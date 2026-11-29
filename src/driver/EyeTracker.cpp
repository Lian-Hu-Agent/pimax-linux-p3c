// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "driver/EyeTracker.h"

#include "common/Log.h"
#include "common/ThreadName.h"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>

namespace pimax {
namespace {

using pimax::tobii::kEpIn;
using pimax::tobii::kEpOut;
using pimax::tobii::kFrameCap;
using pimax::tobii::kFrameHeader;

double hostSecondsNow() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// Take a mutex, but never forever. The IN endpoint is owned by the reader thread for the duration of a
// USB transfer, and a transfer can stall in the kernel (a suspended stream's read once stayed in
// do_proc_bulk for minutes despite a 300 ms timeout). A caller that waited for that lock would freeze
// the wear state machine - and with it SteamVR's standby, which is exactly the bug this bounds.
bool lockWithin(std::mutex &m, int ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!m.try_lock()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

// Frame payloads are TLV streams. Point values carry their own prolog tag and are followed by two
// or three component TLVs, so they must be recognised before the generic scalar path.
struct Reader {
    const uint8_t *p = nullptr;
    size_t n = 0;
    size_t i = 0;
    bool ok = true;

    uint8_t type() const { return p[i]; }
    uint32_t size() const {
        return (static_cast<uint32_t>(p[i + 1]) << 24) | (static_cast<uint32_t>(p[i + 2]) << 16) |
               (static_cast<uint32_t>(p[i + 3]) << 8) | p[i + 4];
    }
    const uint8_t *body() const { return p + i + 5; }
    void skip() { i += 5 + size(); }
    // True when no complete TLV header and body remain. A device frame is untrusted input: a declared
    // size that runs past the buffer must end the walk, not be read through.
    bool done() const { return i + 5 > n || size() > n - i - 5; }

    double scalar(uint8_t t, const uint8_t *b, uint32_t len) {
        if (t == 0x02) {
            if (len < 4) return 0.0;
            return static_cast<double>((b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]);
        }
        if (t == 0x06 || t == 0x07) {
            if (len < 8) return 0.0;
            uint64_t v = 0;
            for (int k = 0; k < 8; ++k) v = (v << 8) | b[k];
            return t == 0x06 ? static_cast<double>(static_cast<int64_t>(v)) : static_cast<double>(v);
        }
        if (t == 0x03) {   // fixed 16.16
            if (len < 4) return 0.0;
            const int32_t v = static_cast<int32_t>((b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]);
            return static_cast<double>(v) / 65536.0;
        }
        if (t == 0x04) {   // Q42
            if (len < 8) return 0.0;
            int64_t v = 0;
            for (int k = 0; k < 8; ++k) v = (v << 8) | b[k];
            return static_cast<double>(v) / static_cast<double>(1ull << 42); // Q42 fixed point
        }
        return 0.0;
    }
};

// Prolog tags for the point values.
constexpr uint32_t kTagColumn = 0x020bb9;
constexpr uint32_t kTagP2dQ42 = 0x021f40;
constexpr uint32_t kTagP2dF16 = 0x021f43;
constexpr uint32_t kTagP3dF16 = 0x031f42;
constexpr uint32_t kTagP3dQ42 = 0x031f41;

}  // namespace

EyeTracker::EyeTracker() = default;
EyeTracker::~EyeTracker() { stop(); }

void EyeTracker::start(uint16_t stream) {
    if (running_.exchange(true)) return;
    stream_ = stream;
    stop_ = false;
    thread_ = std::thread(&EyeTracker::run, this);
    PMX_INFO("eyetracker: reader started (stream 0x%04x)", stream);
}

void EyeTracker::stop() {
    if (!running_.exchange(false)) return;
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    PMX_INFO("eyetracker: reader stopped");
}

bool EyeTracker::latest(Sample &out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!haveSample_) return false;
    out = sample_;
    return true;
}

float EyeTracker::measuredIpd() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ipdMm_;
}

bool EyeTracker::openDevice(std::string &path) {
    const bool found = tobii::findDevice(path);
    if (found) deviceSeenAt_.store(hostSecondsNow());
    return found;
}

bool EyeTracker::sessionInit(int fd, uint16_t stream) {
    (void)fd;
    if (!link_.openSession()) {          // vendor request 0x41 then the hello
        PMX_DEBUG("eyetracker: session open failed");
        return false;
    }
    seq_ = 2;
    if (!link_.initChain(seq_)) return false;
    if (!desired_.load()) {
        // Attached but idle: the link is up and the device is in standby, which is what we want
        // when the headset is on a desk.
        streaming_ = false;
        return true;
    }
    if (!link_.subscribe(stream, seq_)) return false;
    streaming_ = true;
    return true;
}

bool EyeTracker::calibrationBegin(bool keepStreaming) {
    bool expected = false;
    if (!calibrating_.compare_exchange_strong(expected, true)) {
        return false;   // one calibration at a time
    }
    streamingBeforeCalibration_ = desired_.load();
    calibDrained_.store(0);
    // Unsubscribe before the first op unless asked not to: with the stream running and nothing draining
    // it, the device answers 0x20000508 to every calibration command. The reader now drains while
    // calibrating, so keeping the stream is worth testing against Pimax's own behaviour.
    if (!keepStreaming) {
        setStreaming(false);
    } else {
        holdStreaming(true);
    }
    // Let the reader finish whatever read it was already blocked on, so it cannot consume a reply.
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    return true;
}

void EyeTracker::calibrationEnd() {
    if (!calibrating_.load()) return;
    calibrating_.store(false);
    holdStream_.store(false);
    setStreaming(streamingBeforeCalibration_);
}

bool EyeTracker::setLensConfiguration(double halfIpdMm, uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.setLensConfiguration(halfIpdMm, seq_, &code);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::calibrationOpenRealm(uint32_t &realmType, uint32_t &realmId) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    realmType = realmId = 0;
    const bool ok = link_.openRealm(seq_, &realmType, &realmId);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::setDisplayArea(const Point3 &tl, const Point3 &tr, const Point3 &bl,
                                uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.setDisplayArea(tl, tr, bl, seq_, &code);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::getDisplayArea(Point3 &tl, Point3 &tr, Point3 &bl) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    const bool ok = link_.getDisplayArea(seq_, tl, tr, bl);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::calibrationStart(uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.calibrationStart(seq_, &code);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::calibrationPoint3D(double x, double y, double z, uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.calibrationAddPoint3D(x, y, z, seq_, &code);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::calibrationApply(uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.calibrationApply(seq_, &code);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::calibrationStop(uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.calibrationStop(seq_, &code);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::calibrationRetrieve(std::vector<uint8_t> &blob, uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.calibrationRetrieve(seq_, blob, &code);
    requestInFlight_.store(false);
    return ok;
}

bool EyeTracker::calibrationWriteBlob(const std::vector<uint8_t> &blob, uint32_t &code) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    std::lock_guard<std::mutex> in(inMutex_);
    requestInFlight_.store(true);
    code = 0;
    const bool ok = link_.calibrationWriteBlob(blob, seq_, &code);
    requestInFlight_.store(false);
    return ok;
}

void EyeTracker::run() {
    pimax::nameThread("pimax-eye");
    std::string path;
    while (!stop_) {
        if (!openDevice(path)) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        if (!link_.open(path)) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        const int fd = link_.fd();
        if (sessionInit(fd, stream_)) {
            PMX_INFO("eyetracker: session up on %s, streaming", path.c_str());
            lastFrameAt_.store(hostSecondsNow());
            lastParsedAt_.store(hostSecondsNow());
            readLoop(fd);
        }
        streaming_ = false;
        link_.closeSession();
        link_.close();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            haveSample_ = false;
        }
        if (!stop_) {
            PMX_DEBUG("eyetracker: device went away, retrying");
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
}

bool EyeTracker::sendSimple(uint32_t op, uint8_t *payload, size_t n) {
    return link_.send(op, payload, n, seq_);
}

void EyeTracker::holdStreaming(bool on) {
    holdStream_.store(on);
    if (on) {
        setStreaming(true);
    }
}

void EyeTracker::setStreaming(bool on) {
    if (!on && holdStream_.load()) {
        return;   // held for a calibration: the idle/wear gating does not get a vote
    }
    // The desire is the durable part: the reader re-reads it at the top of its loop, so a change made
    // while the endpoint is busy is applied by whoever owns the endpoint rather than lost.
    desired_ = on;
    if (!applyStreaming()) {
        // Bounded, not blocking: the caller is the monitor thread, and it must keep publishing
        // presence/state even when the eye link is wedged.
        PMX_INFO("eyetracker: %s deferred - the endpoint is busy", on ? "resume" : "suspend");
    }
}

bool EyeTracker::applyStreaming() {
    if (!lockWithin(sendMutex_, 200)) return false;
    std::lock_guard<std::mutex> lock(sendMutex_, std::adopt_lock);
    if (!lockWithin(inMutex_, 200)) return false;
    std::lock_guard<std::mutex> in(inMutex_, std::adopt_lock);
    if (!link_.isOpen()) return true;
    if (desired_.load() == streaming_.load()) return true;
    const bool on = desired_.load();
    if (on) {
        if (link_.subscribe(stream_, seq_)) {
            streaming_ = true;
            lastFrameAt_.store(hostSecondsNow());
            lastParsedAt_.store(hostSecondsNow());
            PMX_INFO("eyetracker: streaming resumed");
        } else {
            PMX_INFO("eyetracker: subscribe failed; the reader will retry");
            return false;
        }
    } else {
        // Unsubscribe takes the *same* 20-byte payload as subscribe: two zero bytes, the stream id
        // as a type-2 u32 TLV, then an empty type-0x17 array. The shorter 11-byte form Pimax's
        // runtime sends at session end is accepted but ignored - the device keeps streaming.
        if (link_.unsubscribe(stream_, seq_)) {
            // Read the acknowledgement so a rejection is visible rather than silent.
            uint8_t ack[kFrameCap];
            const int r = link_.readRaw(ack, sizeof ack, 500);
            if (r >= 32) {
                const uint32_t reserved = (static_cast<uint32_t>(ack[24]) << 24) |
                                          (static_cast<uint32_t>(ack[25]) << 16) |
                                          (static_cast<uint32_t>(ack[26]) << 8) | ack[27];
                PMX_INFO("eyetracker: unsubscribe -> %d bytes, status 0x%08x", r, reserved);
            }
            streaming_ = false;
            // Drop the last sample, otherwise the caller keeps republishing a frozen ray.
            std::lock_guard<std::mutex> lock(mutex_);
            haveSample_ = false;
            PMX_INFO("eyetracker: streaming suspended (tracker stays attached)");
        }
    }
    return true;
}

void EyeTracker::readLoop(int fd) {
    static uint8_t buf[kFrameCap];
    uint64_t parsedFrames_ = 0;
    bool announced = false;
    double lastPresenceCheck = 0.0;
    while (!stop_) {
        // A calibration owns the device while it runs. Replies must not be stolen, so nothing is read
        // while a request is in flight - but nothing may be *left unread* either: the device keeps
        // pushing data while it samples, and letting the IN queue back up during a 0.6 s dwell is what
        // made calib-apply answer 0x20000508 after five perfectly good points.
        // A request owns the IN endpoint from its write until its reply is read. Waiting here, rather
        // than only checking the flag inside calibration, covers setLensConfiguration, the display-area
        // queries and the unsubscribe acknowledgement too - all of which are reachable without a
        // calibration session and all of which used to race the reader for their own reply.
        if (requestInFlight_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        // A subscribe/unsubscribe can be asked for at any time; the reader is the one thread that may
        // safely take the endpoint for it, because it is the one that gives the endpoint back.
        if (desired_.load() != streaming_.load()) {
            if (!applyStreaming()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        // Nothing is subscribed, so the endpoint has nothing to give. Polling it anyway is what left a
        // bulk transfer pending for minutes after an unsubscribe - and that transfer held the endpoint
        // lock the wear path needs. Presence is checked from sysfs on a walking pace instead.
        if (!streaming_.load()) {
            const double idleNow = hostSecondsNow();
            if (idleNow - lastPresenceCheck >= 2.0) {
                lastPresenceCheck = idleNow;
                std::string path;
                if (tobii::findDevice(path)) {
                    deviceSeenAt_.store(idleNow);
                } else {
                    deviceSeenAt_.store(0.0);
                    PMX_INFO("eyetracker: device is gone from the bus, releasing the link");
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (calibrating_.load()) {
            uint8_t scratch[2048];
            std::lock_guard<std::mutex> in(inMutex_);
            if (link_.readRaw(scratch, sizeof scratch, 20) > 0) ++calibDrained_;
            continue;
        }
        // Liveness is checked every iteration, not only when a read times out: a stream that keeps
        // delivering frames which never decode would otherwise pass the test forever, which is
        // precisely the state that leaves the wearer on "looking for eyes" with a healthy-looking log.
        if (streaming_.load() && !stop_) {
            const double now = hostSecondsNow();
            const double since = now - lastFrameAt_.load();
            const double sinceParsed = now - lastParsedAt_.load();
            if (since > 2.5) {
                PMX_WARN("eyetracker: subscribed but silent for %.1f s, re-establishing the session",
                         since);
                return;
            }
            if (sinceParsed > 3.0) {
                PMX_WARN("eyetracker: notifications arriving but none decode (last good frame %.1f s "
                         "ago), re-establishing the session", sinceParsed);
                return;
            }
        }
        int n = 0;
        int total = 0;
        {
            // The whole read-and-assemble step holds the endpoint, so a multi-transfer frame cannot be
            // interleaved with a request's reply.
            std::lock_guard<std::mutex> in(inMutex_);
            const double readStart = hostSecondsNow();
            n = link_.readRaw(buf, sizeof buf, 300);
            const int readErr = errno;   // captured here: nothing may run between the call and the check
            // The ioctl asks for 300 ms. Anything much longer means the kernel did not honour it, which
            // is worth saying out loud: it is the state that used to freeze the wear path.
            const double readTook = hostSecondsNow() - readStart;
            if (readTook > 1.5) {
                PMX_WARN("eyetracker: a %.1f s bulk read ignored its 300 ms timeout", readTook);
            }
            const double sampleNow = hostSecondsNow();
            // USBDEVFS_BULK reports a timeout as -1/ETIMEDOUT, exactly like a real failure, so errno is the
            // only thing that separates "nothing to read" from "the device is gone". Treating both alike
            // made the reader tear down a perfectly healthy idle link about once a second.
            const bool timedOut = n < 0 && (readErr == ETIMEDOUT || readErr == EAGAIN || readErr == EINTR);
            if (n > 0) {
                // Traffic is the strongest evidence of presence, and it is what a healthy session produces.
                deviceSeenAt_.store(sampleNow);
            } else if (n < 0 && !timedOut) {
                // A descriptor that has lost its device: say so at once rather than waiting for the timestamp
                // to age, because the driver re-asserting the enable is the whole point of this signal. A
                // stalled endpoint is not the same thing - the device is still there - so its presence is
                // left alone.
                if (readErr == ENODEV || readErr == ENXIO || readErr == ESHUTDOWN) {
                    deviceSeenAt_.store(0.0);
                }
                PMX_INFO("eyetracker: read failed (%s), re-establishing the link", std::strerror(readErr));
                return;
            } else if (sampleNow - lastPresenceCheck >= 2.0) {
                // A read timing out is not evidence of absence: an idle tracker that is simply not streaming
                // times out forever. Enumeration is the only honest check, and it is a sysfs scan, so it runs
                // at a walking pace and only while nothing is arriving.
                lastPresenceCheck = sampleNow;
                std::string path;
                if (tobii::findDevice(path)) {
                    deviceSeenAt_.store(sampleNow);
                } else {
                    deviceSeenAt_.store(0.0);
                    PMX_INFO("eyetracker: device is gone from the bus, releasing the link");
                    return;
                }
            }
            if (n <= 0) continue;
            if (!announced) {
                announced = true;
                PMX_INFO("eyetracker: first read %d bytes, magic %02x%02x%02x%02x", n,
                         buf[8], buf[9], buf[10], buf[11]);
            }
            // An IN envelope announces its total length; a frame can span several transfers.
            const uint32_t need = (static_cast<uint32_t>(buf[4])) |
                                  (static_cast<uint32_t>(buf[5]) << 8) |
                                  (static_cast<uint32_t>(buf[6]) << 16) |
                                  (static_cast<uint32_t>(buf[7]) << 24);
            total = n;
            if (need > static_cast<uint32_t>(n) && need <= sizeof buf) {
                while (static_cast<uint32_t>(total) < need) {
                    const int m = link_.readRaw(buf + total, need - total, 300);
                    if (m <= 0) break;
                    total += m;
                }
                if (static_cast<uint32_t>(total) < need) continue;
            }
        }
        if (total < static_cast<int>(kFrameHeader)) continue;
        if (buf[11] != 0x53) continue;                      // notifications only
        // Any notification proves the stream is alive, whether or not this one decodes into a gaze
        // sample. Subscribing successfully guarantees nothing: the device can accept the subscribe
        // and then fall silent, and without this the driver sits believing it is streaming while the
        // wearer waits for a guide that can never advance past "looking for eyes".
        lastFrameAt_.store(hostSecondsNow());
        if (!streaming_.load()) {
            static double lastNotice = 0.0;
            const double t = hostSecondsNow();
            if (t - lastNotice > 1.0) {
                lastNotice = t;
                PMX_INFO("eyetracker: still receiving frames while suspended (%d bytes)", total);
            }
        }
        const bool parsed = handleFrame(buf, total, hostSecondsNow());
        if (parsed) {
            lastParsedAt_.store(hostSecondsNow());
            // Publish from the reader, so gaze leaves at the device's rate rather than the frame rate. The
            // callback is copied under its own lock and invoked outside it: holding the lock across a runtime
            // call would let anything that sets the callback block the reader.
            SampleCallback callback;
            {
                std::lock_guard<std::mutex> lock(callbackMutex_);
                callback = sampleCallback_;
            }
            if (callback) {
                callback();
            }
        }
        static bool loggedFirst = false;
        if (parsed && !loggedFirst) {
            loggedFirst = true;
            PMX_INFO("eyetracker: first frame decoded (%d bytes)", total);
        }
        if (parsed) {
            if (++parsedFrames_ % 500 == 1) {
                PMX_DEBUG("eyetracker: %llu frames parsed", static_cast<unsigned long long>(parsedFrames_));
            }
        }
    }
}

bool EyeTracker::handleFrame(const uint8_t *frame, int length, double hostTime) {
    if (length < static_cast<int>(kFrameHeader)) return false;
    const uint8_t *p = frame + kFrameHeader;
    const size_t n = static_cast<size_t>(length) - kFrameHeader;
    if (n < 2) return false;

    Sample s;
    Reader r{p, n, 2};       // the payload starts with two bytes before the first prolog
    int column = -1;
    static bool dumpOnce = false;
    const bool dump = !dumpOnce;
    if (dump) {
        char hex[3 * 48 + 1] = {};
        for (int k = 0; k < 48 && k < static_cast<int>(n); ++k)
            std::snprintf(hex + k * 3, 4, "%02x ", p[k]);
        PMX_DEBUG("eyetracker: payload %zu bytes, head: %s", n, hex);
    }
    while (!r.done()) {
        const uint8_t t = r.type();
        if (t == 0x05 && r.size() == 4) {
            const uint8_t *b = r.body();
            const uint32_t tag = (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) |
                                 (static_cast<uint32_t>(b[2]) << 8) | b[3];
            r.skip();
            if (tag == kTagColumn) {
                if (r.done()) break;
                const uint8_t ct = r.type();
                const uint8_t *cb = r.body();
                column = static_cast<int>(r.scalar(ct, cb, r.size()));
                r.skip();
                continue;
            }
            int comps = 0;
            if (tag == kTagP2dQ42 || tag == kTagP2dF16) comps = 2;
            else if (tag == kTagP3dF16 || tag == kTagP3dQ42) comps = 3;
            if (comps) {
                double v[3] = {0, 0, 0};
                for (int k = 0; k < comps && !r.done(); ++k) {
                    const uint8_t vt = r.type();
                    const uint8_t *vb = r.body();
                    v[k] = r.scalar(vt, vb, r.size());
                    r.skip();
                }
                if (comps == 2) {
                    if (column == 0x10) { s.gaze2dLeft[0] = static_cast<float>(v[0]); s.gaze2dLeft[1] = static_cast<float>(v[1]); }
                    else if (column == 0x11) { s.gaze2dRight[0] = static_cast<float>(v[0]); s.gaze2dRight[1] = static_cast<float>(v[1]); }
                    else if (column == 0x17) { s.guide2dRight[0] = static_cast<float>(v[0]); s.guide2dRight[1] = static_cast<float>(v[1]); }
                    else if (column == 0x19) { s.guide2dLeft[0] = static_cast<float>(v[0]); s.guide2dLeft[1] = static_cast<float>(v[1]); }
                }
                if (comps == 3) {
                    switch (column) {
                        // 0x02 sits at +X, which the axis test showed is the wearer's right.
                        case 0x02: for (int k = 0; k < 3; ++k) s.originRight[k] = static_cast<float>(v[k]); break;
                        case 0x08: for (int k = 0; k < 3; ++k) s.originLeft[k] = static_cast<float>(v[k]); break;
                        case 0x04:
                        case 0x0a:
                        case 0x12: {
                            const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                            if (len > 1e-6) for (int k = 0; k < 3; ++k) s.direction[k] = static_cast<float>(v[k] / len);
                            break;
                        }
                        default: break;
                    }
                }
                continue;
            }
            continue;
        }
        const double v = r.scalar(t, r.body(), r.size());
        r.skip();
        switch (column) {
            case 0x06: s.pupilRightMm = static_cast<float>(v); s.rightValid = v > 0.0; break;
            case 0x0c: s.pupilLeftMm = static_cast<float>(v); s.leftValid = v > 0.0; break;
            case 0x0f: s.counter = static_cast<uint32_t>(v); break;
            case 0x01: s.deviceTimeUs = static_cast<int64_t>(v); break;
            default: break;
        }
    }

    if (dump) {
        dumpOnce = true;
        PMX_DEBUG("eyetracker: parsed column=%d pupils=%.2f/%.2f dir=%.2f,%.2f,%.2f origins=(%.1f,%.1f,%.1f)/(%.1f,%.1f,%.1f)",
                 column, s.pupilLeftMm, s.pupilRightMm, s.direction[0], s.direction[1], s.direction[2],
                 s.originLeft[0], s.originLeft[1], s.originLeft[2],
                 s.originRight[0], s.originRight[1], s.originRight[2]);
    }
    s.valid = s.leftValid || s.rightValid;
    s.hostTime = hostTime;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const float dx = s.originLeft[0] - s.originRight[0];
        const float dy = s.originLeft[1] - s.originRight[1];
        const float dz = s.originLeft[2] - s.originRight[2];
        const float ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (s.leftValid && s.rightValid && ipd > 20.0f && ipd < 90.0f) ipdMm_ = ipd;
        sample_ = s;
        haveSample_ = true;
        samplesDecoded_.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

}  // namespace pimax
