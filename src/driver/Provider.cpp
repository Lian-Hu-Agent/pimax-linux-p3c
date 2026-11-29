// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "Provider.h"

#include "../common/Ipc.h"
#include "../common/Log.h"
#include "../common/Number.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <cstring>
#include <string>
#include <vector>

#include <dlfcn.h>
#include <unistd.h>

namespace pimax {

namespace {
void driverLogSink(LogLevel level, const char *message) {
    if (vr::VRDriverLog()) {
        vr::VRDriverLog()->Log((std::string("[pimax] ") + message).c_str());
    }
    // Keep a stderr copy while SteamVR is not capturing driver logs.
    if (level <= LogLevel::Warn) {
        std::fprintf(stderr, "[pimax] %s\n", message);
    }
}

// <driverRoot>/bin/linux64/driver_pimax.so -> <driverRoot>
// The calibration blob is a file the diagnostic verbs write and read. Keep them to the driver's own
// directories: a same-uid process has its own filesystem rights, but it should not be able to use the
// driver - which runs inside the runtime - as a way to write somewhere its own sandbox hides.
// Splits an IPC argument list on whitespace. Numbers are then parsed with pimax::parseDouble; an
// sscanf("%lf") here would silently stop at the decimal separator on a comma-decimal desktop.
std::vector<std::string> words(const std::string &text) {
    std::vector<std::string> out;
    std::string current;
    for (const char c : text) {
        if (c == ' ' || c == '\t') {
            if (!current.empty()) {
                out.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) out.push_back(current);
    return out;
}

bool calibrationPathAllowed(const std::string &path) {
    if (path.size() < 3 || path[0] != '/') return false;
    std::string data;
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        data = std::string(xdg) + "/pimax";
    } else if (const char *home = std::getenv("HOME"); home && *home) {
        data = std::string(home) + "/.local/share/pimax";
    }
    const std::string runtime = controlSocketDir();
    const auto under = [&](const std::string &dir) {
        return path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 &&
               path[dir.size()] == '/';
    };
    return (!data.empty() && under(data)) || under(runtime);
}

std::string findDriverRoot() {
    if (const char *env = std::getenv("PIMAX_DRIVER_ROOT")) {
        if (*env) {
            return env;
        }
    }
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(&driverLogSink), &info) && info.dli_fname) {
        std::string path = info.dli_fname;
        for (int i = 0; i < 3; ++i) {
            const auto slash = path.find_last_of('/');
            if (slash == std::string::npos) {
                return {};
            }
            path.resize(slash);
        }
        return path;
    }
    return {};
}
} // namespace

vr::EVRInitError Provider::Init(vr::IVRDriverContext *driverContext) {
    const auto initStarted = std::chrono::steady_clock::now();
    VR_INIT_SERVER_DRIVER_CONTEXT(driverContext);
    Log::setSink(&driverLogSink);

    driverRoot_ = findDriverRoot();
    const std::string configPath = config::findConfigFile(driverRoot_);
    bool loaded = false;
    config::AppConfig cfg = config::loadEffective(driverRoot_, &loaded);
    config_ = cfg;
    Log::setLevel(cfg.logLevel);
    PMX_INFO("driver: root='%s' config='%s' (%s)", driverRoot_.c_str(),
             configPath.empty() ? "<defaults>" : configPath.c_str(),
             loaded ? "loaded" : "defaults");
    // Every setting the dashboard can change, with what it currently resolves to and where that came from.
    // Named here so a new panel control that forgets to persist itself is visible at startup rather than at the
    // next restart, when the user notices it reverted and nobody knows why.
    PMX_INFO("config: dashboard settings: eyeTracking.autoIpd=%s in %s", 
             config::describeUserSetting("eyeTracking", "autoIpd").c_str(),
             config::userConfigPath().empty() ? "(no user config path)"
                                              : config::userConfigPath().c_str());
    PMX_INFO("config: audio.autoSwitch=%s (resolved: %s)",
             config::describeUserSetting("audio", "autoSwitch").c_str(),
             cfg.audio.autoSwitch ? "on" : "off");

    // Identify the headset before registration so the OpenVR serial is the
    // device's own. The monitor thread reopens the interface afterwards.
    {
        DirectXR2 probe;
        if (probe.start(true)) {
            const auto &info = probe.info();
            if (!info.serialNumber.empty()) {
                cfg.device.serialOverride = info.serialNumber;
                PMX_INFO("driver: identified %s serial=%s", info.productName.c_str(),
                         info.serialNumber.c_str());
            }
            probe.stop();
        }
    }

    device_ = std::make_unique<HeadsetDevice>(cfg, driverRoot_);
    // One unnamed RAM region for the state. Created before anything can subscribe, sealed so no reader (or
    // writer) can resize it and hand the other side a SIGBUS.
    stateFd_ = pimax::shm::create(stateRegion_);
    if (stateFd_ < 0) {
        PMX_WARN("state: could not create the shared region: %s", std::strerror(errno));
    } else {
        device_->setStateRegion(stateRegion_);
        PMX_INFO("state: shared region %zu bytes, fd handed over on subscribe", sizeof(pimax::shm::Header));
    }
    const std::string serial = device_->serialNumber();
    if (!vr::VRServerDriverHost()->TrackedDeviceAdded(serial.c_str(),
                                                      vr::TrackedDeviceClass_HMD,
                                                      device_.get())) {
        PMX_ERROR("driver: TrackedDeviceAdded failed for serial %s", serial.c_str());
        device_.reset();
        releaseStateRegion();
        return vr::VRInitError_Driver_Unknown;
    }
    // Controllers. The headset does their tracking and relays both hands over the same
    // HID interface, so these publish what the device measured - there is no tracking
    // work here. Registering them even before they are powered on is what lets SteamVR
    // show them as connected-but-not-tracking instead of absent.
    if (cfg.controller.enabled) {
        static const char *kSerials[2] = {"pimax-controller-left", "pimax-controller-right"};
        for (int i = 0; i < 2 && cfg.controller.enabled; ++i) {
            controllers_[i] = std::make_unique<ControllerDevice>(*device_, cfg.controller, i,
                                                                kSerials[i]);
            if (!vr::VRServerDriverHost()->TrackedDeviceAdded(
                    kSerials[i], vr::TrackedDeviceClass_Controller, controllers_[i].get())) {
                PMX_WARN("driver: could not register %s", kSerials[i]);
                controllers_[i].reset();
            } else {
                PMX_INFO("driver: controller registered as '%s'", kSerials[i]);
            }
        }
    }

    // The chaperone server reads the active universe id early. Set it on the
    // device's property container here, before Activate, and again in Activate.
    if (cfg.chaperone.provide) {
        auto *props = vr::VRProperties();
        const std::string chaperone = config::chaperoneJson(cfg);
        for (uint32_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
            const auto container = props->TrackedDeviceToPropertyContainer(i);
            if (container == vr::k_ulInvalidPropertyContainer) {
                continue;
            }
            char existing[128] = {};
            vr::ETrackedPropertyError error = vr::TrackedProp_Success;
            props->GetStringProperty(container, vr::Prop_SerialNumber_String, existing,
                                     sizeof(existing), &error);
            if (error != vr::TrackedProp_Success || serial != existing) {
                continue;
            }
            props->SetStringProperty(container, vr::Prop_DriverProvidedChaperoneJson_String,
                                     chaperone.c_str());
            props->SetUint64Property(container, vr::Prop_CurrentUniverseId_Uint64,
                                     cfg.chaperone.universeId);
            PMX_INFO("driver: chaperone universe %u set on device %u",
                     cfg.chaperone.universeId, i);
            break;
        }
    }

    if (cfg.display.virtualDisplayProbe) {
        virtualDisplay_ = std::make_unique<VirtualDisplayDevice>(cfg);
        const std::string redirectSerial = serial + "-display";
        if (!vr::VRServerDriverHost()->TrackedDeviceAdded(
                redirectSerial.c_str(), vr::TrackedDeviceClass_DisplayRedirect,
                virtualDisplay_.get())) {
            PMX_WARN("driver: could not add display redirect device");
            virtualDisplay_.reset();
        } else {
            PMX_INFO("driver: display redirect registered as '%s'",
                     redirectSerial.c_str());
        }
    }

    device_->start();
    PMX_INFO("driver: HMD registered as '%s'", serial.c_str());
    // The apps need a way to ask the driver for the tracker, because the driver is what owns it.
    control_.start([this](const std::string &request) { return handleControl(request); },
                   [this] {
                       // A client that disconnects mid-run must not leave the tracker paused, and if it
                       // finished a calibration first this is when its saved map is worth reading.
                       if (device_) {
                           device_->calibrationEnd();
                           device_->reloadGazeMap();
                       }
                   },
                   [this] { return stateFd_; },
                   [this](bool held) {
                       // The connection is the lease: the guide holds the wear override during room setup,
                       // and letting go of the socket is what ends it.
                       if (device_) device_->setWearOverride(held);
                   },
                   [this](bool held) {
                       if (device_) device_->setCalibrationLock(held);
                   });
    // Audio is its own thread: the sink only exists once the compositor's lease has powered the
    // DisplayPort link, which is later than this function, so it watches for it.
    if (config_.audio.enabled) {
        audio_.start(config_.audio);
    } else {
        PMX_INFO("audio: disabled in config");
    }
    const double initMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - initStarted)
            .count();
    if (initMs >= 100.0) {
        PMX_INFO("driver: Init took %.0f ms (SteamVR aborts the server thread at 10 s)", initMs);
    }
    return vr::VRInitError_None;
}

void Provider::Cleanup() {
    // Stop the audio watcher first: it may be holding the sound card on the headset's profile, and
    // the profile has to be put back while the session that changed it is still there.
    audio_.stop();
    // Tear the control socket down first: a client still connected must not be answered by a driver
    // that is about to drop the device underneath it.
    control_.stop();
    releaseStateRegion();
    if (device_ && config_.controller.powerOffOnExit) {
        // SteamVR is going away. Power the controllers off before the transport closes: a
        // controller left on keeps its radio alive and drains for as long as the PC is off.
        const bool ok = device_->powerOffControllers();
        PMX_INFO("driver: exit - controller power off %s", ok ? "sent" : "failed");
        // Give the write a moment to leave the HID queue before the device is torn down.
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    if (device_) {
        device_->wakePanelForExit();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        device_->stop();
        device_.reset();
    }
    virtualDisplay_.reset();
    PMX_INFO("driver: cleaned up");
}

void Provider::releaseStateRegion() {
    if (stateRegion_ != nullptr) {
        ::munmap(stateRegion_, sizeof(pimax::shm::Header));
        stateRegion_ = nullptr;
    }
    if (stateFd_ >= 0) {
        ::close(stateFd_);
        stateFd_ = -1;
    }
}

std::string Provider::handleControl(const std::string &request) {
    if (!device_) return "error driver not initialised";

    std::string verb = request;
    std::string rest;
    const auto space = request.find(' ');
    if (space != std::string::npos) {
        verb = request.substr(0, space);
        rest = request.substr(space + 1);
    }

    auto codeReply = [](uint32_t code) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "code 0x%08x", code);
        return std::string(buf);
    };

    if (verb == "lens-config") {
        const double half = rest.empty() ? 32.375 : pimax::parseDouble(rest, 32.375);
        uint32_t code = 0;
        const bool ok = device_->setLensConfiguration(half, code);
        char buf[128];
        std::snprintf(buf, sizeof buf, "%s code 0x%08x (eyes at +/-%.3f mm)", ok ? "ok" : "error",
                      code, half);
        return std::string(buf);
    }
    if (verb == "display-area") {
        HeadsetDevice::Point3 tl{}, tr{}, bl{};
        const bool ok = device_->getDisplayArea(tl, tr, bl);
        char buf[256];
        std::snprintf(buf, sizeof buf,
                      "%s tl=(%.1f,%.1f,%.1f) tr=(%.1f,%.1f,%.1f) bl=(%.1f,%.1f,%.1f)",
                      ok ? "ok" : "none", tl.x, tl.y, tl.z, tr.x, tr.y, tr.z, bl.x, bl.y, bl.z);
        return std::string(buf);
    }
    if (verb == "set-display-area") {
        // set-display-area <halfWidth> <halfHeight> <z>   -> corners at +/- that, in mm
        const auto args = words(rest);
        const double hw = args.size() > 0 ? parseDouble(args[0], 1000.0) : 1000.0;
        const double hh = args.size() > 1 ? parseDouble(args[1], 1000.0) : 1000.0;
        const double z = args.size() > 2 ? parseDouble(args[2], 2000.0) : 2000.0;
        const HeadsetDevice::Point3 tl{-hw, hh, z}, tr{hw, hh, z}, bl{-hw, -hh, z};
        uint32_t code = 0;
        const bool ok = device_->setDisplayArea(tl, tr, bl, code);
        char buf[128];
        std::snprintf(buf, sizeof buf, "%s code 0x%08x (corners +/-%.0f, +/-%.0f at z %.0f)",
                      ok ? "ok" : "error", code, hw, hh, z);
        return std::string(buf);
    }
    if (verb == "calib-open-realm") {
        uint32_t type = 0, id = 0;
        const bool ok = device_->calibrationOpenRealm(type, id);
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s realm type %u id %u", ok ? "ok" : "error", type, id);
        return std::string(buf);
    }
    if (verb == "calib-start") {
        const bool keepStreaming = rest.rfind("stream", 0) == 0;
        if (!device_->calibrationBegin(keepStreaming)) return "error already calibrating";
        uint32_t code = 0;
        device_->calibrationStart(code);
        return codeReply(code);
    }
    if (verb == "calib-point3d") {
        const auto args = words(rest);
        if (args.size() < 3) {
            return "error usage: calib-point3d <x> <y> <z>";
        }
        const double x = parseDouble(args[0]);
        const double y = parseDouble(args[1]);
        const double z = parseDouble(args[2]);
        uint32_t code = 0;
        device_->calibrationPoint3D(x, y, z, code);
        return codeReply(code);
    }
    if (verb == "calib-apply") {
        uint32_t code = 0;
        device_->calibrationApply(code);
        return codeReply(code);
    }
    if (verb == "calib-stop") {
        uint32_t code = 0;
        device_->calibrationStop(code);
        return codeReply(code);
    }
    if (verb == "calib-retrieve") {
        if (rest.empty()) return "error usage: calib-retrieve <path>";
        if (!calibrationPathAllowed(rest)) {
            return "error path must be under ~/.local/share/pimax or " + controlSocketDir();
        }
        std::vector<uint8_t> blob;
        uint32_t code = 0;
        const bool ok = device_->calibrationRetrieve(blob, code);
        if (!ok || blob.empty()) {
            // Say what happened rather than writing an empty file and reporting "ok 0 bytes", which
            // reads like success to anything watching the log.
            char buf[64];
            std::snprintf(buf, sizeof buf, "error retrieve failed (code 0x%08x)", code);
            return std::string(buf);
        }
        FILE *f = std::fopen(rest.c_str(), "wb");
        if (f == nullptr) return std::string("error cannot write ") + rest;
        std::fwrite(blob.data(), 1, blob.size(), f);
        std::fclose(f);
        char buf[64];
        std::snprintf(buf, sizeof buf, "ok %zu bytes", blob.size());
        return std::string(buf);
    }
    if (verb == "calib-write-blob") {
        if (rest.empty()) return "error usage: calib-write-blob <path>";
        // Pimax writes the stored model immediately after subscribing at startup, so allow the same
        // here: "<path> stream".
        std::string pathArg = rest;
        bool wantStream = false;
        const auto flagAt = rest.rfind(" stream");
        if (flagAt != std::string::npos) {
            pathArg = rest.substr(0, flagAt);
            wantStream = true;
        }
        if (!calibrationPathAllowed(pathArg)) {
            return "error path must be under ~/.local/share/pimax or " + controlSocketDir();
        }
        FILE *f = std::fopen(pathArg.c_str(), "rb");
        if (f == nullptr) return std::string("error cannot open ") + pathArg;
        std::vector<uint8_t> blob;
        uint8_t buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) blob.insert(blob.end(), buf, buf + n);
        std::fclose(f);
        uint32_t code = 0;
        if (wantStream) device_->calibrationBegin(true);
        const bool ok = device_->calibrationWriteBlob(blob, code);
        if (wantStream) device_->calibrationEnd();
        char reply[96];
        std::snprintf(reply, sizeof reply, "%s %zu bytes, code 0x%08x", ok ? "ok" : "error",
                      blob.size(), code);
        return std::string(reply);
    }
    if (verb == "ipd-tune") {
        // One guided tune, on request. The result comes back through the state region, not as the reply to
        // this: a tune takes tens of seconds and this connection does not live that long.
        if (rest == "stop") {
            return device_->cancelIpdTune() ? "ok, cancelled" : "nothing to cancel";
        }
        if (!device_->autoIpdEnabled()) return "error auto ipd is off";
        if (!device_->startIpdTune()) return "error cannot start (no headset?)";
        return "ok, tuning";
    }

    if (verb == "shutdown-headset-arm") {
        // Arms the one-way action for eight seconds and returns the token the commit must carry. Logged
        // because a shutdown request is the one thing in this driver that leaves the wearer without a
        // display and needs a physical button to undo.
        std::random_device random;
        char token[17];
        std::snprintf(token, sizeof token, "%08x%08x", random(), random());
        shutdownArmToken_ = token;
        shutdownArmUntil_ = std::chrono::duration<double>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count() +
                            8.0;
        PMX_INFO("shutdown: armed for 8 s");
        return std::string("ok ") + token;
    }

    if (verb == "shutdown-headset") {
        // Deliberately not a toggle and not reversible: the panel asks for confirmation, and the wearer has to
        // press the headset's own button to bring it back. The token proves the caller saw the arm reply.
        const double now = std::chrono::duration<double>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
        if (shutdownArmToken_.empty() || now > shutdownArmUntil_) {
            PMX_WARN("shutdown: refused without a valid arm token");
            return "error shutdown is not armed";
        }
        if (rest != shutdownArmToken_) {
            PMX_WARN("shutdown: refused, token did not match");
            return "error shutdown token did not match";
        }
        shutdownArmToken_.clear();
        shutdownArmUntil_ = 0.0;
        const bool ok = device_->shutdownHeadset();
        return ok ? "ok, headset powering off" : "error, shutdown failed";
    }

    if (verb == "controllers") {
        // On request only. The headset answers two small `cat`s (sn_2 and present) per hand; the serial survives an
        // unpair, so `present` is the half that says whether a hand is actually there.
        // The caller says why, because "the panel asked again" is the interesting half of this line once the
        // question is rare: a repeat has a trigger, and naming it is what makes the trigger findable. It arrives as
        // the verb's argument (`controllers <reason>` is split before it gets here), not as part of the verb.
        const std::string reason = rest.empty() ? "unspecified" : rest;
        // Logged before the query, not after: when the headset is idle it does not answer at all, and the questions
        // are then the only evidence in the log. Logging only the answers hid a panel asking every 1.5 s.
        PMX_INFO("controllers: asked (%s)", reason.c_str());
        std::string leftSerial, rightSerial;
        bool leftPresent = false, rightPresent = false;
        if (!device_->queryControllerIdentities(leftSerial, leftPresent, rightSerial, rightPresent)) {
            return "error: the headset did not answer";
        }
        char reply[256];
        std::snprintf(reply, sizeof reply, "ok left=%s present=%d right=%s present=%d",
                      leftSerial.empty() ? "-" : leftSerial.c_str(), leftPresent ? 1 : 0,
                      rightSerial.empty() ? "-" : rightSerial.c_str(), rightPresent ? 1 : 0);
        // Info, not debug: this is a question someone asked, not a stream, and seeing it proves the dashboard
        // reached the driver without needing to instrument either side.
        PMX_INFO("controllers: answered %s", reply + 3);
        return std::string(reply);
    }

    if (verb == "pair" || verb == "unpair") {
        // The device does not acknowledge 0xEA, so this can only ever report that the request went out. Pairing
        // additionally needs the controller awake and advertising; a request against a sleeping controller looks
        // exactly like a request against a working one, which is why the reply says so out loud.
        const bool pair = verb == "pair";
        int index = -1;
        if (rest == "left") {
            index = 0;
        } else if (rest == "right") {
            index = 1;
        } else if (rest != "both" && !rest.empty()) {
            return "error: pair|unpair left|right|both";
        }
        if (!device_->pairController(index, pair)) return "error: send failed";
        return pair ? "ok, sent - the controller must be awake and advertising (blue LED)"
                    : "ok, sent";
    }

    if (verb == "haptic") {
        // A test pulse straight through the driver, for checking a controller without a game running.
        const auto args = words(rest);
        const int side = args.size() > 0 ? static_cast<int>(parseDouble(args[0], 0.0)) : 0;
        const double amp = args.size() > 1 ? parseDouble(args[1], 0.5) : 0.5;
        const double ms = args.size() > 2 ? parseDouble(args[2], 150.0) : 150.0;
        if (side < 0 || side > 1) return "error: side must be 0 or 1";
        const bool ok = device_->sendControllerHaptic(side, static_cast<float>(amp),
                                                      static_cast<uint32_t>(ms < 1.0 ? 1.0 : ms));
        char buf[128];
        std::snprintf(buf, sizeof buf, "%s side %d amp %.2f %d ms", ok ? "ok" : "error", side, amp,
                      static_cast<int>(ms < 1.0 ? 1.0 : ms));
        return std::string(buf);
    }
    if (verb == "audio-auto") {
        // A setting, not a command: the same switch is in the config file and in the dashboard
        // panel, and whichever one changed it last is the one that applies.
        bool on = device_->audioAutoSwitch();
        if (rest == "on") {
            on = true;
        } else if (rest == "off") {
            on = false;
        } else if (rest == "toggle") {
            on = !on;
        } else if (!rest.empty()) {
            return "error: audio-auto on|off|toggle";
        }
        device_->setAudioAutoSwitch(on);
        audio_.setAutoSwitch(on);
        return on ? "on" : "off";
    }
    if (verb == "auto-ipd") {
        if (rest == "on" || rest == "off") {
            device_->setAutoIpdEnabled(rest == "on");
        } else if (rest == "toggle") {
            device_->setAutoIpdEnabled(!device_->autoIpdEnabled());
        }
        return device_->autoIpdEnabled() ? "on" : "off";
    }
    if (verb == "reload-gaze-map") {
        // A measurement writes the map without ever opening a calibration session, so it announces the
        // change itself rather than leaving the driver to guess when to look.
        device_->reloadGazeMap();
        return "ok";
    }
    if (verb == "calib-end") {
        device_->calibrationEnd();
        // The app has written the new mapping by now; pick it up without waiting for a restart.
        device_->reloadGazeMap();
        return "ok";
    }
    if (verb == "status") {
        char buf[96];
        std::snprintf(buf, sizeof buf, "ok streaming=%d calib-drained=%llu",
                      device_->streaming() ? 1 : 0,
                      static_cast<unsigned long long>(device_->calibrationDrained()));
        return std::string(buf);
    }
    return "error unknown command";
}

const char *const *Provider::GetInterfaceVersions() { return vr::k_InterfaceVersions; }

void Provider::RunFrame() {
    if (device_) {
        device_->runFrame();
        // Only touches SteamVR when the audio thread found a change: a node id, or the sink
        // disappearing when the headset is switched off.
        audio::Endpoint endpoint;
        if (audio_.take(endpoint)) {
            device_->setAudioEndpoint(endpoint);
        }
    }
    {
        const double now = std::chrono::duration<double>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
        HeadsetDevice::ControlSummary summary;
        if (controllers_[0]) {
            summary.batteryLeft = controllers_[0]->batteryPercent();
            summary.trackingLeft = controllers_[0]->trackingNow(now);
        }
        if (controllers_[1]) {
            summary.batteryRight = controllers_[1]->batteryPercent();
            summary.trackingRight = controllers_[1]->trackingNow(now);
        }
        device_->setControlSummary(summary);
    }

    for (auto &controller : controllers_) {
        if (controller) {
            controller->runFrame();
        }
    }
    if (virtualDisplay_) {
        virtualDisplay_->runFrame();
    }
    vr::VREvent_t event{};
    while (vr::VRServerDriverHost() &&
           vr::VRServerDriverHost()->PollNextEvent(&event, sizeof(event))) {
        // SteamVR applies seated/standing recenter transforms at the runtime level, so there is no
        // driver-side recenter event to consume. Haptic pulses are the one event a driver must act on:
        // vrserver sends them here, carrying the component that was triggered and the app's
        // amplitude/duration. The motor has no frequency control, so fFrequency is ignored.
        if (event.eventType == vr::VREvent_Input_HapticVibration && device_) {
            const auto &vibration = event.data.hapticVibration;
            for (auto &controller : controllers_) {
                if (!controller || controller->hapticHandle() != vibration.componentHandle) {
                    continue;
                }
                float amplitude = vibration.fAmplitude * config_.controller.hapticScale;
                if (amplitude < 0.0f) amplitude = 0.0f;
                if (amplitude > 1.0f) amplitude = 1.0f;
                // Milliseconds, at least one: a zero-length pulse would leave the strength written but
                // never start the motor. A zero amplitude frame stops an existing buzz.
                uint32_t ms = static_cast<uint32_t>(vibration.fDurationSeconds * 1000.0 + 0.5);
                if (ms == 0) ms = 1;
                if (ms > 5000) ms = 5000;
                device_->sendControllerHaptic(controller->index(), amplitude, ms);
                break;
            }
        }
    }
}

bool Provider::ShouldBlockStandbyMode() { return false; }
void Provider::EnterStandby() {
    if (device_) {
        device_->enterStandby();
    }
}

void Provider::LeaveStandby() {
    if (device_) {
        device_->leaveStandby();
    }
}

} // namespace pimax

// The single exported entry point vrserver calls to reach the provider.
extern "C" __attribute__((visibility("default"))) void *HmdDriverFactory(
    const char *interfaceName, int *returnCode) {
    static pimax::Provider provider;
    if (interfaceName &&
        std::strcmp(vr::IServerTrackedDeviceProvider_Version, interfaceName) == 0) {
        return &provider;
    }
    if (returnCode) {
        *returnCode = vr::VRInitError_Init_InterfaceNotFound;
    }
    return nullptr;
}
