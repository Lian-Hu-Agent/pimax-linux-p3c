// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "Config.h"

#include "../common/Log.h"

#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace pimax::config {

namespace {
using nlohmann::json;

std::vector<RadialBezierProfile::Point> parsePoints(const json &value,
                                                    std::vector<RadialBezierProfile::Point> fallback) {
    if (!value.is_array()) {
        return fallback;
    }
    std::vector<RadialBezierProfile::Point> out;
    out.reserve(value.size());
    for (const auto &entry : value) {
        if (entry.is_array() && entry.size() >= 2 && entry[0].is_number() &&
            entry[1].is_number()) {
            out.push_back({entry[0].get<float>(), entry[1].get<float>()});
        }
    }
    return out.size() >= 2 ? out : fallback;
}

double number(const json &object, const char *key, double fallback) {
    const auto it = object.find(key);
    if (it != object.end() && it->is_number()) {
        return it->get<double>();
    }
    return fallback;
}

bool boolean(const json &object, const char *key, bool fallback) {
    const auto it = object.find(key);
    if (it != object.end() && it->is_boolean()) {
        return it->get<bool>();
    }
    return fallback;
}

std::string string(const json &object, const char *key, const std::string &fallback) {
    const auto it = object.find(key);
    if (it != object.end() && it->is_string()) {
        return it->get<std::string>();
    }
    return fallback;
}
} // namespace

AppConfig defaults() {
    AppConfig c;
    c.name = "Pimax Crystal OG";
    c.modelNumber = "P3B";
    c.manufacturer = "Pimax";
    c.trackingSystem = "pimax";
    c.renderModel = "generic_hmd";
    c.inputProfile = "{pimax}/input/pimax_crystal_profile.json";

    c.display.resolutionX = 2880;
    c.display.resolutionY = 2880;
    c.display.refreshHz = 120.0;
    c.display.rotation = 1;
    c.display.leftTransform = "none";
    c.display.rightTransform = "none";
    c.display.swapEyes = false;
    c.display.ipdMeters = 0.063;
    c.display.eyeRotationDeg = 5.0;
    c.display.edidVendorId = 53826;
    c.display.directMode = false;
    c.display.displayOnDesktop = true;

    c.distortion.settings.resolutionX = 2880;
    c.distortion.settings.resolutionY = 2880;
    c.distortion.settings.maxFovX = 92.3f;
    c.distortion.settings.maxFovY = 93.1f;
    c.distortion.settings.fovClamping = true;
    c.distortion.settings.fovZoom = 1.0f;
    c.distortion.settings.flatFovZoom = 1.0f;
    c.distortion.settings.offsetX = 0.0f;
    // Zero on the Crystal OG. A non-zero value here was inherited from the
    // reference data and split the vertical FOV 39.6/48.4 degrees, which warped
    // as the head pitched and pushed the head-tracked cursor off centre.
    c.distortion.settings.offsetY = 0.0f;
    c.distortion.settings.mapSize = 2048;
    c.distortion.green = {
        {0.00f, 0.000f},  {2.50f, 6.066f},   {5.00f, 12.177f}, {10.0f, 24.230f},
        {15.0f, 36.183f}, {20.0f, 47.859f},  {25.0f, 59.140f}, {30.0f, 69.980f},
        {35.0f, 80.123f}, {40.0f, 89.485f},  {45.0f, 97.878f}, {47.5f, 101.621f},
        {50.0f, 105.079f}, {52.5f, 108.201f}, {55.0f, 110.749f}, {57.5f, 113.563f},
    };
    c.distortion.redPercent = {{0.00f, 0.50f}, {50.0f, 0.80f}};
    c.distortion.bluePercent = {{0.00f, -0.70f}, {50.0f, -1.10f}};
    return c;
}

std::string findConfigFile(const std::string &driverRoot) {
    if (const char *env = std::getenv("PIMAX_CONFIG")) {
        if (*env) {
            return env;
        }
    }
    std::vector<std::string> candidates;
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME")) {
        candidates.push_back(std::string(xdg) + "/pimax/pimax.json");
    }
    if (const char *home = std::getenv("HOME")) {
        candidates.push_back(std::string(home) + "/.config/pimax/pimax.json");
    }
    if (!driverRoot.empty()) {
        candidates.push_back(driverRoot + "/config/pimax.json");
    }
    candidates.push_back("config/pimax.json");
    for (const auto &path : candidates) {
        std::ifstream in(path);
        if (in.good()) {
            return path;
        }
    }
    return {};
}

namespace {

// Applies one JSON document on top of an already-populated AppConfig. Split out
// so several files can be layered: defaults, then the shipped configuration,
// then the user's override.
void applyJson(const json &root, AppConfig &c) {
    c.name = string(root, "name", c.name);
    c.modelNumber = string(root, "modelNumber", c.modelNumber);
    c.manufacturer = string(root, "manufacturer", c.manufacturer);
    c.trackingSystem = string(root, "trackingSystem", c.trackingSystem);
    c.renderModel = string(root, "renderModel", c.renderModel);
    c.inputProfile = string(root, "inputProfile", c.inputProfile);

    if (root.contains("display") && root["display"].is_object()) {
        const auto &d = root["display"];
        c.display.resolutionX = static_cast<uint32_t>(number(d, "resolutionX", c.display.resolutionX));
        c.display.resolutionY = static_cast<uint32_t>(number(d, "resolutionY", c.display.resolutionY));
        c.display.refreshHz = number(d, "refreshHz", c.display.refreshHz);
        c.display.rotation = static_cast<int>(number(d, "rotation", c.display.rotation));
        c.display.ipdMeters = number(d, "ipdMeters", c.display.ipdMeters);
        c.display.eyeRotationDeg = number(d, "eyeRotationDeg", c.display.eyeRotationDeg);
        c.display.edidVendorId = static_cast<int>(number(d, "edidVendorId", c.display.edidVendorId));
        c.display.edidProductId = static_cast<int>(number(d, "edidProductId", c.display.edidProductId));
        c.display.directMode = boolean(d, "directMode", c.display.directMode);
        c.display.displayOnDesktop = boolean(d, "displayOnDesktop", c.display.displayOnDesktop);
        c.display.realDisplay = boolean(d, "realDisplay", c.display.realDisplay);
        c.display.windowX = static_cast<int>(number(d, "windowX", c.display.windowX));
        c.display.windowY = static_cast<int>(number(d, "windowY", c.display.windowY));
        c.display.renderScale = number(d, "renderScale", c.display.renderScale);
        c.display.renderTargetScale = number(d, "renderTargetScale", c.display.renderTargetScale);
        c.display.distortionMeshResolution =
            static_cast<int>(number(d, "distortionMeshResolution", c.display.distortionMeshResolution));
        c.display.ipdPollMs = static_cast<int>(number(d, "ipdPollMs", c.display.ipdPollMs));
        c.display.distortionZoom = number(d, "distortionZoom", c.display.distortionZoom);
        c.display.leftTransform = string(d, "leftTransform", c.display.leftTransform);
        c.display.rightTransform = string(d, "rightTransform", c.display.rightTransform);
        c.display.swapEyes = boolean(d, "swapEyes", c.display.swapEyes);
        c.display.virtualDisplayProbe = boolean(d, "virtualDisplayProbe", c.display.virtualDisplayProbe);
        c.display.rightEyeRollDeg = number(d, "rightEyeRollDeg", c.display.rightEyeRollDeg);
    }

    if (root.contains("distortion") && root["distortion"].is_object()) {
        const auto &d = root["distortion"];
        auto &s = c.distortion.settings;
        s.resolutionX = static_cast<uint32_t>(number(d, "resolutionX", c.display.resolutionX));
        s.resolutionY = static_cast<uint32_t>(number(d, "resolutionY", c.display.resolutionY));
        s.maxFovX = static_cast<float>(number(d, "maxFovX", s.maxFovX));
        s.maxFovY = static_cast<float>(number(d, "maxFovY", s.maxFovY));
        s.fovClamping = boolean(d, "fovClamping", s.fovClamping);
        s.fovZoom = static_cast<float>(number(d, "fovZoom", s.fovZoom));
        s.flatFovZoom = static_cast<float>(number(d, "flatFovZoom", s.flatFovZoom));
        s.offsetX = static_cast<float>(number(d, "offsetX", s.offsetX));
        s.offsetY = static_cast<float>(number(d, "offsetY", s.offsetY));
        s.mapSize = static_cast<int>(number(d, "mapSize", s.mapSize));
        c.distortion.model = string(d, "model", c.distortion.model);
        c.distortion.chromaEnabled = boolean(d, "chromaEnabled", c.distortion.chromaEnabled);
        s.chromaScale = static_cast<float>(number(d, "chromaScale", s.chromaScale));
        s.chromaEdgeBoost = static_cast<float>(number(d, "chromaEdgeBoost", s.chromaEdgeBoost));
        s.chromaRedScale = static_cast<float>(number(d, "chromaRedScale", s.chromaRedScale));
        s.chromaBlueScale = static_cast<float>(number(d, "chromaBlueScale", s.chromaBlueScale));
        if (!c.distortion.chromaEnabled) {
            // Zero strength means every channel samples the same place, i.e. no correction.
            s.chromaScale = 0.0f;
            s.chromaPolynomial = false;
        }
        // "poly" selects Pimax's ratio-against-radius chromatic model; anything else keeps
        // this project's percentage-against-angle fit.
        s.chromaPolynomial = string(d, "chromaModel", s.chromaPolynomial ? "poly" : "percent") == "poly";
        auto parseCoefficients = [&](const char *key, std::vector<float> &out) {
            const json v = d.value(key, json());
            if (!v.is_array()) {
                return;
            }
            std::vector<float> tmp;
            for (const auto &e : v) {
                if (e.is_number()) {
                    tmp.push_back(e.get<float>());
                }
            }
            if (tmp.size() >= 2) {
                out = std::move(tmp);
            }
        };
        parseCoefficients("chromaPolyRed", s.chromaPolyRed);
        parseCoefficients("chromaPolyBlue", s.chromaPolyBlue);
        c.distortion.green = parsePoints(d.value("points", json()), c.distortion.green);
        c.distortion.redPercent =
            parsePoints(d.value("pointsRed", json()), c.distortion.redPercent);
        c.distortion.bluePercent =
            parsePoints(d.value("pointsBlue", json()), c.distortion.bluePercent);
    }

    if (root.contains("displayLink") && root["displayLink"].is_object()) {
        const auto &l = root["displayLink"];
        c.displayLink.waitForLink = boolean(l, "waitForLink", c.displayLink.waitForLink);
        c.displayLink.waitForLinkSeconds =
            number(l, "waitForLinkSeconds", c.displayLink.waitForLinkSeconds);
        c.displayLink.restartOnLoss = boolean(l, "restartOnLoss", c.displayLink.restartOnLoss);
        c.displayLink.restartMinSeconds =
            number(l, "restartMinSeconds", c.displayLink.restartMinSeconds);
    }

    if (root.contains("battery") && root["battery"].is_object()) {
        const auto &b = root["battery"];
        c.battery.enabled = boolean(b, "enabled", c.battery.enabled);
    }

    if (root.contains("eyeTracking") && root["eyeTracking"].is_object()) {
        const auto &e = root["eyeTracking"];
        c.eyeTracking.enabled = boolean(e, "enabled", c.eyeTracking.enabled);
        c.eyeTracking.stream = static_cast<int>(number(e, "stream", c.eyeTracking.stream));
        c.eyeTracking.signX = static_cast<int>(number(e, "signX", c.eyeTracking.signX));
        c.eyeTracking.signY = static_cast<int>(number(e, "signY", c.eyeTracking.signY));
        c.eyeTracking.signZ = static_cast<int>(number(e, "signZ", c.eyeTracking.signZ));
        c.eyeTracking.targetMeters = number(e, "targetMeters", c.eyeTracking.targetMeters);
        c.eyeTracking.retryMs = static_cast<int>(number(e, "retryMs", c.eyeTracking.retryMs));
        c.eyeTracking.requireWorn = boolean(e, "requireWorn", c.eyeTracking.requireWorn);
        c.eyeTracking.autoIpd = boolean(e, "autoIpd", c.eyeTracking.autoIpd);
        c.eyeTracking.autoIpdMinMm = number(e, "autoIpdMinMm", c.eyeTracking.autoIpdMinMm);
        c.eyeTracking.autoIpdMaxMm = number(e, "autoIpdMaxMm", c.eyeTracking.autoIpdMaxMm);
        c.eyeTracking.autoIpdStepMm = number(e, "autoIpdStepMm", c.eyeTracking.autoIpdStepMm);
        c.eyeTracking.autoIpdIntervalMs =
            static_cast<int>(number(e, "autoIpdIntervalMs", c.eyeTracking.autoIpdIntervalMs));
        c.eyeTracking.autoIpdTolerance = number(e, "autoIpdTolerance", c.eyeTracking.autoIpdTolerance);
        c.eyeTracking.autoIpdMaxGazeSpread =
            number(e, "autoIpdMaxGazeSpread", c.eyeTracking.autoIpdMaxGazeSpread);
        c.eyeTracking.autoIpdInvert = boolean(e, "autoIpdInvert", c.eyeTracking.autoIpdInvert);
        c.eyeTracking.autoIpdSkipIfUnchanged =
            boolean(e, "autoIpdSkipIfUnchanged", c.eyeTracking.autoIpdSkipIfUnchanged);
        c.eyeTracking.autoIpdSkipToleranceMm =
            number(e, "autoIpdSkipToleranceMm", c.eyeTracking.autoIpdSkipToleranceMm);
        c.eyeTracking.idleSuspendSeconds =
            static_cast<int>(number(e, "idleSuspendSeconds", c.eyeTracking.idleSuspendSeconds));
    }
    if (root.contains("proximity") && root["proximity"].is_object()) {
        const auto &p = root["proximity"];
        c.proximity.enabled = boolean(p, "enabled", c.proximity.enabled);
        c.proximity.unwearSeconds = number(p, "unwearSeconds", c.proximity.unwearSeconds);
    }

    if (root.contains("tracking") && root["tracking"].is_object()) {
        const auto &t = root["tracking"];
        if (t.contains("axisBasis") && t["axisBasis"].is_array() && t["axisBasis"].size() == 9) {
            for (size_t i = 0; i < 9; ++i) {
                if (t["axisBasis"][i].is_number()) {
                    c.tracking.axisBasis[i / 3][i % 3] = t["axisBasis"][i].get<float>();
                }
            }
        }
        c.tracking.recenterYawOnActivate =
            boolean(t, "recenterOnActivate", c.tracking.recenterYawOnActivate);
        c.tracking.predictionSeconds = number(t, "predictionMs", c.tracking.predictionSeconds * 1000.0) / 1000.0;
        c.tracking.maxPredictionSeconds = number(t, "maxPredictionMs", c.tracking.maxPredictionSeconds * 1000.0) / 1000.0;
        c.tracking.devicePosition = boolean(t, "devicePosition", c.tracking.devicePosition);
        c.tracking.deviceVelocityDeadband =
            number(t, "deviceVelocityDeadband", c.tracking.deviceVelocityDeadband);
        c.tracking.deviceVelocityLeakPerSecond =
            number(t, "deviceVelocityLeakPerSecond", c.tracking.deviceVelocityLeakPerSecond);
        c.tracking.clearVst = boolean(t, "clearVst", c.tracking.clearVst);
        c.tracking.imuSensorDelaySeconds = number(t, "imuSensorDelayMs", c.tracking.imuSensorDelaySeconds * 1000.0) / 1000.0;
        c.tracking.halfExposureSeconds = number(t, "halfExposureMs", c.tracking.halfExposureSeconds * 1000.0) / 1000.0;
        c.tracking.levelOnWear = boolean(t, "levelOnWear", c.tracking.levelOnWear);
        c.tracking.attitudeFromDevice =
            boolean(t, "attitudeFromDevice", c.tracking.attitudeFromDevice);
        if (t.contains("deviceWorldQuat") && t["deviceWorldQuat"].is_array() &&
            t["deviceWorldQuat"].size() == 4) {
            for (int i = 0; i < 4; ++i) {
                if (t["deviceWorldQuat"][i].is_number()) {
                    c.tracking.deviceWorldQuat[i] = t["deviceWorldQuat"][i].get<double>();
                }
            }
        }
        c.tracking.deviceWorldZOffsetDeg =
            number(t, "deviceWorldZOffsetDeg", c.tracking.deviceWorldZOffsetDeg);
        c.tracking.deviceWorldXOffsetDeg =
            number(t, "deviceWorldXOffsetDeg", c.tracking.deviceWorldXOffsetDeg);
        c.tracking.deviceBodyYRotateDeg =
            number(t, "deviceBodyYRotateDeg", c.tracking.deviceBodyYRotateDeg);
        c.tracking.deviceYawOffsetDeg =
            number(t, "deviceYawOffsetDeg", c.tracking.deviceYawOffsetDeg);
        c.tracking.deviceZRotateDeg = number(t, "deviceZRotateDeg", c.tracking.deviceZRotateDeg);
        c.tracking.recenterYawOnWear =
            boolean(t, "recenterYawOnWear", c.tracking.recenterYawOnWear);
        c.tracking.gravityFusion = boolean(t, "gravityFusion", c.tracking.gravityFusion);
        c.tracking.gravityKp = number(t, "gravityKp", c.tracking.gravityKp);
        c.tracking.gravityKi = number(t, "gravityKi", c.tracking.gravityKi);
        c.tracking.gravitySign = number(t, "gravitySign", c.tracking.gravitySign);
        c.tracking.gravityTolerance =
            number(t, "gravityTolerance", c.tracking.gravityTolerance);
        c.tracking.gravityMaxCorrectionDegPerSec = number(
            t, "gravityMaxCorrectionDegPerSec", c.tracking.gravityMaxCorrectionDegPerSec);
        c.tracking.gravityFromDeviceAttitude =
            boolean(t, "gravityFromDeviceAttitude", c.tracking.gravityFromDeviceAttitude);
        c.tracking.gravityMaxRateDegPerSec =
            number(t, "gravityMaxRateDegPerSec", c.tracking.gravityMaxRateDegPerSec);
        c.tracking.levelDelayMs =
            static_cast<int>(number(t, "levelDelayMs", c.tracking.levelDelayMs));
        c.tracking.levelMaxAngularRateDegPerSec = number(
            t, "levelMaxAngularRateDegPerSec", c.tracking.levelMaxAngularRateDegPerSec);
        c.tracking.deviceUpAxis = string(t, "deviceUpAxis", c.tracking.deviceUpAxis);
        c.tracking.passThroughDevicePose =
            boolean(t, "passThroughDevicePose", c.tracking.passThroughDevicePose);
        c.tracking.eyeHeightMeters = number(t, "eyeHeightMeters", c.tracking.eyeHeightMeters);
        c.tracking.integrateOffHead = boolean(t, "integrateOffHead", c.tracking.integrateOffHead);
    }

    if (root.contains("chaperone") && root["chaperone"].is_object()) {
        const auto &ch = root["chaperone"];
        c.chaperone.provide = boolean(ch, "provide", c.chaperone.provide);
        c.chaperone.playAreaX = number(ch, "playAreaX", c.chaperone.playAreaX);
        c.chaperone.playAreaZ = number(ch, "playAreaZ", c.chaperone.playAreaZ);
        c.chaperone.universeId = static_cast<uint32_t>(
            number(ch, "universeId", c.chaperone.universeId));
    }

    if (root.contains("buttons") && root["buttons"].is_object()) {
        const auto &b = root["buttons"];
        c.buttons.enabled = boolean(b, "enabled", c.buttons.enabled);
        c.buttons.upPath = string(b, "upPath", c.buttons.upPath);
        c.buttons.downPath = string(b, "downPath", c.buttons.downPath);
    }

    if (root.contains("audio") && root["audio"].is_object()) {
        const auto &a = root["audio"];
        c.audio.enabled = boolean(a, "enabled", c.audio.enabled);
        c.audio.match = string(a, "match", c.audio.match);
        c.audio.autoSwitch = boolean(a, "autoSwitch", c.audio.autoSwitch);
        c.audio.switchProfile = boolean(a, "switchProfile", c.audio.switchProfile);
        c.audio.pollMs = static_cast<int>(number(a, "pollMs", c.audio.pollMs));
    }

    if (root.contains("controller") && root["controller"].is_object()) {
        const auto &k = root["controller"];
        c.controller.positionFrame = string(k, "positionFrame", c.controller.positionFrame);
        c.controller.positionYawDeg =
            static_cast<float>(number(k, "positionYawDeg", c.controller.positionYawDeg));
        for (int i = 0; i < 16; ++i) {
            if (k.contains("imuToDeviceLeft") && k["imuToDeviceLeft"].is_array() &&
                k["imuToDeviceLeft"].size() == 16 && k["imuToDeviceLeft"][i].is_number()) {
                c.controller.imuToDeviceLeft[i] = k["imuToDeviceLeft"][i].get<float>();
            }
            if (k.contains("imuToDeviceRight") && k["imuToDeviceRight"].is_array() &&
                k["imuToDeviceRight"].size() == 16 && k["imuToDeviceRight"][i].is_number()) {
                c.controller.imuToDeviceRight[i] = k["imuToDeviceRight"][i].get<float>();
            }
        }
        c.controller.hasAnchor = boolean(k, "hasAnchor", c.controller.hasAnchor);
        c.controller.anchorX = static_cast<float>(number(k, "anchorX", c.controller.anchorX));
        c.controller.anchorY = static_cast<float>(number(k, "anchorY", c.controller.anchorY));
        c.controller.anchorZ = static_cast<float>(number(k, "anchorZ", c.controller.anchorZ));
        c.controller.offsetX = static_cast<float>(number(k, "offsetX", c.controller.offsetX));
        c.controller.offsetY = static_cast<float>(number(k, "offsetY", c.controller.offsetY));
        c.controller.offsetZ = static_cast<float>(number(k, "offsetZ", c.controller.offsetZ));
        c.controller.publishVelocity = boolean(k, "publishVelocity", c.controller.publishVelocity);
        c.controller.velocityWindowMs = static_cast<int>(
            number(k, "velocityWindowMs", c.controller.velocityWindowMs));
        c.controller.lostMs = static_cast<int>(number(k, "lostMs", c.controller.lostMs));
        c.controller.frameFix = string(k, "frameFix", c.controller.frameFix);
        c.controller.publishTouch = boolean(k, "publishTouch", c.controller.publishTouch);
        c.controller.debugPose = boolean(k, "debugPose", c.controller.debugPose);
        c.controller.powerOffOnExit =
            boolean(k, "powerOffOnExit", c.controller.powerOffOnExit);
        c.controller.powerOffOnStandby =
            boolean(k, "powerOffOnStandby", c.controller.powerOffOnStandby);
        c.controller.genericModel = boolean(k, "genericModel", c.controller.genericModel);
        c.controller.genericIcons = boolean(k, "genericIcons", c.controller.genericIcons);
        c.controller.useImuToDevice =
            boolean(k, "useImuToDevice", c.controller.useImuToDevice);
        c.controller.inputProfile = string(k, "inputProfile", c.controller.inputProfile);
        c.controller.hapticScale = static_cast<float>(number(k, "hapticScale", c.controller.hapticScale));
        c.controller.enabled = boolean(k, "enabled", c.controller.enabled);
        c.controller.analogRateHz = number(k, "analogRateHz", c.controller.analogRateHz);
        c.controller.typeLeft = string(k, "typeLeft", c.controller.typeLeft);
        c.controller.typeRight = string(k, "typeRight", c.controller.typeRight);
    }

    if (root.contains("device") && root["device"].is_object()) {
        const auto &d = root["device"];
        c.device.serialOverride = string(d, "serialOverride", c.device.serialOverride);
        c.device.startWithoutHeadset = boolean(d, "startWithoutHeadset", c.device.startWithoutHeadset);
        c.device.reconnectIntervalMs =
            static_cast<int>(number(d, "reconnectIntervalMs", c.device.reconnectIntervalMs));
    }

    const std::string level = string(root, "logLevel", "info");
    if (level == "trace") c.logLevel = LogLevel::Trace;
    else if (level == "debug") c.logLevel = LogLevel::Debug;
    else if (level == "info") c.logLevel = LogLevel::Info;
    else if (level == "warn") c.logLevel = LogLevel::Warn;
    else if (level == "error") c.logLevel = LogLevel::Error;

}

} // namespace

AppConfig load(const std::string &path, bool *loaded) {
    AppConfig c = defaults();
    if (loaded) {
        *loaded = false;
    }
    if (path.empty()) {
        return c;
    }
    std::ifstream in(path);
    if (!in) {
        PMX_WARN("config: cannot open %s, using Crystal OG defaults", path.c_str());
        return c;
    }
    json root;
    try {
        in >> root;
    } catch (const std::exception &e) {
        PMX_ERROR("config: %s is not valid JSON: %s", path.c_str(), e.what());
        return c;
    }
    if (loaded) {
        *loaded = true;
    }
    applyJson(root, c);
    return c;
}

namespace {

bool readJson(const std::string &path, json &out) {
    std::ifstream in(path);
    if (!in) {
        return false;
    }
    try {
        in >> out;
    } catch (const std::exception &e) {
        PMX_ERROR("config: %s is not valid JSON: %s", path.c_str(), e.what());
        return false;
    }
    return true;
}

} // namespace

std::string shippedConfigPath(const std::string &driverRoot) {
    std::vector<std::string> candidates;
    if (!driverRoot.empty()) {
        candidates.push_back(driverRoot + "/config/pimax.json");
    }
    candidates.push_back("config/pimax.json");
    for (const auto &path : candidates) {
        std::ifstream in(path);
        if (in.good()) {
            return path;
        }
    }
    return {};
}

std::string userConfigPath() {
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME")) {
        if (*xdg) {
            return std::string(xdg) + "/pimax/pimax.json";
        }
    }
    if (const char *home = std::getenv("HOME")) {
        if (*home) {
            return std::string(home) + "/.config/pimax/pimax.json";
        }
    }
    return {};
}

AppConfig loadEffective(const std::string &driverRoot, bool *loaded) {
    AppConfig c = defaults();
    bool any = false;
    // PIMAX_CONFIG names a single complete configuration and short-circuits the
    // layering, which is what a test or a one-off experiment wants.
    if (const char *env = std::getenv("PIMAX_CONFIG"); env && *env) {
        return load(env, loaded);
    }
    const std::string shipped = shippedConfigPath(driverRoot);
    if (!shipped.empty()) {
        json root;
        if (readJson(shipped, root)) {
            applyJson(root, c);
            any = true;
        }
    }
    // The user file is an override, never a replacement: without this the
    // shipped tuning is silently ignored the moment anyone writes one.
    const std::string user = userConfigPath();
    if (!user.empty() && user != shipped) {
        json root;
        if (readJson(user, root)) {
            applyJson(root, c);
            any = true;
        }
    }
    if (loaded) {
        *loaded = any;
    }
    return c;
}

std::string chaperoneJson(const AppConfig &c) {
    const double hx = c.chaperone.playAreaX * 0.5;
    const double hz = c.chaperone.playAreaZ * 0.5;
    json root;
    root["jsonid"] = "chaperone_info";
    root["json_id"] = "chaperone_info";
    root["version"] = 5;
    root["time"] = "2026-01-01T00:00:00Z";
    json universe;
    universe["collision_bounds"] = json::array(
        {json::array({json::array({-hx, 0.0, -hz}), json::array({hx, 0.0, -hz}),
                      json::array({hx, 0.0, hz}), json::array({-hx, 0.0, hz})})});
    universe["play_area"] = json::array({c.chaperone.playAreaX, c.chaperone.playAreaZ});
    universe["seated"] = json::object({{"translation", json::array({0.0, -c.tracking.eyeHeightMeters, 0.0})},
                                       {"yaw", 0.0}});
    universe["standing"] = json::object({{"translation", json::array({0.0, 0.0, 0.0})},
                                         {"yaw", 0.0}});
    universe["setup_standing2"] =
        json::object({{"translation", json::array({0.0, 0.0, 0.0})}, {"yaw", 0.0}});
    universe["universeID"] = c.chaperone.universeId;
    root["universes"] = json::array({universe});
    return root.dump(2);
}

std::string toJson(const AppConfig &c) {
    json d;
    d["display"]["resolutionX"] = c.display.resolutionX;
    d["display"]["resolutionY"] = c.display.resolutionY;
    d["display"]["refreshHz"] = c.display.refreshHz;
    d["display"]["rotation"] = c.display.rotation;
    d["display"]["ipdMeters"] = c.display.ipdMeters;
    d["display"]["eyeRotationDeg"] = c.display.eyeRotationDeg;
    d["display"]["edidVendorId"] = c.display.edidVendorId;
    d["display"]["renderScale"] = c.display.renderScale;
    d["display"]["renderTargetScale"] = c.display.renderTargetScale;
    d["display"]["distortionMeshResolution"] = c.display.distortionMeshResolution;
    d["display"]["ipdPollMs"] = c.display.ipdPollMs;

    d["distortion"]["maxFovX"] = c.distortion.settings.maxFovX;
    d["distortion"]["maxFovY"] = c.distortion.settings.maxFovY;
    d["distortion"]["offsetX"] = c.distortion.settings.offsetX;
    d["distortion"]["offsetY"] = c.distortion.settings.offsetY;
    d["distortion"]["chromaScale"] = c.distortion.settings.chromaScale;
    json points = json::array();
    for (const auto &p : c.distortion.green) {
        points.push_back({p.degree, p.position});
    }
    d["distortion"]["points"] = points;
    d["battery"]["enabled"] = c.battery.enabled;

    d["eyeTracking"]["enabled"] = c.eyeTracking.enabled;
    d["eyeTracking"]["stream"] = c.eyeTracking.stream;
    d["eyeTracking"]["signX"] = c.eyeTracking.signX;
    d["eyeTracking"]["signY"] = c.eyeTracking.signY;
    d["eyeTracking"]["signZ"] = c.eyeTracking.signZ;
    d["eyeTracking"]["targetMeters"] = c.eyeTracking.targetMeters;
    d["eyeTracking"]["retryMs"] = c.eyeTracking.retryMs;
    d["eyeTracking"]["requireWorn"] = c.eyeTracking.requireWorn;
    d["eyeTracking"]["idleSuspendSeconds"] = c.eyeTracking.idleSuspendSeconds;
    d["eyeTracking"]["autoIpd"] = c.eyeTracking.autoIpd;
    d["eyeTracking"]["autoIpdMinMm"] = c.eyeTracking.autoIpdMinMm;
    d["eyeTracking"]["autoIpdMaxMm"] = c.eyeTracking.autoIpdMaxMm;
    d["eyeTracking"]["autoIpdStepMm"] = c.eyeTracking.autoIpdStepMm;
    d["eyeTracking"]["autoIpdIntervalMs"] = c.eyeTracking.autoIpdIntervalMs;
    d["eyeTracking"]["autoIpdTolerance"] = c.eyeTracking.autoIpdTolerance;
    d["eyeTracking"]["autoIpdMaxGazeSpread"] = c.eyeTracking.autoIpdMaxGazeSpread;
    d["eyeTracking"]["autoIpdSkipIfUnchanged"] = c.eyeTracking.autoIpdSkipIfUnchanged;
    d["eyeTracking"]["autoIpdSkipToleranceMm"] = c.eyeTracking.autoIpdSkipToleranceMm;
    d["eyeTracking"]["autoIpdInvert"] = c.eyeTracking.autoIpdInvert;
    d["proximity"]["enabled"] = c.proximity.enabled;
    d["proximity"]["unwearSeconds"] = c.proximity.unwearSeconds;
    d["buttons"]["enabled"] = c.buttons.enabled;
    d["buttons"]["upPath"] = c.buttons.upPath;
    d["buttons"]["downPath"] = c.buttons.downPath;
    d["audio"]["enabled"] = c.audio.enabled;
    d["audio"]["match"] = c.audio.match;
    d["audio"]["autoSwitch"] = c.audio.autoSwitch;
    d["audio"]["switchProfile"] = c.audio.switchProfile;
    d["audio"]["pollMs"] = c.audio.pollMs;
    d["controller"]["positionFrame"] = c.controller.positionFrame;
    d["controller"]["positionYawDeg"] = c.controller.positionYawDeg;
    d["controller"]["imuToDeviceLeft"] = c.controller.imuToDeviceLeft;
    d["controller"]["imuToDeviceRight"] = c.controller.imuToDeviceRight;
    d["controller"]["hasAnchor"] = c.controller.hasAnchor;
    d["controller"]["anchorX"] = c.controller.anchorX;
    d["controller"]["anchorY"] = c.controller.anchorY;
    d["controller"]["anchorZ"] = c.controller.anchorZ;
    d["controller"]["offsetX"] = c.controller.offsetX;
    d["controller"]["offsetY"] = c.controller.offsetY;
    d["controller"]["offsetZ"] = c.controller.offsetZ;
    d["controller"]["lostMs"] = c.controller.lostMs;
    d["controller"]["frameFix"] = c.controller.frameFix;
    d["controller"]["publishTouch"] = c.controller.publishTouch;
    d["controller"]["debugPose"] = c.controller.debugPose;
    d["controller"]["analogRateHz"] = c.controller.analogRateHz;
    d["controller"]["powerOffOnExit"] = c.controller.powerOffOnExit;
    d["controller"]["powerOffOnStandby"] = c.controller.powerOffOnStandby;
    d["controller"]["genericModel"] = c.controller.genericModel;
    d["controller"]["genericIcons"] = c.controller.genericIcons;
    d["controller"]["useImuToDevice"] = c.controller.useImuToDevice;
    d["controller"]["inputProfile"] = c.controller.inputProfile;
    d["controller"]["hapticScale"] = c.controller.hapticScale;
    d["controller"]["typeLeft"] = c.controller.typeLeft;
    d["controller"]["typeRight"] = c.controller.typeRight;

    d["tracking"]["recenterOnActivate"] = c.tracking.recenterYawOnActivate;
    d["tracking"]["predictionMs"] = c.tracking.predictionSeconds * 1000.0;
    d["tracking"]["devicePosition"] = c.tracking.devicePosition;
    d["tracking"]["deviceVelocityDeadband"] = c.tracking.deviceVelocityDeadband;
    d["tracking"]["deviceVelocityLeakPerSecond"] = c.tracking.deviceVelocityLeakPerSecond;
    d["tracking"]["clearVst"] = c.tracking.clearVst;
    d["tracking"]["imuSensorDelayMs"] = c.tracking.imuSensorDelaySeconds * 1000.0;
    d["tracking"]["halfExposureMs"] = c.tracking.halfExposureSeconds * 1000.0;
    d["tracking"]["levelOnWear"] = c.tracking.levelOnWear;
    d["tracking"]["attitudeFromDevice"] = c.tracking.attitudeFromDevice;
    d["tracking"]["deviceWorldZOffsetDeg"] = c.tracking.deviceWorldZOffsetDeg;
    d["tracking"]["deviceWorldXOffsetDeg"] = c.tracking.deviceWorldXOffsetDeg;
    d["tracking"]["deviceWorldQuat"] = {c.tracking.deviceWorldQuat[0], c.tracking.deviceWorldQuat[1],
                                        c.tracking.deviceWorldQuat[2], c.tracking.deviceWorldQuat[3]};
    d["tracking"]["deviceBodyYRotateDeg"] = c.tracking.deviceBodyYRotateDeg;
    d["tracking"]["deviceYawOffsetDeg"] = c.tracking.deviceYawOffsetDeg;
    d["tracking"]["deviceZRotateDeg"] = c.tracking.deviceZRotateDeg;
    d["tracking"]["recenterYawOnWear"] = c.tracking.recenterYawOnWear;
    d["tracking"]["gravityFusion"] = c.tracking.gravityFusion;
    d["tracking"]["gravityKp"] = c.tracking.gravityKp;
    d["tracking"]["gravityKi"] = c.tracking.gravityKi;
    d["tracking"]["gravitySign"] = c.tracking.gravitySign;
    d["tracking"]["gravityTolerance"] = c.tracking.gravityTolerance;
    d["tracking"]["gravityMaxCorrectionDegPerSec"] = c.tracking.gravityMaxCorrectionDegPerSec;
    d["tracking"]["gravityFromDeviceAttitude"] = c.tracking.gravityFromDeviceAttitude;
    d["tracking"]["gravityMaxRateDegPerSec"] = c.tracking.gravityMaxRateDegPerSec;
    d["tracking"]["levelDelayMs"] = c.tracking.levelDelayMs;
    d["tracking"]["levelMaxAngularRateDegPerSec"] =
        c.tracking.levelMaxAngularRateDegPerSec;
    d["device"]["serialOverride"] = c.device.serialOverride;

    return d.dump(2);
}

namespace {

bool setUserJson(const char *section, const char *key, const json &value) {
    // Panel and guide are separate connections and both can change a setting. The read-modify-write
    // below is the whole file, so two of them interleaved lose one setting.
    static std::mutex writeMutex;
    std::lock_guard<std::mutex> lock(writeMutex);
    const std::string path = userConfigPath();
    if (path.empty()) return false;
    json root = json::object();
    if (FILE *f = std::fopen(path.c_str(), "r")) {
        std::string text;
        char buf[4096];
        while (const size_t n = std::fread(buf, 1, sizeof buf, f)) text.append(buf, n);
        std::fclose(f);
        if (!text.empty()) {
            try {
                root = json::parse(text);
            } catch (const std::exception &e) {
                PMX_WARN("config: %s is not valid JSON (%s), not overwriting it", path.c_str(), e.what());
                return false;
            }
        }
    }
    if (!root.is_object()) return false;
    root[section][key] = value;

    // Written beside the target and renamed: a half-written config is a driver that will not start, and the
    // failure mode has to be "the old file survives", not "there is no file". The temporary is unique (a
    // fixed .tmp lets two writers collide on one name) and is fsynced before the rename, so a power cut
    // cannot leave a rename pointing at an empty file. The directory is fsynced too, which is what makes
    // the rename itself durable.
    std::string temp = path + ".tmp.XXXXXX";
    std::vector<char> tempName(temp.begin(), temp.end());
    tempName.push_back('\0');
    const int fd = ::mkstemp(tempName.data());
    if (fd < 0) return false;
    (void)::fchmod(fd, S_IRUSR | S_IWUSR);
    FILE *f = ::fdopen(fd, "w");
    if (f == nullptr) {
        ::close(fd);
        std::remove(tempName.data());
        return false;
    }
    const std::string text = root.dump(2) + "\n";
    const bool wrote = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    const bool flushed = std::fflush(f) == 0;
    const bool synced = flushed && ::fsync(fd) == 0;
    const bool closed = std::fclose(f) == 0;
    if (!wrote || !flushed || !synced || !closed) {
        std::remove(tempName.data());
        return false;
    }
    if (std::rename(tempName.data(), path.c_str()) != 0) {
        std::remove(tempName.data());
        return false;
    }
    const auto slash = path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "." : path.substr(0, slash);
    if (const int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); dfd >= 0) {
        (void)::fsync(dfd);
        ::close(dfd);
    }
    return true;
}

} // namespace

bool setUserBool(const char *section, const char *key, bool value) {
    return setUserJson(section, key, json(value));
}

bool setUserNumber(const char *section, const char *key, double value) {
    return setUserJson(section, key, json(value));
}

bool setUserString(const char *section, const char *key, const std::string &value) {
    return setUserJson(section, key, json(value));
}

std::string describeUserSetting(const char *section, const char *key) {
    const std::string path = userConfigPath();
    json root;
    if (path.empty() || !readJson(path, root)) return "not stored";
    const json *at = &root;
    for (const char *part : {section, key}) {
        if (!at->is_object() || !at->contains(part)) return "not stored";
        at = &(*at)[part];
    }
    return at->dump();
}

} // namespace pimax::config
