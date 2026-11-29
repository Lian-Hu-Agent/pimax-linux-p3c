// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "ControllerDevice.h"

#include "../common/Log.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstring>
#include <ctime>
#include <string>
#include <numbers>

namespace pimax {
namespace {

double hostSeconds() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

vr::HmdQuaternion_t toHmdQuat(const Quat &q) { return {q.w, q.x, q.y, q.z}; }

} // namespace

ControllerDevice::ControllerDevice(HeadsetDevice &headset,
                                   const config::ControllerConfig &config, int index,
                                   std::string serial)
    : headset_(headset), config_(config), index_(index), serial_(std::move(serial)) {}

ControllerDevice::~ControllerDevice() = default;

vr::EVRInitError ControllerDevice::Activate(uint32_t objectId) {
    objectId_ = objectId;
    active_ = true;

    container_ = vr::VRProperties()->TrackedDeviceToPropertyContainer(objectId_);
    applyProperties(container_);
    setupInput();

    PMX_INFO("controller: %s activated (object %u, container %llu)", serial_.c_str(), objectId_,
             static_cast<unsigned long long>(container_));
    return vr::VRInitError_None;
}

void ControllerDevice::applyProperties(vr::PropertyContainerHandle_t container) {
    auto *props = vr::VRProperties();
    if (props == nullptr || container == vr::k_ulInvalidPropertyContainer) {
        return;
    }
    const bool left = index_ == 0;
    props->SetInt32Property(container, vr::Prop_ControllerRoleHint_Int32,
                            left ? vr::TrackedControllerRole_LeftHand
                                 : vr::TrackedControllerRole_RightHand);
    const std::string &type = left ? config_.typeLeft : config_.typeRight;
    props->SetStringProperty(container, vr::Prop_ControllerType_String, type.c_str());
    // Pimax's own render models, shipped in this driver's resources. Copied unmodified from
    // a Pimax Play installation; see resources/rendermodels/README.md for provenance.
    if (config_.genericModel) {
        // Bisect mode: no custom model, no custom icons. Nothing of ours is uploaded, so if the
        // compositor still aborts, the upload is SteamVR's own.
        props->SetStringProperty(container, vr::Prop_RenderModelName_String,
                                 "generic_controller");
    } else {
        const std::string model = left ? "crystal_controller_left" : "crystal_controller_right";
        props->SetStringProperty(container, vr::Prop_RenderModelName_String,
                                 ("{pimax}" + model).c_str());
    }
    loadRenderModelTip();
    // Without this, CreateBooleanComponent/CreateScalarComponent fail with
    // VRInputError_InvalidParam and the controller has no inputs at all.
    props->SetStringProperty(container, vr::Prop_InputProfilePath_String,
                             config_.inputProfile.c_str());
    props->SetStringProperty(container, vr::Prop_ManufacturerName_String, "Pimax");
    // Battery comes from the relayed report, like the headset's own.
    props->SetBoolProperty(container, vr::Prop_DeviceProvidesBatteryStatus_Bool, true);
    // Only claim the device can be powered off if we are willing to act on EnterStandby. Claiming
    // it while ignoring the request would offer a UI action that silently does nothing.
    props->SetBoolProperty(container, vr::Prop_DeviceCanPowerOff_Bool, config_.powerOffOnStandby);

}

void ControllerDevice::loadRenderModelTip() {
    // SteamVR expects the pose at the origin of the render model. The model's "tip"
    // component says where the grip actually is, so the driver publishes the inverse of
    // that transform as qDriverFromHeadRotation/vecDriverFromHeadTranslation - exactly what
    // the reference driver does with the same file.
    auto *resources = vr::VRResources();
    if (resources == nullptr) {
        return;
    }
    const std::string model = index_ == 0 ? "crystal_controller_left" : "crystal_controller_right";
    const std::string path = "{pimax}/rendermodels/" + model + "/" + model + ".json";
    const uint32_t length = resources->LoadSharedResource(path.c_str(), nullptr, 0);
    if (length == 0) {
        PMX_WARN("controller: render model description %s not found", path.c_str());
        return;
    }
    std::string text(length, '\0');
    if (resources->LoadSharedResource(path.c_str(), text.data(), length) == 0) {
        return;
    }
    try {
        const auto doc = nlohmann::json::parse(text, nullptr, true, true);
        const auto &local = doc.at("components").at("tip").at("component_local");
        const auto origin = local.at("origin").get<std::vector<float>>();
        const auto rot = local.at("rotate_xyz").get<std::vector<float>>();
        if (origin.size() < 3 || rot.size() < 3) {
            PMX_WARN("controller: render model %s tip has %zu origin and %zu rotation values,"
                     " expected at least 3 each", model.c_str(), origin.size(), rot.size());
            return;
        }
        constexpr float kDeg = std::numbers::pi_v<float> / 180.0f;
        const Quat rx = Quat::fromAxisAngle(Vec3{1, 0, 0}, rot[0] * kDeg);
        const Quat ry = Quat::fromAxisAngle(Vec3{0, 1, 0}, rot[1] * kDeg);
        const Quat rz = Quat::fromAxisAngle(Vec3{0, 0, 1}, rot[2] * kDeg);
        const Quat tip = (rz * rx * ry).normalized();
        const Quat inverse = tip.conjugate();
        const Vec3 t{origin[0], origin[1], origin[2]};
        const Vec3 neg = inverse.rotate(Vec3{-t.x, -t.y, -t.z});
        driverFromHeadRotation_ = inverse;
        driverFromHeadTranslation_ = neg;
        PMX_INFO("controller: %s tip origin=(%.3f %.3f %.3f) rot=(%.2f %.2f %.2f)",
                 model.c_str(), t.x, t.y, t.z, rot[0], rot[1], rot[2]);
    } catch (const std::exception &e) {
        PMX_WARN("controller: could not parse render model %s: %s", path.c_str(), e.what());
    }
}

bool ControllerDevice::setupInput() {
    auto *input = vr::VRDriverInput();
    if (input == nullptr) {
        PMX_WARN("controller: no input interface, publishing pose only");
        return false;
    }
    const auto make = [&](vr::VRInputComponentHandle_t &handle, const char *path,
                          vr::EVRScalarType scalar, vr::EVRScalarUnits units, bool isBoolean) {
        // Already created on a previous attempt: leave it alone, creating it twice is an
        // error and the handle would be lost.
        if (handle != vr::k_ulInvalidInputComponentHandle) {
            return;
        }
        vr::EVRInputError err =
            // These take the property *container*, not the device id: passing the id
            // fails with "Invalid parameter unDevice" and the device ends up with no
            // inputs, which also stops SteamVR from showing it as a controller.
            isBoolean ? input->CreateBooleanComponent(container_, path, &handle)
                      : input->CreateScalarComponent(container_, path, &handle, scalar, units);
        if (err != vr::VRInputError_None) {
            handle = vr::k_ulInvalidInputComponentHandle;
        }
    };
    // Paths follow SteamVR's oculus_touch profile ({oculus}/input/touch_profile.json), which is
    // what Pimax's Windows driver uses and the only profile whose input set matches this
    // hardware: A/B on the right, X/Y on the left, joystick with click and touch, trigger and
    // grip as value + touch, plus a thumb rest. The knuckles profile it replaced has no X/Y and
    // no thumb rest, which is why those inputs were simply absent from the bindings UI.
    const bool isLeft = index_ == 0;
    if (isLeft) {
        make(xClick_, "/input/x/click", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
        make(yClick_, "/input/y/click", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
        make(xTouch_, "/input/x/touch", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
        make(yTouch_, "/input/y/touch", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
    } else {
        make(aClick_, "/input/a/click", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
        make(bClick_, "/input/b/click", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
        make(aTouch_, "/input/a/touch", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
        make(bTouch_, "/input/b/touch", vr::VRScalarType_Absolute,
             vr::VRScalarUnits_NormalizedOneSided, true);
    }
    make(triggerClick_, "/input/trigger/click", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(triggerTouch_, "/input/trigger/touch", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(gripClick_, "/input/grip/click", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(gripTouch_, "/input/grip/touch", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(stickClick_, "/input/joystick/click", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(stickTouch_, "/input/joystick/touch", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(thumbrestTouch_, "/input/thumbrest/touch", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(systemClick_, "/input/system/click", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    // The Pimax button (marked "pi" on the housing) is hardware-specific: Windows uses it to open
    // Pimax Play. It is registered under a path of its own so the state is readable and bindable,
    // and deliberately left unbound - no SteamVR action reads it, so pressing it does nothing until
    // the Pimax Control panel exists to use it. Bytes 0x3B and 0x3C, bit 0x40, measured from three
    // presses: the same bit carries the press and the capacitive touch, unlike menu which has none.
    make(pimaxClick_, "/input/pimax/click", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    make(pimaxTouch_, "/input/pimax/touch", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, true);
    if (input->CreateHapticComponent(container_, "/output/haptic", &haptic_) !=
        vr::VRInputError_None) {
        haptic_ = vr::k_ulInvalidInputComponentHandle;
    }
    make(triggerValue_, "/input/trigger/value", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, false);
    make(gripValue_, "/input/grip/value", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedOneSided, false);
    make(stickX_, "/input/joystick/x", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedTwoSided, false);
    make(stickY_, "/input/joystick/y", vr::VRScalarType_Absolute,
         vr::VRScalarUnits_NormalizedTwoSided, false);
    // SteamVR registers the controller's input profile slightly after it asks the
    // driver for the device, and Create*Component fails with InvalidParam until then.
    // Report readiness only when every component exists, and let runFrame retry.
    const vr::VRInputComponentHandle_t all[] = {
        triggerClick_, triggerTouch_, gripClick_, gripTouch_, stickClick_, stickTouch_,
        thumbrestTouch_, systemClick_, pimaxClick_, pimaxTouch_, triggerValue_, gripValue_,
        stickX_, stickY_,
        isLeft ? xClick_ : aClick_, isLeft ? yClick_ : bClick_,
        isLeft ? xTouch_ : aTouch_, isLeft ? yTouch_ : bTouch_};
    for (auto handle : all) {
        if (handle == vr::k_ulInvalidInputComponentHandle) {
            return false;
        }
    }
    return true;
}

void ControllerDevice::updateInput(const DirectXR2::ControllerSample &sample) {
    auto *input = vr::VRDriverInput();
    if (!inputReady_ || input == nullptr) {
        return;
    }
    const bool flagsChanged = config_.publishTouch && sample.flags != publishedFlags_;
    const bool stickChanged =
        sample.stickX != publishedStickX_ || sample.stickY != publishedStickY_;
    if (sample.buttons == publishedButtons_ && !flagsChanged && !stickChanged &&
        sample.trigger == publishedTrigger_ && sample.grip == publishedGrip_) {
        return;
    }
    if (sample.buttons != publishedButtons_ || flagsChanged) {
        PMX_INFO("controller: %s buttons=0x%02X flags=0x%02X", serial_.c_str(), sample.buttons,
                 sample.flags);
    }
    ++inputUpdates_;
    publishedButtons_ = sample.buttons;
    publishedStickX_ = sample.stickX;
    publishedStickY_ = sample.stickY;
    publishedFlags_ = sample.flags;
    publishedTrigger_ = sample.trigger;
    publishedGrip_ = sample.grip;
    // Byte 0x3B: A/X, B/Y, menu, joystick click. Byte 0x3C: 0x10 trigger, 0x20 grip.
    // Publishing all fourteen components on every change is what turned a trigger squeeze into a
    // flood: the analog bytes ramp, so a single slow press produces a publish per frame for its
    // whole travel. Only the components whose value actually changed are sent now, and the analog
    // ones are additionally capped - once per runFrame is all SteamVR can use anyway.
    const auto setBool = [&](int slot, vr::VRInputComponentHandle_t handle, bool value) {
        if (handle == vr::k_ulInvalidInputComponentHandle) {
            return;
        }
        if (boolValid_ && lastBool_[slot] == value) {
            return;
        }
        lastBool_[slot] = value;
        ++componentUpdates_;
        input->UpdateBooleanComponent(handle, value, 0.0);
    };
    // Face buttons: the same two bits are A/B on the right hand and X/Y on the left, which is
    // exactly how Oculus Touch is laid out.
    const bool isLeft = index_ == 0;
    const auto face1 = isLeft ? xClick_ : aClick_;
    const auto face2 = isLeft ? yClick_ : bClick_;
    const auto face1Touch = isLeft ? xTouch_ : aTouch_;
    const auto face2Touch = isLeft ? yTouch_ : bTouch_;
    setBool(0, face1, (sample.buttons & 0x01) != 0);
    setBool(1, face2, (sample.buttons & 0x02) != 0);
    // The menu button doubles as system: this hardware has no separate one, and without a system
    // input SteamVR never offers the dashboard or the laser pointer.
    setBool(2, systemClick_, (sample.buttons & 0x04) != 0);
    setBool(3, stickClick_, (sample.buttons & 0x08) != 0);
    // Press comes from the travel bytes; the flag bits are touch only, which is why a resting
    // finger used to read as a full pull.
    setBool(4, triggerClick_, sample.trigger > 128);
    setBool(5, gripClick_, sample.grip > 128);
    if (config_.publishTouch) {
        setBool(6, triggerTouch_, (sample.flags & 0x10) != 0);
        setBool(7, gripTouch_, (sample.flags & 0x20) != 0);
        setBool(8, face1Touch, (sample.flags & 0x01) != 0);
        setBool(9, face2Touch, (sample.flags & 0x02) != 0);
        setBool(10, stickTouch_, (sample.flags & 0x08) != 0);
        setBool(11, thumbrestTouch_, false);
        // Published but unbound, by design: see the note in setupInput.
        setBool(12, pimaxClick_, (sample.buttons & 0x40) != 0);
        setBool(13, pimaxTouch_, (sample.flags & 0x40) != 0);
    }
    // Analogs: at most once per runFrame, and only when the value moved.
    const double nowScalar = hostSeconds();
    const double analogInterval =
        config_.analogRateHz > 0.0 ? 1.0 / config_.analogRateHz : 0.0;
    const bool scalarAllowed = (nowScalar - lastScalarTime_) >= analogInterval;
    const auto setScalar = [&](int slot, vr::VRInputComponentHandle_t handle, float value) {
        if (handle == vr::k_ulInvalidInputComponentHandle) {
            return;
        }
        if (scalarValid_ && lastScalar_[slot] == value) {
            return;
        }
        if (!scalarAllowed) {
            return; // the next frame will carry the latest value
        }
        lastScalar_[slot] = value;
        ++componentUpdates_;
        input->UpdateScalarComponent(handle, value, 0.0);
    };
    setScalar(0, triggerValue_, static_cast<float>(sample.trigger) / 255.0f);
    setScalar(1, gripValue_, static_cast<float>(sample.grip) / 255.0f);
    // The joystick is signed 8-bit with 0 at centre and +-127 at the extremes, so the published
    // range is a plain division. No deadzone: the stick returns to exactly 0 and stays there, and
    // adding a deadzone would only make small deliberate movements disappear.
    const auto stickValue = [](int8_t v) {
        const float f = static_cast<float>(v) * (1.0f / 127.0f);
        return f > 1.0f ? 1.0f : (f < -1.0f ? -1.0f : f);
    };
    setScalar(2, stickX_, stickValue(sample.stickX));
    setScalar(3, stickY_, stickValue(sample.stickY));
    if (scalarAllowed) {
        lastScalarTime_ = nowScalar;
    }
    boolValid_ = true;
    scalarValid_ = true;
}

void ControllerDevice::Deactivate() {
    active_ = false;
    PMX_INFO("controller: %s deactivated", serial_.c_str());
}

void ControllerDevice::EnterStandby() {
    // SteamVR calls this when the device has been asked to power off - the "power off controller"
    // action and, when configured, its controller idle timeout. The controller is powered through
    // the headset's radio, so the command goes to the headset.
    if (!config_.powerOffOnStandby) {
        PMX_INFO("controller %s: standby requested, powerOffOnStandby is off - ignoring",
                 serial_.c_str());
        return;
    }
    const bool ok = headset_.powerOffController(index_);
    PMX_INFO("controller %s: standby requested, power off %s", serial_.c_str(),
             ok ? "sent" : "failed");
}

void *ControllerDevice::GetComponent(const char *componentNameAndVersion) {
    if (componentNameAndVersion == nullptr) {
        return nullptr;
    }
    // No controller component: input goes through IVRDriverInput components created in
    // setupInput(), which is the modern path. Returning null is the documented answer
    // for a driver that provides none.
    return nullptr;
}

void ControllerDevice::DebugRequest(const char *request, char *responseBuffer,
                                    uint32_t responseBufferSize) {
    (void)request;
    if (responseBuffer != nullptr && responseBufferSize > 0) {
        responseBuffer[0] = '\0';
    }
}

void ControllerDevice::runFrame() {
    if (!active_) {
        return;
    }
    if (!inputReady_) {
        const double now = hostSeconds();
        // Retry at 2 Hz: the profile lands shortly after activation, so a handful of
        // attempts is all this needs.
        if (now - lastInputAttempt_ > 0.5) {
            lastInputAttempt_ = now;
            inputReady_ = setupInput();
            if (inputReady_) {
                PMX_INFO("controller: %s input components created", serial_.c_str());
            }
        }
    }
    {
        // Once a second, report how many component updates this controller published. A healthy
        // number is a handful; hundreds means the raw bytes are jittering and every sample is
        // being forwarded to SteamVR.
        const double now = hostSeconds();
        if (lastRateLog_ == 0.0) {
            lastRateLog_ = now;
        } else if (now - lastRateLog_ >= 1.0) {
            if (inputUpdates_ > 0) {
                // Both numbers matter: publishes are frames where something changed, component
                // updates are the individual calls SteamVR has to process.
                PMX_INFO("input: %s %d publish(es), %d component update(s) in %.2fs",
                         serial_.c_str(), inputUpdates_, componentUpdates_, now - lastRateLog_);
            }
            inputUpdates_ = 0;
            componentUpdates_ = 0;
            lastRateLog_ = now;
        }
    }
    DirectXR2::ControllerSample sample;
    uint64_t sequence = 0;
    if (!headset_.latestController(index_, sample, &sequence)) {
        return;
    }
    if (sequence == lastSequence_) {
        // Nothing new: still publish, so a controller that goes quiet is marked out of
        // range instead of being frozen at its last pose.
        pushPose();
        return;
    }
    const double now = hostSeconds();
    if (!haveLast_) {
        // One line per controller at first sample: proves the relay is alive and shows
        // the raw frame the pose is being built from, which is what to compare against
        // when the orientation constant needs tuning.
        PMX_INFO("controller: %s tracking p=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f) "
                 "buttons=0x%02X flags=0x%02X battery=%u",
                 index_ == 0 ? "left" : "right", sample.px, sample.py, sample.pz, sample.qx,
                 sample.qy, sample.qz, sample.qw, sample.buttons, sample.flags, sample.battery);
    }
    // Byte 61 of the relayed report is the battery, in percent (observed: 61, 55). The container
    // advertises Prop_DeviceProvidesBatteryStatus_Bool, so SteamVR was showing a battery indicator
    // with no value behind it until this was published.
    if (sample.battery > 0 && sample.battery <= 100 && sample.battery != lastBatteryPercent_) {
        lastBatteryPercent_ = sample.battery;
        if (container_ != vr::k_ulInvalidPropertyContainer && vr::VRProperties()) {
            vr::VRProperties()->SetFloatProperty(container_, vr::Prop_DeviceBatteryPercentage_Float,
                                                 static_cast<float>(sample.battery) / 100.0f);
            PMX_INFO("controller: %s battery %u%%", index_ == 0 ? "left" : "right",
                     static_cast<unsigned>(sample.battery));
        }
    }
    last_ = sample;
    haveLast_ = true;
    lastSampleTime_ = now;
    lastSequence_ = sequence;
    updateInput(sample);
    pushPose();
}

void ControllerDevice::pushPose() {
    // This driver publishes poses rather than letting SteamVR poll GetPose, which is
    // what the headset device does. A controller that only implemented the polled path
    // was registered and had inputs, but SteamVR never asked it for a pose and so never
    // showed it at all.
    if (vr::VRServerDriverHost() == nullptr) {
        return;
    }
    cachedPose_ = GetPose();
    vr::VRServerDriverHost()->TrackedDevicePoseUpdated(objectId_, cachedPose_,
                                                      sizeof(cachedPose_));
}

vr::DriverPose_t ControllerDevice::makeLostPose() const {
    vr::DriverPose_t pose{};
    pose.poseIsValid = false;
    pose.deviceIsConnected = true;
    pose.result = vr::TrackingResult_Running_OutOfRange;
    pose.qRotation = {1, 0, 0, 0};
    pose.qWorldFromDriverRotation = {1, 0, 0, 0};
    return pose;
}

vr::DriverPose_t ControllerDevice::makePose() {
    vr::DriverPose_t pose{};
    pose.deviceIsConnected = true;
    pose.result = vr::TrackingResult_Running_OK;
    pose.poseIsValid = true;
    pose.poseTimeOffset = 0.0;
    // Both universe transforms stay identity: the relayed pose is published as it arrives, so
    // there is nothing for SteamVR to undo. The render model's tip offset is a *rendering*
    // detail (where the mesh sits in the hand) and is the only thing still applied here, and
    // only to the model, not to the tracking pose.
    // Same universe declaration as the headset: one frame, stated once, not a pose transform.
    pose.qWorldFromDriverRotation = headset_.worldFromDriverQuat();
    // Identity, deliberately. These fields describe where the *device origin* sits relative to
    // the head for prediction - they are not a place to offset a render model. Feeding the
    // model's tip transform through here rotated the tracked pose itself by its -35.65 degrees
    // about X: with the controllers lying flat, their up axis reads 34.8 degrees off vertical,
    // and removing exactly that rotation puts it back to 0.995. The model's own component data
    // (shipped in the model .json) is what positions the mesh in the hand.
    pose.qDriverFromHeadRotation = {1, 0, 0, 0};
    pose.vecDriverFromHeadTranslation[0] = 0;
    pose.vecDriverFromHeadTranslation[1] = 0;
    pose.vecDriverFromHeadTranslation[2] = 0;

    // The relayed pose, taken as truth: this is the packet's position and quaternion, with one
    // optional frame conversion and nothing else. No anchor, no world rotation, no eye height,
    // no recentring, no mount matrix.
    const Vec3 localPos{last_.px, last_.py, last_.pz};
    const Quat localQ{last_.qx, last_.qy, last_.qz, last_.qw};

    // The full controller transform, determined against an objective criterion rather than by
    // eye: two identical controllers resting on one desk must have their *meshes* touching one
    // common plane. Under the old chain they were 210 mm apart (one floating 100 mm above the
    // desk, the other 110 mm through it). With the composition below they agree to 5 mm, and
    // both origins land at the same height with the pair separated only along Z - exactly the
    // side-by-side placement.
    //
    //   q_world = W^-1 * q_raw * ImuToDevice^T        (W = the declared world-from-driver)
    //   p_world = W^-1 * (p_raw - ImuToDevice^T * t)
    //
    // W^-1 is there because qWorldFromDriverRotation applies to every device: the headset's
    // stream needs W to become Y-up, so the controllers must be pre-multiplied by its inverse
    // or they are rolled by the same amount. ImuToDevice^T is the factory per-hand mount, which
    // the Windows side applies too (pi_server loads controller_params.json), and being mirrored
    // between hands it is the reason no single shared correction ever worked.
    // Published in the same frame as the headset so SteamVR's qWorldFromDriverRotation applies
    // to both; the fixed convention correction below is pre-multiplied here, inside W^-1, so it
    // acts as a WORLD-space rotation (the app ends up seeing W * W^-1 * fix * q = fix * q).
    const vr::HmdQuaternion_t wfd = headset_.worldFromDriverQuat();
    const Quat worldFromDriver{static_cast<float>(wfd.x), static_cast<float>(wfd.y),
                              static_cast<float>(wfd.z), static_cast<float>(wfd.w)};

    Quat q = localQ.normalized();
    Vec3 p = localPos;
    if (config_.useImuToDevice) {
        const float *m = index_ == 0 ? config_.imuToDeviceLeft : config_.imuToDeviceRight;
        float rot[3][3];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                rot[r][c] = m[r * 4 + c];
            }
        }
        const Quat imuToDevice = Quat::fromMatrix3x3(rot).normalized();
        const Quat deviceFromImu = imuToDevice.conjugate();
        const Vec3 t{m[3], m[7], m[11]};
        q = (q * deviceFromImu).normalized();
        p = Vec3{p.x - deviceFromImu.rotate(t).x, p.y - deviceFromImu.rotate(t).y,
                 p.z - deviceFromImu.rotate(t).z};
    }
    // Published in the SAME frame as the headset, so SteamVR's qWorldFromDriverRotation applies
    // to both - which is the point of the two streams living in one map. An earlier version
    // pre-multiplied by W^-1 and let SteamVR apply W; that cancels to a pure 180 degree yaw
    // error, which no height, coplanarity or tilt test can see, but which turns the pointing
    // direction around - so the two lasers crossed instead of pointing away.

    // Optional fixed convention correction, named rather than numeric so the intent is readable
    // in the config. Applied to the attitude only: the position path is verified separately.
    Quat fixQuat = Quat::identity();
    {
        constexpr float kHalfPi = std::numbers::pi_v<float> / 2.0f;
        const std::string &f = config_.frameFix;
        auto axisAngle = [](Vec3 axis, float radians) { return Quat::fromAxisAngle(axis, radians); };
        Quat fix = Quat::identity();
        if (f == "x90") fix = axisAngle({1, 0, 0}, kHalfPi);
        else if (f == "x-90") fix = axisAngle({1, 0, 0}, -kHalfPi);
        else if (f == "y90") fix = axisAngle({0, 1, 0}, kHalfPi);
        else if (f == "y-90") fix = axisAngle({0, 1, 0}, -kHalfPi);
        else if (f == "z90") fix = axisAngle({0, 0, 1}, kHalfPi);
        else if (f == "z-90") fix = axisAngle({0, 0, 1}, -kHalfPi);
        else if (f == "x180") fix = axisAngle({1, 0, 0}, 2.0f * kHalfPi);
        else if (f == "y180") fix = axisAngle({0, 1, 0}, 2.0f * kHalfPi);
        else if (f == "z180") fix = axisAngle({0, 0, 1}, 2.0f * kHalfPi);
        fixQuat = fix;
    }
    // Position, by contrast, needs W^-1: published raw it lands 0.57 m below the headset, while
    // the pose data is verified correct at these heights (both controllers on the desk plane).
    // W^-1 first, then the optional body/world fix, so the app ends up seeing fix * q_raw * C^T.
    // Leaving W in (or mixing it with a quarter turn) collapses into a 120 degree rotation about
    // (1,1,1) - an axis PERMUTATION, which is why rolling the controller about its long axis made
    // the model pitch instead.
    const Quat worldQ = (worldFromDriver.conjugate() * fixQuat * q).normalized();
    const Vec3 worldPos = worldFromDriver.conjugate().rotate(p);

    if (config_.debugPose && ++debugCount_ % 90 == 0) {
        PMX_INFO("DEVDBG %s rawp=(%+.3f %+.3f %+.3f) rawq=(%+.3f %+.3f %+.3f %+.3f) "
                 "pubp=(%+.3f %+.3f %+.3f) pubq=(%+.3f %+.3f %+.3f %+.3f)",
                 serial_.c_str(), localPos.x, localPos.y, localPos.z, localQ.x, localQ.y,
                 localQ.z, localQ.w, worldPos.x, worldPos.y, worldPos.z, worldQ.x, worldQ.y,
                 worldQ.z, worldQ.w);
    }
    pose.qRotation = toHmdQuat(worldQ);
    pose.vecPosition[0] = worldPos.x;
    pose.vecPosition[1] = worldPos.y;
    pose.vecPosition[2] = worldPos.z;

    // Velocity and angular velocity are the derivatives of the *world* pose, so they are
    // computed here after composition rather than from the raw relayed deltas.
    const double now = hostSeconds();
    // SteamVR rejects a whole pose when its velocity fields are implausible, which is how
    // the controllers came to be permanently OutOfRange while their position and rotation
    // were both fine. A discontinuity - a recentre, or two pushes inside the same frame -
    // divided by a tiny dt produces exactly that. Require a sane interval, and treat a jump
    // as a discontinuity rather than as motion.
    const double dt = now - lastWorldPoseTime_;
    const float jump = std::sqrt((worldPos.x - lastWorldPos_.x) * (worldPos.x - lastWorldPos_.x) +
                                 (worldPos.y - lastWorldPos_.y) * (worldPos.y - lastWorldPos_.y) +
                                 (worldPos.z - lastWorldPos_.z) * (worldPos.z - lastWorldPos_.z));
    // Estimate velocity against a sample one window old rather than against the immediately
    // previous one. Adjacent samples are ~3 ms apart and carry ~0.3 mm of SLAM noise, so
    // differencing them yields ~0.1 m/s of noise; SteamVR predicts a frame (~11 ms) ahead with
    // that and the render model visibly buzzes by about a millimetre. Over 25 ms the same noise
    // averages down by roughly sqrt(8) while costing only 25 ms of prediction lag.
    PoseSample cur{now, worldPos, worldQ};
    history_.push_back(cur);
    if (history_.size() > 64) {
        history_.erase(history_.begin());
    }
    if (haveWorldPose_ && (jump >= 0.5f || dt >= 0.25 || dt <= 0.0)) {
        history_.clear();          // discontinuity: start the window again
        history_.push_back(cur);
    }
    const double window = static_cast<double>(config_.velocityWindowMs) / 1000.0;
    const PoseSample *ref = nullptr;
    if (window > 0.0) {
        // Oldest sample that is at least one window back, else the oldest we have.
        for (const auto &s : history_) {
            if (now - s.t >= window) {
                ref = &s;
            } else {
                break;
            }
        }
    }
    if (!ref && haveWorldPose_) {
        ref = &history_.front();
    }
    const double vdt = ref ? (now - ref->t) : 0.0;
    if (config_.publishVelocity && ref && vdt > 0.005 && vdt < 0.25) {
        const float inv = static_cast<float>(1.0 / vdt);
        pose.vecVelocity[0] = (worldPos.x - ref->pos.x) * inv;
        pose.vecVelocity[1] = (worldPos.y - ref->pos.y) * inv;
        pose.vecVelocity[2] = (worldPos.z - ref->pos.z) * inv;
        const Quat dq = worldQ * ref->q.conjugate();
        const float angle = 2.0f * std::acos(std::fmin(1.0f, std::fabs(dq.w)));
        const float sign = dq.w >= 0.0f ? 1.0f : -1.0f;
        const float s = (angle > 1e-5f) ? (sign * angle * inv / std::sin(angle * 0.5f))
                                        : (2.0f * inv);
        pose.vecAngularVelocity[0] = dq.x * s;
        pose.vecAngularVelocity[1] = dq.y * s;
        pose.vecAngularVelocity[2] = dq.z * s;
    }
    // Clamp to physically plausible magnitudes. Values beyond these are artefacts, and an
    // artefact costs the whole pose rather than just the prediction.
    const auto clamp3 = [](double *v, double limit) {
        const double m = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!std::isfinite(m) || m > limit) {
            const double k = (std::isfinite(m) && m > 1e-6) ? (limit / m) : 0.0;
            v[0] *= k;
            v[1] *= k;
            v[2] *= k;
        }
    };
    clamp3(&pose.vecVelocity[0], 10.0);
    clamp3(&pose.vecAngularVelocity[0], 30.0);
    lastWorldPos_ = worldPos;
    lastWorldQ_ = worldQ;
    lastWorldPoseTime_ = now;
    haveWorldPose_ = true;
    return pose;
}

vr::DriverPose_t ControllerDevice::GetPose() {
    if (!active_ || !haveLast_) {
        return makeLostPose();
    }
    const double age = hostSeconds() - lastSampleTime_;
    if (age * 1000.0 > static_cast<double>(config_.lostMs)) {
        return makeLostPose();
    }
    const vr::HmdQuaternion_t level = headset_.worldFromDriverQuat();
    if (poseCached_ && poseSeq_ == lastSequence_ && poseLevel_.w == level.w && poseLevel_.x == level.x &&
        poseLevel_.y == level.y && poseLevel_.z == level.z) {
        return cachedPose_;
    }
    cachedPose_ = makePose();
    poseCached_ = true;
    poseSeq_ = lastSequence_;
    poseLevel_ = level;
    return cachedPose_;
}

} // namespace pimax
