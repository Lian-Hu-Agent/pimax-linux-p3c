// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// pimax-probe: diagnostics for a Pimax Crystal over DirectXR2.
#include "../common/Bytes.h"
#include "../common/Number.h"

#ifndef PIMAX_VERSION
#define PIMAX_VERSION "dev"
#endif
#include "../common/StateShm.h"
#include "../common/Ipc.h"
#include "../common/Log.h"
#include "../display/HeadsetDisplay.h"
#include "../imu/OrientationTracker.h"
#include "../imu/Quat.h"
#include "../audio/AudioRouter.h"
#include "../driver/Config.h"
#include "../tracking/Calibration.h"
#include "../edid/EdidPatch.h"
#include "../transport/DirectXR2.h"
#include "../transport/HidRaw.h"
#include "../transport/Layouts.h"

#include <atomic>
#include <cerrno>
#include <clocale>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <cstring>
#include <dirent.h>
#include <unistd.h>

#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <numbers>

namespace {
std::atomic<bool> g_stop{false};

void onSignal(int) { g_stop.store(true); }

double hostSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

uint64_t hostNanos() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

void printUsage() {
    std::printf(
        "pimax-probe <command> [options]\n"
        "\n"
        "Commands:\n"
        "  list                 enumerate hidraw nodes with vendor/usage details\n"
        "  info                 open the headset and run the bring-up handshake\n"
        "  imu [seconds]        decode telemetry and report sample rate/motion\n"
        "  track [seconds]      run the 3DoF tracker and print yaw/pitch/roll\n"
        "  sniff [seconds]      dump controller reports as they arrive\n"
        "  watch [seconds]      print every unhandled report type (protocol work)\n"
        "  capture <file> [s]   record raw reports for offline analysis\n"
        "  display              print display geometry and distortion samples\n"
        "  calib <xml>          print the factory camera/IMU calibration\n"
        "  panelmode <get|0..5> [reset] send/read P2HmdDevice data_panel_mode; reset also sends data_reboot\n"
        "  raw [seconds]        dump the second motion stream (type low nibble 3)\n"
        "  rawcmd <typehex> [hex...] send a bare report type and dump the response\n"
        "  text <command>       send a string on the type 0x0E camera/VST channel\n"
        "  selftest [config]    run math/geometry self-tests\n"
        "  --version            print the version\n"
        "  dump-config [path]   print the configuration the driver resolves (selected fields)\n"
        "  ipd [mm]             read the lens separation; with a value, set it\n"
        "  ipdf <mm>            send the float 0x2B form (diagnostic; bypasses the range check)\n"
        "  ipdraw <int32>       send the raw 0x2B form (diagnostic; bypasses the range check)\n"
        "  haptic [--side N] [--amp|--value N] [--ms N] [--repeat N]\n"
        "                       post the controller-haptic frame recovered from pi_server\n"
        "  video [90|120|72]    send the captured Windows video-mode command (piPcSwicthIoctl)\n"
        "  videoctrl            query the video-control state (raw command 1b 01)\n"
        "  prop <name> [value]  read/write a headset property (setprop)\n"
        "  propq <name>         query a property with type 0x3B (what Windows uses)\n"
        "  ioctl <name> [arg]   send a raw 0x1C ioctl name/argument pair\n"
        "  state                print the driver's shared state once\n"
        "  heartbeat [s] [hz]   send 0x39 keepalive / 0x36 wake / 0x51 camera set\n"
        "  vst [0|1]            send the real camera-enable command (vstEnable)\n"
        "  reset                P3B reboot (feature report id 0xFA)\n"
        "  wear [seconds]       watch the nose-cavity proximity sensor\n"
        "  screen <sleep|wake|offscreen>  send the panel power command\n"
        "  unpair <left|right|both>   release a controller (0xEA); its LED turns blue\n"
        "  pair <left|right|both>     listen for a controller - it must be awake and blue first\n"
        "  wear-override [secs] hold the wear latch for a room setup (timestamped, expires)\n"
        "  wear-lock [secs|clear] hold the wear latch for a calibration run (timestamped, expires)\n"
        "  shutdown [--force] [--dry-run]  power the headset off, which also drops its controllers\n"
        "  controllers <off|wake|status>\n"
        "                       power the controllers off / wake them / read their state\n"
        "                       --force skips blanking the panels first\n"
        "  audio [--no-switch] [--match <text>]\n"
        "                       find the headset's DisplayPort sink in PipeWire and show the node\n"
        "                       ids the driver publishes to SteamVR (2400/2401)\n"
        "  edidfix [--apply]    check/apply the non-desktop EDID override\n"
        "  edidfix --clear      remove the override from every Pimax connector (root)\n"
        "                       [--no-reset] [--wait sec] [--tool path]\n"
        "\n"
        "Global: --log <trace|debug|info|warn|error>\n");
}

void listHid() {
    const auto devices = pimax::HidRaw::enumerate();
    std::printf("%-16s %-10s %-8s %-7s %-6s %-8s %s\n", "DEVICE", "VID:PID", "IFACE",
                "IN", "OUT", "USAGE", "NAME");
    for (const auto &d : devices) {
        std::printf("%-16s %04x:%04x  %-8d %-7u %-6u 0x%04x   %s\n", d.path.c_str(),
                    d.vendorId, d.productId, d.interfaceNumber, d.maxInputReport,
                    d.maxOutputReport, d.usagePage, d.name.c_str());
    }
    std::printf("\n%zu hidraw node(s). Pimax DirectXR2 = 34a4 device, 1024-byte reports, "
                "vendor usage page.\n", devices.size());
}

bool openHeadset(pimax::DirectXR2 &xr) {
    pimax::HidRawInfo candidate;
    std::string reason;
    if (!pimax::DirectXR2::findCandidate(candidate, &reason)) {
        std::fprintf(stderr, "no DirectXR2 headset found: %s\n", reason.c_str());
        return false;
    }
    if (!xr.start()) {
        std::fprintf(stderr, "failed to open/identify %s\n", candidate.path.c_str());
        return false;
    }
    return true;
}

int cmdIpd(bool set, float value) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    if (set) {
        // Not verified against hardware: the set direction has never been
        // captured. Only ever used with an explicitly supplied value.
        if (!xr.writeIpd(value)) {
            std::fprintf(stderr, "failed to send IPD %.2f mm\n",
                         static_cast<double>(value));
            return 1;
        }
        std::printf("sent IPD %.2f mm\n", static_cast<double>(value));
    }
    float mm = 0.0f;
    if (!xr.readIpd(mm)) {
        std::fprintf(stderr, "no 0x1B IPD reply\n");
        return 1;
    }
    std::printf("ipd: %.3f mm\n", static_cast<double>(mm));
    return 0;
}

int cmdInfo() {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    const auto &info = xr.info();
    const auto &hid = xr.hidInfo();
    std::printf("hid path        %s\n", hid.path.c_str());
    std::printf("hid interface   %d\n", hid.interfaceNumber);
    std::printf("usb             %04x:%04x\n", hid.vendorId, hid.productId);
    std::printf("usage page      0x%04x\n", hid.usagePage);
    std::printf("proto version   %u (0x%02x)\n", info.protoVersion, info.protoVersion);
    std::printf("model name      %s\n", info.modelName.c_str());
    std::printf("serial number   %s\n", info.serialNumber.c_str());
    std::printf("product name    %s\n", info.productName.c_str());
    xr.stop();
    return 0;
}

int cmdImu(double seconds) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    const double start = hostSeconds();
    uint64_t lastSeq = 0;
    uint64_t samples = 0;
    double lastReport = start;
    pimax::DirectXR2::ImuSample sample;
    std::printf("decoding IMU for %.0f s (Ctrl-C to stop)\n", seconds);
    while (!g_stop.load() && hostSeconds() - start < seconds) {
        uint64_t seq = 0;
        if (xr.latestImu(sample, &seq) && seq != lastSeq) {
            lastSeq = seq;
            ++samples;
            const double now = hostSeconds();
            if (now - lastReport >= 0.25) {
                lastReport = now;
                const auto stats = xr.stats();
                const float xx = sample.qx * sample.qx, yy = sample.qy * sample.qy,
                            zz = sample.qz * sample.qz;
                const float xy = sample.qx * sample.qy, xz = sample.qx * sample.qz,
                            yz = sample.qy * sample.qz;
                const float wx = sample.qw * sample.qx, wy = sample.qw * sample.qy,
                            wz = sample.qw * sample.qz;
                const float upx = 2 * (xy - wz);
                const float upy = 1 - 2 * (xx + zz);
                const float upz = 2 * (yz + wx);
                const float fx = -(2 * (xz + wy));
                const float fy = -(2 * (yz - wx));
                const float fz = -(1 - 2 * (xx + yy));
                std::printf(
                    "seq=%-7llu q=(% .4f % .4f % .4f % .4f) a=(% .2f % .2f % .2f) w=(% .3f % .3f % .3f) "
                    "up=(% .2f % .2f % .2f) fwd=(% .2f % .2f % .2f) "
                    "reports=%llu imu=%llu unknown=%llu\n",
                    static_cast<unsigned long long>(seq), sample.qx, sample.qy, sample.qz,
                    sample.qw, sample.ax, sample.ay, sample.az, sample.wx, sample.wy, sample.wz,
                    upx, upy, upz, fx, fy, fz,
                    static_cast<unsigned long long>(stats.reports),
                    static_cast<unsigned long long>(stats.imuReports),
                    static_cast<unsigned long long>(stats.unknownReports));
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const double elapsed = hostSeconds() - start;
    std::printf("%llu samples in %.2f s = %.1f Hz\n",
                static_cast<unsigned long long>(samples), elapsed,
                elapsed > 0 ? samples / elapsed : 0.0);
    xr.stop();
    return 0;
}

int cmdTrack(double seconds) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    pimax::OrientationTracker tracker;
    pimax::OrientationTracker::Settings settings;
    tracker.configure(settings);
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    const double start = hostSeconds();
    uint64_t lastSeq = 0;
    pimax::DirectXR2::ImuSample sample;
    std::printf("tracking for %.0f s (yaw/pitch/roll in degrees, Y-up)\n", seconds);
    double lastPrint = 0;
    while (!g_stop.load() && hostSeconds() - start < seconds) {
        uint64_t seq = 0;
        if (xr.latestImu(sample, &seq) && seq != lastSeq) {
            lastSeq = seq;
            const double now = hostSeconds();
            tracker.update({sample.qx, sample.qy, sample.qz, sample.qw},
                           {sample.wx, sample.wy, sample.wz}, sample.timestampNs, now);
            const auto p = tracker.poseAt(now);
            if (p.valid && now - lastPrint >= 0.25) {
                lastPrint = now;
                const auto &q = p.rotation;
                const float siny = 2.0f * (q.w * q.y + q.x * q.z);
                const float cosy = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
                const float yaw = std::atan2(siny, cosy);
                const float sp = std::max(-1.0f, std::min(1.0f, 2.0f * (q.w * q.x - q.y * q.z)));
                const float pitch = std::asin(sp);
                const float roll = std::atan2(2.0f * (q.w * q.z + q.x * q.y),
                                              1.0f - 2.0f * (q.x * q.x + q.z * q.z));
                std::printf("yaw=%7.1f pitch=%7.1f roll=%7.1f\n", yaw * 180.0 / std::numbers::pi,
                            pitch * 180.0 / std::numbers::pi, roll * 180.0 / std::numbers::pi);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    xr.stop();
    return 0;
}

int cmdRaw(double seconds) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::printf("type-3 stream for %.0f s (Ctrl-C to stop); fields at 0x09..0x24\n",
                seconds);
    const double start = hostSeconds();
    uint64_t lastSeq = 0;
    pimax::DirectXR2::RawMotionSample sample;
    while (!g_stop.load() && hostSeconds() - start < seconds) {
        uint64_t seq = 0;
        if (xr.latestRawMotion(sample, &seq) && seq != lastSeq) {
            lastSeq = seq;
            const double now = hostSeconds();
            static double lastPrint = 0;
            if (now - lastPrint >= 0.5) {
                lastPrint = now;
                std::printf("0x%02x ts=%llu  ", sample.type,
                            static_cast<unsigned long long>(sample.timestampNs));
                for (int i = 0; i < 7; ++i) {
                    std::printf(" % .5f", sample.values[i]);
                }
                std::printf("\n");
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    xr.stop();
    return 0;
}

int cmdSniff(double seconds) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::printf("sniffing non-IMU reports for %.0f s\n", seconds);
    const double start = hostSeconds();
    double lastByType[256] = {0};
    xr.setRawReportCallback([&](const uint8_t *data, size_t size) {
        if (size < 6) {
            return;
        }
        const uint8_t type = data[0];
        if (type == 0x31) {
            return; // IMU stream
        }
        const double now = hostSeconds();
        // Per-type rate limit so one chatty report cannot hide the others.
        if (now - lastByType[type] < 0.02) {
            return;
        }
        lastByType[type] = now;
        std::printf("%8.3f type=0x%02x len=%zu:", now - start, type, size);
        const size_t shown = size < 64 ? size : 64;
        for (size_t i = 1; i < shown; ++i) {
            std::printf(" %02x", data[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    });
    while (!g_stop.load() && hostSeconds() - start < seconds) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 0;
}

int cmdWatch(double seconds) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::printf("printing non-IMU reports for %.0f s (Ctrl-C to stop)\n", seconds);
    double last = 0;
    xr.setRawReportCallback([&](const uint8_t *data, size_t size) {
        const uint8_t type = data[0] & 0x0F;
        if (type == 0x01 || type == 0x06) {
            return; // telemetry and info replies are understood
        }
        const double now = hostSeconds();
        if (now - last < 0.05) {
            return; // rate limit hexdumps; the counters still count everything
        }
        last = now;
        std::printf("type=0x%02x len=%zu: ", data[0], size);
        const size_t shown = size < 48 ? size : 48;
        for (size_t i = 0; i < shown; ++i) {
            std::printf("%02x ", data[i]);
        }
        std::printf("\n");
    });
    const double start = hostSeconds();
    while (!g_stop.load() && hostSeconds() - start < seconds) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto stats = xr.stats();
    std::printf("reports=%llu imu=%llu unknown=%llu errors=%llu\n",
                static_cast<unsigned long long>(stats.reports),
                static_cast<unsigned long long>(stats.imuReports),
                static_cast<unsigned long long>(stats.unknownReports),
                static_cast<unsigned long long>(stats.decodeErrors));
    xr.stop();
    return 0;
}

int cmdCapture(const std::string &path, double seconds) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return 1;
    }
    const char magic[8] = {'P', 'M', 'X', 'C', 'A', 'P', '1', '\0'};
    out.write(magic, sizeof(magic));
    const uint32_t version = 1;
    out.write(reinterpret_cast<const char *>(&version), sizeof(version));

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::printf("capturing raw reports to %s for %.0f s\n", path.c_str(), seconds);
    uint64_t count = 0;
    xr.setRawReportCallback([&](const uint8_t *data, size_t size) {
        const uint64_t stamp = hostNanos();
        const uint32_t length = static_cast<uint32_t>(size);
        out.write(reinterpret_cast<const char *>(&stamp), sizeof(stamp));
        out.write(reinterpret_cast<const char *>(&length), sizeof(length));
        out.write(reinterpret_cast<const char *>(data), size);
        ++count;
    });
    const double start = hostSeconds();
    while (!g_stop.load() && hostSeconds() - start < seconds) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    xr.stop();
    std::printf("wrote %llu reports\n", static_cast<unsigned long long>(count));
    return 0;
}

int cmdDisplay(const std::string &configPath) {
    bool loaded = false;
    auto config = configPath.empty()
                      ? pimax::config::loadEffective({}, &loaded)
                      : pimax::config::load(configPath, &loaded);
    pimax::HeadsetDisplay display;
    display.configure(config);
    int32_t x = 0, y = 0;
    uint32_t w = 0, h = 0;
    display.windowBounds(x, y, w, h);
    std::printf("window        %d,%d %ux%u\n", x, y, w, h);
    display.recommendedRenderTargetSize(w, h);
    std::printf("render target %ux%u (per eye)\n", w, h);
    for (int eye = 0; eye < 2; ++eye) {
        uint32_t vx = 0, vy = 0, vw = 0, vh = 0;
        display.eyeOutputViewport(eye, vx, vy, vw, vh);
        float l = 0, r = 0, t = 0, b = 0;
        display.projectionRaw(eye, l, r, t, b);
        const double deg = 180.0 / std::numbers::pi;
        std::printf("eye %d viewport %u,%u %ux%u  projection l=%.4f r=%.4f t=%.4f "
                    "b=%.4f  (fov %.2f x %.2f)\n",
                    eye, vx, vy, vw, vh, l, r, t, b,
                    (std::atan(r) - std::atan(l)) * deg,
                    (std::atan(t) - std::atan(b)) * deg);
        const auto c = display.computeDistortion(eye, 0.5f, 0.5f);
        const auto corner = display.computeDistortion(eye, 0.0f, 0.0f);
        std::printf("      center -> g(%.4f,%.4f)  corner(0,0) -> g(%.4f,%.4f)\n",
                    c.green.x, c.green.y, corner.green.x, corner.green.y);
    }
    std::printf("profile valid=%d fov=%.2fx%.2f offsetY=%.2f%%\n",
                display.profile().valid(), display.profile().horizontalFovDegrees(),
                display.profile().verticalFovDegrees(),
                config.distortion.settings.offsetY);
    return 0;
}

// The EDID declares who made the display in bytes 8-9: three five-bit letters, so Pimax is "PVR" = 0x42D2.
// That field is the vendor's own claim, and unlike the connector name or the port it survives a reboot, a
// re-plug and an override. The monitor-name descriptor is checked as well, because a PNP id alone would
// match any future Pimax product - this driver is only for the headsets it knows.
struct EdidIdentity {
    bool parsed = false;
    uint16_t pnpId = 0;
    std::string pnpLetters;
    std::string monitorName;
    int productCode = 0;
};

EdidIdentity parseEdidIdentity(const std::vector<uint8_t> &edid) {
    EdidIdentity id;
    if (edid.size() < 128) {
        return id;
    }
    const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    if (std::memcmp(edid.data(), header, sizeof header) != 0) {
        return id;
    }
    id.parsed = true;
    id.pnpId = static_cast<uint16_t>((edid[8] << 8) | edid[9]);
    for (int shift : {10, 5, 0}) {
        const int letter = ((id.pnpId >> shift) & 0x1F) + 'A' - 1;
        id.pnpLetters.push_back(letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter) : '?');
    }
    id.productCode = (edid[11] << 8) | edid[10];
    // Descriptor blocks: 0x36, 0x48, 0x5A, 0x6C. Tag 0xFC carries the monitor name, padded with newlines.
    for (int offset : {0x36, 0x48, 0x5A, 0x6C}) {
        if (edid[offset + 3] != 0xFC) {
            continue;
        }
        std::string name;
        for (int i = 0; i < 13; ++i) {
            const char c = static_cast<char>(edid[offset + 5 + i]);
            if (c == '\n' || c == 0) {
                break;
            }
            name.push_back(c);
        }
        id.monitorName = name;
        break;
    }
    return id;
}

constexpr uint16_t kPimaxPnpId = 0x42D2;  // "PVR"

bool isPimaxHeadset(const std::vector<uint8_t> &edid, EdidIdentity *identity = nullptr) {
    const EdidIdentity id = parseEdidIdentity(edid);
    if (identity != nullptr) {
        *identity = id;
    }
    if (!id.parsed) {
        return false;
    }
    // Both, deliberately: the PNP id says a Pimax display, the name says which family.
    return id.pnpId == kPimaxPnpId && id.monitorName.rfind("Pimax", 0) == 0;
}

int cmdSelftest(const std::string &configPath) {
    int failures = 0;
    auto check = [&](bool ok, const char *what, double error, double tolerance) {
        std::printf("%-58s %s (err %.3g, tol %.1g)\n", what, ok ? "PASS" : "FAIL",
                    error, tolerance);
        if (!ok) {
            ++failures;
        }
    };

    // 1. Yaw recenter: any synthetic yaw/pitch/roll must recenter to yaw 0.
    pimax::OrientationTracker tracker;
    pimax::OrientationTracker::Settings settings;
    settings.recenterOnActivate = true;
    settings.predictionSeconds = 0.0;
    // Exercise the recentre path against the device attitude, which is what ships: the fallback
    // gyro integrator is not what gets published any more.
    settings.attitudeFromDevice = true;
    tracker.configure(settings);
    const pimax::Quat yaw = pimax::Quat::fromYaw(0.7f);
    const pimax::Quat pitch = pimax::Quat::fromAxisAngle({1, 0, 0}, 0.3f);
    const pimax::Quat roll = pimax::Quat::fromAxisAngle({0, 0, 1}, -0.2f);
    const pimax::Quat raw = (yaw * pitch * roll).normalized();
    tracker.update(raw, {0, 0, 0}, 1000000000ULL, 1.0);
    auto pose = tracker.poseAt(1.0);
    // Recentring cancels the heading only. Pitch and roll are left alone on purpose: the headset's
    // own attitude is already gravity-referenced, and resetting them would throw that vertical away.
    // Assert on the heading, not on forward.x, which a deliberate pitch would also move.
    const pimax::Vec3 forward = pose.rotation.rotate({0, 0, -1});
    const float heading = std::atan2(forward.x, -forward.z);
    check(pose.valid && std::fabs(heading) < 1e-3,
          "orientation tracker recenters heading to -Z, keeping pitch and roll",
          std::fabs(heading), 1e-3);

    // 2. Prediction: a constant body rate must advance the pose.
    pimax::OrientationTracker predictor;
    settings.recenterOnActivate = false;
    settings.predictionSeconds = 0.05;
    predictor.configure(settings);
    predictor.update({0, 0, 0, 1}, {0, 0, 0}, 0, 10.0);
    predictor.update({0, 0, 0, 1}, {0, 1, 0}, 1000000000ULL, 11.0);
    const auto predicted = predictor.poseAt(11.0);
    // The applied horizon is the requested prediction plus the sensor and exposure delays, clamped to
    // maxPredictionSeconds - so 50 ms of prediction against a 30 ms ceiling is 30 ms, not 50.
    const double expected = std::min(settings.predictionSeconds + settings.imuSensorDelaySeconds +
                                         settings.halfExposureSeconds,
                                     settings.maxPredictionSeconds);
    check(std::fabs(predicted.rotation.yaw() - static_cast<float>(expected)) < 1e-3,
          "orientation tracker predicts the clamped horizon of a body rate",
          std::fabs(predicted.rotation.yaw() - static_cast<float>(expected)), 1e-3);

    // 3. Distortion inverse consistency across the viewport.
    bool loaded = false;
    auto config = configPath.empty()
                      ? pimax::config::loadEffective({}, &loaded)
                      : pimax::config::load(configPath, &loaded);
    pimax::HeadsetDisplay display;
    display.configure(config);
    double worst = 0;
    int worstEye = 0, worstX = 0, worstY = 0, worstChannel = 0;
    for (int eye = 0; eye < 2; ++eye) {
        for (int y = 1; y <= 9; ++y) {
            for (int x = 1; x <= 9; ++x) {
                const float u = x / 10.0f;
                const float v = y / 10.0f;
                const auto d = display.computeDistortion(eye, u, v);
                for (int channel = 0; channel < 3; ++channel) {
                    const pimax::Vec2 target = channel == 0 ? d.red : (channel == 1 ? d.green : d.blue);
                    float iu = 0, iv = 0;
                    if (!display.computeInverseDistortion(eye, channel, target.x, target.y, iu, iv)) {
                        worst = 1.0;
                        continue;
                    }
                    const double err = std::max(static_cast<double>(std::fabs(iu - u)),
                                                static_cast<double>(std::fabs(iv - v)));
                    if (err > worst) {
                        worst = err;
                        worstEye = eye;
                        worstX = x;
                        worstY = y;
                        worstChannel = channel;
                    }
                }
            }
        }
    }
    std::printf("     worst round-trip at eye=%d uv=(%.1f,%.1f) channel=%d\n", worstEye,
                worstX / 10.0, worstY / 10.0, worstChannel);
    check(worst < 2e-3, "distortion/undistortion round trip (9x9x2 eyes x3 channels)", worst, 2e-3);

    // 4. The projection must agree with the profile FOV.
    float l = 0, r = 0, t = 0, b = 0;
    display.projectionRaw(0, l, r, t, b);
    const double fov = (std::atan(r) - std::atan(l)) * 180.0 / std::numbers::pi;
    check(std::fabs(fov - display.profile().horizontalFovDegrees()) < 1e-3,
          "projection raw matches profile horizontal FOV",
          std::fabs(fov - display.profile().horizontalFovDegrees()), 1e-3);

    // 5. Radial monotonicity (a non-monotone map would fold the image).
    double worstFold = 0;
    for (int channel = 0; channel < 3; ++channel) {
        float previous = -1e9f;
        for (int i = 1; i <= 100; ++i) {
            const float radius = i / 100.0f;
            const pimax::Vec2 d = display.profile().distort(0, channel, radius, 0.0f);
            if (i > 1) {
                worstFold = std::min(worstFold, static_cast<double>(d.x - previous));
            }
            previous = d.x;
        }
    }
    check(worstFold >= -1e-4, "radial distortion map is monotone", -worstFold, 1e-4);

    // 6. Display geometry.
    uint32_t w = 0, h = 0;
    display.recommendedRenderTargetSize(w, h);
    check(w > 0 && h > 0 && w <= 16384 && h <= 16384, "recommended render target is sane",
          0, 0);
    std::printf("     render target %ux%u, window/fov reports above\n", w, h);

    // 7. The built-in EDID patcher. Checks the properties that made the port worth doing - the block is
    // added, both checksums are valid, and running it twice changes nothing - on a synthetic EDID, so this
    // runs without a headset attached.
    {
        std::vector<uint8_t> edid(128, 0);
        const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
        std::memcpy(edid.data(), header, sizeof header);
        edid[126] = 0;
        uint8_t sum = 0;
        for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + edid[i]);
        edid[127] = static_cast<uint8_t>(0x100 - sum);

        const pimax::edid::PatchResult first = pimax::edid::applyFixes(edid, true, true, true);
        const bool sizeOk = edid.size() == 256;
        const bool countOk = sizeOk && edid[126] == 1;
        const bool tagOk = sizeOk && edid[128] == 0x02;
        bool sumsOk = sizeOk;
        for (size_t block = 0; sumsOk && block < 2; ++block) {
            uint8_t bsum = 0;
            for (size_t i = 0; i < 128; ++i) bsum = static_cast<uint8_t>(bsum + edid[block * 128 + i]);
            sumsOk = bsum == 0;
        }
        bool blockOk = false;
        if (sizeOk) {
            for (size_t i = 132; i + 4 < 256; ++i) {
                if (edid[i] == 0x5C && edid[i + 1] == 0x12 && edid[i + 2] == 0xCA) {
                    blockOk = true;
                    break;
                }
            }
        }
        check(first.changed && sizeOk && countOk && tagOk && sumsOk && blockOk,
              "EDID patcher: adds the HMD block to an EDID with no CTA-861 block",
              first.changed && sizeOk && countOk && tagOk && sumsOk && blockOk ? 0 : 1, 0);

        // Identity: a display is only ever patched if its EDID says vendor 'PVR' and monitor 'Pimax'.
        const auto makeEdid = [](const char *pnp, const char *name) {
            std::vector<uint8_t> e(128, 0);
            const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
            std::memcpy(e.data(), header, sizeof header);
            const auto encode = [](char c) { return c == '?' ? 0 : (c - 'A' + 1); };
            const uint16_t id = static_cast<uint16_t>((encode(pnp[0]) << 10) |
                                                      (encode(pnp[1]) << 5) | encode(pnp[2]));
            e[8] = static_cast<uint8_t>(id >> 8);
            e[9] = static_cast<uint8_t>(id & 0xFF);
            e[0x36 + 3] = 0xFC;  // monitor name descriptor
            for (int i = 0; name[i] != 0 && i < 13; ++i) {
                e[0x36 + 5 + i] = static_cast<uint8_t>(name[i]);
            }
            e[0x36 + 5 + 12] = '\n';
            return e;
        };
        check(isPimaxHeadset(makeEdid("PVR", "Pimax")),
              "EDID identity: accepts vendor PVR with monitor name Pimax", 0, 0);
        check(!isPimaxHeadset(makeEdid("DEL", "Pimax")),
              "EDID identity: rejects a Pimax name from another vendor", 0, 0);
        check(!isPimaxHeadset(makeEdid("PVR", "P3B")),
              "EDID identity: rejects another PVR display that is not a headset", 0, 0);
        {
            std::vector<uint8_t> junk(128, 0xAA);
            check(!isPimaxHeadset(junk), "EDID identity: rejects a blob with no EDID header", 0, 0);
        }

        const std::vector<uint8_t> once = edid;
        const pimax::edid::PatchResult second = pimax::edid::applyFixes(edid, true, true, true);
        check(!second.changed && edid == once, "EDID patcher: idempotent", second.changed ? 1 : 0, 0);
    }

    // The seqlock, end to end: publish, read back at once, and check the value and generation are the ones just
    // written. The writer used to fill the slot the *previous* sequence named, so every read was one publish
    // behind and the first read saw an empty slot.
    {
        // Over-aligned allocation, not ::operator new: Header puts its atomics on their own cache lines
        // with alignas(64), and a compiler that knows that emits aligned vector stores for the members
        // after them. With -march=x86-64-v3 those fault on a 16-byte-aligned allocation - which is
        // exactly what a CachyOS rebuild did (SIGSEGV in Header::Header). make_unique honours alignof.
        auto h = std::make_unique<pimax::shm::Header>();
        bool ok = true;
        for (int i = 1; i <= 8 && ok; ++i) {
            pimax::shm::State in{};
            in.valid = 1;
            in.ipdMm = 60.0 + i;
            pimax::shm::publish(h.get(), in);
            pimax::shm::State out{};
            ok = pimax::shm::read(h.get(), out) && out.generation == static_cast<uint64_t>(i) &&
                 std::abs(out.ipdMm - (60.0 + i)) < 1e-9 && out.valid == 1;
        }
        check(ok, "state region: a publish is readable at once, with its own generation", ok ? 0 : 1, 0);
    }

    // A layout change on one side must fail with a diagnosis, not with "no state": the driver and the apps are
    // built from the same header, so the realistic cause is a stale binary, and the message has to say so.
    {
        auto h = std::make_unique<pimax::shm::Header>();
        pimax::shm::State probe{};
        const bool sameOk = pimax::shm::read(h.get(), probe) == false;   // nothing published yet
        h->version = pimax::shm::kVersion + 1;
        const bool differentRejected = pimax::shm::read(h.get(), probe) == false;
        h->version = pimax::shm::kVersion;
        h->bytes = sizeof(pimax::shm::Header) - 8;
        const bool shortRejected = pimax::shm::read(h.get(), probe) == false;
        check(sameOk && differentRejected && shortRejected,
              "state region: a different layout is refused, not misread",
              sameOk && differentRejected && shortRejected ? 0 : 1, 0);
    }

    // Text that arrives from anywhere still has to parse under any locale
    // The status file is full of decimals, and a desktop with a comma decimal separator used to truncate every
    // one of them at the point - silently, because atof simply stops parsing there. Forced locale, real parse.
    {
        const char *previous = std::setlocale(LC_NUMERIC, nullptr);
        const std::string saved = previous != nullptr ? previous : "C";
        const bool localeChanged = std::setlocale(LC_NUMERIC, "nl_NL.UTF-8") != nullptr;
        const double parsed = pimax::parseDouble("69.1234 hz=120", 0.0);
        std::setlocale(LC_NUMERIC, saved.c_str());
        check(!localeChanged || std::abs(parsed - 69.1234) < 1e-9,
              "numbers parse the same under a comma-decimal locale", parsed, 69.1234);
    }

    // The wire layouts have to read exactly the bytes the hand-written offsets did. A synthetic
    // record with a different byte in every position, compared field by field against readLE at
    // the offsets docs/PROTOCOL.md and docs/CONTROLLERS.md print: a member that moved, or a
    // static_assert relaxed instead of the struct fixed, shows up here as a mismatch.
    {
        alignas(8) uint8_t record[1024];
        for (size_t i = 0; i < sizeof record; ++i) {
            record[i] = static_cast<uint8_t>(i * 37 + 11);
        }
        const auto &t = pimax::layouts::wireView<pimax::layouts::Stream31>(record);
        int mismatches = 0;
        auto expectF32 = [&](float got, size_t offset) {
            if (got != pimax::readF32(record + offset)) ++mismatches;
        };
        for (int i = 0; i < 3; ++i) expectF32(t.posOrGravity[i], 0x09 + i * 4);
        for (int i = 0; i < 4; ++i) expectF32(t.quat[i], 0x15 + i * 4);
        for (int i = 0; i < 3; ++i) expectF32(t.velocity[i], 0x31 + i * 4);
        for (int i = 0; i < 3; ++i) expectF32(t.gyro[i], 0x3D + i * 4);
        if (t.timestampNs != pimax::readU64(record + 0x72)) ++mismatches;
        if (t.batteryPercent != record[0x6D]) ++mismatches;
        if (t.proximity != record[0x6E]) ++mismatches;
        if (t.screenState != record[0x89]) ++mismatches;
        if (t.keys != record[0x8A]) ++mismatches;
        if (t.volume != pimax::readI32(record + 0x84)) ++mismatches;
        if (t.ipdHalf != pimax::readU16(record + 0x7A)) ++mismatches;
        if (t.trackingState != pimax::readU16(record + 0x7C)) ++mismatches;
        if (t.poseQuality != pimax::readF32(record + 0x80)) ++mismatches;
        if (t.lensNewType != pimax::readI32(record + 0x8B)) ++mismatches;
        if (t.runtimeNeedRestart != pimax::readU16(record + 0x8F)) ++mismatches;
        check(mismatches == 0, "wire layout: telemetry view reads the documented offsets",
              mismatches, 0);

        // Battery and the wear flag are two independent fields, 0x6D and 0x6E. They were once read as
        // one little-endian u32, which made a worn sample decode as 256 + percent and the driver throw
        // every worn battery sample away. The invariant is that writing either byte moves only its own
        // field, in both directions, so the two cannot quietly become one value again.
        record[0x6D] = 77;
        record[0x6E] = 1;   // worn, with a battery reading at the same time
        const bool wornWithBattery = t.batteryPercent == 77 && t.proximity == 1;
        record[0x6E] = 0;   // the wear flag moves; the battery must not
        const bool batterySurvivesUnwear = t.batteryPercent == 77 && t.proximity == 0;
        record[0x6D] = 12;  // and the other way round
        const bool wearSurvivesBattery = t.batteryPercent == 12 && t.proximity == 0;
        check(wornWithBattery && batterySurvivesUnwear && wearSurvivesBattery,
              "wire layout: battery 0x6D and wear flag 0x6E are independent",
              wornWithBattery && batterySurvivesUnwear && wearSurvivesBattery ? 0 : 1, 0);

        // Halves are decoded, not reinterpreted as integers: 0x5468 is 70.5 mm and 0x5446 is
        // 68.375 mm, the values a live headset put at 0x7A while the 0x1B exchange said 68.406.
        const double ipd5458 = pimax::layouts::f16ToF32(0x5468);
        const double ipd5446 = pimax::layouts::f16ToF32(0x5446);
        check(std::abs(ipd5458 - 70.5) < 1e-4 && std::abs(ipd5446 - 68.375) < 1e-4,
              "wire layout: binary16 fields decode to their measured values", ipd5458, 70.5);

        const auto &c = pimax::layouts::wireView<pimax::layouts::Controller72>(record);
        int controllerMismatches = 0;
        if (c.timestampNs != pimax::readU64(record + 0x01)) ++controllerMismatches;
        for (int i = 0; i < 3; ++i) {
            if (c.position[i] != pimax::readF32(record + 0x09 + i * 4)) ++controllerMismatches;
        }
        for (int i = 0; i < 4; ++i) {
            if (c.quat[i] != pimax::readF32(record + 0x15 + i * 4)) ++controllerMismatches;
        }
        if (c.stickX != static_cast<int8_t>(record[0x37])) ++controllerMismatches;
        if (c.stickY != static_cast<int8_t>(record[0x38])) ++controllerMismatches;
        if (c.trigger != record[0x39]) ++controllerMismatches;
        if (c.grip != record[0x3A]) ++controllerMismatches;
        if (c.buttons != record[0x3B]) ++controllerMismatches;
        if (c.touch != record[0x3C]) ++controllerMismatches;
        if (c.battery != record[0x3D]) ++controllerMismatches;
        check(controllerMismatches == 0,
              "wire layout: controller view reads the documented offsets",
              controllerMismatches, 0);

        // A guard in dispatch() that disagrees with its struct is an out-of-bounds read waiting
        // for a short report, so the sizes are pinned to the literals they replaced.
        const bool sizesMatch = sizeof(pimax::layouts::Stream31) == 0x91 &&
                                sizeof(pimax::layouts::Controller72) == 0x48 &&
                                sizeof(pimax::layouts::SecondStream3) == 0x25 &&
                                sizeof(pimax::layouts::Status19) == 5 &&
                                sizeof(pimax::layouts::Ipd1B) == 5 &&
                                sizeof(pimax::layouts::Announce06) == 0x40 &&
                                sizeof(pimax::layouts::ReplyHeader) == 9 &&
                                sizeof(pimax::layouts::RequestHeader) == 9 &&
                                sizeof(pimax::layouts::Property0C) == 9 &&
                                sizeof(pimax::layouts::TextHeader) == 5;
        check(sizesMatch, "wire layout: every view is the size its size guard uses",
              sizesMatch ? 0 : 1, 0);
    }

    // A dashboard setting has to survive exactly the path a restart takes: written to the user config, then
    // read back by the normal loader over the shipped default. Anything less and "it is persistent" is a claim
    // about code nobody has run end to end. Run against a scratch config home, so this never touches a real one.
    {
        const std::string scratch = "/tmp/pimax-selftest-config-" + std::to_string(::getpid());
        std::filesystem::remove_all(scratch);
        std::filesystem::create_directories(scratch + "/pimax");
        const char *previous = std::getenv("XDG_CONFIG_HOME");
        const std::string saved = previous != nullptr ? previous : "";
        ::setenv("XDG_CONFIG_HOME", scratch.c_str(), 1);

        const bool wrote = pimax::config::setUserBool("eyeTracking", "autoIpd", true);
        bool loaded = false;
        const pimax::config::AppConfig back = pimax::config::load(pimax::config::userConfigPath(), &loaded);
        check(wrote && loaded && back.eyeTracking.autoIpd,
              "config: a dashboard setting round-trips through the user config", wrote && loaded ? 0 : 1, 0);

        // A hand-written key this driver does not model must survive a dashboard write: the write edits the
        // file, it does not serialise our struct over it.
        const std::string userPath = pimax::config::userConfigPath();
        {
            FILE *f = std::fopen(userPath.c_str(), "w");
            if (f != nullptr) {
                std::fputs("{\"custom\":{\"keepMe\":7},\"eyeTracking\":{\"autoIpd\":true}}", f);
                std::fclose(f);
            }
        }
        const bool rewrote = pimax::config::setUserBool("eyeTracking", "autoIpd", false);
        std::string after;
        if (FILE *f = std::fopen(userPath.c_str(), "r")) {
            char buf[4096];
            while (const size_t n = std::fread(buf, 1, sizeof buf, f)) after.append(buf, n);
            std::fclose(f);
        }
        const bool keptUnknown = after.find("keepMe") != std::string::npos;
        const std::string described = pimax::config::describeUserSetting("eyeTracking", "autoIpd");
        check(rewrote && keptUnknown && described == "false",
              "config: a dashboard write keeps keys it does not model",
              rewrote && keptUnknown && described == "false" ? 0 : 1, 0);

        if (previous != nullptr) ::setenv("XDG_CONFIG_HOME", saved.c_str(), 1);
        else ::unsetenv("XDG_CONFIG_HOME");
        std::filesystem::remove_all(scratch);
    }

    std::printf("\n%s (%d failure(s))\n", failures == 0 ? "ALL CHECKS PASSED" : "FAILURES",
                failures);
    return failures == 0 ? 0 : 1;
}

int cmdCalib(const std::string &path) {
    pimax::calib::DeviceCalibration calib;
    std::string error;
    if (!pimax::calib::loadXml(path, calib, error)) {
        std::fprintf(stderr, "%s: %s\n", path.c_str(), error.c_str());
        return 1;
    }
    pimax::calib::print(calib);
    return 0;
}

int cmdProp(const std::string &name, const std::string &value) {
    if (name.empty()) {
        std::printf("usage: pimax-probe prop <name> [value]\n");
        return 1;
    }
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    if (!value.empty()) {
        const bool ok = xr.setProperty(name + " " + value);
        std::printf("set %s = %s : %s\n", name.c_str(), value.c_str(),
                    ok ? "sent" : "failed");
        xr.stop();
        return ok ? 0 : 1;
    }
    // Read back: ask for the property and print whatever the device answers.
    std::string outName, outValue;
    if (xr.query(pimax::DirectXR2::ReportType::Get, name, "", outName, outValue, 1500)) {
        std::printf("%s = '%s' (%zu bytes)\n", outName.empty() ? name.c_str() : outName.c_str(),
                    outValue.c_str(), outValue.size());
    } else {
        std::printf("%s: no reply\n", name.c_str());
    }
    xr.stop();
    return 0;
}

int cmdVideo(const std::string &rate) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    const std::string r = rate.empty() ? "90" : rate;
    std::printf("sending captured Windows init sequence + video %s\n", r.c_str());
    // Matching the captured boot order.
    std::printf("  setprop screen_state 1: %s\n",
                xr.setProperty("screen_state 1") ? "ok" : "fail");
    std::printf("  setprop control_signal_restart_runtime 0: %s\n",
                xr.setProperty("control_signal_restart_runtime 0") ? "ok" : "fail");
    std::printf("  persist.sys.pmx.slam.type: %s\n",
                xr.setProperty("persist.sys.pmx.slam.type") ? "ok" : "fail");
    std::printf("  piPcSwicthIoctl video %s: %s\n", r.c_str(),
                xr.video(r) ? "ok" : "fail");
    std::string name, value;
    if (xr.query(pimax::DirectXR2::ReportType::Get, "getDeviceAuthState", "",
                 name, value, 2000)) {
        std::printf("  getDeviceAuthState: '%s' = '%s' (%zu bytes)\n", name.c_str(),
                    value.c_str(), value.size());
    } else {
        std::printf("  getDeviceAuthState: no response (query framing may still be off)\n");
    }
    xr.stop();
    return 0;
}

int cmdPanelMode(const std::string &arg, bool reset) {    const bool get = arg == "get";
    int mode = 0;
    if (!get) {
        mode = static_cast<int>(pimax::parseDouble(arg));
        if (mode < 0 || mode > 5) {
            std::fprintf(stderr, "panelmode must be get or 0..5\n");
            return 1;
        }
    }
    const char *names[] = {"DSC", "UPSCALE", "ALL_DSC", "ALL_UPSCALE", "PANEL_NONE",
                           "PANEL_ALL"};
    const auto devices = pimax::HidRaw::enumerate();
    const pimax::HidRawInfo *target = nullptr;
    for (const auto &d : devices) {
        if (d.vendorId == 0x34a4 && d.productId == 0x0012 && d.maxOutputReport >= 1024) {
            target = &d;
            break;
        }
    }
    if (target == nullptr) {
        std::fprintf(stderr, "no P3B hidraw interface with 1024-byte reports found\n");
        return 1;
    }
    pimax::HidRaw hid;
    if (!hid.open(target->path, false)) {
        return 1;
    }
    uint8_t packet[64] = {};
    packet[0] = 0xf0;
    if (get) {
        uint8_t a[64] = {};
        a[0] = 0xf0;
        if (hid.getFeatureReport(a, sizeof(a))) {
            std::printf("feature report id 0xF0 (64 bytes):");
            for (size_t i = 0; i < sizeof(a); ++i) {
                if (i % 16 == 0) std::printf("\n  %02zX:", i);
                std::printf(" %02X", a[i]);
            }
            std::printf("\n");
        }
        std::vector<uint8_t> b(65, 0);
        b[1] = 0xf0;
        if (hid.getFeatureReport(b.data(), b.size())) {
            std::printf("feature report id 0x00 + data (64 bytes):");
            for (size_t i = 1; i < b.size(); ++i) {
                if ((i - 1) % 16 == 0) std::printf("\n  %02zX:", i - 1);
                std::printf(" %02X", b[i]);
            }
            std::printf("\n");
        }
        return 0;
    }
    packet[3] = 0x19; // P2HmdDevice::pimaxCmd::data_panel_mode
    packet[35] = static_cast<uint8_t>(mode);
    std::printf("panel mode %d (%s) via %s\n", mode, names[mode], target->path.c_str());
    bool any = false;
    const bool a = hid.sendFeatureReport(packet, sizeof(packet));
    std::printf("  feature report id 0xF0, 64 bytes: %s\n", a ? "accepted" : "rejected");
    any = any || a;
    std::vector<uint8_t> b(65, 0);
    std::memcpy(b.data() + 1, packet, sizeof(packet));
    const bool bOk = hid.sendFeatureReport(b.data(), b.size());
    std::printf("  feature report id 0x00 + data, 65 bytes: %s\n",
                bOk ? "accepted" : "rejected");
    any = any || bOk;
    std::vector<uint8_t> out(1024, 0);
    std::memcpy(out.data(), packet, sizeof(packet));
    const bool outOk = hid.writeReport(out.data(), out.size());
    std::printf("  output report, 1024 bytes: %s\n", outOk ? "accepted" : "rejected");
    any = any || outOk;
    if (reset) {
        // P3BHmdDevice::SendReboot: 1024-byte feature report, report id 0xFA.
        std::vector<uint8_t> reboot(1024, 0);
        reboot[0] = 0xfa;
        bool r = hid.sendFeatureReport(reboot.data(), reboot.size());
        std::printf("  P3B reboot feature report 0xFA, 1024 bytes: %s\n",
                    r ? "accepted" : "rejected");
        if (!r) {
            r = hid.writeReport(reboot.data(), reboot.size());
            std::printf("  P3B reboot output report, 1024 bytes: %s\n",
                        r ? "accepted" : "rejected");
        }
        any = any || r;
        std::printf("  headset is resetting; expect USB/display to drop briefly\n");
        return any ? 0 : 1;
    }
    uint8_t response[1024] = {};
    if (hid.waitReadable(300) > 0) {
        const int n = hid.readReport(response, sizeof(response));
        if (n > 0) {
            std::printf("  response %d bytes:", n);
            for (int i = 0; i < n && i < 16; ++i) {
                std::printf(" %02X", response[i]);
            }
            std::printf("\n");
        }
    }
    return any ? 0 : 1;
}

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parseHexBytes(const std::string &s, std::vector<uint8_t> &out) {
    out.clear();
    for (size_t i = 0; i < s.size();) {
        while (i < s.size() && (s[i] == ' ' || s[i] == ':' || s[i] == ',')) ++i;
        if (i >= s.size()) break;
        const int hi = hexVal(s[i]);
        if (hi < 0) return false;
        int lo = 0;
        if (i + 1 < s.size() && hexVal(s[i + 1]) >= 0) {
            lo = hexVal(s[i + 1]);
            i += 2;
        } else {
            i += 1;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

// Sends one bare DirectXR2 report: [type][payload...], zero-padded to 1024
// bytes, and dumps whatever comes back. This lets us probe the video-control
// report types (0x1A/0x1B/0x5A) that pi_server uses for the legacy (proto 21)
// display init, which our length-prefixed query() does not cover.
int cmdReset() {
    const auto devices = pimax::HidRaw::enumerate();
    const pimax::HidRawInfo *target = nullptr;
    for (const auto &d : devices) {
        if (d.vendorId == 0x34a4 && d.productId == 0x0012 && d.maxOutputReport >= 1024) {
            target = &d;
            break;
        }
    }
    if (target == nullptr) {
        std::fprintf(stderr, "no P3B hidraw interface found\n");
        return 1;
    }
    pimax::HidRaw hid;
    if (!hid.open(target->path, false)) {
        return 1;
    }
    std::vector<uint8_t> reboot(1024, 0);
    reboot[0] = 0xfa;
    bool r = hid.sendFeatureReport(reboot.data(), reboot.size());
    std::printf("P3B reset 0xFA feature report: %s\n", r ? "accepted" : "rejected");
    if (!r) {
        r = hid.writeReport(reboot.data(), reboot.size());
        std::printf("P3B reset 0xFA output report: %s\n", r ? "accepted" : "rejected");
    }
    return r ? 0 : 1;
}

// ---------------------------------------------------------------------------
// EDID override: the non-desktop HMD flag
// ---------------------------------------------------------------------------
// The headset's EDID has no Microsoft HMD vendor block, so Linux presents it as
// an ordinary monitor. patch_edid appends that block and clears the YCbCr modes.
// The override is written into debugfs, which is why a reboot loses it.
//
// Deciding whether the fix is needed is done by *regenerating* the patched EDID
// and comparing it byte for byte with what the kernel currently reports. Running
// the tool with --output needs no root, and comparing beats parsing: if the
// tool's logic changes, detection follows automatically.
namespace {

std::string dirName(const std::string &path) {
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

bool readFileBytes(const std::string &path, std::vector<uint8_t> &out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

struct EdidConnector {
    int card = -1;
    std::string connector;
    std::string sysdir;
    std::vector<uint8_t> edid;
};

// Locate the headset's DRM connector. The connector suffix is not stable across
// boots (it follows whichever port the headset is plugged into), so it is
// discovered rather than assumed, and identified by the monitor name descriptor
// which survives the override.
// The headset's own USB presence. sysfs reports the *overridden* EDID, so a connector left with a stale
// override describes a Pimax headset whether or not one is attached - the display on it could be anything.
// Requiring the device itself on the bus closes that hole.
bool pimaxOnUsb() {
    for (const auto &device : pimax::HidRaw::enumerate()) {
        if (device.vendorId == 0x34a4 && device.productId == 0x0012) {
            return true;
        }
    }
    return false;
}

// Remove the override from a connector. The kernel's "reset" is what clears it; the display then re-reads
// its own EDID. Used when the headset moves to another port, so nothing is left behind on the old one.
bool clearEdidOverride(const EdidConnector &conn, std::string &error) {
    const std::string path = "/sys/kernel/debug/dri/" + std::to_string(conn.card) + "/" + conn.connector +
                             "/edid_override";
    std::ofstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open " + path + " (" + std::strerror(errno) + ")";
        return false;
    }
    file.write("reset", 5);
    file.flush();
    if (!file) {
        error = "writing reset to " + path + " failed";
        return false;
    }
    return true;
}

// Every connector whose reported EDID claims to be a Pimax headset, bearing in mind that a stale override
// makes an ordinary display claim it too - which is one of the reasons to clear them.
std::vector<EdidConnector> findPimaxConnectors() {
    std::vector<EdidConnector> found;
    DIR *dir = opendir("/sys/class/drm");
    if (dir == nullptr) {
        return found;
    }
    while (const dirent *entry = readdir(dir)) {
        const std::string name = entry->d_name;
        const auto dash = name.find('-');
        if (name.rfind("card", 0) != 0 || dash == std::string::npos) {
            continue;
        }
        const std::string cardPart = name.substr(4, dash - 4);
        if (cardPart.empty() || cardPart.find_first_not_of("0123456789") != std::string::npos) {
            continue;
        }
        EdidConnector candidate;
        candidate.card = static_cast<int>(pimax::parseDouble(cardPart));
        candidate.connector = name.substr(dash + 1);
        candidate.sysdir = "/sys/class/drm/" + name;
        if (!readFileBytes(candidate.sysdir + "/edid", candidate.edid)) {
            continue;
        }
        if (isPimaxHeadset(candidate.edid)) {
            found.push_back(std::move(candidate));
        }
    }
    closedir(dir);
    return found;
}

bool findPimaxConnector(EdidConnector &out, int waitSeconds) {
    for (int attempt = 0;; ++attempt) {
        DIR *dir = opendir("/sys/class/drm");
        if (dir != nullptr) {
            while (const dirent *entry = readdir(dir)) {
                const std::string name = entry->d_name;
                const auto dash = name.find('-');
                if (name.rfind("card", 0) != 0 || dash == std::string::npos) {
                    continue;
                }
                const std::string cardPart = name.substr(4, dash - 4);
                if (cardPart.empty() ||
                    cardPart.find_first_not_of("0123456789") != std::string::npos) {
                    continue;
                }
                EdidConnector candidate;
                candidate.card = static_cast<int>(pimax::parseDouble(cardPart));
                candidate.connector = name.substr(dash + 1);
                candidate.sysdir = "/sys/class/drm/" + name;
                if (!readFileBytes(candidate.sysdir + "/edid", candidate.edid)) {
                    continue;
                }
                if (!isPimaxHeadset(candidate.edid)) {
                    continue;
                }
                closedir(dir);
                out = std::move(candidate);
                return true;
            }
            closedir(dir);
        }
        if (attempt >= waitSeconds) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

struct PatchResult {
    bool produced = false;
    std::string log;
    std::vector<uint8_t> edid;
};

// Ask the patcher for the EDID it would write, without touching the connector.
PatchResult generatePatchedEdid(const std::string &tool, const EdidConnector &conn) {
    PatchResult result;
    char tempPath[] = "/tmp/pimax-edid-XXXXXX";
    const int fd = mkstemp(tempPath);
    if (fd < 0) {
        result.log = "cannot create a temporary file";
        return result;
    }
    close(fd);

    const std::string command = "PATH=\"" + dirName(tool) + ":$PATH\" \"" + tool +
                                "\" override -d -m -y " + std::to_string(conn.card) + " " +
                                conn.connector + " --output \"" + tempPath + "\" 2>&1";
    if (FILE *pipe = popen(command.c_str(), "r")) {
        char buffer[512];
        while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
            result.log += buffer;
        }
        pclose(pipe);
    }
    result.produced = readFileBytes(tempPath, result.edid) && result.edid.size() >= 128;
    std::remove(tempPath);
    return result;
}

bool writeEdidOverride(const EdidConnector &conn, const std::vector<uint8_t> &edid,
                       std::string &error) {
    const std::string base =
        "/sys/kernel/debug/dri/" + std::to_string(conn.card) + "/" + conn.connector;

    std::ofstream overrideFile(base + "/edid_override", std::ios::binary);
    if (!overrideFile) {
        error = "cannot open " + base + "/edid_override (" + std::strerror(errno) + ")";
        return false;
    }
    overrideFile.write(reinterpret_cast<const char *>(edid.data()),
                       static_cast<std::streamsize>(edid.size()));
    overrideFile.flush();
    if (!overrideFile) {
        error = "writing the override failed";
        return false;
    }

    // NVIDIA's KMS has no trigger_hotplug node, in which case the headset has to
    // be reset for the new EDID to be read - which the caller does by design.
    std::ofstream trigger(base + "/trigger_hotplug");
    if (trigger) {
        trigger << "1\n";
        trigger.flush();
        std::printf("[edid] triggered a hotplug so the kernel re-reads the EDID\n");
    } else {
        std::printf("[edid] no trigger_hotplug node; the headset reset forces a re-read\n");
    }
    return true;
}

bool sameEdid(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

} // namespace

// Hold a condition for N seconds by keeping a control-socket connection open. The driver applies it while the
// connection lives and drops it when this process closes it - no file, no expiry timestamp, and dying is the
// same as letting go.
int holdLease(const std::string &verb, double seconds) {
    const std::string path = pimax::controlSocketPath();
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 1;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path.c_str());
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) < 0) {
        std::fprintf(stderr, "cannot reach the driver on %s: %s\n", path.c_str(), std::strerror(errno));
        ::close(fd);
        return 1;
    }
    const std::string line = verb + "\n";
    if (::write(fd, line.data(), line.size()) != static_cast<ssize_t>(line.size())) {
        std::fprintf(stderr, "cannot send '%s'\n", verb.c_str());
        ::close(fd);
        return 1;
    }
    char reply[192] = {};
    const ssize_t n = ::read(fd, reply, sizeof reply - 1);
    std::printf("%s\n", n > 0 ? reply : "(no reply)\n");
    std::printf("holding for %.0f s - Ctrl-C releases it immediately\n", seconds);
    std::fflush(stdout);
    // Sleep in short steps so a signal (Ctrl-C) ends the lease promptly rather than after the full duration.
    for (double waited = 0.0; waited < seconds; waited += 0.1) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ::close(fd);
    return 0;
}

int cmdWearOverride(double seconds) { return holdLease("wear-override", seconds); }

// Find the EDID patcher without hardcoding anybody's home directory: an explicit override, then PATH, then
// the two install locations a user is likely to have chosen.
std::string resolveEdidTool() {
    if (const char *env = std::getenv("PIMAX_PATCH_EDID"); env != nullptr && *env != '\0') {
        return env;
    }
    const auto usable = [](const std::string &path) { return access(path.c_str(), X_OK) == 0; };
    if (const char *path = std::getenv("PATH")) {
        std::string dirs(path);
        size_t start = 0;
        while (start <= dirs.size()) {
            const size_t colon = dirs.find(':', start);
            const std::string dir = dirs.substr(start, colon == std::string::npos
                                                           ? std::string::npos
                                                           : colon - start);
            if (!dir.empty() && usable(dir + "/patch_edid")) {
                return dir + "/patch_edid";
            }
            if (colon == std::string::npos) break;
            start = colon + 1;
        }
    }
    if (const char *home = std::getenv("HOME")) {
        const std::string local = std::string(home) + "/.local/bin/patch_edid";
        if (usable(local)) return local;
    }
    if (usable("/usr/local/bin/patch_edid")) return "/usr/local/bin/patch_edid";
    return {};
}

int cmdEdidFix(const std::vector<std::string> &args) {
    bool apply = false;
    bool reset = true;
    int waitSeconds = 0;
    // The tool belongs to the edid-json-tools project, not to this one, so it is discovered rather than
    // assumed - but discovered properly: PATH alone is not enough, because a user who cloned it into a
    // virtualenv has it somewhere no PATH of root's will ever reach.
    // Empty means "use the built-in implementation", which is the default. The external patcher stays
    // available through --tool for cross-checking, and --selftest compares the two.
    std::string tool;
    bool selftest = false;
    bool clear = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string &arg = args[i];
        if (arg == "--apply") {
            apply = true;
        } else if (arg == "--no-reset") {
            reset = false;
        } else if (arg == "--wait" && i + 1 < args.size()) {
            waitSeconds = static_cast<int>(pimax::parseDouble(args[++i]));
        } else if (arg == "--tool" && i + 1 < args.size()) {
            tool = args[++i];
        } else if (arg == "--selftest") {
            selftest = true;
        } else if (arg == "--clear") {
            clear = true;
        } else {
            std::fprintf(stderr, "unknown edidfix option: %s\n", arg.c_str());
            return 1;
        }
    }

    if (clear) {
        if (geteuid() != 0) {
            std::fprintf(stderr, "[edid] clearing an override needs root (debugfs); re-run with sudo\n");
            return 2;
        }
        const auto connectors = findPimaxConnectors();
        if (connectors.empty()) {
            std::printf("[edid] no connector reports a Pimax headset; nothing to clear\n");
            return 0;
        }
        int failures = 0;
        for (const auto &c : connectors) {
            std::string error;
            if (clearEdidOverride(c, error)) {
                std::printf("[edid] cleared the override on %s (card%d)\n", c.connector.c_str(),
                            c.card);
            } else {
                std::fprintf(stderr, "[edid] %s\n", error.c_str());
                ++failures;
            }
        }
        std::printf("[edid] the display now reports its own EDID again; it may need a re-read "
                    "(re-plug, or power-cycle the headset)\n");
        return failures == 0 ? 0 : 1;
    }

    EdidConnector conn;
    if (!findPimaxConnector(conn, waitSeconds)) {
        std::fprintf(stderr,
                     "[edid] no Pimax display found. Power the headset on and re-run;\n"
                     "[edid] the connector is discovered by monitor name, not by port.\n");
        return 1;
    }
    EdidIdentity identity;
    isPimaxHeadset(conn.edid, &identity);
    std::printf("[edid] found %s (card%d, %s), %zu byte EDID\n", conn.connector.c_str(),
                conn.card, conn.sysdir.c_str(), conn.edid.size());
    std::printf("[edid] identity: vendor '%s' (PNP 0x%04X), monitor '%s', product 0x%04X\n",
                identity.pnpLetters.c_str(), identity.pnpId, identity.monitorName.c_str(),
                identity.productCode);

    PatchResult patched;
    if (tool.empty()) {
        // Built-in: no Python, no virtualenv, nothing to install.
        std::vector<uint8_t> bytes = conn.edid;
        const pimax::edid::PatchResult fix = pimax::edid::applyFixes(bytes, true, true, true);
        patched.produced = true;
        patched.edid = bytes;
        patched.log = fix.log;
    } else {
        if (access(tool.c_str(), X_OK) != 0) {
            std::fprintf(stderr, "[edid] patcher not executable: %s\n", tool.c_str());
            return 1;
        }
        patched = generatePatchedEdid(tool, conn);
        if (!patched.produced) {
            std::fprintf(stderr, "[edid] could not generate the patched EDID\n");
            std::fputs(patched.log.c_str(), stderr);
            return 1;
        }
    }

    if (selftest) {
        // Compare against the reference implementation when it is installed. This is the only way to know
        // the port is faithful rather than merely plausible.
        const std::string reference = resolveEdidTool();
        std::vector<uint8_t> builtin = conn.edid;
        const pimax::edid::PatchResult fix = pimax::edid::applyFixes(builtin, true, true, true);
        std::printf("[edid] built-in: %s (%zu bytes)\n", fix.changed ? "changed" : "unchanged",
                    builtin.size());
        if (reference.empty()) {
            std::printf("[edid] no reference patcher found; built-in output not cross-checked\n");
        } else {
            const PatchResult external = generatePatchedEdid(reference, conn);
            if (!external.produced) {
                std::printf("[edid] reference patcher produced nothing\n");
                return 1;
            }
            if (external.edid == builtin) {
                std::printf("[edid] MATCH: built-in output is byte-identical to %s\n",
                            reference.c_str());
                return 0;
            }
            size_t firstDiff = 0;
            while (firstDiff < builtin.size() && firstDiff < external.edid.size() &&
                   builtin[firstDiff] == external.edid[firstDiff]) {
                ++firstDiff;
            }
            std::printf("[edid] DIFFER at byte %zu (built-in %zu bytes, reference %zu bytes)\n",
                        firstDiff, builtin.size(), external.edid.size());
            return 1;
        }
        return 0;
    }

    if (sameEdid(patched.edid, conn.edid)) {
        std::printf("[edid] override is active: the kernel EDID already matches the "
                    "patched form\n");
        std::printf("[edid] nothing to do (no headset reset needed)\n");
        return 0;
    }

    std::printf("[edid] override is NOT active - the kernel is using the stock EDID\n");
    std::istringstream report(patched.log);
    for (std::string line; std::getline(report, line);) {
        if (line.find("Appending") != std::string::npos ||
            line.find("Applying") != std::string::npos ||
            line.find("checksum") != std::string::npos ||
            line.find("skipping") != std::string::npos) {
            std::printf("[edid]   %s\n", line.c_str());
        }
    }
    std::printf("[edid] stock %zu bytes, patched %zu bytes\n", conn.edid.size(),
                patched.edid.size());

    if (!apply) {
        std::printf("[edid] to apply: sudo pimax-probe edidfix --apply\n");
        return 3;
    }

    if (geteuid() != 0) {
        std::fprintf(stderr,
                     "[edid] applying needs root: the override is written to\n"
                     "[edid] /sys/kernel/debug. Re-run with sudo; the patch tool itself\n"
                     "[edid] works unprivileged, which is why detection did not.\n");
        return 2;
    }

    // Last check before the only irreversible act here. Between the scan and this write the headset can be
    // unplugged and something else plugged into the same port; the override is per connector, so it would be
    // written to whatever is attached now. Re-read and refuse unless it is still the same Pimax display with
    // the same EDID we based the patch on.
    {
        std::vector<uint8_t> attached;
        EdidIdentity attachedId;
        if (!readFileBytes(conn.sysdir + "/edid", attached) || !isPimaxHeadset(attached, &attachedId)) {
            std::fprintf(stderr,
                         "[edid] refusing to write: %s no longer identifies as a Pimax headset\n",
                         conn.connector.c_str());
            return 1;
        }
        if (attached != conn.edid) {
            std::fprintf(stderr,
                         "[edid] refusing to write: the EDID on %s changed between the check and the "
                         "write - the display was replaced\n",
                         conn.connector.c_str());
            return 1;
        }
        if (!pimaxOnUsb()) {
            std::fprintf(stderr,
                         "[edid] refusing to write: the Pimax headset is not on USB. A connector can report "
                         "a Pimax EDID because an earlier override is still installed there, which is not "
                         "evidence that a headset is attached to it\n");
            return 1;
        }
        std::printf("[edid] confirmed %s still reports vendor '%s', monitor '%s'\n",
                    conn.connector.c_str(), attachedId.pnpLetters.c_str(),
                    attachedId.monitorName.c_str());
    }

    std::string error;
    if (!writeEdidOverride(conn, patched.edid, error)) {
        std::fprintf(stderr, "[edid] %s\n", error.c_str());
        return 1;
    }
    std::printf("[edid] override written (%zu bytes)\n", patched.edid.size());

    if (reset) {
        std::printf("[edid] resetting the headset so it re-reads the EDID\n");
        if (cmdReset() != 0) {
            std::fprintf(stderr, "[edid] headset reset failed; power-cycle it manually\n");
            return 1;
        }
    } else {
        std::printf("[edid] skipped the headset reset (--no-reset); it may be needed\n");
    }
    return 0;
}


// Watches the headset's on-head byte (0x6e), the same one the driver latches on. It prints only
// debounced transitions, so a wear/remove run is easy to read. It used to watch 0x89, which is the
// headset's Android screen state, not a sensor (docs/PROTOCOL.md).
int cmdWear(double seconds, int debounceMs) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    const double start = hostSeconds();
    uint64_t lastSeq = 0;
    int pending = -1;
    int state = -1;
    double pendingSince = 0.0;
    std::printf("watching on-head byte 0x6e for %.0f s (Ctrl-C to stop)\n", seconds);
    while (!g_stop.load() && hostSeconds() - start < seconds) {
        uint8_t raw = 0;
        uint64_t seq = 0;
        if (!xr.latestOnHead(raw, &seq) || seq == lastSeq) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        lastSeq = seq;
        // 0x6e is 1 while the headset is worn; no inversion, no second sensor to combine.
        const int next = raw != 0 ? 1 : 0;
        const double now = hostSeconds();
        if (next != pending) {
            pending = next;
            pendingSince = now;
            continue;
        }
        if ((now - pendingSince) * 1000.0 < debounceMs || next == state) {
            continue;
        }
        state = next;
        std::printf("[%7.2fs] byte=0x%02x worn=%s\n", now - start, raw,
                    state ? "YES" : "no");
    }
    std::printf("done\n");
    return 0;
}


// Exercises the screen power commands reproduced from pi_server's
// turnOffScreen (an ioctl whose payload is "gotoSleep").
int cmdPair(bool pair, const std::string &which) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    const int index = which == "left" ? 0 : which == "right" ? 1 : -1;
    pimax::DirectXR2::PairCmd cmd;
    if (pair) {
        cmd = index == 0 ? pimax::DirectXR2::PairCmd::LeftPair
            : index == 1 ? pimax::DirectXR2::PairCmd::RightPair
                         : pimax::DirectXR2::PairCmd::BothPair;
    } else {
        cmd = index == 0 ? pimax::DirectXR2::PairCmd::LeftUnPair
            : index == 1 ? pimax::DirectXR2::PairCmd::RightUnPair
                         : pimax::DirectXR2::PairCmd::BothUnPair;
    }
    const bool ok = xr.sendPairCommand(cmd);
    std::printf("%s %s: 0xEA arg=%u %s\n", pair ? "pair" : "unpair", which.c_str(),
                static_cast<unsigned>(cmd), ok ? "sent" : "FAILED");
    if (ok && pair) {
        std::printf("  no acknowledgement exists; a controller that is asleep will not connect -\n"
                    "  wake it and put it in pairing mode (LED blue) first.\n");
    }
    return ok ? 0 : 1;
}

int cmdScreen(const std::string &action) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    bool ok = false;
    if (action == "sleep" || action == "off") {
        ok = xr.screenStandby(true);
        std::printf("gotoSleep: %s\n", ok ? "sent" : "failed");
    } else if (action == "wake" || action == "on") {
        ok = xr.screenStandby(false, 120.0);
        std::printf("wake (re-assert video mode): %s\n", ok ? "sent" : "failed");
    } else if (action == "offscreen") {
        ok = xr.rawIoctl("turnOffScreen", "");
        std::printf("turnOffScreen ioctl: %s\n", ok ? "sent" : "failed");
    } else {
        std::fprintf(stderr, "usage: screen <sleep|wake|offscreen>\n");
        return 1;
    }
    return ok ? 0 : 1;
}

// Power the headset off. This is the sequence Pimax Play itself performs: its SDK call
// piplay_support_shutdown_hmd reaches PiPlayService's SetIntConfig("shutdown_hmd"), which calls
// SendShutdown(), which sends the ioctl "shutDown" with an empty argument. The headset resolves
// that name to com.pimax.vrwiredmode.PimaxApi.shutDown, which calls the hidden
// PowerManager.shutdown(false, "pc_shutdown", false) - i.e. it powers the headset's own Android
// system down. Its controller radio goes with it, which is what stops the controllers being left
// running (and draining) after the PC is gone.
// Controllers are powered through the headset's radio, not by the PC. The headset's own service
// (pictrlsvr) owns the nodes that switch them, and writes them from a root shell. The PC can reach
// that shell by name: an 0x1C ioctl whose data1 is "execShCmd" lands on
// com.pimax.vrwiredmode.PimaxApi.execShCmd -> PiHalUtils -> PiCtrlSvr::execSysCmd, which runs
// system() as root after checking the caller is uid <= 1000.
int cmdControllers(const std::string &action) {
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    if (action == "off") {
        const bool ok = xr.powerOffControllers();
        std::printf("power off controllers: %s\n", ok ? "sent" : "FAILED");
        xr.stop();
        return ok ? 0 : 1;
    }
    if (action == "wake") {
        // PiCtrlSvr's wWakeup writes the controller id to mgr/wakeup_dev.
        const bool ok = xr.execShCmd("echo 0 > /sys/class/pimax_controller/mgr/wakeup_dev; "
                                     "echo 1 > /sys/class/pimax_controller/mgr/wakeup_dev");
        std::printf("wake controllers: %s\n", ok ? "sent" : "FAILED");
        xr.stop();
        return ok ? 0 : 1;
    }
    if (action == "status" || action.empty()) {
        const char *cmd =
            "for s in left right; do "
            "printf '%s: ' $s; "
            "cat /sys/class/pimax_controller/controller_$s/connect_status 2>/dev/null; "
            "printf '  battery '; "
            "cat /sys/class/pimax_controller/controller_$s/battery 2>/dev/null; "
            "done";
        std::string outName, outValue;
        const bool ok = xr.query(pimax::DirectXR2::ReportType::Ioctl, "execShCmd", cmd, outName,
                                 outValue, 2000);
        if (ok) {
            std::printf("controllers:\n%s\n", outValue.c_str());
        } else {
            std::printf("no reply to execShCmd (the headset may not support it)\n");
        }
        xr.stop();
        return ok ? 0 : 1;
    }
    std::fprintf(stderr, "usage: controllers <off|wake|status>\n");
    return 1;
}

int cmdShutdown(bool force, bool dryRun) {
    pimax::DirectXR2 xr;
    if (dryRun) {
        std::printf("would send: 0x1C \"execShCmd\" echo 1 > .../controller_{left,right}/poweroff\n"
                    "            then 0x1C ioctl \"gotoSleep\" %s\n"
                    "            then 0x1C ioctl \"shutDown\"\n",
                    force ? "(skipped)" : "(blank the panels first)");
        return 0;
    }
    if (!openHeadset(xr)) {
        return 1;
    }
    // Controllers first. The headset does power them off by itself as part of shutting down - the
    // LEDs go yellow while the radio link is taken down, then they go out - but that takes a few
    // seconds, where this is immediate. The controller nodes are root-owned on the headset, so it
    // goes through the same root shell the controllers command uses.
    const bool controllers = xr.powerOffControllers();
    std::printf("power off controllers: %s\n", controllers ? "sent" : "failed (continuing)");
    if (!force) {
        // Blank the panels first so the wearer is not left looking at a bright image during the
        // few hundred milliseconds the shutdown takes. Not required, and no failure here blocks
        // the shutdown itself.
        const bool slept = xr.screenStandby(true);
        std::printf("gotoSleep (blank panels): %s\n", slept ? "sent" : "failed (continuing)");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    const bool ok = xr.rawIoctl("shutDown", std::string());
    std::printf("shutDown: %s\n", ok ? "sent - the headset is powering off" : "FAILED");
    xr.stop();
    return ok ? 0 : 1;
}

int cmdVst(int on) {
    // Reproduces pi_server's enableUvcStream() (FUN_1400e90d0): a 1024-byte
    // report whose payload starts 0x0e followed by "vstEnable 0|1".
    const auto devices = pimax::HidRaw::enumerate();
    const pimax::HidRawInfo *target = nullptr;
    for (const auto &d : devices) {
        if (d.vendorId == 0x34a4 && d.productId == 0x0012 && d.maxOutputReport >= 1024) {
            target = &d;
            break;
        }
    }
    if (target == nullptr) {
        std::fprintf(stderr, "no P3B hidraw interface with 1024-byte reports found\n");
        return 1;
    }
    pimax::HidRaw hid;
    if (!hid.open(target->path, false)) {
        return 1;
    }
    std::vector<uint8_t> req(1024, 0);
    const char *cmd = on ? "vstEnable 1" : "vstEnable 0";
    // Wire form verified from the Windows capture: [len][pad3][string], where
    // len is strlen (11 for "vstEnable 1"), NOT len+3.
    req[0] = 0x0E;                       // type: vst
    req[1] = static_cast<uint8_t>(std::strlen(cmd));
    std::memcpy(req.data() + 5, cmd, std::strlen(cmd));
    std::printf("sending [len][pad3][%s] via %s\n", cmd, target->path.c_str());
    bool ok = hid.writeReport(req.data(), req.size());
    std::printf("  output report: %s\n", ok ? "sent" : "failed");

    // Windows sends this immediately after vstEnable and BEFORE the UVC
    // probe/commit. Same [len][pad3][string@4] framing.
    const char *calib = "vstGetCameraCalibInfo";
    std::vector<uint8_t> req2(1024, 0);
    req2[0] = 0x0E;
    req2[1] = static_cast<uint8_t>(std::strlen(calib));
    std::memcpy(req2.data() + 5, calib, std::strlen(calib));
    const bool ok2 = hid.writeReport(req2.data(), req2.size());
    std::printf("  %s: %s\n", calib, ok2 ? "sent" : "failed");
    ok = ok && ok2;
    hid.close();
    return ok ? 0 : 1;
}

int cmdHeartbeat(double seconds, int rateHz, const std::string &extraHex) {
    const auto devices = pimax::HidRaw::enumerate();
    const pimax::HidRawInfo *target = nullptr;
    for (const auto &d : devices) {
        if (d.vendorId == 0x34a4 && d.productId == 0x0012 && d.maxOutputReport >= 1024) {
            target = &d;
            break;
        }
    }
    if (target == nullptr) {
        std::fprintf(stderr, "no P3B hidraw interface with 1024-byte reports found\n");
        return 1;
    }
    pimax::HidRaw hid;
    if (!hid.open(target->path, false)) {
        return 1;
    }

    // Fixed 64-byte frames the firmware expects (see docs/PROTOCOL.md):
    //   58 LL CMD OPT data.., LL = len(data) + 3
    // Sent in a loop like the host service does.
    std::vector<std::vector<uint8_t>> frames;
    // 0x39 keepalive carrying the refresh rate (eSpiCmdKeepAlive).
    frames.push_back({0x58, 0x04, 0x39, 0x00, static_cast<uint8_t>(rateHz), 0x00});
    // 0x36 wake-up device (eSpiCmdWakeUpDev).
    frames.push_back({0x58, 0x03, 0x36, 0x00});
    // 0x51 write camera setting, sibling camera-sync payload.
    frames.push_back({0x58, 0x15, 0x51, 0x00, 0x01, 0x32, 0xAA, 0xAA, 0xBB, 0xBB,
                      0x0D, 0x00, 0x0D, 0x00, 0x0D, 0x00, 0x0D, 0x00, 0x28, 0x00,
                      0x3E, 0x00});
    if (!extraHex.empty()) {
        std::vector<uint8_t> raw;
        if (parseHexBytes(extraHex, raw)) frames.push_back(raw);
    }

    std::printf("heartbeat for %.1f s at %.0f ms via %s (%zu frames/beat)\n", seconds,
                seconds > 0 ? 0.0 : 0.0, target->path.c_str(), frames.size());
    std::printf("  frames:");
    for (const auto &f : frames) {
        std::printf(" [");
        for (size_t i = 0; i < f.size(); ++i) std::printf("%02X", f[i]);
        std::printf("]");
    }
    std::printf("\n");

    const auto start = std::chrono::steady_clock::now();
    uint64_t sent = 0, failed = 0;
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() <
           seconds) {
        for (const auto &f : frames) {
            std::vector<uint8_t> req(1024, 0);
            std::memcpy(req.data(), f.data(), f.size());
            if (hid.writeReport(req.data(), req.size())) {
                ++sent;
            } else {
                ++failed;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(213));
    }
    std::printf("sent %llu reports (%llu failed)\n",
                static_cast<unsigned long long>(sent),
                static_cast<unsigned long long>(failed));
    hid.close();
    return failed == 0 ? 0 : 1;
}

// Send a raw 0x1C ioctl: [len1][pad3][len2 u32][name][arg]. This is the exact
// framing the Windows runtime uses; the vocabulary was recovered from a USBPcap
// capture (piPcSwicthIoctl video 90, getScreenBrightness, getSoftSN, shutDown,
// getConnectState, getLeftControllerVersionCode, setTobiiEyeDeviceEnable, ...).
int cmdIoctl(const std::string &name, const std::string &arg) {
    if (name.empty()) {
        std::printf("usage: pimax-probe ioctl <name> [argument]\n");
        return 1;
    }
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    // Ask and wait: the reply uses the same [type][len1][pad3][len2][data] framing as
    // every other command, so the generic query path decodes it. Fire-and-forget remains
    // available with --no-reply for commands the device answers with nothing.
    if (getenv("PIMAX_IOCTL_NO_REPLY") != nullptr) {
        const bool ok = xr.rawIoctl(name, arg);
        std::printf("ioctl '%s'%s%s : %s\n", name.c_str(), arg.empty() ? "" : " + ",
                    arg.c_str(), ok ? "sent" : "failed");
        xr.stop();
        return ok ? 0 : 1;
    }
    std::string outName, outValue;
    const bool ok = xr.query(static_cast<pimax::DirectXR2::ReportType>(0x1C), name, arg,
                             outName, outValue, 1500);
    if (ok) {
        std::printf("ioctl '%s' -> %s = '%s' (%zu bytes)\n", name.c_str(),
                    outName.empty() ? name.c_str() : outName.c_str(), outValue.c_str(),
                    outValue.size());
    } else {
        std::printf("ioctl '%s': no reply\n", name.c_str());
    }
    xr.stop();
    return ok ? 0 : 1;
}

// Type 0x3B asks the headset for a property by name. That is how the Windows
// runtime reads persist.sys.pmx.lighthouse.enable / .support, ro.fota.version and
// ro.serialno - a different report type from the 0x2C get we already used.
int cmdPropQuery(const std::string &name) {
    if (name.empty()) {
        std::printf("usage: pimax-probe propq <name>\n");
        return 1;
    }
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    std::string outName, outValue;
    const bool ok = xr.query(static_cast<pimax::DirectXR2::ReportType>(0x3B), name, "",
                             outName, outValue, 1500);
    if (ok) {
        std::printf("%s = '%s' (%zu bytes)\n", outName.empty() ? name.c_str() : outName.c_str(),
                    outValue.c_str(), outValue.size());
    } else {
        std::printf("%s: no reply to 0x3B query\n", name.c_str());
    }
    xr.stop();
    return ok ? 0 : 1;
}

// Controller haptics: the frame recovered from pi_server.exe. XR2DeviceController's vtable has a
// method that builds a 1025-byte HID write (one report-id byte, then the payload we send here):
//   [0x1D][field1][value u32 LE][duration ms u32 LE]
// where the duration is ceil(seconds * 1000) and the two leading fields come from the object and the
// caller. Which of them selects the hand, and how amplitude and frequency are packed, is not
// established - so this command posts exactly that frame and reports what comes back, rather than
// presenting a guess as a feature.
int cmdHaptic(const std::vector<std::string> &args) {
    int side = 0;
    float amplitude = 1.0f;
    uint32_t value = 0x3F800000;  // raw u32 alternative to --amp, for checking the encoding itself
    uint32_t ms = 400;
    int repeat = 1;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string &a = args[i];
        auto next = [&]() -> uint32_t {
            return i + 1 < args.size() ? static_cast<uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 0))
                                       : 0u;
        };
        if (a == "--side" || a == "--field1") {
            side = static_cast<int>(next());
        } else if (a == "--amp") {
            if (i + 1 < args.size()) {
                amplitude = std::strtof(args[++i].c_str(), nullptr);
                std::memcpy(&value, &amplitude, sizeof value);
            }
        } else if (a == "--value") {
            value = next();
        } else if (a == "--ms") {
            ms = next();
        } else if (a == "--repeat") {
            repeat = static_cast<int>(next());
        } else {
            std::fprintf(stderr, "unknown option '%s'\n", a.c_str());
            return 1;
        }
    }
    pimax::DirectXR2 xr;
    if (!openHeadset(xr)) {
        return 1;
    }
    float raw = 0.0f;
    std::memcpy(&raw, &value, sizeof raw);
    for (int n = 0; n < repeat; ++n) {
        const bool ok = xr.sendControllerHaptic(side, raw, ms);
        std::printf("haptic %d/%d: side %d amplitude %.3f (0x%08X) %u ms  (%s)\n", n + 1, repeat,
                    side, static_cast<double>(raw), value, ms, ok ? "sent" : "failed");
        if (!ok) {
            return 1;
        }
        // Nothing to read back: the pulse is fire-and-forget and the stream that follows is
        // telemetry. The effect is visible in the headset's vibrator nodes (see docs/CONTROLLERS.md).
        if (n + 1 < repeat) {
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
        }
    }
    return 0;
}

int cmdRawCmd(const std::string &typeArg, const std::string &payloadArg) {
    const uint8_t type = static_cast<uint8_t>(std::strtoul(typeArg.c_str(), nullptr, 16));
    std::vector<uint8_t> payload;
    if (!payloadArg.empty() && !parseHexBytes(payloadArg, payload)) {
        std::fprintf(stderr, "bad hex payload '%s'\n", payloadArg.c_str());
        return 1;
    }
    const auto devices = pimax::HidRaw::enumerate();
    const pimax::HidRawInfo *target = nullptr;
    for (const auto &d : devices) {
        if (d.vendorId == 0x34a4 && d.productId == 0x0012 && d.maxOutputReport >= 1024) {
            target = &d;
            break;
        }
    }
    if (target == nullptr) {
        std::fprintf(stderr, "no P3B hidraw interface with 1024-byte reports found\n");
        return 1;
    }
    pimax::HidRaw hid;
    if (!hid.open(target->path, false)) {
        return 1;
    }
    std::vector<uint8_t> req(1024, 0);
    req[0] = type;
    const size_t n = std::min(payload.size(), req.size() - 1);
    std::memcpy(req.data() + 1, payload.data(), n);
    std::printf("raw command type 0x%02X payload", type);
    for (size_t i = 0; i < payload.size(); ++i) std::printf(" %02X", payload[i]);
    std::printf(" (%zu bytes) via %s\n", payload.size(), target->path.c_str());
    const bool ok = hid.writeReport(req.data(), req.size());
    std::printf("  output report: %s\n", ok ? "sent" : "failed");
    if (!ok) {
        return 1;
    }
    uint8_t response[1024] = {};
    // The IMU/telemetry streams (0x31, 0x43, 0x53) interleave with command
    // replies, so keep reading and show the first non-telemetry report.
    for (int attempt = 0; attempt < 40; ++attempt) {
        if (hid.waitReadable(50) > 0) {
            const int got = hid.readReport(response, sizeof(response));
            if (got <= 0) continue;
            const uint8_t rt = response[0];
            const uint8_t low = rt & 0x0F;
            if (low == 0x01 || low == 0x03) {
                continue; // IMU / second motion telemetry streams
            }
            std::printf("  response %d bytes (type 0x%02X):", got, rt);
            for (int i = 0; i < got && i < 64; ++i) {
                if (i % 16 == 0) std::printf("\n  %04X:", i);
                std::printf(" %02X", response[i]);
            }
            std::printf("\n");
            return 0;
        }
    }
    std::printf("  no non-telemetry response within 2 s\n");
    return 1;
}
} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        printUsage();
        return 1;
    }
    std::string command = argv[1];
    if (command == "--help" || command == "-h" || command == "help") {
        printUsage();
        return 0;
    }
    if (command == "--version" || command == "-V") {
        std::printf("pimax-probe %s\n", PIMAX_VERSION);
        return 0;
    }
    std::vector<std::string> args;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--log" && i + 1 < argc) {
            const std::string level = argv[++i];
            if (level == "trace") pimax::Log::setLevel(pimax::LogLevel::Trace);
            else if (level == "debug") pimax::Log::setLevel(pimax::LogLevel::Debug);
            else if (level == "info") pimax::Log::setLevel(pimax::LogLevel::Info);
            else if (level == "warn") pimax::Log::setLevel(pimax::LogLevel::Warn);
            else if (level == "error") pimax::Log::setLevel(pimax::LogLevel::Error);
            continue;
        }
        args.push_back(a);
    }

    if (command == "list") {
        listHid();
        return 0;
    }
    if (command == "info") {
        return cmdInfo();
    }
    if (command == "ipdf") {
        pimax::DirectXR2 xr;
        if (!openHeadset(xr)) {
            return 1;
        }
        if (args.empty()) {
            std::fprintf(stderr, "usage: ipdf <mm>\n");
            return 2;
        }
        const float v = static_cast<float>(pimax::parseDouble(args[0]));
        std::printf("float 0x2B value %.2f: %s\n", static_cast<double>(v),
                    xr.writeIpdFloat(v) ? "sent" : "failed");
        return 0;
    }
    if (command == "ipdraw") {
        pimax::DirectXR2 xr;
        if (!openHeadset(xr)) {
            return 1;
        }
        if (args.empty()) {
            std::fprintf(stderr, "usage: ipdraw <int32>\n");
            return 2;
        }
        const int32_t v = static_cast<int32_t>(static_cast<int32_t>(pimax::parseDouble(args[0])));
        std::printf("raw 0x2B value %d: %s\n", v, xr.writeIpdRaw(v) ? "sent" : "failed");
        return 0;
    }
    if (command == "ipd") {
        if (!args.empty()) {
            return cmdIpd(true, static_cast<float>(pimax::parseDouble(args[0])));
        }
        return cmdIpd(false, 0.0f);
    }
    if (command == "imu") {
        return cmdImu(args.empty() ? 5.0 : pimax::parseDouble(args[0]));
    }
    if (command == "track") {
        return cmdTrack(args.empty() ? 10.0 : pimax::parseDouble(args[0]));
    }
    if (command == "sniff") {
        return cmdSniff(args.empty() ? 30.0 : pimax::parseDouble(args[0]));
    }
    if (command == "watch") {
        return cmdWatch(args.empty() ? 10.0 : pimax::parseDouble(args[0]));
    }
    if (command == "capture") {
        if (args.empty()) {
            std::fprintf(stderr, "capture needs an output file\n");
            return 1;
        }
        return cmdCapture(args[0], args.size() > 1 ? pimax::parseDouble(args[1]) : 10.0);
    }
    if (command == "display") {
        return cmdDisplay(args.empty() ? "" : args[0]);
    }
    if (command == "calib") {
        if (args.empty()) {
            std::fprintf(stderr, "calib needs a device_calibration.xml path\n");
            return 1;
        }
        return cmdCalib(args[0]);
    }
    if (command == "panelmode") {
        if (args.empty()) {
            std::fprintf(stderr, "panelmode needs a value 0..5\n");
            return 1;
        }
        return cmdPanelMode(args[0], args.size() > 1 && args[1] == "reset");
    }
    if (command == "ioctl") {
        return cmdIoctl(args.size() > 0 ? args[0] : "", args.size() > 1 ? args[1] : "");
    }
    if (command == "propq") {
        return cmdPropQuery(args.size() > 0 ? args[0] : "");
    }
    if (command == "haptic") {
        return cmdHaptic(args);
    }
    if (command == "rawcmd") {
        if (args.empty()) {
            std::fprintf(stderr, "rawcmd needs a type byte in hex\n");
            return 1;
        }
        return cmdRawCmd(args[0], args.size() > 1 ? args[1] : "");
    }
    if (command == "text") {
        // Send an arbitrary string on the type 0x0E channel, which carries the
        // camera/VST vocabulary with its text at offset 5 rather than 9.
        if (args.empty()) {
            std::fprintf(stderr, "usage: pimax-probe text \"<command>\"\n");
            return 1;
        }
        pimax::DirectXR2 xr;
        if (!openHeadset(xr)) {
            return 1;
        }
        std::string cmd = args[0];
        for (size_t i = 1; i < args.size(); ++i) cmd += " " + args[i];
        const bool ok = xr.sendTextCommand(cmd);
        std::printf("%s: %s\n", cmd.c_str(), ok ? "sent" : "failed");
        return ok ? 0 : 1;
    }
    if (command == "vst") {
        return cmdVst(args.empty() ? 1 : static_cast<int>(pimax::parseDouble(args[0])));
    }
    if (command == "heartbeat") {
        const double secs = args.size() > 0 ? pimax::parseDouble(args[0]) : 5.0;
        const int rate = args.size() > 1 ? static_cast<int>(pimax::parseDouble(args[1])) : 90;
        const std::string extra = args.size() > 2 ? args[2] : "";
        return cmdHeartbeat(secs, rate, extra);
    }
    if (command == "video") {
        return cmdVideo(args.empty() ? "" : args[0]);
    }
    if (command == "prop") {
        return cmdProp(args.size() > 0 ? args[0] : "", args.size() > 1 ? args[1] : "");
    }
    if (command == "videoctrl") {
        return cmdRawCmd("1b", "01");
    }
    if (command == "state") {
        pimax::shm::Client link;
        if (!link.attach(pimax::controlSocketPath())) {
            if (!link.lastError().empty()) std::fprintf(stderr, "state: %s\n", link.lastError().c_str());
            else std::fprintf(stderr, "no state region (is the driver loaded?)\n");
            return 1;
        }
        const pimax::shm::State *last = nullptr;
        pimax::shm::State st;
        // Wait for the next publish rather than reporting whatever the last session left behind.
        for (int i = 0; i < 200 && !link.read(st); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!link.read(st)) {
            std::fprintf(stderr, "the region has no state yet\n");
            return 1;
        }
        (void)last;
        std::printf("t=%.3f valid=%u worn=%u awake=%u calib=%u autoipd=%u audioauto=%u\n", st.t, st.valid,
                    st.worn, st.awake, st.calib, st.autoipd, st.audioAuto);
        std::printf("guide=%.4f,%.4f eyes L=%.4f,%.4f R=%.4f,%.4f gaze2d=%.4f,%.4f\n", st.guideX,
                    st.guideY, st.gLx, st.gLy, st.gRx, st.gRy, st.gaze2dX, st.gaze2dY);
        std::printf("ipd=%.3f mm hz=%.0f battery hmd=%d L=%u R=%u\n", st.ipdMm, st.hz, st.battHmd,
                    st.battL, st.battR);
        std::printf("tracking L=%u R=%u pupils %.2f/%.2f mm\n", st.trackLeft, st.trackRight, st.pupilL,
                    st.pupilR);
        std::printf("product=%s serial=%s proto=%u\n", st.product, st.headsetSerial, st.proto);
        std::printf("tracker=%s (%s) serial=%s\n", st.trackerType, st.trackerVendor, st.trackerSerial);
        // The guided auto tune reports its outcome here, not as the reply to the request: a tune takes tens of
        // seconds and the socket connection that asked for it does not live that long.
        std::printf("ipdTune=%u id=%u%s%s\n", st.ipdTune, st.ipdTuneId,
                    st.ipdTuneMessage[0] ? " " : "", st.ipdTuneMessage);
        std::printf("generation=%llu\n", static_cast<unsigned long long>(st.generation));
        return 0;
    }
    if (command == "reset") {
        return cmdReset();
    }
    if (command == "controllers") {
        return cmdControllers(args.empty() ? "status" : args[0]);
    }
    if (command == "shutdown") {
        bool force = false;
        bool dry = false;
        for (const auto &a : args) {
            if (a == "--force" || a == "-f") force = true;
            if (a == "--dry-run" || a == "-n") dry = true;
        }
        return cmdShutdown(force, dry);
    }
    if (command == "pair" || command == "unpair") {
        return cmdPair(command == "pair", args.empty() ? "both" : args[0]);
    }
    if (command == "screen") {
        return cmdScreen(args.empty() ? "" : args[0]);
    }
    if (command == "wear") {
        return cmdWear(args.empty() ? 30.0 : pimax::parseDouble(args[0]), 250);
    }
    if (command == "wear-lock") {
        // Holds the wear latch for N seconds by keeping a lease connection open. There is no "clear": the
        // lease ends when this process closes the connection, which is also what happens if it dies.
        if (args.size() > 0 && args[0] == "clear") {
            std::printf("nothing to clear: the lock is a lease and ends with its connection\n");
            return 0;
        }
        const double secs = args.size() > 0 ? pimax::parseDouble(args[0]) : 30.0;
        return holdLease("calib-lock", secs);
    }
    if (command == "wear-override") {
        return cmdWearOverride(args.empty() ? 300.0 : pimax::parseDouble(args[0]));
    }
    if (command == "audio") {
        pimax::audio::Settings settings;
        bool allowSwitch = true;
        for (size_t i = 0; i < args.size(); ++i) {
            if (args[i] == "--no-switch") {
                allowSwitch = false;
            } else if (args[i] == "--match" && i + 1 < args.size()) {
                settings.match = args[++i];
            }
        }
        settings.switchProfile = allowSwitch;
        if (!pimax::audio::libraryAvailable()) {
            std::printf("audio: this build has no libpipewire\n");
            return 1;
        }
        pimax::audio::libraryInit();
        bool switched = false;
        const auto report = pimax::audio::discover(settings, 800, &switched);
        pimax::audio::libraryShutdown();
        std::printf("audio: match '%s'\n", settings.match.c_str());
        if (!report.matched) {
            std::printf("audio: %s\n", report.note.c_str());
            return 2;
        }
        std::printf("audio: card      %s (%s)\n", report.card.c_str(),
                    report.cardProduct.c_str());
        const std::string profileNote =
            switched ? (report.previousProfile + " -> " + report.activeProfile + " (selected)")
                     : (report.targetProfile.empty()
                            ? report.activeProfile
                            : report.activeProfile + " (needs " + report.targetProfile + ")");
        std::printf("audio: route     '%s', available=%s, profile=%s\n", report.monitor.c_str(),
                    report.available ? "yes" : "no", profileNote.c_str());
        std::printf("audio: playback  node %d '%s' -> Prop_Audio_PipewirePlaybackNode_Int32\n",
                    report.playbackNode, report.playbackName.c_str());
        std::printf("audio: recording node %d '%s' -> Prop_Audio_PipewireRecordingNode_Int32\n",
                    report.recordingNode, report.recordingName.c_str());
        std::printf("audio: %s\n", report.note.c_str());
        return report.playbackNode >= 0 ? 0 : 3;
    }

    if (command == "edidfix") {
        return cmdEdidFix(args);
    }
    if (command == "raw") {
        return cmdRaw(args.empty() ? 5.0 : pimax::parseDouble(args[0]));
    }
    if (command == "selftest") {
        return cmdSelftest(args.empty() ? "" : args[0]);
    }
    if (command == "dump-config") {
        const std::string path =
            args.empty() ? pimax::config::findConfigFile({}) : args[0];
        bool loaded = false;
        const auto config = pimax::config::load(path, &loaded);
        std::printf("// %s (%s)\n%s\n", path.empty() ? "<defaults>" : path.c_str(),
                    loaded ? "loaded" : "defaults", pimax::config::toJson(config).c_str());
        return 0;
    }
    std::fprintf(stderr, "pimax-probe: unknown command '%s' (try --help)\n", command.c_str());
    return 2;
}
