// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "HeadsetDevice.h"

#include "driver/EyeTracker.h"

#include "../common/Log.h"
#include "common/Number.h"
#include "common/ThreadName.h"

#include <chrono>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>

// SteamVR can hold more than one HeadsetDevice in a session; the tracker is a single device, so its
// wear state and power state are process-wide. Per-instance state let two instances disagree and
// flip the tracker on and off every few seconds.
namespace {

// Times a driver entry point and complains if it overran. SteamVR aborts the whole runtime when a driver
// call on its server thread takes more than ten seconds, so the useful thing to know is which call did it
// and how long it really took - not that the watchdog fired.
struct SlowCall {
    const char *what;
    double started;
    explicit SlowCall(const char *w) : what(w), started(0.0) {
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        started = static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
    }
    ~SlowCall() {
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const double now = static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
        const double ms = (now - started) * 1000.0;
        if (ms > 100.0) {
            PMX_WARN("%s took %.0f ms", what, ms);
        }
    }
};

} // namespace

static std::atomic<int> gWorn{0};       // the sensor's debounced answer
// The wear state proper. Neither sensor is trusted alone, so this is a latch:
//   unworn -> worn   requires the sensor to say on-head AND the tracker to see eyes
//   worn   -> unworn requires both to be clear, continuously, for kUnwearSeconds
// A wearer with eyes closed, a headset on a shirt, a 0.6 s dip in the flag and a blink are all
// handled by construction rather than by each consumer inventing its own rule.
// Starts "worn" on purpose. The latch has no evidence either way until the sensor and the eye tracker
// have both reported, and starting from "unworn" means the driver freezes its pose and tells SteamVR
// nobody is present at the exact moment SteamVR is deciding what the headset is doing - which it renders
// as "Searching..." rather than "standby". Starting worn means the first frames look like a headset in
// use; the ordinary unwear path clears it a few seconds later if the headset really is on a desk, because
// both the sensor and the eyes have to stay clear for proximity.unwearSeconds.
// 0 = unworn, 1 = worn. Starts worn deliberately: SteamVR only detects an HMD that is sending a pose, and a pose is
// withheld while nobody is wearing it, so starting unworn means the headset never appears. The evidence takes the
// latch away - sensor and eyes both clear for three seconds - which is what happens on a desk a few seconds in. See
// "The wear latch starts *worn*, on purpose" in docs/TRACKING-6DOF.md.
static std::atomic<int> gWearState{1};
static std::atomic<double> gBothClearSince{0.0};
// When the headset last moved meaningfully. A headset on a desk is still; a worn one never is, which
// makes this a far better presence signal than the nose-cavity sensor. Shared because the IMU
// callback belongs to whichever device instance happens to own it.
// Wear presence is decided by two inputs only: eyes, and the on-head sensor. Movement is explicitly
// not used - taking the headset off and handling it is not wearing it, so motion would only ever
// report presence that is not there.
static std::atomic<double> gWornSince{0.0};
static std::atomic<int> gTrackerPowered{-1};   // -1 unknown, 1 on, 0 off

#include <cmath>
#include <sys/stat.h>
#include <cstdio>
#include <dirent.h>
#include <cstring>
#include <vector>
#include <numbers>

namespace pimax {

namespace {
// cos(45 deg): the quaternion components of a 90 degree rotation about one axis.
constexpr double kSqrtHalf = std::numbers::sqrt2 / 2.0;

vr::HmdMatrix34_t toHmdMatrix(const Mat34 &m) {
    vr::HmdMatrix34_t out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            out.m[r][c] = m.m[r][c];
        }
    }
    return out;
}
} // namespace

namespace {

// The remembered result of the last successful tune, kept next to the rest of the configuration.
std::string ipdCachePath() {
    const char *xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return std::string(xdg) + "/pimax/eye-ipd.txt";
    const char *home = std::getenv("HOME");
    return std::string(home ? home : "") + "/.config/pimax/eye-ipd.txt";
}

bool readIpdCache(double &mm) {
    std::ifstream in(ipdCachePath());
    std::string line;
    if (!std::getline(in, line)) return false;
    const auto at = line.find("ipd=");
    if (at == std::string::npos) return false;
    const double value = pimax::parseDouble(line.c_str() + at + 4, 0.0);
    if (value < 50.0 || value > 80.0) return false;
    mm = value;
    return true;
}

void writeIpdCache(double mm) {
    const std::string path = ipdCachePath();
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) {
        const std::string dir = path.substr(0, slash);
        mkdir(dir.c_str(), 0755);
        const size_t parent = dir.find_last_of('/');
        if (parent != std::string::npos) mkdir(dir.substr(0, parent).c_str(), 0755);
    }
    FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return;
    std::fprintf(f, "ipd=%.2f\ntime=%ld\n", mm, static_cast<long>(time(nullptr)));
    std::fclose(f);
}

}  // namespace


HeadsetDevice::HeadsetDevice(config::AppConfig config, std::string driverRoot)
    : config_(std::move(config)), driverRoot_(std::move(driverRoot)) {
    display_.configure(config_);
    // Make the chromatic-aberration correction observable. The per-channel UVs
    // separate by tens of pixels at the panel edge; a disabled or inverted
    // correction is otherwise invisible in the logs, and the sign cannot be
    // derived from geometry - it depends on the lens dispersion.
    if (display_.profile().valid()) {
        PMX_INFO("fov: %.2f x %.2f deg (outer %.2f, inner %.2f, top %.2f, bottom %.2f)",
                 static_cast<double>(display_.profile().horizontalFovDegrees()),
                 static_cast<double>(display_.profile().verticalFovDegrees()),
                 static_cast<double>(display_.profile().halfFovOuterDegrees()),
                 static_cast<double>(display_.profile().halfFovInnerDegrees()),
                 static_cast<double>(display_.profile().halfFovTopDegrees()),
                 static_cast<double>(display_.profile().halfFovBottomDegrees()));
        // Make the tracking configuration auditable: with an experiment running it
        // must be possible to tell from the log alone whether prediction, levelling
        // or an external pose source are in play.
        PMX_INFO("tracking: prediction %.1f ms (max %.1f), levelOnWear=%d, "
                 "eye height %.2f m, attitude=%s, gravity=%d "
                 "(Kp %.3f Ki %.3f)",
                 config_.tracking.predictionSeconds * 1000.0,
                 config_.tracking.maxPredictionSeconds * 1000.0,
                 config_.tracking.levelOnWear ? 1 : 0,
                 config_.tracking.eyeHeightMeters,
                 config_.tracking.attitudeFromDevice ? "device AHRS, no integration"
                                                     : "own integration",
                 config_.tracking.gravityFusion ? 1 : 0,
                 config_.tracking.gravityKp, config_.tracking.gravityKi);
        const float halfPx = static_cast<float>(config_.display.resolutionX) * 0.5f;
        const Vec2 g = display_.profile().distort(0, RadialBezierProfile::Green, 1.0f, 0.0f);
        const Vec2 r = display_.profile().distort(0, RadialBezierProfile::Red, 1.0f, 0.0f);
        const Vec2 b = display_.profile().distort(0, RadialBezierProfile::Blue, 1.0f, 0.0f);
        PMX_INFO("chroma: edge separation red %+.1f px, blue %+.1f px "
                 "(chromaScale %.2f, mesh %d)",
                 static_cast<double>((r.x - g.x) * halfPx),
                 static_cast<double>((b.x - g.x) * halfPx),
                 static_cast<double>(config_.distortion.settings.chromaScale),
                 config_.display.distortionMeshResolution);
    }
    OrientationTracker::Settings settings;
    std::memcpy(settings.axisBasis, config_.tracking.axisBasis, sizeof(settings.axisBasis));
    settings.recenterOnActivate = config_.tracking.recenterYawOnActivate;
    settings.predictionSeconds = config_.tracking.predictionSeconds;
    settings.maxPredictionSeconds = config_.tracking.maxPredictionSeconds;
    settings.gravityFusion = config_.tracking.gravityFusion;
    settings.deviceAttitudeZRotateDeg = static_cast<float>(config_.tracking.deviceZRotateDeg);
    settings.deviceYawOffsetDeg = static_cast<float>(config_.tracking.deviceYawOffsetDeg);
    settings.deviceBodyYRotateDeg = static_cast<float>(config_.tracking.deviceBodyYRotateDeg);
    settings.deviceWorldXOffsetDeg = static_cast<float>(config_.tracking.deviceWorldXOffsetDeg);
    settings.deviceWorldZOffsetDeg = static_cast<float>(config_.tracking.deviceWorldZOffsetDeg);
    for (int i = 0; i < 4; ++i) {
        settings.deviceWorldQuat[i] = static_cast<float>(config_.tracking.deviceWorldQuat[i]);
    }
    settings.attitudeFromDevice = config_.tracking.attitudeFromDevice;
    settings.gravityKp = static_cast<float>(config_.tracking.gravityKp);
    settings.gravityKi = static_cast<float>(config_.tracking.gravityKi);
    settings.gravitySign = static_cast<float>(config_.tracking.gravitySign);
    settings.gravityTolerance = static_cast<float>(config_.tracking.gravityTolerance);
    settings.gravityMaxCorrectionDegPerSec =
        static_cast<float>(config_.tracking.gravityMaxCorrectionDegPerSec);
    settings.gravityFromDeviceAttitude = config_.tracking.gravityFromDeviceAttitude;
    settings.gravityMaxRateDegPerSec =
        static_cast<float>(config_.tracking.gravityMaxRateDegPerSec);
    orientation_.configure(settings);
    // Feed every decoded IMU sample to the tracker from the read thread, so
    // the attitude integrates at the full ~700-950 Hz instead of the frame
    // rate. The tracker is mutex-guarded; poseAt() reads it from the frame
    // thread.
    xr_.setImuCallback([this](const DirectXR2::ImuSample &s) {
        const double sampleTime = hostSeconds();
        // Integrate the headset's own velocity into a position. The triple at 0x31 is a
        // *velocity* in metres per second, not a position: it spikes while the head moves
        // and returns to zero when it stops, and its integral over an out-and-back move
        // gives equal and opposite displacements of the measured distance. Publishing it
        // directly makes the user snap back to the origin every time they stop.
        {
            std::lock_guard<std::mutex> lock(deviceStateMutex_);
            const double dt = (devicePrevSampleTime_ > 0.0)
                                  ? (sampleTime - devicePrevSampleTime_)
                                  : 0.0;
            devicePrevSampleTime_ = sampleTime;
            const double vx = s.px, vy = s.py, vz = s.pz;
            const double speed = std::sqrt(vx * vx + vy * vy + vz * vz);
            const double deadband = config_.tracking.deviceVelocityDeadband;
            const bool moving = speed > deadband;
            // Do not integrate while the headset is off the wearer's head. Handling it
            // produces whatever velocity the device's SLAM hallucinates, and that adds up:
            // a session spent putting the headset on and taking it off again accumulated
            // 0.9 m of false displacement, which reads as the controllers being in the
            // wrong place because they carry an absolute pose while the headset does not.
            // The controllers are unaffected by this - they never use this position.
            const int worn = gWorn.load();
            const bool integrate = config_.tracking.integrateOffHead ||
                                   !config_.proximity.enabled || worn != 0;
            if (moving) {
                deviceVelocitySeen_ = true;
                lastDeviceVelocityTime_ = sampleTime;
            }
            if (moving && integrate && dt > 0.0 && dt < 0.05) {
                devicePos_.x += static_cast<float>(vx * dt);
                devicePos_.y += static_cast<float>(vy * dt);
                devicePos_.z += static_cast<float>(vz * dt);
            }
            // While SLAM runs, 0x09 is the headset's position in the same map the controllers
            // report in - so the relative placement needs no calibration. Latched once SLAM has
            // been seen: switching back to the integrated fallback whenever the wearer stands
            // still would alternate between two different quantities and make the controllers
            // jump.
            if (deviceVelocitySeen_ || vstCleared_) {
                deviceMapPos_ = Vec3{s.mapX, s.mapY, s.mapZ};
                deviceMapPosSeen_ = true;
            }
            // Optional bleed: the device's velocity is not perfectly zero at rest, so a
            // slow bias accumulates whenever the wearer is merely sitting still.
            const double leak = config_.tracking.deviceVelocityLeakPerSecond;
            if (leak > 0.0 && dt > 0.0) {
                const float f = static_cast<float>(std::max(0.0, 1.0 - leak * dt));
                devicePos_.x *= f;
                devicePos_.y *= f;
                devicePos_.z *= f;
            }
        }
        orientation_.update({s.qx, s.qy, s.qz, s.qw}, {s.wx, s.wy, s.wz},
                            {s.ax, s.ay, s.az}, s.timestampNs, sampleTime);
        // vecAcceleration stays zero: this headset exposes no accelerometer. The field at
        // 0x09 is a gravity *direction*, unit length and unmoved by translation, so
        // feeding it here would tell SteamVR the head is accelerating at 9.8 m/s^2.
        // Say once, out loud, whether gravity is actually being measured and how
        // far off level the world currently is; after that keep it to debug.
        const double now = hostSeconds();
        if (now - lastGravityLog_ > 5.0) {
            lastGravityLog_ = now;
            const auto g = orientation_.gravityState();
            if (g.active) {
                const char *fmt =
                    "gravity: source=%s, |a|=%.3f (rest %.3f), tilt %.2f deg, "
                    "correcting %.2f deg/s, bias (%.4f %.4f %.4f)";
                const char *source = g.fromDeviceAttitude ? "device attitude" : "accelerometer";
                if (!gravityLogged_) {
                    PMX_INFO(fmt, source, g.accelMagnitude, g.referenceMagnitude,
                             g.tiltErrorDeg, g.correctionDegPerSec, g.biasX, g.biasY,
                             g.biasZ);
                    gravityLogged_ = true;
                } else {
                    PMX_DEBUG(fmt, source, g.accelMagnitude, g.referenceMagnitude,
                              g.tiltErrorDeg, g.correctionDegPerSec, g.biasX, g.biasY,
                              g.biasZ);
                }
            }
        }
    });
    serial_ = config_.device.serialOverride.empty() ? "PIMAXXR2"
                                                    : config_.device.serialOverride;
}

HeadsetDevice::~HeadsetDevice() { stop(); }

std::string HeadsetDevice::serialNumber() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return serial_;
}

double HeadsetDevice::hostSeconds() const {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void HeadsetDevice::start() {
    if (shouldRun_.exchange(true)) {
        return;
    }
    stopping_.store(false);
    monitor_ = std::thread(&HeadsetDevice::monitorLoop, this);
}

void HeadsetDevice::wakePanelForExit() {
    // SteamVR's compositor fails its direct-mode surface if the panel is dark when it starts, and never
    // retries. Leaving the panel lit on the way out is what makes a restart unnecessary - the panel was
    // being put to sleep on unwear, so a session that ended with the headset on the desk left the next one
    // with a dark display.
    if (!xr_.running()) {
        return;
    }
    if (xr_.screenStandby(false, config_.display.refreshHz)) {
        PMX_INFO("display: panel left awake for the next start");
    }
}

// Returns false when the device is stopping, so callers can leave the loop with one branch.
bool HeadsetDevice::monitorWait(double seconds) {
    if (stopping_.load()) return false;
    std::unique_lock<std::mutex> lock(monitorWaitMutex_);
    monitorWait_.wait_for(lock, std::chrono::milliseconds(std::max(1, static_cast<int>(seconds * 1000.0))),
                          [this] { return stopping_.load(); });
    return !stopping_.load();
}

void HeadsetDevice::stop() {
    stopping_.store(true);
    monitorWait_.notify_all();   // wake the sleeping monitor so it can leave
    shouldRun_.store(false);
    if (monitor_.joinable()) {
        monitor_.join();
    }
    stopEyeTracking();
    xr_.stop();
    stopping_.store(false);
}


namespace {

// Is the headset's DisplayPort link up *and* lit?
//
// A reconnected headset comes back in two steps: the USB device re-enumerates at once,
// but the DisplayPort link trains separately and the compositor has to set the mode on it
// again. Reporting the headset before that has finished makes SteamVR re-initialise its
// display path while the output is still dark; its compositor then abandons presenting
// ("disabling wait-for-present mode") and trips its watchdog.
//
// The connector is found by EDID rather than by name, because the connector number
// depends on the machine: bytes 8 and 9 hold the manufacturer id big-endian, 0x42D2 being
// "PVR".
//
// Readiness means the *link* is up, not that the compositor has already lit it. `enabled`
// and `dpms` are set by the compositor, and waiting for those would deadlock: it sets a
// mode only once the driver has reported the HMD, which is the very report being gated.
// They are logged for diagnosis only.
std::filesystem::path pimaxConnector() {
    // Cached: this walks /sys/class/drm and reads every connector's EDID, and it is called by the readiness
    // check on every monitor iteration and every 50 ms while waiting for the link. The connector does not move,
    // so rescanning dozens of times a second is pure syscall traffic; the cache still drops immediately if the
    // path it remembers disappears (a headset moved to another port).
    static std::string cached;
    static double cachedAt = -1e9;
    {
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const double now = static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
        if (!cached.empty() && now - cachedAt < 2.0) {
            std::error_code statError;
            if (std::filesystem::exists(cached, statError)) return std::filesystem::path(cached);
            cached.clear();
        }
        cachedAt = now;
    }
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::path("/sys") / "class" / "drm";
    for (const auto &entry : std::filesystem::directory_iterator(root, ec)) {
        if (entry.path().filename().string().find('-') == std::string::npos) {
            continue; // "card1" itself, not a connector
        }
        unsigned char hdr[10] = {};
        std::ifstream edid(entry.path() / "edid", std::ios::binary);
        if (!edid) {
            continue;
        }
        edid.read(reinterpret_cast<char *>(hdr), sizeof(hdr));
        if (edid.gcount() < static_cast<std::streamsize>(sizeof(hdr))) {
            continue;
        }
        if (hdr[0] == 0 && hdr[7] == 0 && hdr[8] == 0x42 && hdr[9] == 0xD2) {
            cached = entry.path().string();
            return entry.path();
        }
    }
    return {};
}

std::string connectorWord(const std::filesystem::path &dir, const char *file) {
    if (dir.empty()) {
        return {};
    }
    std::ifstream f(dir / file);
    std::string v;
    if (f) {
        std::getline(f, v);
    }
    while (!v.empty() && (v.back() == ' ' || v.back() == '\r')) {
        v.pop_back();
    }
    return v;
}

// "Off" means the sink is asleep: nothing drawn now would be seen, by us or by anyone else.
std::string headsetDpms() { return connectorWord(pimaxConnector(), "dpms"); }

// A sysfs string for the first USB device with this id, e.g. the eye tracker's own product name and serial.
// Read here rather than through the tracker's protocol: these are USB descriptors, available whenever the
// device is enumerated, and they are what the device itself reports about itself.
std::string usbDescriptorString(const char *vid, const char *pid, const char *what) {
    DIR *d = opendir("/sys/bus/usb/devices");
    if (d == nullptr) return {};
    std::string found;
    while (dirent *e = readdir(d)) {
        const std::string base = std::string("/sys/bus/usb/devices/") + e->d_name;
        auto read = [&](const char *name) {
            std::string value;
            if (FILE *f = std::fopen((base + "/" + name).c_str(), "r")) {
                char buf[256] = {0};
                if (std::fgets(buf, sizeof buf, f) != nullptr) {
                    value = buf;
                    while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) value.pop_back();
                }
                std::fclose(f);
            }
            return value;
        };
        if (read("idVendor") != vid || read("idProduct") != pid) continue;
        found = read(what);
        break;
    }
    closedir(d);
    return found;
}

bool headsetDisplayReady(std::string *detail) {
    const std::filesystem::path dir = pimaxConnector();
    if (dir.empty()) {
        if (detail != nullptr) {
            *detail = "no Pimax connector found";
        }
        return false;
    }
    const std::string name = dir.filename().string();
    const std::string status = connectorWord(dir, "status");
    const std::string enabled = connectorWord(dir, "enabled");
    const std::string dpms = connectorWord(dir, "dpms");
    if (detail != nullptr) {
        *detail = name + " status=" + status + " enabled=" + enabled + " dpms=" + dpms;
    }
    return status == "connected";
}

} // namespace

namespace {

// Where this driver was loaded from, so a restart can relaunch SteamVR without hardcoding
// a path. The driver lives at <SteamVR>/drivers/pimax/bin/linux64/driver_pimax.so.
std::string steamVrRoot() {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(&headsetDisplayReady), &info) == 0 ||
        info.dli_fname == nullptr) {
        return {};
    }
    std::filesystem::path p(info.dli_fname);
    for (int i = 0; i < 5 && p.has_parent_path(); ++i) {
        p = p.parent_path(); // linux64, bin, pimax, drivers, <root>
    }
    return p.string();
}

} // namespace

void HeadsetDevice::ensureConnected() {
    // The monitor thread owns the HID lifecycle. The one thing that has to be asserted
    // here is the camera pipeline's ownership: the headset keeps VST enabled across
    // sessions, and while it is on the device cannot run its own SLAM, so the reported
    // velocity stays exactly zero and there is no tracking.
    {
        std::lock_guard<std::mutex> lock(deviceStateMutex_);
        if (!config_.tracking.clearVst || vstCleared_ || !xr_.running()) {
            return;
        }
        vstCleared_ = true;
    }
    const bool ok = xr_.sendTextCommand("vstEnable 0");
    PMX_INFO("device tracking: vstEnable 0 %s", ok ? "sent" : "failed");
}

void HeadsetDevice::monitorLoop() {
    pimax::nameThread("pimax-monitor");
    // Nothing may escape this thread. It belongs to steamvr's process, so an uncaught
    // exception here terminates the entire runtime rather than just our driver - which is
    // exactly what a std::thread reassignment did before the fix in DirectXR2::start().
    try {
        monitorLoopImpl();
    } catch (const std::exception &e) {
        PMX_ERROR("headset: monitor loop aborted: %s", e.what());
    } catch (...) {
        PMX_ERROR("headset: monitor loop aborted: unknown exception");
    }
}

void HeadsetDevice::monitorLoopImpl() {
    // One responsibility: own the HID interface. There is no external pose source -
    // the headset's own SLAM is the tracking source, and its data arrives on this
    // interface, so nothing else can hold it.
    while (!stopping_.load()) {
        if (reopenRequested_.exchange(false) && xr_.running()) {
            // Asked for by the frame thread when the controller relay stayed idle: the whole connection goes
            // down and the loop below brings it back, on a thread where a multi-millisecond join costs nothing.
            PMX_INFO("headset: reopening the HID device on request");
            xr_.stop();
        }
        if (!xr_.running()) {
            const double now = hostSeconds();
            // A device going away is not by itself a display loss - a brief HID hiccup
            // should not restart anything. Remember the moment only if the DisplayPort
            // output actually disappeared; that is the case SteamVR's compositor cannot
            // recover from.
            if (displayLostAt_ <= 0.0 && !headsetDisplayReady(nullptr)) {
                displayLostAt_ = now;
                PMX_INFO("display: output lost");
            }
            if (now - lastConnectAttempt_ >= config_.device.reconnectIntervalMs / 1000.0) {
                lastConnectAttempt_ = now;
                if (xr_.start()) {
                    const auto &info = xr_.info();
                    hidUpSince_ = hostSeconds();
                    eyeReassertTries_ = 0;
                    PMX_INFO("headset: connected %s serial=%s proto=%u",
                             info.productName.c_str(), info.serialNumber.c_str(),
                             info.protoVersion);
                    // Wake the panel first, before anything that can wait. SteamVR's compositor
                    // creates its direct-mode surface within about 300 ms of the driver loading and
                    // gives up permanently if the display is dark: "Failed to create direct mode
                    // surface / VR requires direct mode", which is the "Failed to connect to headset
                    // display" alert, and only a restart clears it. Everything between the handshake
                    // and this send is time the compositor is already counting.
                    //
                    // Unless SteamVR is in standby: a reconnect while nobody is wearing it must not
                    // switch the panels back on. This is also the retry for a standby whose screen-off
                    // command missed its window because the link was down at the time.
                    const bool wantAwake = !standby_;
                    if (xr_.screenStandby(!wantAwake, config_.display.refreshHz)) {
                        PMX_INFO(wantAwake ? "display: panel woken at connect"
                                           : "display: panel kept asleep at connect (SteamVR is in standby)");
                    }

                    // Wait for the DisplayPort link before telling SteamVR the headset is
                    // back. This applies to the first connect as well: when the headset is
                    // already plugged in the connector is up before vrserver even starts, so
                    // the wait returns immediately, and when it is plugged in later the link
                    // is exactly what we would otherwise be racing.
                    if (config_.displayLink.waitForLink) {
                        displayReady_.store(false);
                        const double until = hostSeconds() + config_.displayLink.waitForLinkSeconds;
                        std::string detail;
                        while (hostSeconds() < until && !headsetDisplayReady(&detail)) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        }
                        // Sequence matters: the call fills `detail`, and passing
                        // detail.c_str() as another argument of the same call leaves the
                        // order unspecified - the pointer can be taken before the string is
                        // rebuilt, which is a dangling read, not a log line.
                        const bool linkReady = headsetDisplayReady(&detail);
                        PMX_INFO("display: link %s (%s)", linkReady ? "ready" : "not ready",
                                 detail.c_str());
                    }
                    displayReady_.store(true);
                    // SteamVR's compositor does not survive losing its DRM output: its render
                    // thread blocks in vkWaitForPresent and its watchdog aborts about five
                    // seconds later, before any reconnect can help. It also does not respawn
                    // the compositor, so the session is dead. The one mechanism a driver has
                    // is to ask for a restart, which brings everything up cleanly with a
                    // message for the user instead of a silently dead session.
                    if (config_.displayLink.restartOnLoss && displayLostAt_ > 0.0 &&
                        hostSeconds() - displayLostAt_ >= config_.displayLink.restartMinSeconds) {
                        const double lost = hostSeconds() - displayLostAt_;
                        displayLostAt_ = -1.0;
                        if (vr::VRServerDriverHost()) {
                            PMX_INFO("display: output was gone for %.1f s; asking SteamVR to restart",
                                     lost);
                            // Passing an empty executable makes SteamVR shut down and stay
                            // down. Point it at its own launcher so the restart actually
                            // restarts, and the user is not left with a dead runtime.
                            const std::string root = steamVrRoot();
                            std::string launcher;
                            if (!root.empty()) {
                                const std::filesystem::path candidate =
                                    std::filesystem::path(root) / "bin" / "vrmonitor.sh";
                                std::error_code ec;
                                if (std::filesystem::exists(candidate, ec)) {
                                    launcher = candidate.string();
                                }
                            }
                            PMX_INFO("display: relaunching via %s",
                                     launcher.empty() ? "(none)" : launcher.c_str());
                            vr::VRServerDriverHost()->RequestRestart(
                                "Pimax headset display was disconnected. Restarting SteamVR.",
                                launcher.c_str(), "", root.c_str());
                            return;
                        }
                    }
                    displayLostAt_ = 0.0;
                    // Drive the panel. A reconnected headset comes back dark - it
                    // re-enumerates as if freshly powered - and a dark panel means no vsync,
                    // which makes the compositor's watchdog abort the whole session. Windows
                    // sends this at startup too ("piPcSwicthIoctl video 90" in the capture);
                    // without it the panel only ever lit up from leftover state.
                    const bool woken = xr_.screenStandby(false, config_.display.refreshHz);
                    standby_ = false;
                    // Start watching whether the panel actually lights. The command above is the
                    // same one Windows sends, but it is fire-and-forget, and the sink can stay
                    // asleep for a long time afterwards - which is what "the headset takes ages to
                    // display anything" looks like from the outside, with no measurement to show
                    // for it.
                    panelWakeStarted_ = hostSeconds();
                    panelWakeLastCheck_ = 0.0;
                    panelWakeLastNudge_ = hostSeconds();
                    PMX_INFO("display: video %.0f Hz %s", config_.display.refreshHz,
                             woken ? "sent" : "send failed");
                    {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        if (!info.serialNumber.empty()) {
                            serial_ = info.serialNumber;
                        }
                    }
                    propertiesApplied_.store(false);
                    // The headset knows its own lens separation. Read it before
                    // SteamVR starts asking for geometry, so the eye transforms
                    // and the distortion centre use the real IPD.
                    refreshIpd();
                } else {
                    PMX_DEBUG("headset: not connected, retrying");
                }
            }
        }

        // Keepalive, once every three seconds. The device stops relaying controller reports after a while
        // without traffic; this is a cheap write, and it belongs on the thread that owns HID housekeeping
        // rather than on the thread that has to produce a pose every frame.
        {
            const double now = hostSeconds();
            if (lastKeepalive_ == 0.0) lastKeepalive_ = now;
            if (now - lastKeepalive_ > 3.0) {
                lastKeepalive_ = now;
                if (xr_.running()) xr_.send(DirectXR2::ReportType::Get, "getSoftSN");
            }
        }

        updateBattery(hostSeconds());
        if (config_.proximity.enabled) {
            updateProximity();
            updateButtons();
        }
        const double frameNow = hostSeconds();
        if (config_.eyeTracking.enabled) {
            updateEyeTracking();
        }
        updateWearState(frameNow);
        updatePresence(frameNow);
        updatePlacementMetrics(hostSeconds());

        // Track the physical lens knob: the headset reports its current
        // separation, and SteamVR needs the matching eye transforms.
        if (xr_.running()) {
            const double now = hostSeconds();
            const double period =
                std::max(0.05, static_cast<double>(config_.display.ipdPollMs) / 1000.0);
            if (now - lastIpdPoll_ >= period) {
                lastIpdPoll_ = now;
                // While the guided tuner is moving the lenses, the SteamVR property still holds the
                // old request; syncing it back would undo every step.
                if (!autoIpdActive_) {
                    applyRequestedIpd();
                }
                refreshIpd();
            }
        }

        // Panel wake watch. Nothing here drives the display - the compositor does that when it
        // presents - but until now nothing observed it either, so a headset that sat dark for half a
        // minute looked identical to one that was lit and drawing an overlay nobody could see.
        if (panelWakeStarted_ > 0.0 && xr_.running()) {
            const double now = hostSeconds();
            if (now - panelWakeLastCheck_ >= 1.0) {
                panelWakeLastCheck_ = now;
                const std::string dpms = headsetDpms();
                const double waited = now - panelWakeStarted_;
                if (dpms == "On") {
                    PMX_INFO("display: panel awake after %.1f s", waited);
                    panelWakeStarted_ = 0.0;
                } else if (waited > 30.0) {
                    // Reported as an observation, not as a failure. With SteamVR holding the panel through a DRM
                    // lease, the connector's dpms reads Off permanently - that is the normal reading, not a dark
                    // panel - so a warning here fires on every healthy session and trains the reader to ignore
                    // the one that matters. The genuine failure announces itself ("Failed to connect to headset
                    // display"), and restarting with the panel lit is what clears it.
                    PMX_INFO("display: dpms still reads %s after %.0f s. The compositor drives the panel through "
                             "a DRM lease, where that reading is normal; if SteamVR reports \"Failed to connect "
                             "to headset display\", restart with the panel lit",
                             dpms.empty() ? "?" : dpms.c_str(), waited);
                    panelWakeStarted_ = 0.0;
                } else if (now - panelWakeLastNudge_ >= 5.0) {
                    // Ask again rather than assume the first request was heard.
                    panelWakeLastNudge_ = now;
                    xr_.screenStandby(false, config_.display.refreshHz);
                    PMX_DEBUG("display: dpms still %s at %.0f s, asked again",
                              dpms.empty() ? "?" : dpms.c_str(), waited);
                }
            }
        }

        // Keep the monitor cadence in step with the IPD poll, otherwise the
        // loop's own 200 ms sleep halves the effective update rate.
        const int loopMs = std::max(20, std::min(200, config_.display.ipdPollMs));
        if (!monitorWait(loopMs / 1000.0)) {
            return;
        }
    }
}

void HeadsetDevice::applyProperties(vr::PropertyContainerHandle_t container) {
    propertyContainer_ = container;
    auto *props = vr::VRProperties();
    PMX_INFO("applyProperties: props=%p container=%llu", static_cast<void *>(props),
             static_cast<unsigned long long>(container));
    if (!props || container == vr::k_ulInvalidPropertyContainer) {
        PMX_WARN("applyProperties: no property container yet");
        return;
    }
    const auto &info = xr_.info();
    props->SetStringProperty(container, vr::Prop_TrackingSystemName_String,
                             config_.trackingSystem.c_str());
    props->SetStringProperty(container, vr::Prop_ManufacturerName_String,
                             config_.manufacturer.c_str());
    props->SetStringProperty(container, vr::Prop_ModelNumber_String,
                             info.productName.empty() ? config_.modelNumber.c_str()
                                                      : info.productName.c_str());
    props->SetStringProperty(container, vr::Prop_SerialNumber_String, serialNumber().c_str());
    props->SetStringProperty(container, vr::Prop_RenderModelName_String,
                             config_.renderModel.c_str());
    props->SetStringProperty(container, vr::Prop_TrackingFirmwareVersion_String,
                             ("proto " + std::to_string(info.protoVersion)).c_str());
    props->SetStringProperty(container, vr::Prop_HardwareRevision_String,
                             info.modelName.empty() ? "P3B" : info.modelName.c_str());
    props->SetInt32Property(container, vr::Prop_EdidVendorID_Int32,
                            config_.display.edidVendorId);
    props->SetInt32Property(container, vr::Prop_EdidProductID_Int32,
                            config_.display.edidProductId);
    // How finely the compositor samples ComputeDistortion. Chroma correction
    // is a smooth, low-frequency field so a coarse mesh mostly survives, but
    // the radial warp does not: too coarse and the barrel correction shows
    // faceting and edge stretch. 0 or negative leaves SteamVR's default.
    if (config_.display.distortionMeshResolution > 0) {
        props->SetInt32Property(container, vr::Prop_DistortionMeshResolution_Int32,
                                config_.display.distortionMeshResolution);
    }

    // Declare the capability up front: SteamVR reads the device list at registration,
    // and a battery percentage with no "provides status" flag is not shown.
    if (config_.battery.enabled) {
        props->SetBoolProperty(container, vr::Prop_DeviceProvidesBatteryStatus_Bool, true);
        props->SetFloatProperty(container, vr::Prop_DeviceBatteryPercentage_Float, 1.0f);
    }
    props->SetFloatProperty(container, vr::Prop_DisplayFrequency_Float,
                            static_cast<float>(config_.display.refreshHz));
    props->SetFloatProperty(container, vr::Prop_UserIpdMeters_Float,
                            static_cast<float>(config_.display.ipdMeters));
    props->// Distance from the HMD tracking origin to the eye midpoint. SteamVR uses this
    // when placing head-relative content (dashboard, system UI). Zero is legal but
    // leaves the origin exactly at the eyes, and working drivers all publish a
    // real value (0.02 in CustomHeadsetOpenVR, 0.16 in the DIY driver).
    SetFloatProperty(container, vr::Prop_UserHeadToEyeDepthMeters_Float,
                     static_cast<float>(config_.tracking.eyeHeightMeters * 0.1));
    props->SetFloatProperty(container, vr::Prop_SecondsFromVsyncToPhotons_Float,
                            static_cast<float>(1.0 / std::max(1.0, config_.display.refreshHz)));
    props->SetFloatProperty(container, vr::Prop_DashboardScale_Float, 1.0f);

    props->SetBoolProperty(container, vr::Prop_IsOnDesktop_Bool,
                           config_.display.displayOnDesktop);
    props->SetBoolProperty(container, vr::Prop_HasDisplayComponent_Bool, true);
    props->SetBoolProperty(container, vr::Prop_HasDriverDirectModeComponent_Bool, false);
    props->SetBoolProperty(container, vr::Prop_HasCameraComponent_Bool, false);
    props->SetBoolProperty(container, vr::Prop_ContainsProximitySensor_Bool,
                           config_.proximity.enabled);
    if (config_.proximity.enabled && vr::VRDriverInput()) {
        // SteamVR treats a boolean "/proximity" component on the HMD as the
        // wearer sensor: false blanks the display and parks the compositor.
        const auto err = vr::VRDriverInput()->CreateBooleanComponent(
            container, "/proximity", &proximityComponent_);
        PMX_INFO("proximity: input component %s (err=%d)",
                 err == vr::VRInputError_None ? "created" : "FAILED",
                 static_cast<int>(err));
    }
    if (config_.eyeTracking.enabled && vr::VRDriverInput()) {
        // SteamVR exposes this as an eye tracking device; consumers that ask for gaze (and any
        // foveated rendering layer) read it from here.
        // There is no "has eye tracker" property in OpenVR; 6009 is what consumers query for
        // XR_EXT_eye_gaze_interaction support, and it is what makes the runtime report gaze.
        props->SetBoolProperty(container, vr::Prop_SupportsXrEyeGazeInteraction_Bool, true);
        const auto err = vr::VRDriverInput()->CreateEyeTrackingComponent(
            container, "eyetracker", &eyeComponent_);
        PMX_INFO("eye tracking: component %s (err=%d)",
                 err == vr::VRInputError_None ? "created" : "FAILED", static_cast<int>(err));
    }
    if (config_.buttons.enabled && vr::VRDriverInput()) {
        const auto up = vr::VRDriverInput()->CreateBooleanComponent(
            container, config_.buttons.upPath.c_str(), &buttonUpComponent_);
        const auto down = vr::VRDriverInput()->CreateBooleanComponent(
            container, config_.buttons.downPath.c_str(), &buttonDownComponent_);
        PMX_INFO("buttons: '%s' %s (err=%d), '%s' %s (err=%d)",
                 config_.buttons.upPath.c_str(),
                 up == vr::VRInputError_None ? "created" : "FAILED", static_cast<int>(up),
                 config_.buttons.downPath.c_str(),
                 down == vr::VRInputError_None ? "created" : "FAILED", static_cast<int>(down));
        // Advertise them so bindings and the legacy button ids line up.
        props->SetUint64Property(container, vr::Prop_SupportedButtons_Uint64,
                                 (1ull << vr::k_EButton_System) |
                                     (1ull << vr::k_EButton_ApplicationMenu));
    }
    props->SetBoolProperty(container, vr::Prop_DeviceIsWireless_Bool, true);
    // Battery status is declared above, next to the percentage it qualifies.
    props->SetBoolProperty(container, vr::Prop_DeviceCanPowerOff_Bool, false);

    // The play space can come from two places, and they exclude each other:
    //
    //  - the driver supplies the chaperone JSON, so SteamVR has a play space immediately and never asks for
    //    room setup. The cost is that the driver owns the universe: SteamVR hides Room Setup, and its own
    //    "recentre" updates the zero pose of a universe it believes we own, so nothing moves.
    //  - SteamVR owns it, which needs a universe id to exist but no geometry from us. Room setup then
    //    works, its commit has somewhere to land, and recentre is applied by the runtime as normal.
    //
    // Setting the id without the JSON is the second case. With neither, SteamVR has no universe at all and
    // room setup fails with "no universe was set".
    if (config_.chaperone.playAreaX > 0.0f && config_.chaperone.playAreaZ > 0.0f &&
        config_.chaperone.provide) {
        const std::string chaperone = config::chaperoneJson(config_);
        uint64_t universeId = config_.chaperone.universeId;
        vr::PropertyWrite_t writes[2]{};
        writes[0].prop = vr::Prop_DriverProvidedChaperoneJson_String;
        writes[0].writeType = vr::PropertyWrite_Set;
        writes[0].pvBuffer = const_cast<char *>(chaperone.c_str());
        writes[0].unBufferSize = static_cast<uint32_t>(chaperone.size() + 1);
        writes[0].unTag = vr::k_unStringPropertyTag;
        writes[1].prop = vr::Prop_CurrentUniverseId_Uint64;
        writes[1].writeType = vr::PropertyWrite_Set;
        writes[1].pvBuffer = &universeId;
        writes[1].unBufferSize = sizeof(universeId);
        writes[1].unTag = vr::k_unUint64PropertyTag;
        const auto batchError = vr::VRPropertiesRaw()->WritePropertyBatch(container, writes, 2);
        PMX_INFO("chaperone: %zu bytes, universe %u, batch=%d (json=%d id=%d)",
                 chaperone.size(), config_.chaperone.universeId,
                 static_cast<int>(batchError), static_cast<int>(writes[0].eError),
                 static_cast<int>(writes[1].eError));
    } else if (config_.chaperone.universeId != 0) {
        uint64_t universeId = config_.chaperone.universeId;
        vr::PropertyWrite_t write{};
        write.prop = vr::Prop_CurrentUniverseId_Uint64;
        write.writeType = vr::PropertyWrite_Set;
        write.pvBuffer = &universeId;
        write.unBufferSize = sizeof(universeId);
        write.unTag = vr::k_unUint64PropertyTag;
        const auto batchError = vr::VRPropertiesRaw()->WritePropertyBatch(container, &write, 1);
        PMX_INFO("chaperone: geometry not provided, universe %u set for SteamVR, batch=%d",
                 config_.chaperone.universeId, static_cast<int>(batchError));
    } else {
        PMX_INFO("chaperone: not provided");
    }

    // No custom status icons at all: SteamVR's defaults are used. Our own icon files were what
    // kept overflowing the compositor's Vulkan transfer ring, and the shipped glyphs are correct
    // for the controller type we bind as.

    {
        std::lock_guard<std::mutex> lock(audioMutex_);
        applyAudioProperties(container);
        audioPublished_ = true;
    }
    propertiesApplied_.store(true);
}

void HeadsetDevice::applyAudioProperties(vr::PropertyContainerHandle_t container) {
    auto *props = vr::VRProperties();
    if (!props || container == vr::k_ulInvalidPropertyContainer) {
        return;
    }
    // SteamVR's CVRPipewireAppManager reads these two and moves the default sink/source to the
    // node when it exists; the string ids are the same endpoint names, for the paths that still
    // resolve a device by name. -1 means "no node", which is what the manager compares against.
    const int playbackNode = audioEndpoint_.valid ? audioEndpoint_.playbackNode : -1;
    const int recordingNode = audioEndpoint_.recordingNode;
    props->SetInt32Property(container, vr::Prop_Audio_PipewirePlaybackNode_Int32, playbackNode);
    props->SetStringProperty(container, vr::Prop_Audio_DefaultPlaybackDeviceId_String,
                             audioEndpoint_.valid ? audioEndpoint_.playbackName.c_str() : "");
    props->SetInt32Property(container, vr::Prop_Audio_PipewireRecordingNode_Int32, recordingNode);
    props->SetStringProperty(container, vr::Prop_Audio_DefaultRecordingDeviceId_String,
                             audioEndpoint_.recordingName.c_str());
    PMX_INFO("audio: published playback=%d '%s' recording=%d '%s'", playbackNode,
             audioEndpoint_.playbackName.c_str(), recordingNode,
             audioEndpoint_.recordingName.c_str());
}

void HeadsetDevice::setAudioEndpoint(const audio::Endpoint &endpoint) {
    std::lock_guard<std::mutex> lock(audioMutex_);
    if (audioPublished_ && endpoint.valid == audioEndpoint_.valid &&
        endpoint.playbackNode == audioEndpoint_.playbackNode &&
        endpoint.playbackName == audioEndpoint_.playbackName &&
        endpoint.recordingNode == audioEndpoint_.recordingNode &&
        endpoint.recordingName == audioEndpoint_.recordingName) {
        return;
    }
    audioEndpoint_ = endpoint;
    if (!audioPublished_) {
        // The property container does not exist yet; applyProperties() will publish this when it
        // arrives, so nothing is lost.
        return;
    }
    applyAudioProperties(propertyContainer_);
}

    // Wait for the DisplayPort link before letting SteamVR announce this headset. The compositor is started
    // by vrstartup within milliseconds of the driver loading, asks the desktop for a DRM lease about 300 ms
    // later, and gives up permanently - VRInitError_Compositor_CannotDRMLeaseDisplay - if no ready output is
    // offered yet. The link only comes up after the monitor thread's handshake, panel wake and video-control
    // send, which took 1.1 s on a cold start; waiting for it *there* is too late, because by then SteamVR has
    // already asked. The bound is short on purpose: a driver that takes seconds to initialise is a worse
    // problem than a dark panel, and the headset being unplugged must not hold the session hostage.
void HeadsetDevice::waitForDisplayLink() {
    if (config_.displayLink.waitForLink) {
        const double started = hostSeconds();
        const double until = started + std::min(config_.displayLink.waitForLinkSeconds, 4.0);
        std::string detail;
        while (hostSeconds() < until && !headsetDisplayReady(&detail)) {
            // Nothing to wait for if the headset has not even connected, and no amount of waiting will
            // bring a link up for a device that is not there.
            if (!xr_.running() && hostSeconds() - started > 0.5) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        const bool ready = headsetDisplayReady(&detail);
        PMX_INFO("display: activation waited %.2f s for the link (%s: %s)", hostSeconds() - started,
                 ready ? "ready" : "not ready", detail.c_str());
    }
}

vr::EVRInitError HeadsetDevice::Activate(uint32_t objectId) {
    // Deliberate and bounded, and outside SlowCall on purpose: that warning is for calls that are slow by
    // accident, and a fault report the reader learns to ignore is worse than none.
    waitForDisplayLink();
    SlowCall slowActivate("Activate");
    objectId_ = objectId;
    active_.store(true);

    const auto container = vr::VRProperties()->TrackedDeviceToPropertyContainer(objectId_);
    PMX_INFO("headset: Activate object %u container=%llu", objectId_,
             static_cast<unsigned long long>(container));
    applyProperties(container);

    if (vr::VRServerDriverHost()) {
        vr::VRServerDriverHost()->SetDisplayEyeToHead(
            objectId_, toHmdMatrix(display_.eyeToHead(0)), toHmdMatrix(display_.eyeToHead(1)));
        uint32_t w = 0, h = 0;
        display_.recommendedRenderTargetSize(w, h);
        if (config_.display.renderTargetScale > 0.0 && config_.display.renderTargetScale != 1.0) {
            w = static_cast<uint32_t>(w * config_.display.renderTargetScale);
            h = static_cast<uint32_t>(h * config_.display.renderTargetScale);
        }
        vr::VRServerDriverHost()->SetRecommendedRenderTargetSize(objectId_, w, h);
    }
    PMX_INFO("headset: activated object %u (%ux%u per eye, %.0f Hz)", objectId_,
             display_.panelWidth(), display_.panelHeight(), config_.display.refreshHz);
    return vr::VRInitError_None;
}

void HeadsetDevice::refreshIpd() {
    float mm = 0.0f;
    if (!xr_.readIpd(mm, 120)) {
        PMX_DEBUG("ipd: headset did not report a value");
        return;
    }
    // Two different problems, one value:
    //  - the encoder reads a few hundredths of a millimetre apart between
    //    polls, so publish quantised to 0.1 mm;
    //  - the reading also drifts slowly on its own (~0.03 mm/s when idle), which
    //    crosses those 0.1 mm steps every few seconds and pops SteamVR's IPD
    //    overlay for changes nobody asked for.
    // So track live while the knob is actually moving, and ignore slow drift
    // otherwise. Half a millimetre is far below anything perceptible in the eye
    // transforms, and it keeps the overlay quiet until someone really turns it.
    mm = static_cast<float>(std::round(static_cast<double>(mm) * 10.0) / 10.0);

    const double now = hostSeconds();
    if (std::fabs(mm - lastRawIpdMm_) >= 0.2f) {
        lastRawIpdMm_ = mm;
        lastIpdChangeTime_ = now;
    }
    const bool adjusting = (now - lastIpdChangeTime_) < 1.0;
    const float threshold = adjusting ? 0.05f : 0.5f;
    if (publishedIpdMm_ > 0.0f && std::fabs(mm - publishedIpdMm_) < threshold) {
        return;
    }

    const double meters = static_cast<double>(mm) / 1000.0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        config_.display.ipdMeters = meters;
    }
    publishedIpdMm_ = mm;
    // Only when it moves. The poll runs five times a second and this line was true every time, which is
    // eighteen thousand lines an hour that hide the ones that matter.
    const bool reportThisOne = lastLoggedIpd_ != mm;
    lastLoggedIpd_ = mm;
    if (reportThisOne) {
        PMX_INFO("ipd: headset reports %.1f mm (publishing %.4f m)", static_cast<double>(mm), meters);
    }
    // Rebuild the display model so eyeToHead() and the projection use it.
    display_.configure(config_);
    if (!active_.load() || !vr::VRProperties() || !vr::VRServerDriverHost()) {
        lastRequestedIpdMm_ = mm;
        return;
    }
    const auto container = vr::VRProperties()->TrackedDeviceToPropertyContainer(objectId_);
    vr::VRProperties()->SetFloatProperty(container, vr::Prop_UserIpdMeters_Float,
                                         static_cast<float>(meters));
    vr::VRServerDriverHost()->SetDisplayEyeToHead(
        objectId_, toHmdMatrix(display_.eyeToHead(0)), toHmdMatrix(display_.eyeToHead(1)));
    // Publishing is also the baseline for change detection, otherwise the first
    // poll would see our own value as a fresh request.
    lastRequestedIpdMm_ = mm;
}

void HeadsetDevice::updateBattery(double now) {
    (void)now;
    if (!config_.battery.enabled || propertyContainer_ == vr::k_ulInvalidPropertyContainer) {
        return;
    }
    int percent = 0;
    uint64_t seq = 0;
    if (!xr_.latestBattery(&percent, &seq) || percent == batteryPercent_) {
        return;
    }
    batteryPercent_ = percent;
    if (percent == publishedBatteryPercent_) {
        return;
    }
    publishedBatteryPercent_ = percent;
    if (auto *props = vr::VRProperties()) {
        props->SetBoolProperty(propertyContainer_, vr::Prop_DeviceProvidesBatteryStatus_Bool,
                               true);
        props->SetFloatProperty(propertyContainer_, vr::Prop_DeviceBatteryPercentage_Float,
                                static_cast<float>(percent) / 100.0f);
        PMX_INFO("battery: %d%%", percent);
    }
}

void HeadsetDevice::updateProximity() {
    // Which bytes to read is not configurable: 0x6e is the firmware's own debounced conclusion and
    // 0x89 is the noisy sensor behind it, both fixed offsets in this record. The old "offset" key
    // could only disable this function while claiming to select a byte, which it never did.

    // Byte 0x6e is the headset's own on-head conclusion; 0x89 is the raw proximity sensor it is
    // derived from. Measured over a labelled wear/remove sequence: 0x6e is 0 on a desk and 1 for
    // exactly the worn interval, while 0x89 stays 1 for about eleven seconds after removal and also
    // false-triggers when the headset is merely moved. The firmware already debounces the sensor, so
    // use its answer and keep the raw byte for the log.
    uint8_t raw = 0;
    uint64_t seq = 0;
    if (!xr_.latestOnHead(raw, &seq) || seq == proximityStatusSeq_) {
        return;
    }
    proximityStatusSeq_ = seq;
    uint8_t rawSensor = 0;
    xr_.latestPresence(rawSensor, nullptr);

    // 1 is worn. Not configurable: this was measured against a labelled wear/remove capture (see
    // docs/PROTOCOL.md), and a polarity switch in a config file can only ever be set wrong once and
    // then look exactly like a hardware fault.
    const bool worn = raw != 0;
    const int state = worn ? 1 : 0;
    if (state == gWorn.load()) {
        return;   // nothing to record, nothing to announce
    }

    // No debounce here. Every consumer of this byte already demands persistence: the wear latch needs
    // both inputs clear for three seconds to drop, entering it needs eyes as well, re-arming the
    // tracker needs a claim held for 1.5 s, and the panel wake only fires on a rising edge. Adding a
    // second filter in front of a state machine is the complexity this was meant to replace.
    gWorn.store(state);
    gWornSince.store(state == 1 ? hostSeconds() : 0.0);
    if (state == 1) {
        if (wornSince_ == 0.0) {
            wornSince_ = hostSeconds();
        }
        leveledThisWear_ = false;
    } else {
        wornSince_ = 0.0;
    }
    PMX_INFO("on-head: byte 0x6e=%02x -> worn=%d (raw proximity 0x89=%02x)", raw, state, rawSensor);
    // Deliberately not published as user presence: this sensor reports "worn" for long stretches on
    // a desk and "not worn" while being worn, and SteamVR reacts to the flag by blanking and
    // unblanking the panels. Presence is derived in updatePresence() instead.
}

namespace {
// SteamVR can hold more than one HeadsetDevice in a session; the tracker is a single device, so its
// reader and the wear state that gates it are process-wide. With per-instance state the two would
// disagree and flip the tracker on and off every few seconds.
EyeTracker &eyeTrackerInstance() {
    // Function-local static: initialisation is thread-safe, unlike the "if (!ptr) ptr = make_unique"
    // this used to be, which four threads could enter at once and construct two trackers - one leaked,
    // with a reader thread bound to the object the unique_ptr no longer owned. Deliberately never
    // destroyed: stop() is explicit, and running it from a static destructor at process exit would
    // race the runtime's own teardown.
    static EyeTracker *tracker = new EyeTracker();
    return *tracker;
}

}  // namespace

bool HeadsetDevice::calibrationBegin(bool keepStreaming) {
    return eyeTrackerInstance().calibrationBegin(keepStreaming);
}
void HeadsetDevice::calibrationEnd() { eyeTrackerInstance().calibrationEnd(); }
bool HeadsetDevice::setDisplayArea(const Point3 &tl, const Point3 &tr, const Point3 &bl,
                                   uint32_t &code) {
    return eyeTrackerInstance().setDisplayArea(tl, tr, bl, code);
}
bool HeadsetDevice::getDisplayArea(Point3 &tl, Point3 &tr, Point3 &bl) {
    return eyeTrackerInstance().getDisplayArea(tl, tr, bl);
}
bool HeadsetDevice::setLensConfiguration(double halfIpdMm, uint32_t &code) {
    return eyeTrackerInstance().setLensConfiguration(halfIpdMm, code);
}
bool HeadsetDevice::calibrationOpenRealm(uint32_t &realmType, uint32_t &realmId) {
    return eyeTrackerInstance().calibrationOpenRealm(realmType, realmId);
}
bool HeadsetDevice::calibrationStart(uint32_t &code) {
    return eyeTrackerInstance().calibrationStart(code);
}
bool HeadsetDevice::calibrationPoint3D(double x, double y, double z, uint32_t &code) {
    return eyeTrackerInstance().calibrationPoint3D(x, y, z, code);
}
bool HeadsetDevice::calibrationApply(uint32_t &code) {
    return eyeTrackerInstance().calibrationApply(code);
}
bool HeadsetDevice::calibrationStop(uint32_t &code) {
    return eyeTrackerInstance().calibrationStop(code);
}
bool HeadsetDevice::calibrationRetrieve(std::vector<uint8_t> &blob, uint32_t &code) {
    return eyeTrackerInstance().calibrationRetrieve(blob, code);
}
bool HeadsetDevice::streaming() const { return eyeTrackerInstance().streaming(); }
bool HeadsetDevice::calibrationWriteBlob(const std::vector<uint8_t> &blob, uint32_t &code) {
    return eyeTrackerInstance().calibrationWriteBlob(blob, code);
}
uint64_t HeadsetDevice::calibrationDrained() const {
    return eyeTrackerInstance().calibrationDrained();
}
void HeadsetDevice::setTrackerPowered(bool on) {
    const int want = on ? 1 : 0;
    if (!xr_.running()) return;
    std::string name;
    std::string value;
    const bool sent =
        xr_.query(DirectXR2::ReportType::Ioctl, "setTobiiEyeDeviceEnable", on ? "1" : "0", name, value, 600);
    if (sent) {
        gTrackerPowered.store(want);
        PMX_INFO("eye tracking: tracker %s", on ? "powered on" : "powered off");
    }
}

bool HeadsetDevice::shutdownHeadset() {
    if (!xr_.running()) {
        PMX_WARN("shutdown: headset is not connected");
        return false;
    }
    // Controllers first: the headset does power them down as part of shutting down, but only after a few
    // seconds, and this is immediate. Then blank the panels, so the wearer is not left looking at a bright
    // image while the device powers down.
    const bool controllers = xr_.powerOffControllers();
    xr_.screenStandby(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const bool ok = xr_.rawIoctl("shutDown", std::string());
    PMX_INFO("shutdown: controllers %s, headset %s", controllers ? "off" : "power-off failed",
             ok ? "powering off" : "shutdown command FAILED");
    return ok;
}

void HeadsetDevice::stopEyeTracking() {
    // SteamVR is going away, so this is where the tracker is actually detached - not when the
    // headset is merely taken off.
    EyeTracker &tracker = eyeTrackerInstance();
    if (tracker.running()) {
        tracker.setStreaming(false);
        tracker.stop();
    }
    setTrackerPowered(false);
}

// Entering the worn state, wherever the evidence came from: the natural transition and the calibration
// lock must produce the same side effects, or the panel wakes in one case and not the other.
void HeadsetDevice::enterWornState(const char *reason) {
    gWearState.store(1);
    gBothClearSince.store(0.0);
    PMX_INFO("wear: unworn -> worn (%s)", reason);
    // Waking belongs to the wear transition, not to the sensor edge: the sensor going high while the
    // headset is merely being carried must not light the panels.
    if (headsetDpms() != "On" && xr_.running()) {
        const bool woke = xr_.screenStandby(false, config_.display.refreshHz);
        standby_ = false;
        PMX_INFO("display: panel on with wear, video %.0f Hz %s", config_.display.refreshHz,
                 woke ? "sent" : "send failed");
    }
}

void HeadsetDevice::updateWearState(double now) {
    // The calibration lock outranks every other input: while it holds, the tracker is released, so eyes
    // can never arrive, and the headset is being worn by definition. Transitions are the driver's to
    // make from external signals only, which is what keeps presence - and with it the pose - stable.
    if (wearLockActive()) {
        gBothClearSince.store(0.0);
        if (gWearState.load() != 1) {
            enterWornState("calibration lock");
        }
        return;
    }

    const bool sensorWorn = config_.proximity.enabled && gWorn.load() == 1;
    // Eyes are only evidence while they are fresh. Half a second is long enough to span a dropped
    // frame and short enough that a blink cannot carry a stale claim.
    bool eyes = lastValidEye_ > 0.0 && (now - lastValidEye_) < 0.5;
    bool sensor = sensorWorn;
    if (!config_.eyeTracking.enabled) {
        eyes = false;   // nothing will ever refresh lastValidEye_; the sensor has to suffice
    } else if (!config_.proximity.enabled) {
        sensor = false; // no sensor: eyes are the only input, which is still a valid wear claim
    }

    if (gWearState.load() == 0 && sensor && !eyes && wornSince_ > 0.0 && now - wornSince_ >= 3.0 &&
        now - lastWearNote_ >= 5.0) {
        // The single most confusing failure in the whole wear path: the sensor says someone is there, the
        // latch refuses to enter worn because no valid eye sample has arrived, and nothing says which half is
        // missing. Name both, and whether the tracker is even running.
        lastWearNote_ = now;
        char lastEye[32];
        if (lastValidEye_ > 0.0) std::snprintf(lastEye, sizeof lastEye, "%.1f s ago", now - lastValidEye_);
        else std::snprintf(lastEye, sizeof lastEye, "never");
        PMX_WARN("wear: sensor says worn for %.1f s, but no valid eye sample (streaming=%d, tracker running=%d, "
                 "last valid eye %s) - the latch needs both",
                 now - wornSince_, eyeTrackerInstance().streaming() ? 1 : 0,
                 eyeTrackerInstance().running() ? 1 : 0, lastEye);
    }

    if (gWearState.load() == 0) {
        // Worn needs both. The sensor alone is not enough - a headset resting on fabric reads worn -
        // and eyes alone cannot enter because the state is what licenses the guide to run.
        if (sensor && eyes) {
            char reason[64];
            std::snprintf(reason, sizeof reason, "sensor %d, eyes %d", sensor ? 1 : 0, eyes ? 1 : 0);
            enterWornState(reason);
        }
        return;
    }

    // Leaving needs both clear for five continuous seconds. Either one alone is not evidence: the
    // sensor dips mid-wear and is debounced, and the eyes vanish on every blink. Resetting on any
    // activity means a wearer who blinks or glances never accumulates the five seconds.
    if (!sensor && !eyes) {
        if (gBothClearSince.load() == 0.0) {
            gBothClearSince.store(now);
        } else if (now - gBothClearSince.load() >= config_.proximity.unwearSeconds) {
            gWearState.store(0);
            gBothClearSince.store(0.0);
            PMX_INFO("wear: worn -> unworn (sensor and eyes both clear for %.1f s)",
                     config_.proximity.unwearSeconds);
            // Turn the panel off here rather than waiting for the runtime to arrive at the same
            // conclusion: this is the difference the user sees, and SteamVR's own standby transition
            // takes several seconds more than the state change does.
            if (xr_.running()) {
                const bool slept = xr_.screenStandby(true, config_.display.refreshHz);
                standby_ = true;
                PMX_INFO("display: panel off on unwear (%s)",
                         slept ? "command sent" : "send failed");
            }
        }
    } else {
        gBothClearSince.store(0.0);
    }
}

// Room setup is the one time SteamVR wants live tracking from a headset nobody is wearing: it runs the
// setup UI and asks you to put the headset down. Freezing the pose there makes it impossible to complete.
// The per-wearer gaze mapping written by pimax-control --measure. The device's normalized 2D gaze does not
// put straight-ahead at 0.5 - on this headset it reads about 0.515, 0.414 - because the display area is not
// configured, so anything that treats the value as "0.5 is centre" is offset by a constant. The 3D gaze ray
// published to SteamVR needs no correction: its angle is already zero at straight ahead. This shift is for
// consumers of the normalized 2D value, including our own apps.
struct GazeMap {
    bool loaded = false;
    double offsetX = 0.0;   // add to the raw value so straight-ahead reads 0.5
    double offsetY = 0.0;
    double checkedAt = -1e9;
};

GazeMap &gazeMap() {
    static GazeMap m;
    return m;
}

bool readMapKey(const std::string &path, const char *key, double &out) {
    FILE *f = std::fopen(path.c_str(), "r");
    if (f == nullptr) return false;
    std::string text;
    char buf[2048];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);
    const std::string needle = std::string("\"") + key + "\"";
    const auto at = text.find(needle);
    if (at == std::string::npos) return false;
    const auto colon = text.find(':', at);
    if (colon == std::string::npos) return false;
    out = pimax::parseDouble(text.c_str() + colon + 1);
    return true;
}

// Read once at startup, and again when a calibration session ends: the app writes the file before it
// closes the session, so that is the moment the new mapping becomes true. No polling - the control socket
// already tells us exactly when something changed.
void refreshGazeMap() {
    GazeMap &m = gazeMap();
    const char *home = std::getenv("HOME");
    if (home == nullptr) return;
    const std::string path = std::string(home) + "/.local/share/pimax/gaze-map.json";
    double cx = 0, cy = 0;
    const bool hadX = readMapKey(path, "centreX", cx);
    const bool hadY = readMapKey(path, "centreY", cy);
    if (!hadX || !hadY) return;
    const double nx = 0.5 - cx, ny = 0.5 - cy;
    if (!m.loaded || std::fabs(nx - m.offsetX) > 1e-4 || std::fabs(ny - m.offsetY) > 1e-4) {
        PMX_INFO("gaze: map %s offset %+.4f,%+.4f (centres %.3f,%.3f)", m.loaded ? "reloaded" : "loaded",
                 nx, ny, cx, cy);
    }
    m.offsetX = nx;
    m.offsetY = ny;
    m.loaded = true;
}

// The guide app polls SteamVR's own chaperone events and creates this file while setup is running, so the
// driver only overrides the wear latch while SteamVR says setup is in progress. Creating the file by hand
// does the same, for when the app is not running.
void HeadsetDevice::setWearOverride(bool held) {
    if (wearOverrideHeld_.exchange(held) == held) return;
    PMX_INFO("proximity: wear override %s (socket lease)", held ? "on" : "off");
}

bool HeadsetDevice::wearOverrideActive() const { return wearOverrideHeld_.load(); }

void HeadsetDevice::setCalibrationLock(bool held) {
    if (calibrationLockHeld_.exchange(held) == held) return;
    PMX_INFO("proximity: calibration lock %s (socket lease)", held ? "on" : "off");
}

bool HeadsetDevice::wearLockActive() const { return calibrationLockHeld_.load(); }

void HeadsetDevice::updatePresence(double now) {
    if (!config_.proximity.enabled || proximityComponent_ == vr::k_ulInvalidInputComponentHandle ||
        !vr::VRDriverInput()) {
        return;
    }
    // The latched wear state, which is the only thing SteamVR should be told. Sending it the raw
    // sensor made the runtime blank the display on a flag that dips mid-wear, and made it wake for a
    // headset lying on a shirt.
    const bool presence = gWearState.load() == 1 || wearOverrideActive() || wearLockActive();
    const bool eyes = lastValidEye_ > 0.0 && (now - lastValidEye_) < 5.0;
    const bool onHead = gWorn.load() == 1;
    if (presence == publishedPresence_) {
        return;
    }
    publishedPresence_ = presence;
    vr::VRDriverInput()->UpdateBooleanComponent(proximityComponent_, presence, 0.0);
    PMX_INFO("presence: %s (wear %d, sensor %d, eyes %d)", presence ? "present" : "absent",
             gWearState.load(), onHead ? 1 : 0, eyes ? 1 : 0);
}

void HeadsetDevice::reloadGazeMap() { refreshGazeMap(); }

bool HeadsetDevice::pairController(int index, bool pair) {
    DirectXR2::PairCmd cmd;
    if (pair) {
        cmd = index == 0 ? DirectXR2::PairCmd::LeftPair
            : index == 1 ? DirectXR2::PairCmd::RightPair
                         : DirectXR2::PairCmd::BothPair;
    } else {
        cmd = index == 0 ? DirectXR2::PairCmd::LeftUnPair
            : index == 1 ? DirectXR2::PairCmd::RightUnPair
                         : DirectXR2::PairCmd::BothUnPair;
    }
    return xr_.sendPairCommand(cmd);
}

bool HeadsetDevice::autoIpdEnabled() const { return config_.eyeTracking.autoIpd; }

bool HeadsetDevice::startIpdTune() {
    if (!autoIpdEnabled()) return false;
    if (!xr_.running()) return false;
    // Accepted is not started: the tune cannot sample until both eyes are tracked and the gaze is centred, and
    // a request that shows nothing at all until then looks like a button that did not work.
    ipdTuneMessage_ = "waiting for both eyes and a centred gaze";
    ipdTuneState_.store(pimax::shm::State::TuneRunning);
    ipdTuneId_.fetch_add(1);
    ipdTuneRequested_.store(true);
    PMX_INFO("ipd: auto tune requested");
    return true;
}

bool HeadsetDevice::cancelIpdTune() {
    // A tune that already finished is not cancelled by this: saying "cancelled" then leaving the previous
    // result in the state region would be a reply that claims work it did not do.
    if (!ipdTuneRequested_.exchange(false)) return false;
    ipdTuneState_.store(pimax::shm::State::TuneIdle);
    ipdTuneMessage_.clear();
    ipdTuneId_.fetch_add(1);
    autoIpdActive_ = false;
    autoIpdDone_ = false;
    PMX_INFO("ipd: auto tune cancelled");
    return true;
}

void HeadsetDevice::setAutoIpdEnabled(bool on) {
    config_.eyeTracking.autoIpd = on;
    // A dashboard setting belongs in the config file, because that is where settings live: anywhere else is a
    // second place to look, and the user has no reason to expect their choice to be somewhere they never put
    // it. Written into the user layer the loader already reads, so the next session - and a human editing the
    // file by hand - see the same value.
    if (!config::setUserBool("eyeTracking", "autoIpd", on)) {
        const std::string path = config::userConfigPath();
        PMX_WARN("ipd: could not store auto tune in %s (it still applies to this session)",
                 path.empty() ? "(no config path)" : path.c_str());
    }
    // Disabling mid-tune must stop it: the trigger is what runs the motors, so removing it is the stop.
    if (!on && ipdTuneRequested_.load()) {
        ipdTuneRequested_.store(false);
        ipdTuneState_.store(pimax::shm::State::TuneIdle);
        autoIpdActive_ = false;
        PMX_INFO("ipd: auto tune disabled, stopping");
    }
    PMX_INFO("ipd: auto tune %s (stored in the config)", on ? "enabled" : "disabled");
}

void HeadsetDevice::setAudioAutoSwitch(bool on) {
    config_.audio.autoSwitch = on;
    if (!config::setUserBool("audio", "autoSwitch", on)) {
        const std::string path = config::userConfigPath();
        PMX_WARN("audio: could not store the auto-switch setting in %s (it still applies to this "
                 "session)",
                 path.empty() ? "(no config path)" : path.c_str());
    }
    PMX_INFO("audio: auto switch %s (stored in the config)", on ? "enabled" : "disabled");
}

void HeadsetDevice::updateEyeTracking() {
    // Load the saved mapping once, then only when a calibration session says it changed.
    static bool mapLoaded = false;
    if (!mapLoaded) {
        mapLoaded = true;
        refreshGazeMap();
    }
    const double now = hostSeconds();
    EyeTracker &eyeTracker = eyeTrackerInstance();
    if (!gazeCallbackBound_) {
        gazeCallbackBound_ = true;
        // From here the tracker publishes each sample itself; see publishGaze().
        eyeTracker.setSampleCallback([this] { publishGaze(); });
    }

    // The nose-cavity sensor's claim and how long it has been held. The re-assert below and the
    // resume further down both need it: the wear *latch* cannot enter without eyes, so a latch-only
    // gate deadlocks the moment the tracker's USB mux is off - no eyes means no latch, no latch means
    // no re-enable, no re-enable means no eyes. The sensor's sustained claim is the one piece of wear
    // evidence that exists in that state.
    //
    // The nose-cavity sensor cannot be trusted on its own - on a desk it reads worn for long stretches -
    // so a *sustained* claim is what counts. A momentary blip does not: that produced a resume/suspend
    // cycle every twelve seconds while the headset lay on a desk.
    const bool sensorClaim = config_.proximity.enabled ? (gWorn.load() == 1)
                                                       : !config_.eyeTracking.requireWorn;
    const double wornSince = gWornSince.load();
    const bool onHeadHeld = sensorClaim && wornSince > 0.0 && (now - wornSince) >= 1.5;

    // Attach the tracker once, when the headset is present, and leave it attached. Standby is
    // handled by subscribing and unsubscribing; detaching is reserved for SteamVR shutting down.
    if (!eyeTracker.running()) {
        if (lastEyeEnable_ == 0.0 || now - lastEyeEnable_ >= config_.eyeTracking.retryMs / 1000.0) {
            lastEyeEnable_ = now;
            setTrackerPowered(true);
        }
        eyeTracker.start(static_cast<uint16_t>(config_.eyeTracking.stream));
        eyeLogUntil_ = now + 60.0;
    } else if (config_.eyeTracking.enabled) {
        // A headset reset clears the USB mux that carries the tracker, so the device detaches - while the
        // reader thread goes on "running", retrying an absent device forever. Nothing used to re-assert the
        // enable in that state, which is why eye tracking stayed dead after a reset until someone sent the
        // ioctl by hand.
        //
        // Only while the headset is *worn*, though. The enable is not idempotent: sending it while the mux is
        // already on re-initialises it, which detaches the tracker and re-enumerates the HID interface - so a
        // retry loop while nobody is wearing the headset manufactures the very absence it is reacting to, and
        // holds our ioctl right next to a HID reopen. An unworn headset's own power management may take the
        // tracker away; that is not a fault, and it comes back when the user does.
        const double seenAt = eyeTracker.deviceSeenAt();
        const bool present = seenAt > 0.0 && now - seenAt <= 2.0;
        // A headset reset detaches this HID interface and re-attaches it, and the tracker's USB mux is behind
        // that same interface. The enable is therefore only re-asserted once the link has been up for a while,
        // and only a bounded number of times per loss - the useful case is a mux that stayed off, not a link
        // that is still settling, and an unbounded retry loop against a device that will never answer is how
        // a recovery mechanism becomes a fault of its own.
        const bool linkStable = hidUpSince_ > 0.0 && now - hidUpSince_ >= 5.0;
        const bool worn = gWearState.load() == 1;
        if (present) {
            eyeEnableBackoff_ = 0.0;
            eyeReassertTries_ = 0;
        } else if ((worn || onHeadHeld) && linkStable && eyeReassertTries_ < 4) {
            ++eyeReassertTries_;
            if (eyeEnableBackoff_ <= 0.0) eyeEnableBackoff_ = config_.eyeTracking.retryMs / 1000.0;
            if (now - lastEyeEnable_ >= eyeEnableBackoff_) {
                lastEyeEnable_ = now;
                setTrackerPowered(true);
                eyeEnableBackoff_ = std::min(30.0, eyeEnableBackoff_ * 2.0);
                PMX_INFO("eye tracking: device absent %.0f s, re-asserted the enable "
                         "(attempt %d of 4, next in %.0f s)",
                         seenAt > 0.0 ? now - seenAt : 0.0, eyeReassertTries_, eyeEnableBackoff_);
            }
        }
    }

    // --- presence -------------------------------------------------------------------------------
    // The sensor only *wakes* the tracker; the eyes themselves keep it awake. That way a flaky sensor
    // cannot cut a real session short, and a false "worn" on a desk still stands down as soon as no
    // eyes appear. The claim itself was computed at the top of this function, where the mux re-assert
    // uses it too.
    if (onHeadHeld) {
        eyeIdleLatched_ = false;
    }
    const double grace = std::max(5.0, static_cast<double>(config_.eyeTracking.idleSuspendSeconds));

    if (!eyeTracker.streaming()) {
        if (eyeIdleLatched_) {
            // Standing down. Normally a worn blip re-arms it, but this sensor can stay silent for
            // minutes while the headset is genuinely being worn, so retry slowly as a safety net.
            if (now - eyeLastWakeAttempt_ >= 30.0) {
                eyeLastWakeAttempt_ = now;
                eyeIdleLatched_ = false;
                PMX_DEBUG("eye tracking: periodic presence re-check");
            } else {
                return;
            }
        }
        eyeTracker.setStreaming(true);
        eyeLogUntil_ = now + 60.0;
        eyeStreamStarted_ = now;
        eyeSawEyes_ = false;
        lastValidEye_ = 0.0;
        lastAutoIpdStep_ = 0.0;
    }

    EyeTracker::Sample probe;
    const bool eyesNow = eyeTracker.latest(probe) && probe.valid && (now - probe.hostTime) < 0.5;
    if (eyesNow) {
        eyeSawEyes_ = true;
        lastValidEye_ = now;
    }

    if (config_.eyeTracking.idleSuspendSeconds > 0) {
        const bool neverSaw = !eyeSawEyes_ && (now - eyeStreamStarted_ > grace);
        const bool eyesGone = eyeSawEyes_ && (now - lastValidEye_ > 10.0);
        // Only stand down when the headset agrees it is not being worn. Suspending on "no eyes"
        // alone, while the on-head flag still says worn, produced a resume/suspend cycle every
        // thirteen seconds: each resume re-established the session, spent its first seconds warming
        // up, and was torn down again before it could report anything. If the flag says worn, keep
        // looking - that is also exactly the broken-tracker case, where the wearer needs the waiting
        // card to stay up rather than flicker.
        // Standing down needs *no* wear evidence, not merely "the latch has not entered worn yet". The latch
        // deliberately requires eyes as well as the sensor, so using it here made the tracker switch off the
        // very evidence it was waiting for, and the session became a resume/suspend metronome (a resume, a
        // grace period with no eyes, a stand-down, a sensor blip, a resume...) every dozen seconds. If the
        // device itself says it is on a head, keep looking.
        const bool anybodyThere = gWearState.load() == 1 || wearOverrideActive() || wearLockActive() ||
                                  (onHeadHeld && gWorn.load() == 1);
        if ((neverSaw || eyesGone) && !anybodyThere) {
            PMX_INFO("eye tracking: %s, suspending until the headset is worn again",
                     neverSaw ? "no eyes after starting" : "eyes lost");
            eyeTracker.setStreaming(false);
            eyeIdleLatched_ = true;
            eyeLogUntil_ = 0.0;
            return;
        }
    }

    if (eyeComponent_ == vr::k_ulInvalidInputComponentHandle || !vr::VRDriverInput()) {
        return;
    }
    EyeTracker::Sample sample;
    if (!eyeTracker.latest(sample)) {
        return;
    }
    if (now - sample.hostTime > 0.5) {
        return;   // stale: report nothing rather than a frozen ray
    }

    // The gaze itself is published from the frame thread, not here: see publishGaze(). This loop runs at the
    // IPD poll cadence, and eye data that arrives at a fifth of the frame rate is of no use to a compositor
    // that foveates on it.


    // --- auto IPD (guided, one-shot) ---------------------------------------------------------------
    // Pimax's AutoTuneIPD, recovered from their EyeTrackingGuide assembly: step the motors 1 mm at a
    // time inside [58, 72] and stop when each pupil sits at the same normalised X in its own sensor
    // image. It is a guided procedure, not a background loop: the pupil's X in the sensor image moves
    // with gaze, so a glance is indistinguishable from asymmetry and would walk the lenses to a stop.
    // Requested over the control socket, requires the wearer to be looking straight ahead, ends at a bound or
    // when cancelled, and publishes its outcome as ipdTune/ipdTuneMessage for the guide to read.
    {
        if (!autoIpdEnabled()) {
            // The panel can switch the guided tune off without touching the user's config.
            ipdTuneRequested_.store(false);
            ipdTuneState_.store(pimax::shm::State::TuneIdle);
        }
        const bool requested = autoIpdEnabled() && ipdTuneRequested_.load();
        if (requested && !autoIpdActive_) {
            // The lenses do not drift on their own. If the hardware still reports the separation a
            // previous tune measured, that measurement is still valid and there is nothing to move.
            double remembered = 0.0;
            const bool unchanged =
                config_.eyeTracking.autoIpdSkipIfUnchanged && readIpdCache(remembered) &&
                lastRequestedIpdMm_ > 0.0f &&
                std::fabs(static_cast<double>(lastRequestedIpdMm_) - remembered) <=
                    config_.eyeTracking.autoIpdSkipToleranceMm;
            if (unchanged) {
                char msg[160];
                std::snprintf(msg, sizeof msg, "already at %.1f mm (unchanged since the last tune)",
                              remembered);
                // Re-measure later if the wearer moves: this result is a statement about the lenses,
                // not about the fit, and the guide still confirms the fit on every wear.
                ipdTuneMessage_ = msg;
                ipdTuneState_.store(pimax::shm::State::TuneFinished);
                ipdTuneRequested_.store(false);
                autoIpdActive_ = false;
                autoIpdDone_ = true;
                PMX_INFO("ipd: %s", msg);
            } else {
            autoIpdActive_ = true;
            autoIpdDone_ = false;
            ipdAccCount_ = 0;
            ipdReversals_ = 0;
            lastIpdDirection_ = 0;
            ipdTuneMessage_.clear();
            ipdTuneState_.store(pimax::shm::State::TuneRunning);
            PMX_INFO("ipd: guided auto tune started - look straight ahead");
            }
        } else if (!requested) {
            // No trigger means the request is over; the next one is a fresh request, whether the last
            // one tuned, skipped or gave up.
            autoIpdActive_ = false;
            autoIpdDone_ = false;
        }
        if (autoIpdActive_ && !autoIpdDone_) {
            const double interval = std::max(0.05, config_.eyeTracking.autoIpdIntervalMs / 1000.0);
            const bool forward = std::fabs(sample.direction[0]) <= 0.45 &&
                                 std::fabs(sample.direction[1]) <= 0.45;
            if (now - lastAutoIpdStep_ >= interval) {
                lastAutoIpdStep_ = now;
                float current = 0.0f;
                const double lx = sample.guide2dLeft[0];
                const double rx = sample.guide2dRight[0];
                const double tol = config_.eyeTracking.autoIpdTolerance;
                auto const finish = [&](const char *text, bool ok) {
                    ipdTuneMessage_ = text;
                    ipdTuneState_.store(pimax::shm::State::TuneFinished);
                    ipdTuneRequested_.store(false);
                    autoIpdDone_ = true;
                    autoIpdActive_ = false;
                    PMX_INFO("ipd: guided auto tune finished: %s", text);
                    (void)ok;
                };
                if (!sample.leftValid || !sample.rightValid) {
                    ipdAccCount_ = 0;
                    if (now - lastAutoIpdNote_ >= 2.0) {
                        lastAutoIpdNote_ = now;
                        PMX_INFO("ipd: auto tune waiting - both eyes not tracked");
                    }
                } else if (!forward) {
                    ipdAccCount_ = 0;
                    if (now - lastAutoIpdNote_ >= 2.0) {
                        lastAutoIpdNote_ = now;
                        PMX_INFO("ipd: auto tune waiting - look at the target (gaze %.2f %.2f)",
                                 sample.direction[0], sample.direction[1]);
                    }
                } else if (!xr_.readIpd(current, 200)) {
                    ipdAccCount_ = 0;
                    if (now - lastAutoIpdNote_ >= 2.0) {
                        lastAutoIpdNote_ = now;
                        PMX_INFO("ipd: auto tune waiting - no motor reading");
                    }
                } else {
                    // Average a few samples before deciding: the per-sample pupil position jitters by
                    // about +/-0.02, which is enough to flip a single-sample decision. Also require
                    // the gaze itself to be steady - the reading only means something while the
                    // wearer is fixating something, which is what eye_target provides.
                    ipdAccL_[ipdAccCount_] = static_cast<float>(lx);
                    ipdAccR_[ipdAccCount_] = static_cast<float>(rx);
                    ipdAccDirX_[ipdAccCount_] = sample.direction[0];
                    ipdAccDirY_[ipdAccCount_] = sample.direction[1];
                    if (++ipdAccCount_ >= 5) {
                        double meanL = 0.0, meanR = 0.0, meanDX = 0.0, meanDY = 0.0;
                        for (int i = 0; i < ipdAccCount_; ++i) {
                            meanL += ipdAccL_[i];
                            meanR += ipdAccR_[i];
                            meanDX += ipdAccDirX_[i];
                            meanDY += ipdAccDirY_[i];
                        }
                        meanL /= ipdAccCount_;
                        meanR /= ipdAccCount_;
                        meanDX /= ipdAccCount_;
                        meanDY /= ipdAccCount_;
                        double spread = 0.0;
                        for (int i = 0; i < ipdAccCount_; ++i) {
                            spread = std::max(spread, std::fabs(ipdAccDirX_[i] - meanDX));
                            spread = std::max(spread, std::fabs(ipdAccDirY_[i] - meanDY));
                        }
                        ipdAccCount_ = 0;
                        if (spread > config_.eyeTracking.autoIpdMaxGazeSpread) {
                            if (now - lastAutoIpdNote_ >= 2.0) {
                                lastAutoIpdNote_ = now;
                                PMX_INFO("ipd: auto tune waiting - hold the target still "
                                         "(spread %.3f)", spread);
                            }
                            current = -1.0f;      // skip the decision this round
                        }
                        const double d = meanL - meanR;
                        if (current >= 0.0f) {
                            const int dir = d > 0.0 ? 1 : -1;
                            bool stopped = false;
                            // Direction flapping means there is no clean minimum here; walking on
                            // would just run to a mechanical stop and call that a result.
                            if (lastIpdDirection_ != 0 && dir != lastIpdDirection_ &&
                                ++ipdReversals_ >= 2) {
                                char msg[128];
                                std::snprintf(msg, sizeof msg,
                                              "no stable minimum near %.1f mm (pupils %.2f / %.2f)",
                                              static_cast<double>(current), meanL, meanR);
                                finish(msg, false);
                                ipdReversals_ = 0;
                                lastIpdDirection_ = 0;
                                stopped = true;
                            }
                            if (!stopped) {
                                lastIpdDirection_ = dir;
                                // "Converged at X mm" is a claim about where the lenses are, so wait for the
                                // motor to arrive before making it: the pupils can balance while a step from
                                // the previous round is still slewing, and publishing then would name a
                                // position the lens has not reached yet - and would take the card away early.
                                const bool arrived =
                                    lastRequestedIpdMm_ <= 0.0f ||
                                    std::fabs(static_cast<double>(current) - lastRequestedIpdMm_) <= 0.1;
                                // Not arrived and not converging: neither step nor finish, measure again next
                                // round. Stepping on top of a slew would compound the move.
                                if (arrived && std::fabs(d) <= tol) {
                                    char msg[128];
                                    const bool atLimit =
                                        current <= config_.eyeTracking.autoIpdMinMm + 0.05 ||
                                        current >= config_.eyeTracking.autoIpdMaxMm - 0.05;
                                    if (atLimit) {
                                        std::snprintf(msg, sizeof msg,
                                                      "stopped at the %.0f mm limit (pupils %.2f / %.2f) - check the fit",
                                                      static_cast<double>(current), meanL, meanR);
                                    } else {
                                        std::snprintf(msg, sizeof msg,
                                                      "converged at %.1f mm (pupils %.2f / %.2f)",
                                                      static_cast<double>(current), meanL, meanR);
                                    }
                                    if (!atLimit) writeIpdCache(current);
                                    finish(msg, !atLimit);
                                } else if (arrived) {
                                    bool increase = d > 0.0;
                                    if (config_.eyeTracking.autoIpdInvert) increase = !increase;
                                    const double step = config_.eyeTracking.autoIpdStepMm;
                                    double next = current + (increase ? step : -step);
                                    next = std::max(config_.eyeTracking.autoIpdMinMm,
                                                    std::min(config_.eyeTracking.autoIpdMaxMm, next));
                                    if (std::fabs(next - current) < 0.05) {
                                        char msg[128];
                                        std::snprintf(msg, sizeof msg,
                                                      "reached the %.0f mm limit at %.1f mm",
                                                      increase ? config_.eyeTracking.autoIpdMaxMm
                                                               : config_.eyeTracking.autoIpdMinMm,
                                                      static_cast<double>(current));
                                        finish(msg, false);
                                    } else {
                                        PMX_INFO("ipd: auto tune step %.1f -> %.1f mm "
                                                 "(pupils %.2f / %.2f)",
                                                 static_cast<double>(current), next, meanL, meanR);
                                        lastRequestedIpdMm_ = static_cast<float>(next);
                                        if (!xr_.writeIpd(static_cast<float>(next))) {
                                            finish("could not move the motors", false);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if (now - lastEyeSampleLog_ >= 1.0 && now < eyeLogUntil_) {
        lastEyeSampleLog_ = now;
        PMX_INFO("eye tracking: valid=%d pupils %.2f/%.2f mm ipd %.1f mm dir (%.2f %.2f %.2f)",
                 sample.valid ? 1 : 0, sample.pupilLeftMm, sample.pupilRightMm,
                 eyeTracker.measuredIpd(), sample.direction[0], sample.direction[1],
                 sample.direction[2]);
    }
}

void HeadsetDevice::updatePlacementMetrics(double now) {
    // Written every frame regardless of the tracker's state. It used to live inside the eye-tracking
    // path, which meant a suspended tracker left the file frozen at its last values - the guide would
    // go on reading valid=1 from a headset that had been on a desk for minutes.
    if (now - lastPlacementWrite_ < 0.2) {
        return;
    }
    lastPlacementWrite_ = now;

    EyeTracker &tracker = eyeTrackerInstance();
    EyeTracker::Sample s;
    const bool fresh = tracker.latest(s) && s.valid && (now - s.hostTime) < 0.5;
    const bool eyes = fresh && s.leftValid && s.rightValid;

    // Defaults keep every field well-formed when there are no eyes: the guide checks `valid` first,
    // but a consumer that does not should still see something sane rather than the previous wearer.
    float gx = 0.5f, gy = 0.5f, glx = 0.5f, gly = 0.5f, grx = 0.5f, gry = 0.5f;
    float midX = 0.0f, midY = 0.0f, midZ = 0.0f, ipd = 0.0f, rollDeg = 0.0f;
    float g2x = 0.5f, g2y = 0.5f, pupilL = 0.0f, pupilR = 0.0f;
    int leftValid = 0, rightValid = 0;
    if (fresh) {
        const float dx = s.originLeft[0] - s.originRight[0];
        const float dy = s.originLeft[1] - s.originRight[1];
        const float dz = s.originLeft[2] - s.originRight[2];
        midX = 0.5f * (s.originLeft[0] + s.originRight[0]);
        midY = 0.5f * (s.originLeft[1] + s.originRight[1]);
        midZ = 0.5f * (s.originLeft[2] + s.originRight[2]);
        ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
        rollDeg = std::atan2(dy, -dx) * static_cast<float>(180.0 / std::numbers::pi);      // +ve when the left eye sits higher
        g2x = 0.5f * (s.gaze2dLeft[0] + s.gaze2dRight[0]);
        g2y = 0.5f * (s.gaze2dLeft[1] + s.gaze2dRight[1]);
        // Straight ahead should read 0.5, not wherever this display happens to put it.
        if (gazeMap().loaded) {
            g2x += static_cast<float>(gazeMap().offsetX);
            g2y += static_cast<float>(gazeMap().offsetY);
        }
        gx = 0.5f * (s.guide2dLeft[0] + s.guide2dRight[0]);
        gy = 0.5f * (s.guide2dLeft[1] + s.guide2dRight[1]);
        glx = s.guide2dLeft[0]; gly = s.guide2dLeft[1];
        grx = s.guide2dRight[0]; gry = s.guide2dRight[1];
        leftValid = s.leftValid ? 1 : 0;
        rightValid = s.rightValid ? 1 : 0;
        pupilL = s.pupilLeftMm;
        pupilR = s.pupilRightMm;
    }

    // The latched wear state. "Eyes tracked while unworn" is not representable, by construction.
    const bool wornNow = gWearState.load() == 1;
    if (stateRegion_ == nullptr) return;

    // Filled straight into the shared region's struct: no text, no parsing, no second copy. A field added here
    // is visible to every app that was built from the same header, and to nothing else.
    pimax::shm::State st{};
    st.t = now;
    st.valid = eyes ? 1 : 0;
    st.worn = wornNow ? 1 : 0;
    // calib=1 tells the apps that the wear latch is being held by a calibration run: the guide must not pop
    // up over the calibration target, even though "worn" is true.
    st.awake = standby_ ? 0 : 1;
    st.calib = wearLockActive() ? 1 : 0;
    st.autoipd = autoIpdEnabled() ? 1 : 0;
    st.audioAuto = config_.audio.autoSwitch ? 1 : 0;
    st.leftValid = leftValid;
    st.rightValid = rightValid;
    st.guideX = gx;
    st.guideY = gy;
    st.gLx = glx;
    st.gLy = gly;
    st.gRx = grx;
    st.gRy = gry;
    st.midX = midX;
    st.midY = midY;
    st.midZ = midZ;
    st.eyeSep = ipd;   // the eye separation the tracker reports, in millimetres
    st.roll = rollDeg;
    st.gaze2dX = g2x;
    st.gaze2dY = g2y;
    st.pupilL = pupilL;
    st.pupilR = pupilR;
    // Full resolution: the panel decides how many digits to show, and rounding here would decide it for
    // every consumer, including one that wants to see a knob's fine steps.
    st.ipdMm = static_cast<double>(lastRequestedIpdMm_ > 0.0f ? lastRequestedIpdMm_
                                                              : static_cast<float>(tracker.measuredIpd()));
    st.hz = config_.display.refreshHz;
    st.ipdTune = ipdTuneState_.load();
    pimax::shm::copyText(st.ipdTuneMessage, ipdTuneMessage_);
    st.ipdTuneId = ipdTuneId_.load();
    st.battHmd = batteryPercent_;
    st.battL = controlSummary_.batteryLeft;
    st.battR = controlSummary_.batteryRight;
    st.trackLeft = controlSummary_.trackingLeft ? 1 : 0;
    st.trackRight = controlSummary_.trackingRight ? 1 : 0;

    if (xr_.running()) {
        const auto &info = xr_.info();
        st.proto = info.protoVersion;
        pimax::shm::copyText(st.product, info.productName.empty() ? "-" : info.productName);
        pimax::shm::copyText(st.headsetSerial, serialNumber().empty() ? "-" : serialNumber());
        // Pimax Play calls these "Crystal Controller"; the protocol exposes no per-unit identity yet, which is
        // why the serials are absent rather than invented.
        pimax::shm::copyText(st.ctrlTypeL, "Crystal Controller");
        pimax::shm::copyText(st.ctrlTypeR, "Crystal Controller");
        if (!trackerDescriptorScanned_ && now >= nextTrackerDescriptorScan_) {
            trackerProduct_ = usbDescriptorString("2104", "0220", "product");
            trackerVendor_ = usbDescriptorString("2104", "0220", "manufacturer");
            trackerSerial_ = usbDescriptorString("2104", "0220", "serial");
            trackerDescriptorScanned_ = !trackerProduct_.empty() || !trackerSerial_.empty();
            nextTrackerDescriptorScan_ = now + 5.0;
        }
        pimax::shm::copyText(st.trackerType, trackerProduct_);
        pimax::shm::copyText(st.trackerVendor, trackerVendor_);
        pimax::shm::copyText(st.trackerSerial, trackerSerial_);
    }

    // Published even when nothing changed: the sequence number is the liveness signal, the same role a file's
    // mtime used to play, and it is what lets an app say "the driver has stopped updating".
    pimax::shm::publish(stateRegion_, st);
}

void HeadsetDevice::updateButtons() {
    if (!config_.buttons.enabled) {
        return;
    }
    uint8_t raw = 0;
    uint64_t seq = 0;
    if (!xr_.latestButtons(raw, &seq) || seq == 0 || raw == previousButtons_) {
        return;
    }
    const uint8_t previous = previousButtons_;
    previousButtons_ = raw;
    if (raw == previous) {
        return;
    }
    const bool upPressed = raw == 2;
    const bool downPressed = raw == 1;
    const bool upWasPressed = previous == 2;
    const bool downWasPressed = previous == 1;
    PMX_DEBUG("buttons: raw 0x%02x -> up=%d down=%d", raw, upPressed ? 1 : 0,
              downPressed ? 1 : 0);
    if (vr::VRDriverInput()) {
        if (buttonUpComponent_ != vr::k_ulInvalidInputComponentHandle) {
            vr::VRDriverInput()->UpdateBooleanComponent(buttonUpComponent_, upPressed, 0.0);
        }
        if (buttonDownComponent_ != vr::k_ulInvalidInputComponentHandle) {
            vr::VRDriverInput()->UpdateBooleanComponent(buttonDownComponent_, downPressed, 0.0);
        }
    }
    if (upPressed) PMX_INFO("buttons: volume up pressed");
    else if (upWasPressed) PMX_INFO("buttons: volume up released");
    if (downPressed) PMX_INFO("buttons: volume down pressed");
    else if (downWasPressed) PMX_INFO("buttons: volume down released");
}

void HeadsetDevice::applyRequestedIpd() {
    if (!active_.load() || !vr::VRProperties() || !vr::VRPropertiesRaw()) {
        return;
    }
    const auto container = vr::VRProperties()->TrackedDeviceToPropertyContainer(objectId_);
    float requested = 0.0f;
    vr::PropertyRead_t read{};
    read.prop = vr::Prop_UserIpdMeters_Float;
    read.pvBuffer = &requested;
    read.unBufferSize = sizeof(requested);
    if (vr::VRPropertiesRaw()->ReadPropertyBatch(container, &read, 1) !=
        vr::TrackedProp_Success) {
        return;
    }
    const float mm = static_cast<float>(
        std::round(static_cast<double>(requested) * 1000.0 * 10.0) / 10.0);
    if (!(mm >= DirectXR2::kIpdMinMm && mm <= DirectXR2::kIpdMaxMm)) {
        return;
    }
    // Compare at the same quantisation we publish, so reading our own rounded
    // value back never looks like a new request.
    if (std::fabs(mm - lastRequestedIpdMm_) < 0.05f) {
        return;
    }
    // The property also carries values *we* published from the measured position (refreshIpd writes
    // it every poll). Chasing those made the driver walk the lenses toward its own last published
    // number, which is how a stale 62.4 mm kept overriding the wearer's 66.5 mm. Only act when the
    // request actually disagrees with what the hardware reports.
    if (publishedIpdMm_ > 0.0f && std::fabs(mm - publishedIpdMm_) < 0.2f) {
        lastRequestedIpdMm_ = mm;
        return;
    }
    lastRequestedIpdMm_ = mm;
    if (xr_.writeIpd(mm)) {
        PMX_INFO("ipd: request %.2f mm, moving lenses", static_cast<double>(mm));
    } else {
        PMX_WARN("ipd: failed to send %.2f mm", static_cast<double>(mm));
    }
}

void HeadsetDevice::Deactivate() {
    SlowCall slowDeactivate("Deactivate");
    active_.store(false);
    PMX_INFO("headset: deactivated");
}

void HeadsetDevice::EnterStandby() {
    SlowCall slowStandby("EnterStandby");
    enterStandby();
}

void HeadsetDevice::enterStandby() {
    // SteamVR reaching this means its power management decided the headset should not be lit (nobody
    // is wearing it, or it has been idle). The panel is a plain DisplayPort link that stays lit until
    // the headset is told otherwise, so pass the request through as the firmware's own "gotoSleep"
    // ioctl.
    //
    // This is safe only because the wear path cannot wedge any more. The headset keeps answering while
    // it is asleep (the HID stream and the tracker's USB mux stay up - measured), so the sensor and the
    // eyes still arrive and the wear transition can raise the latch, publish presence and wake the
    // panel through leaveStandby(). What used to break was our own eye reader, not the headset: it held
    // the endpoint lock across a bulk read that stalled after an unsubscribe and froze the monitor
    // thread, so nothing was left to notice the headset being put back on.
    const bool sent = config_.proximity.enabled && xr_.running()
                          ? xr_.screenStandby(true, config_.display.refreshHz)
                          : false;
    PMX_INFO("standby: enter (screen-off command %s)", sent ? "accepted" : "not sent/failed");
    standby_ = true;
}

void HeadsetDevice::leaveStandby() {
    standby_ = false;
    const bool sent = config_.proximity.enabled && xr_.running()
                          ? xr_.screenStandby(false, config_.display.refreshHz)
                          : false;
    PMX_INFO("standby: leave (screen-on command %s)", sent ? "accepted" : "not sent/failed");
}

void *HeadsetDevice::GetComponent(const char *componentNameAndVersion) {
    if (std::strcmp(componentNameAndVersion, vr::IVRDisplayComponent_Version) == 0) {
        return static_cast<vr::IVRDisplayComponent *>(this);
    }
    return nullptr;
}

void HeadsetDevice::DebugRequest(const char *request, char *responseBuffer,
                                 uint32_t responseBufferSize) {
    if (!request || !responseBuffer || responseBufferSize == 0) {
        return;
    }
    if (std::strstr(request, "recenter") != nullptr) {
        recenter();
        std::snprintf(responseBuffer, responseBufferSize, "recentered");
        PMX_INFO("headset: recenter requested");
        return;
    }
    const auto stats = xr_.stats();
    std::snprintf(responseBuffer, responseBufferSize,
                  "connected=%d active=%d serial=%s proto=%u reports=%llu imu=%llu "
                  "unknown=%llu decodeErrors=%llu fov=%.2fx%.2f",
                  xr_.running() ? 1 : 0, active_.load() ? 1 : 0, serialNumber().c_str(),
                  xr_.info().protoVersion, static_cast<unsigned long long>(stats.reports),
                  static_cast<unsigned long long>(stats.imuReports),
                  static_cast<unsigned long long>(stats.unknownReports),
                  static_cast<unsigned long long>(stats.decodeErrors),
                  display_.profile().horizontalFovDegrees(),
                  display_.profile().verticalFovDegrees());
}

vr::DriverPose_t HeadsetDevice::makeRestingPose() {
    vr::DriverPose_t pose{};
    pose.deviceIsConnected = false;
    pose.poseIsValid = false;
    pose.result = vr::TrackingResult_Running_OutOfRange;
    pose.qRotation = {1, 0, 0, 0};
    pose.qWorldFromDriverRotation = {1, 0, 0, 0};
    pose.qDriverFromHeadRotation = {1, 0, 0, 0};
    return pose;
}

vr::DriverPose_t HeadsetDevice::GetPose() {
    for (;;) {
        const uint32_t before = poseSeq_.load(std::memory_order_acquire);
        if (before & 1u) {
            // The writer is halfway through a slot. The other slot is stable, but its age is not known;
            // yielding is cheaper than reasoning about which one it is and this window is microseconds.
            std::this_thread::yield();
            continue;
        }
        const vr::DriverPose_t copy = poseSlots_[(before / 2u) & 1u];
        std::atomic_thread_fence(std::memory_order_acquire);
        if (poseSeq_.load(std::memory_order_relaxed) == before) return copy;
    }
}
void HeadsetDevice::runFrame() {
    SlowCall slowFrame("RunFrame");
    {
        // Measured behaviour: the device stops relaying controller reports after roughly
        // ten seconds, while headset telemetry keeps arriving on the same endpoint. Nothing
        // signals it - the counter simply stops - and only re-opening the node revives it.
        // Reopen ourselves rather than wait for a disconnect that never comes.
        // A device write no longer happens on this thread: the keepalive moved to the monitor loop, where the
        // rest of the HID housekeeping lives. The frame thread should only read state and publish a pose.
        const double keepaliveNow = hostSeconds();
        const auto cs = xr_.controllerStats();
        if (cs.accepted != lastControllerAccepted_) {
            lastControllerAccepted_ = cs.accepted;
            lastControllerProgress_ = keepaliveNow;
        } else if (xr_.running() && lastControllerProgress_ > 0.0 &&
                   keepaliveNow - lastControllerProgress_ > 30.0 &&
                   cs.accepted > lastReopenAccepted_) {
            // Last resort only: DirectXR2 re-arms the HID node in place when the controller
            // relay goes idle, which is the cheap fix. A full stop/start here tears down the
            // whole connection (display link included) and makes SteamVR rebuild the controller
            // render models, so it must not run on a short timer.
            //
            // One attempt per observed activity, not every 30 s forever: with no controllers paired
            // the relay accepts nothing at all, which used to look like a stall and tore the HID
            // connection down twice a minute - taking the display link and the eye tracker's USB mux
            // with it, and making a standby screen-off command miss its window entirely.
            PMX_WARN("controller relay stalled at %llu samples, reopening the HID device",
                     (unsigned long long)cs.accepted);
            lastControllerProgress_ = keepaliveNow;
            lastReopenAccepted_ = cs.accepted;
            // Deliberately NOT clearing vstCleared_: sending vstEnable 0 again restarts the
            // device's SLAM, which resets its map origin. Since the headset pose is now published
            // as the device's absolute map position, that reset teleports the wearer - and the
            // controller relay stall happens every few seconds, so it would happen constantly.
            // The teardown is requested, not performed: xr_.stop() joins the relay and eye threads and
            // would stall this frame for as long as they take to notice they are done.
            reopenRequested_.store(true);
        } else if (lastControllerProgress_ == 0.0) {
            lastControllerProgress_ = keepaliveNow;
        }
    }
    // Object id 0 is the normal HMD index, not a sentinel.
    if (!active_.load()) {
        return;
    }
    ++frameCount_;
    ensureConnected();
    maybeLevel(hostSeconds());
    publishPose();
    const double now = hostSeconds();
    if (now - lastStatusLog_ >= 2.0) {
        lastStatusLog_ = now;
        DirectXR2::ImuSample sample;
        uint64_t seq = 0;
        const bool haveImu = xr_.latestImu(sample, &seq);
        PMX_DEBUG("status: frames=%llu hid=%d imu=%d seq=%llu active=%d",
                  static_cast<unsigned long long>(frameCount_), xr_.running() ? 1 : 0,
                  haveImu ? 1 : 0, static_cast<unsigned long long>(seq),
                  active_.load() ? 1 : 0);
    }
}

void HeadsetDevice::publishGaze() {
    // Once per frame with the newest sample. SteamVR pairs the eye data with the frame it is about to render;
    // a five-times-a-second update would mean foveating on last-look direction that is hundreds of milliseconds
    // old, which is worse than not foveating. The age of the sample is passed along rather than 0.0 so the
    // runtime can decide how much to trust it.
    if (eyeComponent_ == vr::k_ulInvalidInputComponentHandle || !vr::VRDriverInput()) {
        return;
    }
    if (gWearState.load() != 1) {
        // Nobody is wearing it: a gaze ray from an empty headset means nothing. Counted rather than silently
        // dropped, so the log can distinguish "not worn" from "the publish path is broken".
        ++gazeSkipped_;
        return;
    }
    EyeTracker &eyeTracker = eyeTrackerInstance();
    EyeTracker::Sample sample;
    if (!eyeTracker.latest(sample)) {
        return;
    }
    const double now = hostSeconds();
    const double age = now - sample.hostTime;
    if (age > 0.5) {
        return;   // stale: report nothing rather than a frozen ray
    }

    // Tracker frame -> OpenVR frame. The tracker puts X to the wearer's left and Z forward; OpenVR
    // wants X right, Y up, Z back. Signs are config because this is a one-off calibration, and a
    // wrong sign is invisible except to whoever is looking through it.
    const float sx = config_.eyeTracking.signX >= 0 ? 1.0f : -1.0f;
    const float sy = config_.eyeTracking.signY >= 0 ? 1.0f : -1.0f;
    const float sz = config_.eyeTracking.signZ >= 0 ? 1.0f : -1.0f;

    if (sample.valid) {
        lastGazeDirection_ = sample.direction;
    } else {
        sample.direction = lastGazeDirection_;   // hold rather than jump to the invalid sentinel
    }

    const float ox = 0.5f * (sample.originLeft[0] + sample.originRight[0]) * 0.001f;
    const float oy = 0.5f * (sample.originLeft[1] + sample.originRight[1]) * 0.001f;
    const float oz = 0.5f * (sample.originLeft[2] + sample.originRight[2]) * 0.001f;

    vr::VREyeTrackingData_t data{};
    data.bActive = true;
    data.bValid = sample.valid;
    data.bTracked = sample.valid;
    data.vGazeOrigin.v[0] = sx * ox;
    data.vGazeOrigin.v[1] = sy * oy;
    data.vGazeOrigin.v[2] = sz * oz;
    const float d = static_cast<float>(config_.eyeTracking.targetMeters);
    data.vGazeTarget.v[0] = data.vGazeOrigin.v[0] + sx * sample.direction[0] * d;
    data.vGazeTarget.v[1] = data.vGazeOrigin.v[1] + sy * sample.direction[1] * d;
    data.vGazeTarget.v[2] = data.vGazeOrigin.v[2] + sz * sample.direction[2] * d;
    vr::VRDriverInput()->UpdateEyeTrackingComponent(eyeComponent_, &data,
                                                    static_cast<float>(std::max(0.0, age)));
    ++gazePublished_;
    // Republishing the same sample at the frame rate would look like a healthy rate while carrying no new eye
    // data at all, so count the frames that actually brought one.
    if (sample.hostTime != lastGazeSampleTime_) {
        lastGazeSampleTime_ = sample.hostTime;
        ++gazeNewSamples_;
    }

    // Every ten seconds, so the rate can be read instead of assumed. Foveated rendering is only as good as this
    // number: samples faster than the frame rate are wasted, slower ones are a lie.
    if (now - gazeLogAt_ >= 10.0) {
        const double seconds = gazeLogAt_ > 0.0 ? now - gazeLogAt_ : 0.0;
        const uint64_t frames = gazePublished_ - gazePublishedAtLog_;
        const uint64_t fresh = gazeNewSamples_ - gazeNewSamplesAtLog_;
        const uint64_t decoded = eyeTracker.samplesDecoded() - samplesDecodedAtLog_;
        const uint64_t skipped = gazeSkipped_ - gazeSkippedAtLog_;
        if (seconds > 0.0) {
            const double hz = static_cast<double>(frames) / seconds;
            if (!gazeRateReported_) {
                // Once, so the number exists: foveated rendering is only as good as this rate, and a reader
                // should not have to infer it.
                gazeRateReported_ = true;
                // Both numbers, because gaze cannot beat the frame rate and a reader should see which one is
                // the limit rather than guess.
                PMX_INFO("eye: device %.1f Hz; gaze published %.1f Hz (%llu with a new sample), "
                         "%llu samples skipped while nobody was wearing it; sample %.1f ms old",
                         static_cast<double>(decoded) / seconds, hz,
                         static_cast<unsigned long long>(fresh),
                         static_cast<unsigned long long>(skipped), age * 1000.0);
            } else if (hz < 50.0 && now - gazeWarnedAt_ >= 30.0) {
                gazeWarnedAt_ = now;
                PMX_WARN("eye: gaze fell to %.1f Hz, last sample %.1f ms old - foveated rendering would be "
                         "following stale data", hz, age * 1000.0);
            }
        }
        gazeLogAt_ = now;
        gazePublishedAtLog_ = gazePublished_;
        gazeNewSamplesAtLog_ = gazeNewSamples_;
        samplesDecodedAtLog_ = eyeTracker.samplesDecoded();
        gazeSkippedAtLog_ = gazeSkipped_;
    }
}

namespace {
// Temporary: what the headset actually sends back for the identity question, newlines shown as '|'.
void pmx_logRawIdentity(const std::string &v) {
    std::string shown;
    for (char c : v) shown += (c == '\n') ? '|' : c;
    PMX_DEBUG("controllers: raw identity reply '%s'", shown.c_str());
}
}  // namespace

bool HeadsetDevice::queryControllerIdentities(std::string &leftSerial, bool &leftPresent,
                                              std::string &rightSerial, bool &rightPresent) {
    if (!xr_.running()) return false;
    // One command, one round trip: both hands in a single `cat` run. Two separate queries doubled the work the
    // headset has to do on its own CPU, which is the part that is not free - the SLAM that poses the controllers
    // runs there, not here.
    static std::atomic<uint32_t> tagCounter{0};
    const uint32_t tag = tagCounter.fetch_add(1) + 1;
    char cmd[512];
    std::snprintf(cmd, sizeof cmd,
                  "echo tag%u; "
                  "cat /sys/class/pimax_controller/controller_left/sn_2; echo; "
                  "cat /sys/class/pimax_controller/controller_left/present; echo; "
                  "cat /sys/class/pimax_controller/controller_right/sn_2; echo; "
                  "cat /sys/class/pimax_controller/controller_right/present",
                  tag);
    char expected[32];
    std::snprintf(expected, sizeof expected, "tag%u", tag);
    std::string name, value;
    if (!xr_.query(DirectXR2::ReportType::Ioctl, "execShCmd", cmd, name, value, 1500)) {
        PMX_WARN("controllers: no answer to the identity query");
        return false;
    }
    if (value.rfind(expected, 0) != 0) {
        PMX_WARN("controllers: identity answer did not identify itself, ignored");
        return false;
    }
    pmx_logRawIdentity(value);
    // Non-empty lines only: `cat` ends its output with a newline and each `echo` adds another, so the reply is
    // tag | serial | "" | present | "" | serial | "" | present | . Counting lines instead of fields is what made
    // the serials come back blank while the presence flags looked fine.
    std::vector<std::string> fields;
    size_t at = 0;
    while (at <= value.size()) {
        const size_t next = value.find('\n', at);
        std::string line = value.substr(at, (next == std::string::npos ? value.size() : next) - at);
        if (!line.empty()) fields.push_back(line);
        if (next == std::string::npos) break;
        at = next + 1;
    }
    if (fields.size() < 5) {
        PMX_WARN("controllers: identity reply had %zu fields, expected 5", fields.size());
        return false;
    }
    leftSerial = fields[1];
    leftPresent = fields[2].find('1') != std::string::npos;
    rightSerial = fields[3];
    rightPresent = fields[4].find('1') != std::string::npos;
    return true;
}

void HeadsetDevice::captureLevel() {
    // Take the attitude from a *live* source. Using the last published pose is not
    // enough: before tracking is valid that pose is the driver's resting fallback
    // (identity), and capturing it silently produces an identity offset, i.e. no
    // levelling at all.
    double w = 1, x = 0, y = 0, z = 0;
    bool valid = false;
    const char *source = "";
    if (const auto pose = orientation_.poseAt(hostSeconds()); pose.valid) {
        w = pose.rotation.w;
        x = pose.rotation.x;
        y = pose.rotation.y;
        z = pose.rotation.z;
        valid = true;
        source = "IMU";
    }
    const double norm = std::sqrt(w * w + x * x + y * y + z * z);
    if (!valid || norm < 1e-6) {
        PMX_DEBUG("level: skipped, no valid attitude yet");
        return;
    }
    w /= norm;
    x /= norm;
    y /= norm;
    z /= norm;
    worldFromDriver_[0] = w;
    worldFromDriver_[1] = -x;
    worldFromDriver_[2] = -y;
    worldFromDriver_[3] = -z;
    haveLevel_ = true;
    leveledThisWear_ = true;
    PMX_INFO("level: universe set from %s attitude (yaw %.1f pitch %.1f roll %.1f)",
             source, std::atan2(2 * (w * y + x * z), 1 - 2 * (y * y + z * z)) * 180.0 / M_PI,
             std::asin(std::max(-1.0, std::min(1.0, 2 * (w * x - y * z)))) * 180.0 / M_PI,
             std::atan2(2 * (w * z + x * y), 1 - 2 * (x * x + y * y)) * 180.0 / M_PI);
}

void HeadsetDevice::maybeLevel(double now) {
    // Manual trigger first: creating the file levels on the next frame and the
    // Recentring belongs to SteamVR: it owns the seated zero pose and offers its own recentre. There is no
    // second levelling path here - the old ~/.config/pimax/relevel trigger file was a leftover from before that
    // was true, and a user who wants to level looks at SteamVR's own control.
    if (wornSince_ == 0.0) {
        return;
    }
    if ((now - wornSince_) * 1000.0 < config_.tracking.levelDelayMs) {
        return;
    }
    const double rate =
        std::sqrt(lastPose_.vecAngularVelocity[0] * lastPose_.vecAngularVelocity[0] +
                  lastPose_.vecAngularVelocity[1] * lastPose_.vecAngularVelocity[1] +
                  lastPose_.vecAngularVelocity[2] * lastPose_.vecAngularVelocity[2]) *
        180.0 / M_PI;
    if (rate > config_.tracking.levelMaxAngularRateDegPerSec) {
        return; // still moving: revisit next frame
    }
    // Turn the world so the heading at first wear becomes forward. Without this
    // the room inherits whatever direction the headset happened to face when the
    // driver started, which reads as a room rotated by a fixed angle - often
    // exactly backwards.
    if (config_.tracking.recenterYawOnWear && !config_.tracking.passThroughDevicePose &&
        !recenteredThisWear_) {
        orientation_.recenter();
        recenteredThisWear_ = true;
        PMX_INFO("tracking: recentred yaw on wear");
    }
    if (config_.tracking.levelOnWear && !config_.tracking.passThroughDevicePose &&
        !leveledThisWear_) {
        captureLevel();
    }
}

vr::HmdQuaternion_t HeadsetDevice::worldFromDriverQuat() const {
    // SteamVR's driver space is +Y up, -Z forward, +X right. The headset's stream is converted by
    // the firmware to X-up; the controllers arrive in the native Z-up frame (PROTOCOL.md, "The
    // frame asymmetry"). The shipped setting is therefore X, mapping X onto Y with +90 deg about Z.
    // The horizontal orientation is left alone on purpose - which way the room faces is what
    // SteamVR's own recentre is for.
    if (config_.tracking.deviceUpAxis == "Z") {
        return {kSqrtHalf, -kSqrtHalf, 0.0, 0.0}; // -90 deg about X
    }
    if (config_.tracking.deviceUpAxis == "X") {
        return {kSqrtHalf, 0.0, 0.0, kSqrtHalf}; // +90 deg about Z
    }
    return {1.0, 0.0, 0.0, 0.0};
}

void HeadsetDevice::sendPose(const vr::DriverPose_t &pose) {
    lastPose_ = pose;
    // Seqlock: odd means "a write is in progress", even publishes a complete slot. A reader that is
    // preempted across two publishes re-reads the counter and retries instead of returning a mixture.
    const uint32_t seq = poseSeq_.load(std::memory_order_relaxed);
    poseSeq_.store(seq + 1, std::memory_order_seq_cst);
    poseSlots_[((seq + 2) / 2u) & 1u] = pose;
    poseSeq_.store(seq + 2, std::memory_order_release);
    if (!vr::VRServerDriverHost()) {
        return;
    }
    // While nobody is wearing it, do not tell SteamVR that the headset is moving. The runtime treats
    // pose motion as activity and wakes the display for it, which is exactly the wrong answer for a
    // headset being carried across a room: the wear signal says "unworn", the motion says "active",
    // and motion wins. Holding the last pose keeps the device tracking as far as the runtime is
    // concerned - frames still arrive - while removing the only signal it wakes on.
    const bool worn = gWearState.load() == 1 || wearOverrideActive() || wearLockActive();
    if (worn || !haveFrozenPose_) {
        frozenPose_ = pose;
        haveFrozenPose_ = true;
    }
    vr::DriverPose_t out = worn ? pose : frozenPose_;
    if (!worn) {
        out.vecVelocity[0] = out.vecVelocity[1] = out.vecVelocity[2] = 0.0;
        out.vecAngularVelocity[0] = out.vecAngularVelocity[1] = out.vecAngularVelocity[2] = 0.0;
        out.vecAcceleration[0] = out.vecAcceleration[1] = out.vecAcceleration[2] = 0.0;
        out.vecAngularAcceleration[0] = out.vecAngularAcceleration[1] = 0.0;
        out.vecAngularAcceleration[2] = 0.0;
        // Deliberately still valid. Marking it out of range is the only pose-level way to tell the
        // runtime "not usable", but it makes SteamVR report the headset as untracked, which is untrue
        // - it tracks perfectly well, nobody is wearing it - and it bought no speed anyway: standby
        // still arrived about six seconds later. Presence is the channel that means what we mean.
    }
    vr::VRServerDriverHost()->TrackedDevicePoseUpdated(objectId_, out, sizeof(out));
}

void HeadsetDevice::publishPose() {
    SlowCall slowPublish("publishPose");
    const double now = hostSeconds();
    // IMU samples are consumed at full rate by the read-thread callback, so the
    // tracker only needs to be sampled here.

    const bool connected = xr_.running() && displayReady_.load();

    vr::DriverPose_t pose{};
    pose.poseIsValid = false;
    // Never leave qRotation zeroed, even when tracking is invalid.
    pose.qRotation = {1, 0, 0, 0};
    pose.deviceIsConnected = connected;
    pose.result = connected ? vr::TrackingResult_Running_OK
                            : vr::TrackingResult_Running_OutOfRange;
    // Universe offset from the on-wear levelling. Identity until the headset has
    // been worn (or levelled manually), so behaviour is unchanged for anyone who
    // disables it.
    // Under pass-through the universe must stay identity: worldFromDriver_ is derived from the
    // old attitude pipeline, so letting it act here would be an adjustment to a pose we are
    // otherwise publishing verbatim.
    if (config_.tracking.passThroughDevicePose) {
        pose.qWorldFromDriverRotation = worldFromDriverQuat();
    } else {
        pose.qWorldFromDriverRotation = {worldFromDriver_[0], worldFromDriver_[1],
                                         worldFromDriver_[2], worldFromDriver_[3]};
    }
    pose.vecWorldFromDriverTranslation[0] = 0;
    pose.vecWorldFromDriverTranslation[1] = 0;
    pose.vecWorldFromDriverTranslation[2] = 0;
    pose.qDriverFromHeadRotation = {1, 0, 0, 0};
    pose.vecDriverFromHeadTranslation[0] = 0;
    pose.vecDriverFromHeadTranslation[1] = 0;
    pose.vecDriverFromHeadTranslation[2] = 0;

    // Publish a usable pose from the very first frame. SteamVR positions the
    // dashboard and the system UI relative to the HMD; if the HMD pose is
    // invalid while those are placed, the overlay transform becomes non-finite
    // and the compositor silently culls it ("has a non-finite distance or
    // transform"). A resting pose at eye height is a valid starting point and
    // gets replaced as soon as real tracking data arrives.
    pose.qRotation = {1, 0, 0, 0};
    pose.vecPosition[0] = 0.0f;
    pose.vecPosition[1] = config_.tracking.eyeHeightMeters;
    pose.vecPosition[2] = 0.0f;
    // Position-only mode: the packet carries a solved translation but the rotation is
    // still this driver's own device attitude, which is in the calibrated world frame
    // already. The packet's position arrives in the sensor's start frame, so it is
    // rotated by the same world transform the attitude gets - without that, walking
    // forward moves the room sideways.
    // Device-side 6DoF first: it is the headset's own SLAM, it needs no estimator here and
    // it cannot be confused by hands or anything else moving in view.
    bool usedDevicePosition = false;
    static bool loggedDeviceProbe = false;
    if (config_.tracking.devicePosition) {
        // One snapshot, rather than reading the IMU thread's fields several times through the body.
        Vec3 devicePos, deviceMapPos;
        bool deviceVelocitySeen, deviceMapPosSeen, vstCleared;
        {
            std::lock_guard<std::mutex> lock(deviceStateMutex_);
            devicePos = devicePos_;
            deviceMapPos = deviceMapPos_;
            deviceVelocitySeen = deviceVelocitySeen_;
            deviceMapPosSeen = deviceMapPosSeen_;
            vstCleared = vstCleared_;
        }
        DirectXR2::ImuSample sample;
        uint64_t seq = 0;
        if (xr_.latestImu(sample, &seq)) {
            const float mag = std::sqrt(sample.px * sample.px + sample.py * sample.py +
                                        sample.pz * sample.pz);
            (void)mag;
            if (!loggedDeviceProbe) {
                loggedDeviceProbe = true;
                PMX_DEBUG("device tracking: probe v=(%.4f %.4f %.4f) |v|=%.4f",
                          sample.px, sample.py, sample.pz, mag);
            }

            // Pass-through: the device already did all the work. It runs its own SLAM and
            // converts its pose before sending it (PROTOCOL.md, section 4), so the pose we
            // receive is the pose to publish. No world rotation, no recentring, no eye height,
            // no anchor, no integration - every one of those was us second-guessing data that
            // was already complete, and each of them moved the wearer somewhere the device did
            // not say they were.
            bool passthrough = false;
            if (config_.tracking.passThroughDevicePose) {
                const bool havePose = sample.mapX != 0.0f || sample.mapY != 0.0f ||
                                      sample.mapZ != 0.0f ||
                                      (sample.qw != 0.0f || sample.qx != 0.0f);
                if (havePose) {
                    pose.qRotation.w = sample.qw;
                    pose.qRotation.x = sample.qx;
                    pose.qRotation.y = sample.qy;
                    pose.qRotation.z = sample.qz;
                    pose.vecPosition[0] = sample.mapX;
                    pose.vecPosition[1] = sample.mapY;
                    pose.vecPosition[2] = sample.mapZ;
                    pose.vecVelocity[0] = sample.px;
                    pose.vecVelocity[1] = sample.py;
                    pose.vecVelocity[2] = sample.pz;
                    pose.vecAngularVelocity[0] = sample.wx;
                    pose.vecAngularVelocity[1] = sample.wy;
                    pose.vecAngularVelocity[2] = sample.wz;
                    pose.poseIsValid = true;
                    pose.result = vr::TrackingResult_Running_OK;
                    pose.deviceIsConnected = true;
                    pose.poseTimeOffset = 0.0;
                    passthrough = true;
                    usedDevicePosition = true;
                    if (!passthroughLogged_) {
                        passthroughLogged_ = true;
                        PMX_INFO("device tracking: pass-through - device pose published unmodified");
                    }
                }
            }
            if (passthrough) {
                // publishPose() builds a local pose and sends it at the end; returning early
                // would silently publish nothing at all, which is exactly what happened first
                // time round. Send and remember it here instead.
                sendPose(pose);
                return;
            }

            // Deliberately sticky: the raw value is exactly zero when the wearer holds
            // still, so any timeout would drop the mode and teleport them to the origin.
            if (deviceVelocitySeen) {
                if (!usedDevicePositionLog_) {
                    usedDevicePositionLog_ = true;
                    PMX_INFO("device tracking: using the headset's own 6DoF position");
                }
                const auto p = orientation_.poseAt(now);
                if (p.valid) {
                    pose.qRotation = {p.rotation.w, p.rotation.x, p.rotation.y, p.rotation.z};
                }
                // The DEVICE's own position, not our integration of its velocity. 0x09 carries
                // it in the converted frame the whole telemetry uses; integrating the velocity
                // instead starts at session start rather than the map's origin, and that
                // difference is precisely the anchor mismatch that made the controllers sit at a
                // fixed but wrong offset. The anchor is latched on the first sample so the
                // wearer still begins at the world origin.
                const Quat world = orientation_.worldRotation();
                // Latched on the first sample where the device position is trustworthy, and
                // never re-latched: a moving anchor would drag the controllers with the wearer.
                //
                // "Trustworthy" means SLAM is running, which it is once we have sent vstEnable 0 -
                // NOT once velocity has been observed. Gating on velocity meant the anchor (and
                // so the controllers) only appeared after the wearer happened to move.
                if (!mapAnchorSeen_ && (deviceMapPosSeen || vstCleared)) {
                    mapAnchorSeen_ = true;
                    mapAnchor_ = deviceMapPos;
                    PMX_INFO("headset: map anchor latched at (%.3f %.3f %.3f)", mapAnchor_.x,
                             mapAnchor_.y, mapAnchor_.z);
                }
                const Vec3 source = deviceMapPosSeen
                                        ? Vec3{deviceMapPos.x - mapAnchor_.x,
                                               deviceMapPos.y - mapAnchor_.y,
                                               deviceMapPos.z - mapAnchor_.z}
                                        : devicePos;
                const Vec3 rotated = world.rotate(source);
                pose.vecPosition[0] = rotated.x;
                pose.vecPosition[1] = rotated.y + static_cast<float>(config_.tracking.eyeHeightMeters);
                pose.vecPosition[2] = rotated.z;
                pose.vecAngularVelocity[0] = sample.wx;
                pose.vecAngularVelocity[1] = sample.wy;
                pose.vecAngularVelocity[2] = sample.wz;
                pose.poseIsValid = true;
                usedDevicePosition = true;
            }
        }
    }

    if (auto p = orientation_.poseAt(now); !usedDevicePosition && p.valid) {
        // The 3DoF fallback. It must stay out of the way when the device is tracking:
        // this branch writes vecPosition from the orientation tracker, which has no
        // position and would silently flatten a real device pose back to eye height.
        pose.qRotation = {p.rotation.w, p.rotation.x, p.rotation.y, p.rotation.z};
        pose.vecPosition[0] = p.position.x;
        pose.vecPosition[1] = p.position.y + config_.tracking.eyeHeightMeters;
        pose.vecPosition[2] = p.position.z;
        pose.vecVelocity[0] = p.velocity.x;
        pose.vecVelocity[1] = p.velocity.y;
        pose.vecVelocity[2] = p.velocity.z;
        pose.vecAngularVelocity[0] = p.angularVelocity.x;
        pose.vecAngularVelocity[1] = p.angularVelocity.y;
        pose.vecAngularVelocity[2] = p.angularVelocity.z;
        pose.poseIsValid = true;
        if (accelValid_.load()) {
            pose.vecAcceleration[0] = accelX_.load();
            pose.vecAcceleration[1] = accelY_.load();
            pose.vecAcceleration[2] = accelZ_.load();
        }
        predSum_ += p.appliedPrediction;
        predMax_ = std::max(predMax_, p.appliedPrediction);
        ++predCount_;
    }


    // Diagnostics: the pose actually published, and the headset's own attitude for
    // comparison. When the world looks wrong these two numbers say whether the
    // fault is in the reference, the correction, or what we hand to SteamVR.
    if (now - lastPoseLog_ > 2.0) {
        lastPoseLog_ = now;
        const double d = 180.0 / M_PI;
        float w = pose.qRotation.w, x = pose.qRotation.x, y = pose.qRotation.y,
              z = pose.qRotation.z;
        const double pyaw = std::atan2(2 * (w * y + x * z), 1 - 2 * (y * y + z * z)) * d;
        const double ppitch = std::asin(std::max(-1.0, std::min(1.0, 2.0 * (w * x - y * z)))) * d;
        const double proll = std::atan2(2 * (w * z + x * y), 1 - 2 * (x * x + y * y)) * d;
        // The headset's attitude with the same transform applied as the published
        // one, so the two are directly comparable; and the raw sensor attitude
        // beside it, which is what any remaining frame question is about.
        double dyaw = 0, dpitch = 0, droll = 0;
        double rawYaw = 0, rawPitch = 0, rawRoll = 0;
        const Quat dev = orientation_.deviceAttitude();
        {
            dyaw = std::atan2(2 * (dev.w * dev.y + dev.x * dev.z),
                              1 - 2 * (dev.y * dev.y + dev.z * dev.z)) * d;
            dpitch = std::asin(std::max(-1.0, std::min(1.0, 2.0 * (dev.w * dev.x - dev.y * dev.z)))) * d;
            droll = std::atan2(2 * (dev.w * dev.z + dev.x * dev.y),
                               1 - 2 * (dev.x * dev.x + dev.y * dev.y)) * d;
            DirectXR2::ImuSample raw;
            uint64_t seq = 0;
            if (xr_.latestImu(raw, &seq) && seq != 0) {
                const double n = std::sqrt(static_cast<double>(raw.qx) * raw.qx +
                                           static_cast<double>(raw.qy) * raw.qy +
                                           static_cast<double>(raw.qz) * raw.qz +
                                           static_cast<double>(raw.qw) * raw.qw);
                if (n > 0.5) {
                    const double rw = raw.qw / n, rx = raw.qx / n, ry = raw.qy / n,
                                 rz = raw.qz / n;
                    rawYaw = std::atan2(2 * (rw * ry + rx * rz), 1 - 2 * (ry * ry + rx * rx)) * d;
                    rawPitch = std::asin(std::max(-1.0, std::min(1.0, 2.0 * (rw * rx - ry * rz)))) * d;
                    rawRoll = std::atan2(2 * (rw * rz + rx * ry), 1 - 2 * (rx * rx + rz * rz)) * d;
                }
            }
        }
        // The angle between what we publish and what the headset reports. Euler
        // angles at large pitch are degenerate and cannot be compared by eye; this
        // single number can.
        double deltaDeg = -1.0;
        {
            const auto &q = dev;
            const double dot = std::fabs(static_cast<double>(pose.qRotation.w) * q.w +
                                         static_cast<double>(pose.qRotation.x) * q.x +
                                         static_cast<double>(pose.qRotation.y) * q.y +
                                         static_cast<double>(pose.qRotation.z) * q.z);
            deltaDeg = 2.0 * std::acos(std::max(0.0, std::min(1.0, dot))) * d;
        }
        const double predMean = predCount_ ? (predSum_ / static_cast<double>(predCount_)) * 1000.0 : 0.0;
        PMX_INFO("pose: delta %.2f deg | out yaw %6.1f pitch %6.1f roll %6.1f | pos %.3f %.3f %.3f"
                 " | accel %5.2f %5.2f %5.2f | device yaw %6.1f "
                 "pitch %6.1f roll %6.1f | raw yaw %6.1f pitch %6.1f roll %6.1f | pred mean %.2f "
                 "max %.2f ms | valid=%d",
                 deltaDeg, pyaw, ppitch, proll, pose.vecPosition[0], pose.vecPosition[1],
                 pose.vecPosition[2], pose.vecAcceleration[0], pose.vecAcceleration[1],
                 pose.vecAcceleration[2], dyaw, dpitch, droll, rawYaw, rawPitch, rawRoll,
                 predMean, predMax_ * 1000.0, pose.poseIsValid ? 1 : 0);
        predSum_ = 0.0;
        predMax_ = 0.0;
        predCount_ = 0;
    }


    sendPose(pose);

    if (!propertiesApplied_.load() && xr_.running()) {
        const auto container = vr::VRProperties()->TrackedDeviceToPropertyContainer(objectId_);
        applyProperties(container);
    }
}

void HeadsetDevice::GetWindowBounds(int32_t *x, int32_t *y, uint32_t *width,
                                    uint32_t *height) {
    int32_t bx = 0, by = 0;
    uint32_t bw = 0, bh = 0;
    display_.windowBounds(bx, by, bw, bh);
    if (x) *x = bx;
    if (y) *y = by;
    if (width) *width = bw;
    if (height) *height = bh;
}

bool HeadsetDevice::IsDisplayOnDesktop() { return display_.displayOnDesktop(); }
bool HeadsetDevice::IsDisplayRealDisplay() { return display_.displayIsReal(); }

void HeadsetDevice::GetRecommendedRenderTargetSize(uint32_t *width, uint32_t *height) {
    uint32_t w = 0, h = 0;
    display_.recommendedRenderTargetSize(w, h);
    if (width) *width = w;
    if (height) *height = h;
}

void HeadsetDevice::GetEyeOutputViewport(vr::EVREye eye, uint32_t *x, uint32_t *y,
                                         uint32_t *width, uint32_t *height) {
    uint32_t vx = 0, vy = 0, vw = 0, vh = 0;
    display_.eyeOutputViewport(static_cast<int>(eye), vx, vy, vw, vh);
    if (x) *x = vx;
    if (y) *y = vy;
    if (width) *width = vw;
    if (height) *height = vh;
}

void HeadsetDevice::GetProjectionRaw(vr::EVREye eye, float *left, float *right,
                                     float *top, float *bottom) {
    float l = -1, r = 1, t = 1, b = -1;
    display_.projectionRaw(static_cast<int>(eye), l, r, t, b);
    if (left) *left = l;
    if (right) *right = r;
    if (top) *top = t;
    if (bottom) *bottom = b;
}

vr::DistortionCoordinates_t HeadsetDevice::ComputeDistortion(vr::EVREye eye, float u,
                                                              float v) {
    const DistortionUV uv = display_.computeDistortion(static_cast<int>(eye), u, v);
    vr::DistortionCoordinates_t out{};
    out.rfRed[0] = uv.red.x;
    out.rfRed[1] = uv.red.y;
    out.rfGreen[0] = uv.green.x;
    out.rfGreen[1] = uv.green.y;
    out.rfBlue[0] = uv.blue.x;
    out.rfBlue[1] = uv.blue.y;
    return out;
}

bool HeadsetDevice::ComputeInverseDistortion(vr::HmdVector2_t *result, vr::EVREye eye,
                                             uint32_t channel, float u, float v) {
    if (!result) {
        return false;
    }
    float outU = u, outV = v;
    if (!display_.computeInverseDistortion(static_cast<int>(eye),
                                           static_cast<int>(channel), u, v, outU, outV)) {
        return false;
    }
    result->v[0] = outU;
    result->v[1] = outV;
    return true;
}

} // namespace pimax
