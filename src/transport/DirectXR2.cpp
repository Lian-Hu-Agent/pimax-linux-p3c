// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "DirectXR2.h"

#include "common/ThreadName.h"


#include <cmath>

#include "../common/Bytes.h"
#include "../common/Log.h"
#include "Layouts.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <unistd.h>
#include <cstring>

namespace pimax {

namespace {
constexpr uint16_t kPimaxVendorId = 0x34A4;
constexpr size_t kReportSize = 1024;
constexpr size_t kMaxPayload = kReportSize - 9; // type + two u32 lengths
// data1's length is one byte in the framing, so a command name or text longer than this is
// truncated on the wire and parsed by the device as a different command. Refuse it instead.
constexpr size_t kMaxData1 = 255;

uint64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
} // namespace

DirectXR2::DirectXR2() = default;

DirectXR2::~DirectXR2() { stop(); }

bool DirectXR2::findCandidate(HidRawInfo &out, std::string *reason) {
    HidRawInfo fallback;
    bool haveFallback = false;
    for (const auto &info : HidRaw::enumerate()) {
        if (info.vendorId != kPimaxVendorId) {
            continue;
        }
        if (info.maxInputReport != kReportSize) {
            continue;
        }
        if (info.usagePage < 0xFF00) {
            continue;
        }
        if (info.interfaceNumber == 2) {
            out = info;
            return true;
        }
        if (!haveFallback) {
            fallback = info;
            haveFallback = true;
        }
    }
    if (haveFallback) {
        out = fallback;
        return true;
    }
    if (reason) {
        *reason = "no 34a4 hidraw interface with vendor usage page and 1024-byte reports";
    }
    return false;
}

std::string DirectXR2::cString(const uint8_t *data, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && data[len] != 0) {
        ++len;
    }
    return std::string(reinterpret_cast<const char *>(data), len);
}

bool DirectXR2::openAndIdentify() {
    HidRawInfo candidate;
    if (!findCandidate(candidate)) {
        PMX_DEBUG("xr2: no candidate interface found");
        return false;
    }
    PMX_INFO("xr2: candidate %s pid=%04x iface=%d usage=%04x", candidate.path.c_str(),
             candidate.productId, candidate.interfaceNumber, candidate.usagePage);
    if (!hid_.open(candidate.path, true)) {
        return false;
    }
    hid_.info() = candidate;
    return true;
}

int DirectXR2::readReportWithTimeout(uint8_t *buffer, size_t size, int timeoutMs) {
    const uint64_t deadline = nowMs() + static_cast<uint64_t>(timeoutMs);
    for (;;) {
        const int ready = hid_.waitReadable(10);
        if (ready < 0) {
            return -1;
        }
        if (ready > 0) {
            const int n = hid_.readReport(buffer, size);
            if (n < 0) {
                return -1;
            }
            if (n > 0) {
                return n;
            }
        }
        if (nowMs() >= deadline) {
            return 0;
        }
    }
}

bool DirectXR2::writeFrame(ReportType type, const std::string &data1,
                          const std::string &data2) {
    if (!hid_.isOpen()) {
        return false;
    }
    if (data1.size() > kMaxData1 || data2.size() > kMaxPayload ||
        data1.size() + data2.size() > kMaxPayload) {
        return false;
    }
    // Framing verified against a Windows USBPcap capture (2026-11-04):
    //   [type(1)][len1(1)][pad(3)][len2(u32 LE)][data1][data2]
    // Type 0x0C = setprop, 0x2C = get, 0x1C = ioctl, 0x05 = info.
    // The type byte is mandatory: without it the device sees the length as an
    // invalid type and silently ignores the command. The offsets live in
    // Layouts.h with static_asserts; a stack array keeps the 1 KiB frame off the
    // heap, and every command in this file builds one this way.
    std::array<uint8_t, kReportSize> request{};
    auto &header = layouts::wireView<layouts::RequestHeader>(request.data());
    header.type = static_cast<uint8_t>(type);
    header.len1 = static_cast<uint8_t>(data1.size());
    header.len2 = static_cast<uint32_t>(data2.size());
    constexpr size_t kPayload = layouts::RequestHeader::kPayloadOffset;
    std::memcpy(request.data() + kPayload, data1.data(), data1.size());
    std::memcpy(request.data() + kPayload + data1.size(), data2.data(), data2.size());

    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(request.data(), request.size());
}

bool DirectXR2::query(ReportType type, const std::string &data1,
                      const std::string &data2, std::string &outName,
                      std::string &outValue, int timeoutMs) {
    std::lock_guard<std::mutex> exchange(requestMutex_);
    // Taken before the write: a reply captured earlier must not be mistaken for this command's answer.
    const uint64_t before = replySeq_.load();
    if (!writeFrame(type, data1, data2)) {
        return false;
    }
    const uint64_t deadline = nowMs() + static_cast<uint64_t>(timeoutMs);
    while (nowMs() < deadline) {
        if (replySeq_.load() != before) {
            std::lock_guard<std::mutex> lock(replyMutex_);
            outName = replyName_;
            outValue = replyValue_;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

bool DirectXR2::send(ReportType type, const std::string &data1) {
    return writeFrame(type, data1, std::string());
}

bool DirectXR2::send(const std::string &data1, const std::string &data2) {
    if (!hid_.isOpen()) {
        return false;
    }
    if (data1.size() > kMaxData1 || data2.size() > kMaxPayload ||
        data1.size() + data2.size() > kMaxPayload) {
        return false;
    }
    std::array<uint8_t, kReportSize> request{};
    auto &header = layouts::wireView<layouts::RequestHeader>(request.data());
    header.type = static_cast<uint8_t>(ReportType::SetProperty);
    header.len1 = static_cast<uint8_t>(data1.size());
    header.len2 = static_cast<uint32_t>(data2.size());
    constexpr size_t kPayload = layouts::RequestHeader::kPayloadOffset;
    std::memcpy(request.data() + kPayload, data1.data(), data1.size());
    std::memcpy(request.data() + kPayload + data1.size(), data2.data(), data2.size());
    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(request.data(), request.size());
}

void DirectXR2::runHandshake(bool identifyOnly) {
    // ReadHmdInfo: the one request that is not a named query. It is a bare
    // 0x05 type with a single 0x06 length byte, matching DriverXR2's bring-up.
    {
        // Not RequestHeader: DriverXR2 sends this one with a single length byte of 6 and a
        // zero byte after it, rather than the u32 second length every other command carries.
        std::array<uint8_t, kReportSize> request{};
        request[0] = 0x05;
        request[1] = 0x06;
        request[2] = 0x00;
        std::lock_guard<std::mutex> lock(ioMutex_);
        if (!hid_.writeReport(request.data(), request.size())) {
            PMX_ERROR("xr2: failed to send HMD info request");
            return;
        }
        std::array<uint8_t, kReportSize> reply{};
        const uint64_t deadline = nowMs() + 2000;
        while (nowMs() < deadline) {
            const int n = readReportWithTimeout(reply.data(), reply.size(), 50);
            if (n <= 0) {
                continue;
            }
            if ((reply[0] & 0x0F) != 0x06 || n < 0x40) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(infoMutex_);
                info_.protoVersion = reply[1];
                info_.flag = reply[2];
                info_.modelName = cString(reply.data() + 3, 6);
                info_.serialNumber = cString(reply.data() + 9, 20);
                info_.productName = cString(reply.data() + 29, 20);
                info_.valid = true;
            }
            break;
        }
    }

    if (!info_.valid) {
        PMX_ERROR("xr2: no HMD info reply");
        return;
    }

    PMX_INFO("xr2: proto=%u model='%s' serial='%s' product='%s'", info_.protoVersion,
             info_.modelName.c_str(), info_.serialNumber.c_str(),
             info_.productName.c_str());

    if (identifyOnly) {
        return;
    }

    if (info_.protoVersion > 0x13) {
        send(ReportType::SetProperty, "setprop screen_state 1");
    }
    if (info_.protoVersion > 0x14) {
        send(ReportType::SetProperty, "setprop control_signal_restart_runtime 0");
    }

    // Informational only. This firmware generation never gates bring-up on it,
    // and no Pimax account, licence or cloud service is involved.
    std::string name, value;
    if (query(ReportType::Get, "getDeviceAuthState", "", name, value, 1500)) {
        PMX_INFO("xr2: auth state present (%zu bytes, informational)", value.size());
    }

    // Dynamic video control needs proto >= 0x16. Crystal OG firmware 0x15
    // rejects it; that is expected and harmless.
    if (query(ReportType::Ioctl, "piPcSwicthIoctl", "getVideoCtrlInfo 1", name, value,
              1500)) {
        PMX_INFO("xr2: video ctrl info '%s'", value.c_str());
    } else {
        PMX_DEBUG("xr2: video ctrl info unavailable (expected below proto 0x16)");
    }
}

bool DirectXR2::start(bool identifyOnly) {
    if (running_.load()) {
        return true;
    }
    // readLoop clears running_ and returns when the device goes away, leaving thread_
    // joinable. Assigning a new std::thread over a joinable one calls std::terminate, and
    // because this runs on the driver's monitor thread that aborts vrserver itself. Reap
    // the finished thread and its stale handle first, before opening a new one.
    if (thread_.joinable()) {
        thread_.join();
        hid_.close();
    }
    {
        std::lock_guard<std::mutex> lock(infoMutex_);
        info_ = {};
    }
    if (!openAndIdentify()) {
        return false;
    }
    runHandshake(identifyOnly);
    if (!info_.valid) {
        hid_.close();
        return false;
    }
    stopping_.store(false);
    running_.store(true);
    thread_ = std::thread(&DirectXR2::readLoop, this);
    return true;
}


void DirectXR2::stop() {
    // Join regardless of running_. readLoop may already have cleared running_ and left a
    // joinable thread behind; letting that reach ~std::thread terminates the process, and
    // that happens during a normal quit.
    stopping_.store(true);
    running_.store(false);
    if (thread_.joinable()) {
        thread_.join();
    }
    hid_.close();
    {
        std::lock_guard<std::mutex> lock(infoMutex_);
        info_ = {};
    }
}

void DirectXR2::readLoop() {
    pimax::nameThread("pimax-hid");
    std::array<uint8_t, kReportSize> buffer{};
    // The device stops feeding the interrupt endpoint after a short while unless the node
    // is opened again: measured by watching report counters freeze while a second reader
    // opening hidraw revived the stream for both. Nothing reports an error, so this
    // watchdog is what notices - without it the telemetry silently dies and every pose the
    // driver publishes goes stale.
    auto lastReport = std::chrono::steady_clock::now();
    auto lastReopen = std::chrono::steady_clock::now();
    uint64_t lastAcceptedAtRearm = 0;
    // Back off while nothing is arriving: re-arming a node whose controllers are simply asleep
    // is pure churn, and churn is what makes SteamVR rebuild the controller render models and
    // overflow the compositor's Vulkan transfer ring. Fast recovery is kept for the real stall
    // case by resetting the delay as soon as samples flow again.
    auto rearmDelay = std::chrono::seconds(6);   // fixed cadence, see below
    while (!stopping_.load()) {
        // The device stops relaying CONTROLLER reports about ten seconds after the node is
        // opened, while headset telemetry keeps flowing; re-opening the node revives them.
        //
        // Re-arm only when that has actually happened - judged by the accepted-controller
        // counter not moving since the last check. The previous version re-opened on a blanket
        // 6-second timer, which churned the node ~24 times in two minutes even while the relay
        // was healthy; each churn makes SteamVR tear down and rebuild the controller render
        // models and status icons, and those uploads are what overflow the compositor's Vulkan
        // transfer ring ("transfer ring buffer overflow; transfer size 71100") and abort it.
        if (std::chrono::steady_clock::now() - lastReopen > rearmDelay) {
            lastReopen = std::chrono::steady_clock::now();
            uint64_t accepted = 0;
            {
                std::lock_guard<std::mutex> lock(controllerMutex_);
                accepted = controllerStats_.accepted;
            }
            if (accepted == lastAcceptedAtRearm) {
                const std::string path = hid_.info().path;
                if (!path.empty()) {
                    PMX_INFO("xr2: controller relay idle at %llu samples, re-arming (next in %lld s)",
                             static_cast<unsigned long long>(accepted),
                             static_cast<long long>(rearmDelay.count() * 2));
                    hid_.close();
                    if (!hid_.open(path, true)) {
                        PMX_WARN("xr2: could not re-arm %s", path.c_str());
                        break;
                    }
                }
                // Keep the re-arm cadence fixed and short. Validity is held for lostMs (10 s),
                // so reviving every 6 s means the pose never expires and SteamVR never tears the
                // controller render models down - the rebuild is what overflowed the compositor.
                (void)rearmDelay;
            } else {
                rearmDelay = std::chrono::seconds(6);
            }
            lastAcceptedAtRearm = accepted;
        }
        {
            counters_.loopIterations.fetch_add(1, std::memory_order_relaxed);
        }
        const int ready = hid_.waitReadable(100);
        if (ready < 0) {
            PMX_WARN("xr2: device disconnected");
            break;
        }
        if (ready == 0) {
            {
                counters_.pollTimeouts.fetch_add(1, std::memory_order_relaxed);
            }
            if (std::chrono::steady_clock::now() - lastReport > std::chrono::seconds(3)) {
                PMX_WARN("xr2: no reports for 3 s, reopening the device");
                break;
            }
            continue;
        }
        const int n = hid_.readReport(buffer.data(), buffer.size());
        if (n < 0) {
            PMX_WARN("xr2: read failed");
            break;
        }
        if (n == 0) {
            {
                counters_.emptyReads.fetch_add(1, std::memory_order_relaxed);
            }
            // Empty reads are not benign here: after the device stalls, the endpoint keeps
            // reporting readable while every read returns nothing, so the timeout branch
            // above is never reached and the stream dies silently. Treat a few seconds of
            // it as a stall and reopen.
            if (std::chrono::steady_clock::now() - lastReport > std::chrono::seconds(3)) {
                PMX_WARN("xr2: reads returning empty for 3 s, reopening the device");
                break;
            }
            continue;
        }
        lastReport = std::chrono::steady_clock::now();
        dispatch(buffer.data(), static_cast<size_t>(n));
    }
    running_.store(false);
}

void DirectXR2::dispatch(const uint8_t *data, size_t size) {
    {
        counters_.reports.fetch_add(1, std::memory_order_relaxed);
    }
    if (rawCallback_) {
        rawCallback_(data, size);
    }
    {
        std::lock_guard<std::mutex> lock(controllerMutex_);
        switch (data[0]) {
            case 0x52: ++controllerStats_.raw52; break;
            case 0x53: ++controllerStats_.raw53; break;
            case 0x72: ++controllerStats_.raw72; break;
            case 0x73: ++controllerStats_.raw73; break;
            default: ++controllerStats_.rawOther; break;
        }
    }
    // 0x19: device status. Keep the first word and a sequence number; the exact
    // bit for the wearer sensor is being confirmed, so nothing is assumed here.
    if (data[0] == 0x19 && size >= sizeof(layouts::Status19)) {
        const auto &status = layouts::wireView<layouts::Status19>(data);
        latestStatus_.store(status.word);
        statusSequence_.fetch_add(1);
    }
    // 0x2C: reply to a get/ioctl command, same framing as the command itself:
    // [type][len1][pad3][len2 u32 LE][name][value]. Captured here because this is the only thread that reads the
    // device; a caller reading the fd directly raced the relay and lost roughly half of its answers.
    // 0x1C is the reply to an ioctl, 0x2C to a get; both carry the same name/value framing.
    if ((data[0] == 0x1C || data[0] == 0x2C) && size >= sizeof(layouts::ReplyHeader)) {
        const auto &reply = layouts::wireView<layouts::ReplyHeader>(data);
        const uint32_t nameLen = reply.nameLen;
        const uint32_t valueLen = reply.valueLen;
        if (nameLen <= 400 && valueLen <= 700 &&
            static_cast<size_t>(size) >= layouts::ReplyHeader::kPayloadOffset + nameLen + valueLen) {
            std::lock_guard<std::mutex> lock(replyMutex_);
            const char *payload = reinterpret_cast<const char *>(data) + layouts::ReplyHeader::kPayloadOffset;
            replyName_.assign(payload, nameLen);
            replyValue_.assign(payload + nameLen, valueLen);
            replySeq_.fetch_add(1);
        }
    }

    // 0x1B: IPD report. Same type byte back, float32 millimetres at offset 1.
    if (data[0] == 0x1B && size >= sizeof(layouts::Ipd1B)) {
        const float mm = layouts::wireView<layouts::Ipd1B>(data).millimetres;
        if (mm >= 20.0f && mm <= 100.0f) {
            latestIpd_.store(mm);
            ipdSequence_.fetch_add(1);
        }
    }
    // Controller relay. The two hands arrive on the same interface as everything else,
    // distinguished by the full type byte rather than its low nibble: the left uses
    // 0x72/0x52 and the right 0x73/0x53, and bit 0x20 toggles for reasons not yet
    // known. Matching on the nibble would drop the left hand, whose byte ends in 2.
    {
        const uint8_t base = static_cast<uint8_t>(data[0] & 0xDF);
        const int hand = base == 0x53 ? 1 : (base == 0x52 ? 0 : -1);
        if (hand >= 0 && size >= 0x3E) {
            const auto &report = layouts::wireView<layouts::Controller72>(data);
            std::lock_guard<std::mutex> statLock(controllerMutex_);
            ++controllerStats_.seen;
            ControllerSample c;
            c.type = data[0];
            c.timestampNs = report.timestampNs;
            c.px = report.position[0];
            c.py = report.position[1];
            c.pz = report.position[2];
            c.qx = report.quat[0];
            c.qy = report.quat[1];
            c.qz = report.quat[2];
            c.qw = report.quat[3];
            c.stickX = report.stickX;
            c.stickY = report.stickY;
            c.buttons = report.buttons;
            c.flags = report.touch;
            c.battery = report.battery;
            c.trigger = report.trigger;
            c.grip = report.grip;
            const float qnorm = c.qx * c.qx + c.qy * c.qy + c.qz * c.qz + c.qw * c.qw;
            const float pmag = std::sqrt(c.px * c.px + c.py * c.py + c.pz * c.pz);
            if (c.timestampNs == 0) {
                ++controllerStats_.noTimestamp;
            } else if (!(qnorm > 0.5f && qnorm < 1.5f)) {
                ++controllerStats_.badQuat;
            } else if (!(std::isfinite(pmag) && pmag < 50.0f)) {
                ++controllerStats_.badPos;
            } else {
                controllerSamples_[hand] = c;
                ++controllerSequences_[hand];
                ++controllerStats_.accepted;
            }
            return;
        }
    }
    const uint8_t type = data[0] & 0x0F;
    if (type == 0x01) { // stream report, full type 0x31
        if (size < sizeof(layouts::Stream31)) {
            return;
        }
        const auto &report = layouts::wireView<layouts::Stream31>(data);
        ImuSample sample;
        sample.flags = report.type;
        // Byte 0x89 of the telemetry report is the nose-cavity proximity
        // sensor. It was found by covering the sensor while the headset lay
        // still: it is the only byte in the record that moved, and it is
        // active-low.
        presenceRaw_.store(report.screenState);
        onHeadRaw_.store(report.proximity);
        onHeadSequence_.fetch_add(1);
        buttonsRaw_.store(report.keys);
        buttonsSequence_.fetch_add(1);
        presenceSequence_.fetch_add(1);
        sample.timestampNs = report.timestampNs;
        sample.qx = report.quat[0];
        sample.qy = report.quat[1];
        sample.qz = report.quat[2];
        sample.qw = report.quat[3];
        sample.wx = report.gyro[0];
        sample.wy = report.gyro[1];
        sample.wz = report.gyro[2];
        // The field the protocol documentation calls acceleration (0x31) is identically
        // zero on this headset - it is the device's own 6DoF velocity, and the device
        // cannot run SLAM while VST streams. The vector at 0x09 is the real physical
        // field, in units of g and in body axes (norm ~1.081 at rest). Feeding the
        // zeros to a visual-inertial estimator leaves it with no gravity, so it cannot
        // initialise and the state diverges - which is exactly what happened.
        //
        // 0x09 is the GRAVITY DIRECTION in body axes while VST runs, not an
        // accelerometer. Three observations force that reading:
        //
        //   - its magnitude is about 1 and does not change with motion: a shake at
        //     222 deg/s left it flat at 0.16-0.33, where an accelerometer would spike;
        //   - rotating it by the device attitude gives a constant world vector
        //     (sd 0.0003) - a world-fixed direction, which is gravity;
        //   - it reads ~0.2 rather than ~1 while the headset's gravity alignment has not
        //     yet settled, and ~1.03 once it has.
        //
        // So the telemetry carries no accelerometer at all. The fields read here are left
        // at zero rather than filled with a direction masquerading as acceleration.
        sample.ax = 0.0f;
        sample.ay = 0.0f;
        sample.az = 0.0f;
        // The gravity direction itself is kept, so consumers can synthesise the
        // accelerometer reading a stationary IMU would produce. It is left unnormalised
        // because its magnitude carries information: it reads about 0.2 while the
        // headset's gravity alignment is settling and about 1.03 once it has.
        sample.gx = report.posOrGravity[0];
        sample.gy = report.posOrGravity[1];
        sample.gz = report.posOrGravity[2];
        // Same bytes, other meaning: while SLAM runs this is the headset's map position.
        sample.mapX = sample.gx;
        sample.mapY = sample.gy;
        sample.mapZ = sample.gz;
        // The headset's own 6DoF position. It reads exactly zero while VST is enabled -
        // the device cannot run its SLAM and stream the cameras to the host at once - so
        // a zero here means "not tracking on the device", not "at the origin".
        // Battery percentage, little-endian u32 at 0x6D. Verified against the headset's
        // own Android battery service: 44, 51 and 47 across an hour of discharge, then
        // 97 immediately after a pack swap, matching dumpsys battery each time.
        // One byte at 0x6D, and nothing to do with the wear flag next door at 0x6E. Reading the four
        // bytes of a little-endian u32 from 0x6D folded the wear flag in as bits 8..15, so a worn
        // sample decoded as 256 + percent and was rejected - battery only ever arrived off-head. The
        // two are independent fields; `pimax-probe selftest` fails if they are ever merged again.
        const uint8_t battery = report.batteryPercent;
        if (battery <= 100) {
            batteryPercent_.store(static_cast<int>(battery));
            batterySequence_.fetch_add(1);
        }
        sample.px = report.velocity[0];
        sample.py = report.velocity[1];
        sample.pz = report.velocity[2];
        if (sample.timestampNs == 0) {
            return;
        }
        const float norm = sample.qx * sample.qx + sample.qy * sample.qy +
                           sample.qz * sample.qz + sample.qw * sample.qw;
        if (!(norm > 0.5f && norm < 1.5f)) {
            counters_.decodeErrors.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(imuMutex_);
            latest_ = sample;
            ++imuSequence_;
        }
        {
            counters_.imuReports.fetch_add(1, std::memory_order_relaxed);
        }
        if (imuCallback_) {
            imuCallback_(sample);
        }
        return;
    }
    if (type == 0x03) { // second motion stream (0x43/0x53)
        if (size < sizeof(layouts::SecondStream3)) {
            return;
        }
        const auto &report = layouts::wireView<layouts::SecondStream3>(data);
        RawMotionSample sample;
        sample.type = report.type;
        sample.timestampNs = report.timestampNs;
        for (int i = 0; i < 7; ++i) {
            sample.values[i] = report.values[i];
        }
        if (sample.timestampNs == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(rawMutex_);
        latestRaw_ = sample;
        ++rawSequence_;
        return;
    }
    if (type == 0x06) { // controller announcement
        if (size < sizeof(layouts::Announce06)) {
            return;
        }
        const auto &report = layouts::wireView<layouts::Announce06>(data);
        ControllerAnnouncement announce;
        announce.index = report.index;
        announce.modelName = cString(data + layouts::Announce06::kModelOffset, sizeof(report.model));
        announce.serialNumber = cString(data + layouts::Announce06::kSerialOffset, sizeof(report.serial));
        announce.productName = cString(data + layouts::Announce06::kProductOffset, sizeof(report.product));
        // The device repeats this announcement every few seconds. Logging each one wrote fifty lines an hour
        // that said nothing new and buried the ones that did; the values and their order identify it.
        const std::string key = announce.modelName + "\x1f" + announce.serialNumber + "\x1f" +
                                announce.productName;
        const bool announceChanged =
            announce.index < 2 && lastAnnounce_[announce.index] != key;
        if (announce.index < 2) lastAnnounce_[announce.index] = key;
        if (announceChanged)
        PMX_INFO("xr2: controller %d model='%s' serial='%s' product='%s'",
                 announce.index, announce.modelName.c_str(),
                 announce.serialNumber.c_str(), announce.productName.c_str());
        if (announceCallback_) {
            announceCallback_(announce);
        }
        return;
    }
    if (type == 0x0C) { // property push / reply
        // Note the u32 name length at 0x01: the firmware frames a 0x0C with four bytes here, not
        // the single byte a 0x1C command carries. Property0C exists so that difference is a field
        // name rather than something to re-derive from a capture next time.
        if (size >= sizeof(layouts::Property0C)) {
            const auto &reply = layouts::wireView<layouts::Property0C>(data);
            const uint32_t nameLen = reply.nameLen;
            const uint32_t valueLen = reply.valueLen;
            constexpr size_t kPayload = layouts::Property0C::kPayloadOffset;
            if (nameLen <= 400 && valueLen <= 700 && size >= kPayload + nameLen + valueLen) {
                PMX_DEBUG("xr2: property '%s' = '%.*s'",
                          cString(data + kPayload, nameLen).c_str(), static_cast<int>(valueLen),
                          reinterpret_cast<const char *>(data + kPayload + nameLen));
                return;
            }
        }
    }
    {
        counters_.unknownReports.fetch_add(1, std::memory_order_relaxed);
    }
    if (size > 0) {
        PMX_TRACE("xr2: unhandled report type 0x%02X len=%zu", data[0], size);
    }
}

bool DirectXR2::latestImu(ImuSample &out, uint64_t *sequence) const {
    std::lock_guard<std::mutex> lock(imuMutex_);
    if (imuSequence_ == 0) {
        return false;
    }
    out = latest_;
    if (sequence) {
        *sequence = imuSequence_;
    }
    return true;
}

bool DirectXR2::latestController(int index, ControllerSample &out, uint64_t *sequence) const {
    if (index < 0 || index >= kControllerCount) {
        return false;
    }
    std::lock_guard<std::mutex> lock(controllerMutex_);
    if (controllerSequences_[index] == 0) {
        return false;
    }
    out = controllerSamples_[index];
    if (sequence != nullptr) {
        *sequence = controllerSequences_[index];
    }
    return true;
}

bool DirectXR2::latestRawMotion(RawMotionSample &out, uint64_t *sequence) const {
    std::lock_guard<std::mutex> lock(rawMutex_);
    if (rawSequence_ == 0) {
        return false;
    }
    out = latestRaw_;
    if (sequence) {
        *sequence = rawSequence_;
    }
    return true;
}

DirectXR2::Stats DirectXR2::stats() const {
    Stats out;
    out.loopIterations = counters_.loopIterations.load(std::memory_order_relaxed);
    out.emptyReads = counters_.emptyReads.load(std::memory_order_relaxed);
    out.pollTimeouts = counters_.pollTimeouts.load(std::memory_order_relaxed);
    out.reports = counters_.reports.load(std::memory_order_relaxed);
    out.imuReports = counters_.imuReports.load(std::memory_order_relaxed);
    out.unknownReports = counters_.unknownReports.load(std::memory_order_relaxed);
    out.decodeErrors = counters_.decodeErrors.load(std::memory_order_relaxed);
    return out;
}

void DirectXR2::setAnnounceCallback(AnnounceCallback callback) {
    announceCallback_ = std::move(callback);
}

void DirectXR2::setRawReportCallback(RawReportCallback callback) {
    rawCallback_ = std::move(callback);
}

void DirectXR2::setImuCallback(ImuCallback callback) {
    imuCallback_ = std::move(callback);
}

bool DirectXR2::setProperty(const std::string &assignment) {
    return send("setprop " + assignment, std::string());
}

bool DirectXR2::ioctl(const std::string &command) {
    // The PcSwitch channel carries the command name in data1 and the argument
    // in data2, with no space between them on the wire.
    return send("piPcSwicthIoctl", command);
}

bool DirectXR2::video(const std::string &mode) {
    lastVideoMode_ = mode;
    return ioctl("video " + mode);
}

// "powerOffHmd" is what pi_server sends for its shut_down_hmd config key, but this firmware
// has no such method: the headset resolves an unknown ioctl name against
// com.pimax.vrwiredmode.PimaxApi by reflection and logs
//   NoSuchMethodError: no static method ... PimaxApi;.powerOffHmd(...)
// "shutDown" is the name that exists, and it is what Pimax Play's own SDK call
// (piplay_support_shutdown_hmd -> SetIntConfig("shutdown_hmd")) ends up sending.
bool DirectXR2::powerOff() { return rawIoctl("shutDown", std::string()); }
bool DirectXR2::reboot() { return ioctl("rebootHmd"); }

bool DirectXR2::execShCmd(const std::string &command) {
    return rawIoctl("execShCmd", command);
}

bool DirectXR2::sendControllerHaptic(int index, float amplitude, uint32_t effectMs) {
    if (!hid_.isOpen()) {
        return false;
    }
    // Layout taken from the headset's own handler, which reads the device id at payload[1], an IEEE
    // float amplitude at [2..5] and an int32 effect time in milliseconds at [6..9]. The float matters:
    // sending an integer where it expects a float produces a denormal near zero, which is silent.
    std::array<uint8_t, kReportSize> frame{};
    frame[0] = 0x1D;
    frame[1] = static_cast<uint8_t>(index & 0x01);
    std::memcpy(frame.data() + 2, &amplitude, sizeof amplitude);
    std::memcpy(frame.data() + 6, &effectMs, sizeof effectMs);
    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(frame.data(), frame.size());
}

bool DirectXR2::powerOffController(int index) {
    // Same node and value PiCtrlSvr::controllerIoctl writes for the name "wPoweroff": the service
    // maps id 0 to controller_left and anything else to controller_right, and writes "1".
    const char *side = index == 0 ? "controller_left" : "controller_right";
    char command[256];
    std::snprintf(command, sizeof(command),
                  "echo 1 > /sys/class/pimax_controller/%s/poweroff", side);
    return execShCmd(command);
}

bool DirectXR2::powerOffControllers() {
    // Two separate writes: PiCtrlSvr's wPoweroff takes one controller id per call.
    const bool left = powerOffController(0);
    const bool right = powerOffController(1);
    return left && right;
}
bool DirectXR2::sleep() { return ioctl("gotoSleep"); }
bool DirectXR2::turnOffScreen() { return ioctl("turnOffScreen"); }

bool DirectXR2::screenStandby(bool standby, double refreshHz) {
    // Reproduces DriverXR2::turnOffScreen (pi_server FUN_1400f3a00), which is
    // named after its log line but actually sends an ioctl whose data1 is the
    // ASCII command "gotoSleep":
    //   payload[0] = 0x1C (ioctl), payload[1] = length, payload[9..] = "gotoSleep"
    // Sending it as type 0x0C (a setprop) does nothing, which is why the type
    // has to be explicit here.
    if (standby) {
        // Proven on hardware: this blanks the panels. (A "failed" return here
        // only means no reply arrived within the timeout - the write itself
        // lands, and the panel goes dark.)
        return rawIoctl("gotoSleep", std::string());
    }
    // Waking is not documented anywhere in the runtime: the decompiled code only
    // ever implements the off direction. Re-asserting the video mode is the
    // command the headset already accepts to drive the panel, so use that - with
    // the configured rate, not a guess, so a wake cannot silently drop the panel
    // to a different refresh rate.
    char mode[16];
    std::snprintf(mode, sizeof(mode), "%d", static_cast<int>(refreshHz + 0.5));
    lastVideoMode_ = mode;
    return video(lastVideoMode_);
}

bool DirectXR2::rawPacket(ReportType type, const std::vector<uint8_t> &payload) {
    if (!hid_.isOpen() || payload.size() > kMaxPayload) {
        return false;
    }
    std::array<uint8_t, kReportSize> request{};
    request[0] = static_cast<uint8_t>(type);
    std::memcpy(request.data() + 1, payload.data(), payload.size());
    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(request.data(), request.size());
}

bool DirectXR2::rawIoctl(const std::string &command, const std::string &argument) {
    // Write only: the device acknowledges ioctls by acting on them, not by
    // replying, so waiting for a reply would report a false failure.
    return writeFrame(ReportType::Ioctl, command, argument);
}

bool DirectXR2::setSlamType(int type) {
    return setProperty("persist.sys.pmx.slam.type " + std::to_string(type)) &&
           setProperty("slam_type " + std::to_string(type));
}

bool DirectXR2::sendTextCommand(const std::string &text) {
    if (!hid_.isOpen() || text.size() > kMaxData1) {
        return false;
    }
    std::array<uint8_t, kReportSize> request{};
    auto &header = layouts::wireView<layouts::TextHeader>(request.data());
    header.type = 0x0E;
    header.len = static_cast<uint8_t>(text.size());
    std::memcpy(request.data() + layouts::TextHeader::kPayloadOffset, text.data(), text.size());
    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(request.data(), request.size());
}

bool DirectXR2::setVstEnabled(bool enabled) {
    return setProperty(std::string("persist.sys.pmx.vst.enable ") + (enabled ? "1" : "0"));
}

bool DirectXR2::latestStatus(uint32_t &word, uint64_t *sequence) const {
    const uint64_t seq = statusSequence_.load();
    if (seq == 0) {
        return false;
    }
    word = latestStatus_.load();
    if (sequence) {
        *sequence = seq;
    }
    return true;
}

bool DirectXR2::latestButtons(uint8_t &value, uint64_t *sequence) const {
    std::lock_guard<std::mutex> lock(imuMutex_);
    value = buttonsRaw_.load();
    const uint64_t seq = buttonsSequence_.load();
    if (sequence != nullptr) {
        *sequence = seq;
    }
    return seq != 0;
}

bool DirectXR2::latestScreenState(uint8_t &value, uint64_t *sequence) const {
    const uint64_t seq = presenceSequence_.load();
    if (seq == 0) {
        return false;
    }
    value = presenceRaw_.load();
    if (sequence) {
        *sequence = seq;
    }
    return true;
}

bool DirectXR2::latestOnHead(uint8_t &value, uint64_t *sequence) const {
    const uint64_t seq = onHeadSequence_.load();
    if (seq == 0) return false;
    value = onHeadRaw_.load();
    if (sequence) *sequence = seq;
    return true;
}

bool DirectXR2::readIpd(float &ipdMm, int timeoutMs) {
    if (!hid_.isOpen()) {
        return false;
    }
    // Bare 0x1B report: type byte only, zero filled. See DirectXR2.h. The reply
    // is picked up by the read thread (dispatch), not here: reading directly
    // would race with it and lose the packet.
    std::array<uint8_t, kReportSize> request{};
    request[0] = 0x1B;

    std::lock_guard<std::mutex> exchange(requestMutex_);
    const uint64_t before = ipdSequence_.load();
    {
        std::lock_guard<std::mutex> lock(ioMutex_);
        if (!hid_.writeReport(request.data(), request.size())) {
            return false;
        }
    }

    const uint64_t deadline = nowMs() + static_cast<uint64_t>(timeoutMs);
    while (nowMs() < deadline) {
        if (ipdSequence_.load() != before) {
            ipdMm = latestIpd_.load();
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    // Fall back to the last value the device volunteered, if any.
    if (latestIpd_.load() > 0.0f) {
        ipdMm = latestIpd_.load();
        return true;
    }
    return false;
}

bool DirectXR2::sendPairCommand(PairCmd cmd) {
    if (!hid_.isOpen()) {
        return false;
    }
    std::array<uint8_t, kReportSize> request{};
    request[0] = 0xEA;
    writeLE<uint32_t>(request.data() + 1, static_cast<uint32_t>(cmd));
    std::lock_guard<std::mutex> lock(ioMutex_);
    const bool ok = hid_.writeReport(request.data(), request.size());
    PMX_INFO("pairing: sent 0xEA arg=%u (%s)", static_cast<unsigned>(cmd), ok ? "ok" : "FAILED");
    return ok;
}

bool DirectXR2::writeIpd(float ipdMm) {
    if (!hid_.isOpen()) {
        return false;
    }
    // Set direction: report 0x2B carrying the target as float32 LE millimetres
    // at payload offset 1. Verified on hardware - 66.5 reads back 66.498 and
    // 70.0 reads back 69.998. Note this is NOT the 0x1B read command with a
    // payload, and NOT an integer: sending an int makes the firmware read
    // denormals/NaN and slam to whichever end of the travel matches the sign.
    if (!(ipdMm >= kIpdMinMm && ipdMm <= kIpdMaxMm)) {
        PMX_WARN("ipd: refusing %.2f mm, outside %.1f-%.1f", static_cast<double>(ipdMm),
                 static_cast<double>(kIpdMinMm), static_cast<double>(kIpdMaxMm));
        return false;
    }
    std::array<uint8_t, kReportSize> request{};
    request[0] = 0x2B;
    std::memcpy(request.data() + 1, &ipdMm, sizeof(ipdMm));
    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(request.data(), request.size());
}

bool DirectXR2::writeIpdFloat(float mm) {
    if (!hid_.isOpen()) {
        return false;
    }
    std::array<uint8_t, kReportSize> request{};
    request[0] = 0x2B;
    std::memcpy(request.data() + 1, &mm, sizeof(mm));
    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(request.data(), request.size());
}

bool DirectXR2::writeIpdRaw(int32_t value) {
    if (!hid_.isOpen()) {
        return false;
    }
    std::array<uint8_t, kReportSize> request{};
    request[0] = 0x2B;
    std::memcpy(request.data() + 1, &value, sizeof(value));
    std::lock_guard<std::mutex> lock(ioMutex_);
    return hid_.writeReport(request.data(), request.size());
}

} // namespace pimax
