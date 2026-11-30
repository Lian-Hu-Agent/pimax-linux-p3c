// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#pragma once

#include "HidRaw.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pimax {

// DirectXR2 is the command/telemetry protocol used by the Crystal OG (P3B,
// 34a4:0012) and the XR2 family. One 1024-byte HID interface carries a framed
// request/response channel and a continuous ~700-950 Hz telemetry stream.
//
// Wire format (verified; see docs/PROTOCOL.md):
//   request:  [0]=0x00 report id, [1]=type, [2..5]=len1, [6..9]=len2,
//             [10..]=data1, [10+len1..]=data2
//   response: [0]=type, [1..4]=len1, [5..8]=len2, [9..]=data1, [9+len1..]=data2
class DirectXR2 {
public:
    enum class ReportType : uint8_t {
        InfoRequest = 0x05,
        SetProperty = 0x0C,
        Ioctl = 0x1C,
        Get = 0x2C,
        Stream = 0x31,
        ControllerAnnounce = 0x36,
        SetScreenState = 0x58,
    };

    struct DeviceInfo {
        bool valid = false;
        uint8_t protoVersion = 0;
        uint8_t flag = 0;
        std::string modelName;
        std::string serialNumber;
        std::string productName;
    };

    // Battery percentage from the headset's own fuel gauge, carried in the telemetry.
    // Valid only after batterySequence() moves.
    bool latestBattery(int *percent, uint64_t *seq) const {
        if (batterySequence_.load() == 0) {
            return false;
        }
        *percent = batteryPercent_.load();
        if (seq != nullptr) {
            *seq = batterySequence_.load();
        }
        return true;
    }

    struct ImuSample {
        uint64_t timestampNs = 0; // device wall clock, nanoseconds
        float qx = 0, qy = 0, qz = 0, qw = 0;
        float wx = 0, wy = 0, wz = 0; // rad/s
        float ax = 0, ay = 0, az = 0; // gravity-removed linear acceleration (m/s^2)
        // The triple at 0x09 is POLYMORPHIC, which is what made it so
        // hard to pin down. (The triple at 0x25 is a different field that happens to agree
        // with it in ~38% of samples - PROTOCOL.md §4 - and is not decoded.) Measured on
        // hardware in both modes:
        //   - VST on, SLAM stopped: a world-fixed direction, sd 0.0001 across a session -
        //     gravity, exactly as the original notes said;
        //   - VST off, SLAM running: the headset's POSITION in the tracking map, in metres,
        //     scaling 1:1 with independently integrated velocity (correlation 0.9998, ratio
        //     1.00 over half a metre of travel), and no longer world-fixed at all.
        // Controllers report positions in that same map, so while SLAM runs this is the
        // anchor that was missing. Read it as gx/gy/gz for gravity work and as mapX/Y/Z
        // when tracking; both name the same bytes.
        float mapX = 0, mapY = 0, mapZ = 0;
        // The gravity reading of the same bytes, kept under its historical name because the
        // gravity-alignment code predates the discovery and is still correct in VST mode.
        float gx = 0, gy = 0, gz = 0;
        // Device-side 6DoF velocity in metres per second, from the triple at 0x31. It is zero
        // whenever VST is enabled: the XR2 cannot run its own SLAM and hand the camera
        // pipeline to the host at the same time. Median frame-to-frame step measured on
        // hardware is 1.3 mm, 95th percentile 3.1 mm, so this is real tracked motion.
        float px = 0, py = 0, pz = 0;
        uint8_t flags = 0;
    };

    // The second telemetry stream (report type low nibble 3, observed as 0x43
    // and 0x53) carries ~7 floats after a monotonic device timestamp. The field
    // semantics are still being verified on hardware; they are exposed raw so
    // the VIO backend and pimax-probe can use them without guessing.
    struct RawMotionSample {
        uint64_t timestampNs = 0; // device monotonic clock, ns (offset 0x01)
        float values[7] = {};     // floats at 0x09..0x24
        uint8_t type = 0;
    };

    // One controller's state. The headset tracks the controllers itself and relays the
    // result over the same HID interface - there is no second USB device. See
    // docs/PROTOCOL.md "Controller reports": two streams at ~338 Hz, one per hand,
    // selected by bit 0 of the report type (`0x73`/`0x53` right, `0x72`/`0x52` left).
    struct ControllerSample {
        uint64_t timestampNs = 0; // device clock
        float px = 0, py = 0, pz = 0;      // metres, device tracking frame
        float qx = 0, qy = 0, qz = 0, qw = 0;
        // Byte 59. Established by pressing one control at a time with the controller
        // still, then matching transitions to the stated sequence.
        uint8_t buttons = 0;   // 0x01 A/X, 0x02 B/Y, 0x04 menu, 0x08 joystick click
        // Byte 60: the capacitive *touch* companion to byte 59. Measured with a finger
        // resting on the trigger: 0x10 appears with no press at all, so these must not be
        // published as presses.
        uint8_t flags = 0;     // 0x01/0x02 face, 0x08 stick, 0x10 trigger, 0x20 grip touched
        // Bytes 0x37 and 0x38: the joystick, signed 8-bit with 0 at centre. Measured by holding the
        // stick at each extreme: right reads +127, up +127, down -127, left -127, and it returns to
        // exactly 0 when released. Before this, both axes were published as a hardcoded zero.
        int8_t stickX = 0;     // + right
        int8_t stickY = 0;     // + up
        // Bytes 0x39 and 0x3A: trigger and grip travel. They ramp continuously, and the driver
        // publishes them as an analog 0..1 scalar plus a click past halfway (see CONTROLLERS.md;
        // an earlier note here claimed they only read 0 or 255, which was a capture artefact).
        uint8_t trigger = 0;
        uint8_t grip = 0;
        uint8_t battery = 0;   // byte 0x3D, percent
        uint8_t type = 0;      // full report type byte, for diagnostics
    };

    struct ControllerAnnouncement {
        int index = 0; // 1 or 2, from byte 2
        std::string modelName;
        std::string serialNumber;
        std::string productName;
    };

    struct ControllerStats {
        uint64_t raw52 = 0, raw53 = 0, raw72 = 0, raw73 = 0, rawOther = 0;
        uint64_t seen = 0;
        uint64_t accepted = 0;
        uint64_t badQuat = 0;
        uint64_t badPos = 0;
        uint64_t noTimestamp = 0;
    };
    ControllerStats controllerStats() const {
        std::lock_guard<std::mutex> lock(controllerMutex_);
        return controllerStats_;
    }

    struct Stats {
        uint64_t loopIterations = 0;
        uint64_t emptyReads = 0;
        uint64_t pollTimeouts = 0;
        uint64_t reports = 0;
        uint64_t imuReports = 0;
        uint64_t unknownReports = 0;
        uint64_t decodeErrors = 0;
    };

    // index 0 is the left controller, 1 the right. Returns false until that hand has
    // sent at least one report.
    bool latestController(int index, ControllerSample &out, uint64_t *sequence) const;

    using AnnounceCallback = std::function<void(const ControllerAnnouncement &)>;
    using RawReportCallback = std::function<void(const uint8_t *, size_t)>;
    using ImuCallback = std::function<void(const ImuSample &)>;

    DirectXR2();
    ~DirectXR2();
    DirectXR2(const DirectXR2 &) = delete;
    DirectXR2 &operator=(const DirectXR2 &) = delete;

    // Finds the first hidraw node that looks like a DirectXR2 interface.
    // Returns false when no candidate is present.
    static bool findCandidate(HidRawInfo &out, std::string *reason = nullptr);

    // Opens the device, runs the bring-up handshake, and starts the read thread.
    // Safe to call repeatedly; returns false if the device is absent or the
    // handshake failed. identifyOnly stops after the info reply: that is all the
    // driver's startup probe needs, and skipping the two optional queries keeps
    // Init inside SteamVR's watchdog.
    bool start(bool identifyOnly = false);
    void stop();
    bool running() const { return running_.load(); }

    // A copy under the handshake lock: the monitor thread rewrites the three strings on a reconnect while
    // the frame thread reads them for the device properties, and a torn std::string is a crash.
    DeviceInfo info() const {
        std::lock_guard<std::mutex> lock(infoMutex_);
        return info_;
    }
    const HidRawInfo &hidInfo() const { return hid_.info(); }

    // Latest telemetry sample. Returns false until the first valid IMU report.
    bool latestImu(ImuSample &out, uint64_t *sequence = nullptr) const;
    bool latestRawMotion(RawMotionSample &out, uint64_t *sequence = nullptr) const;
    bool latestStatus(uint32_t &word, uint64_t *sequence = nullptr) const;
    // The headset's Android screen on/off state, byte 0x89 of the telemetry record. It is NOT a
    // sensor and NOT the nose-cavity proximity reading: `notifyScreenState` in libVrWiredMode.so
    // stores it from the Java service, and a live capture changed it exactly when the screen went
    // off and on (docs/PROTOCOL.md). Diagnostics only.
    bool latestScreenState(uint8_t &value, uint64_t *sequence = nullptr) const;
    // The headset's on-head conclusion, byte 0x6e of the telemetry record, 1 = worn. Written by
    // `notifyPsensorChange` (gProximity = "the P-sensor reports 0") in libVrWiredMode.so, so it is
    // the headset's own answer and the only wear signal the driver uses. See docs/PROTOCOL.md.
    bool latestOnHead(uint8_t &value, uint64_t *sequence = nullptr) const;

    // Hardware rocker state from byte 0x8a of the telemetry report: 0 idle,
    // 1 volume down, 2 volume up, held for as long as the button is pressed.
    bool latestButtons(uint8_t &value, uint64_t *sequence = nullptr) const;

    Stats stats() const;

    // Optional hooks for diagnostics tooling. All run on the read thread.
    void setAnnounceCallback(AnnounceCallback callback);
    void setRawReportCallback(RawReportCallback callback);
    // Every decoded IMU sample, on the read thread (~700-950 Hz).
    void setImuCallback(ImuCallback callback);

    // Blocks until a reply arrives. Used only by the handshake, before the read
    // thread starts, and by diagnostic tools via query() while stopped.
    bool query(ReportType type, const std::string &data1, const std::string &data2,
               std::string &outName, std::string &outValue, int timeoutMs = 1500);
    // Fire-and-forget property write. The on-wire framing is
    // [len1][pad3][len2][pad3][data1][data2] with len1/len2 as single bytes.
    bool send(const std::string &data1, const std::string &data2);
    bool send(ReportType type, const std::string &data1);

    // High-level device commands (all no-ops if the device is not open).
    bool setProperty(const std::string &assignment); // "name value"
    bool ioctl(const std::string &command);          // "getVideoCtrlInfo 1"
    std::string lastVideoMode_ = "90";               // for wake-after-standby
    bool video(const std::string &mode);             // "90" -> video 90
    bool powerOff();
    // Power a controller off through the headset. The controller nodes are root-owned on the
    // headset (/sys/class/pimax_controller/controller_{left,right}/poweroff) and the PC has no
    // direct route to them, but the headset exposes a root shell by name: an 0x1C ioctl whose
    // data1 is "execShCmd" reaches com.pimax.vrwiredmode.PimaxApi.execShCmd -> PiHalUtils ->
    // PiCtrlSvr::execSysCmd, which runs system() as root after checking the caller is uid <= 1000.
    // index is 0 for the left controller, non-zero for the right, matching PiCtrlSvr's wPoweroff.
    bool powerOffController(int index);
    // One haptic pulse on a controller: [type 0x1D][device][float amplitude][int32 effect ms].
    // The headset's own service (libVrWiredMode's handleControllerVibrate) turns that into
    // vibrator_strength = amplitude * 127, vibrator_effective_time = effect ms, and vibrator_run = 1.
    // The motor has no variable frequency - the "resolution" of the effect comes from the amplitude
    // and from chains of pulses with their own effect times, which is what the Pimax API's
    // pvr_triggerHapticPulse(amplitude, duration, frequency) ends up meaning in practice.
    bool sendControllerHaptic(int index, float amplitude, uint32_t effectMs);
    bool powerOffControllers();
    // Run an arbitrary shell command on the headset as root (see powerOffController). Used by
    // pimax-probe for diagnostics; nothing in the normal tracking path relies on it.
    bool execShCmd(const std::string &command);
    bool reboot();
    bool sleep();
    // Screen power, reproduced from pi_server's turnOffScreen. standby sends the
    // "gotoSleep" ioctl; the wake direction re-asserts the last video mode.
    bool screenStandby(bool standby, double refreshHz = 90.0);
    // Raw 0x1C ioctl with an explicit command/argument pair (diagnostics).
    bool rawIoctl(const std::string &command, const std::string &argument);
    // Raw report with an explicit type byte and payload (diagnostics).
    bool rawPacket(ReportType type, const std::vector<uint8_t> &payload);
    // Writes one framed report and returns whether the write landed.
    bool writeFrame(ReportType type, const std::string &data1,
                    const std::string &data2);
    bool turnOffScreen();
    bool setSlamType(int type);
    bool setVstEnabled(bool enabled);

    // The type 0x0E channel carries a plain string for the camera / VST feature,
    // framed differently from the command frames: the text starts at offset 5
    // rather than 9. The camera does not stream until it has received
    // "vstEnable 1" here, so this is a prerequisite for any frame capture.
    bool sendTextCommand(const std::string &text);

    // Interpupillary distance as the headset measures it.
    //
    // The P3B has a dedicated IPD service: the host sends a bare 0x1B report
    // (1024 bytes, type byte only, everything else zero) and the device answers
    // with the same 0x1B type carrying a little-endian float32 in millimetres
    // at offset 1. Verified against hardware: one unit reports 67.758 mm.
    // Lens travel is 58-72 mm on a Crystal; the firmware clamps too, but a
    // bad value should never reach it.
    static constexpr float kIpdMinMm = 58.0f;
    static constexpr float kIpdMaxMm = 72.0f;
    bool readIpd(float &ipdMm, int timeoutMs = 800);
    // Move the lenses to `ipdMm` (millimetres, absolute).
    bool writeIpd(float ipdMm);

    // 0xEA: controller pairing. A bare report with a four-byte little-endian argument and nothing else, sent
    // through the same hidraw write as every other command. The device does not acknowledge it - there is no
    // reply to wait for - so the only observable result is the controller appearing or disappearing. Values and
    // evidence: docs/CONTROLLERS-PAIRING.md.
    enum class PairCmd : uint32_t {
        BothPair = 0,
        LeftUnPair = 1,
        RightUnPair = 2,
        BothUnPair = 3,
        LeftPair = 4,
        RightPair = 5,
    };
    bool sendPairCommand(PairCmd cmd);
    // Raw 0x2B payload, for calibrating the encoding against real hardware.
    bool writeIpdRaw(int32_t value);
    bool writeIpdFloat(float mm);

private:
    bool openAndIdentify();
    void runHandshake(bool identifyOnly);
    // Returns bytes read, 0 on timeout, -1 on error.
    int readReportWithTimeout(uint8_t *buffer, size_t size, int timeoutMs);
    void readLoop();
    void dispatch(const uint8_t *data, size_t size);
    static std::string cString(const uint8_t *data, size_t maxLen);

    HidRaw hid_;
    mutable std::mutex infoMutex_;
    DeviceInfo info_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};

    mutable std::mutex ioMutex_;
    // One request/response exchange at a time. query() reads the device directly while the relay thread reads it
    // too, so without this the two steal each other's replies: the right-hand identity query answered with the
    // left-hand one, which is how a controller serial appeared under the wrong hand.
    mutable std::mutex requestMutex_;
    // Command replies are captured by the one thread that reads the device and handed over here. Letting a caller
    // read the fd directly instead made every request/response a race with the relay, which is why `execShCmd`
    // answered "no reply" about half the time.
    std::mutex replyMutex_;
    std::string replyName_, replyValue_;
    std::atomic<uint64_t> replySeq_{0}; // serialises query()/send() with the read thread
    mutable std::mutex imuMutex_;
    static constexpr int kControllerCount = 2;

    mutable std::mutex controllerMutex_;
    ControllerSample controllerSamples_[kControllerCount];
    uint64_t controllerSequences_[kControllerCount] = {0, 0};
    ControllerStats controllerStats_;

    mutable std::mutex rawMutex_;
    ImuSample latest_{};
    uint64_t imuSequence_ = 0;
    // Device status reports (type 0x19). pi_server reads a wearer/proximity bit
    // out of one of these; the field mapping is not confirmed yet, so the raw
    // word is exposed and interpretation lives in the driver.
    std::atomic<uint32_t> latestStatus_{0};
    std::atomic<uint64_t> statusSequence_{0};
    // Screen state byte carried by every telemetry report (0x89); see latestScreenState().
    std::atomic<uint8_t> presenceRaw_{0xFF};
    std::atomic<uint8_t> onHeadRaw_{0};
    std::atomic<uint8_t> buttonsRaw_{0};
    // Its own sequence: deriving it from imuSequence_ made an unchanged button look new on every
    // telemetry report, which is what the consumers use to avoid republishing.
    std::atomic<uint64_t> buttonsSequence_{0};
    std::atomic<uint64_t> presenceSequence_{0};
    std::atomic<uint64_t> onHeadSequence_{0};
    // IPD replies arrive on the read thread, so readIpd() sends the request and
    // then waits for the value to change rather than reading the socket itself.
    std::atomic<float> latestIpd_{0.0f};
    std::atomic<uint64_t> ipdSequence_{0};
    std::atomic<int> batteryPercent_{0};
    std::atomic<uint64_t> batterySequence_{0};
    RawMotionSample latestRaw_{};
    uint64_t rawSequence_ = 0;

    // Counters are written on the report path (~1300 reports/s) and read by a human. Taking a mutex twice per
    // report to maintain numbers nobody reads in a tight loop was the only locking left in that path; relaxed
    // atomics are the whole job here.
    struct Counters {
        std::atomic<uint64_t> loopIterations{0};
        std::atomic<uint64_t> emptyReads{0};
        std::atomic<uint64_t> pollTimeouts{0};
        std::atomic<uint64_t> reports{0};
        std::atomic<uint64_t> imuReports{0};
        std::atomic<uint64_t> unknownReports{0};
        std::atomic<uint64_t> decodeErrors{0};
    };
    mutable Counters counters_;
    Stats stats_{};

    AnnounceCallback announceCallback_;
    // Per-instance, so a second transport (the startup probe) cannot suppress or repeat the
    // first one's announcement line.
    std::string lastAnnounce_[2];
    RawReportCallback rawCallback_;
    ImuCallback imuCallback_;
};

} // namespace pimax
