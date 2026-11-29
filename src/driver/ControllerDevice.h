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

#include "../imu/Quat.h"
#include "../transport/DirectXR2.h"
#include "Config.h"
#include "HeadsetDevice.h"

#include <cstdint>
#include <string>
#include <vector>

#include <openvr_driver.h>

namespace pimax {

// A tracked controller whose pose comes from the headset. The XR2 runs the controller
// SLAM from its own cameras (~30 fps of images, ~1 kHz of controller IMU, per the
// device's log) and relays each hand over the HID interface we already read, so
// nothing here tracks anything - it converts the relayed pose into the driver frame and
// publishes it.
//
// The digital inputs are wired from the button bits at offsets 0x3B/0x3C. The analog
// trigger, grip and joystick are stubs that stay at zero: no capture under any
// condition has ever shown an analog value in this payload, so inventing one would be
// guessing. The components exist so wiring them is a local change once a source is
// found.
class ControllerDevice : public vr::ITrackedDeviceServerDriver {
public:
    ControllerDevice(HeadsetDevice &headset, const config::ControllerConfig &config,
                     int index, std::string serial);
    virtual ~ControllerDevice();

    vr::EVRInitError Activate(uint32_t objectId) override;
    void Deactivate() override;
    void EnterStandby() override;
    void *GetComponent(const char *componentNameAndVersion) override;
    void DebugRequest(const char *request, char *responseBuffer,
                      uint32_t responseBufferSize) override;
    vr::DriverPose_t GetPose() override;

    // Polls the transport and refreshes pose, velocities and input.
    void runFrame();

    const std::string &serialNumber() const { return serial_; }
    bool active() const { return active_; }
    // What the settings panel shows: the battery the device reports, and whether samples are arriving at
    // all. Pose validity is a separate question and already goes to SteamVR.
    unsigned batteryPercent() const {
        return lastBatteryPercent_ == 0xFFFFFFFFu ? 0u : lastBatteryPercent_;
    }
    bool trackingNow(double now) const { return active_ && lastSampleTime_ > 0.0 && (now - lastSampleTime_) < 0.5; }

private:
    void applyProperties(vr::PropertyContainerHandle_t container);
    void loadRenderModelTip();
    bool setupInput();
    void updateInput(const DirectXR2::ControllerSample &sample);
    void pushPose();
    vr::DriverPose_t makeLostPose() const;
    vr::DriverPose_t makePose();

    HeadsetDevice &headset_;
    config::ControllerConfig config_;
    int index_; // 0 = left, 1 = right
    std::string serial_;
    uint32_t objectId_ = 0;
    vr::PropertyContainerHandle_t container_ = vr::k_ulInvalidPropertyContainer;
    unsigned lastBatteryPercent_ = 0xFFFFFFFFu;   // sentinel: nothing published yet
    bool active_ = false;
    bool inputReady_ = false;
    double lastInputAttempt_ = 0.0;

    uint64_t lastSequence_ = 0;
    DirectXR2::ControllerSample last_{};
    // Debounce state for the capacitive touch bits: they chatter around 10 Hz while a control is
    // held, and every transition makes SteamVR re-evaluate the controller's component states.
    // A transition is only published once several consecutive samples agree.
    // Last value actually pushed for each component, so an unchanged component is never re-sent.
    bool lastBool_[16] = {};   // slots 0..13 in use; see updateInput
    float lastScalar_[4] = {};
    bool boolValid_ = false;
    bool scalarValid_ = false;
    double lastScalarTime_ = 0.0;
    // Input publish rate, so "is the driver flooding SteamVR" is measurable instead of guessed.
    int inputUpdates_ = 0;
    int componentUpdates_ = 0;
    double lastRateLog_ = 0.0;
    uint8_t publishedTrigger_ = 0;
    uint8_t publishedGrip_ = 0;
    bool haveLast_ = false;
    double lastSampleTime_ = 0.0;
    Quat lastQ_ = Quat::identity();
    vr::DriverPose_t cachedPose_{};
    // makePose() is a pure function of (sample, universe), and the runtime asks for a pose more often than a
    // new sample arrives - 338 samples a second per hand, but two GetPose calls per frame plus the one pushPose
    // makes. Rebuilding identical matrices was the single most frequent piece of arithmetic in the driver.
    bool poseCached_ = false;
    uint64_t poseSeq_ = ~0ull;
    vr::HmdQuaternion_t poseLevel_{1.0, 0.0, 0.0, 0.0};
    // World-frame pose and time, for computing the world velocity and angular velocity
    // after composition with the headset pose.
    // Short history used to estimate velocity over a window instead of over one 3 ms
    // interval, so SLAM noise is not turned into prediction-visible velocity spikes.
    struct PoseSample {
        double t;
        Vec3 pos;
        Quat q;
    };
    std::vector<PoseSample> history_;
    Vec3 lastWorldPos_{};
    Quat lastWorldQ_ = Quat::identity();
    bool haveWorldPose_ = false;
    // The headset's published position captured once, when the first controller sample
    // arrives. The relayed controller poses are absolute in the device's tracking world,
    // whose origin sits wherever tracking started; the driver's world places the headset at
    // eye height. Using the headset's pose *once* gives a constant that comes from the
    // runtime's own placement, and unlike the live pose it does not drag the hands along
    // when the wearer turns their head.
    // Transform from the pose origin to the render model's grip point, taken from the
    // model's own "tip" component. SteamVR expects the pose at the model's origin, so this
    // is what puts the model in the hand rather than floating at the wrist.
    Quat driverFromHeadRotation_ = Quat::identity();
    Vec3 driverFromHeadTranslation_ = Vec3{};
    Vec3 origin_ = Vec3{};
    Vec3 anchor_ = Vec3{};
    int debugCount_ = 0;
    double lastWorldPoseTime_ = 0.0;

    // Digital inputs, from bits we can prove on hardware.
    vr::VRInputComponentHandle_t triggerClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t gripClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t stickClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t aClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t bClick_ = vr::k_ulInvalidInputComponentHandle;
    // Oculus Touch has X/Y on the left hand where A/B sit on the right. The hardware sends the
    // same two bits either way; which component they drive depends on the hand.
    vr::VRInputComponentHandle_t xClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t yClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t triggerTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t gripTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t stickTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t thumbrestTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t aTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t bTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t xTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t yTouch_ = vr::k_ulInvalidInputComponentHandle;
    // The dashboard button. SteamVR will not summon the dashboard (and therefore never shows
    // the laser pointer) for a controller with no system input at all.
    vr::VRInputComponentHandle_t pimaxClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t pimaxTouch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t systemClick_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t haptic_ = vr::k_ulInvalidInputComponentHandle;

public:
    // Which hand, and the haptic component SteamVR names in a vibration event, so RunFrame can
    // route the event to the controller it belongs to.
    int index() const { return index_; }
    vr::VRInputComponentHandle_t hapticHandle() const { return haptic_; }
    // Analog stubs. Created so the components exist and the wiring is visible, then
    // published as zero because this protocol has never carried an analog value.
    vr::VRInputComponentHandle_t triggerValue_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t gripValue_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t stickX_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t stickY_ = vr::k_ulInvalidInputComponentHandle;
    uint8_t publishedButtons_ = 0xFF;
    int8_t publishedStickX_ = -128;
    int8_t publishedStickY_ = -128;
    uint8_t publishedFlags_ = 0xFF;
};

} // namespace pimax
