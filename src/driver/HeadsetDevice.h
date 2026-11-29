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

#include "../display/HeadsetDisplay.h"
#include "../imu/OrientationTracker.h"
#include "../eyetrack/TobiiLink.h"
#include "../audio/AudioRouter.h"
#include "../transport/DirectXR2.h"
#include "Config.h"
#include "common/StateShm.h"

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <array>
#include <memory>
#include <unistd.h>
#include <string>
#include <thread>

#include <openvr_driver.h>

namespace pimax {

// The tracked HMD device: OpenVR device lifecycle + display component, backed by
// the DirectXR2 transport. The transport runs on its own read thread; RunFrame
// only consumes the newest sample.
class HeadsetDevice : public vr::ITrackedDeviceServerDriver,
                      public vr::IVRDisplayComponent {
public:
    HeadsetDevice(config::AppConfig config, std::string driverRoot);
    // The region the driver publishes its state into. Owned by the provider; the device only writes.
    void setStateRegion(pimax::shm::Header *region) { stateRegion_ = region; }
    virtual ~HeadsetDevice();

    // ITrackedDeviceServerDriver
    vr::EVRInitError Activate(uint32_t objectId) override;
    void Deactivate() override;
    void EnterStandby() override;
    // ITrackedDeviceServerDriver only carries the enter half; the provider
    // receives LeaveStandby() and forwards it here.
    void enterStandby();
    void leaveStandby();
    void *GetComponent(const char *componentNameAndVersion) override;
    void DebugRequest(const char *request, char *responseBuffer,
                      uint32_t responseBufferSize) override;
    vr::DriverPose_t GetPose() override;

    // IVRDisplayComponent
    void GetWindowBounds(int32_t *x, int32_t *y, uint32_t *width,
                         uint32_t *height) override;
    bool IsDisplayOnDesktop() override;
    bool IsDisplayRealDisplay() override;
    void GetRecommendedRenderTargetSize(uint32_t *width, uint32_t *height) override;
    void GetEyeOutputViewport(vr::EVREye eye, uint32_t *x, uint32_t *y,
                              uint32_t *width, uint32_t *height) override;
    void GetProjectionRaw(vr::EVREye eye, float *left, float *right, float *top,
                          float *bottom) override;
    vr::DistortionCoordinates_t ComputeDistortion(vr::EVREye eye, float u,
                                                  float v) override;
    bool ComputeInverseDistortion(vr::HmdVector2_t *result, vr::EVREye eye,
                                  uint32_t channel, float u, float v) override;

    // Provider-facing lifecycle.
    void start();
    void stop();
    // Leave the panel lit so the next session's compositor finds a display it can take.
    void wakePanelForExit();
    void runFrame();
    void ensureConnected();
    void setObjectId(uint32_t objectId) { objectId_ = objectId; }

    // A pose with identity driver transforms and a valid identity rotation.
    static vr::DriverPose_t makeRestingPose();

    std::string serialNumber() const;
    void recenter() { orientation_.recenter(); }
    // Ask the headset for its measured IPD and apply it to the display model.
    // Safe to call repeatedly; only reacts when the value changes.
    void refreshIpd();
    // Push an IPD change requested through Prop_UserIpdMeters_Float down to the
    // lens motors.
    void applyRequestedIpd();
    // Forward the headset's wearer sensor to SteamVR as the HMD proximity input.
    void updateProximity();
    void updateEyeTracking();
    void setTrackerPowered(bool on);
    // Leases taken and released over the control socket: the guide holds the wear override during room setup,
    // the calibration app holds the lock while the tracker is released. The connection is the lease, so a
    // crashed holder cannot leave the headset stuck.
    void setWearOverride(bool held);
    void setCalibrationLock(bool held);

    // Bounded wait for the DisplayPort link, before SteamVR is told the headset exists.
    void waitForDisplayLink();
    void stopEyeTracking();
    void updateButtons();
    bool connected() const { return xr_.running(); }
    bool active() const { return active_.load(); }

    // Controller relay. The headset tracks both hands and sends the result over HID,
    // so the controller devices read it here rather than tracking anything.
    DirectXR2::ControllerStats controllerStats() const { return xr_.controllerStats(); }
    // Power a controller off (0 = left). See DirectXR2::powerOffController for the mechanism.
    bool powerOffController(int index) { return xr_.powerOffController(index); }
    // Calibration, via the tracker the driver owns (defined in the .cpp: the tracker is a module-level
    // instance, not a member). See EyeTracker::calibrationBegin.
    bool calibrationBegin(bool keepStreaming = false);
    void calibrationEnd();
    using Point3 = tobii::Link::Point3;
    bool setDisplayArea(const Point3 &tl, const Point3 &tr, const Point3 &bl, uint32_t &code);
    bool getDisplayArea(Point3 &tl, Point3 &tr, Point3 &bl);
    bool setLensConfiguration(double halfIpdMm, uint32_t &code);
    bool calibrationOpenRealm(uint32_t &realmType, uint32_t &realmId);
    bool calibrationStart(uint32_t &code);
    bool calibrationPoint3D(double x, double y, double z, uint32_t &code);
    bool calibrationApply(uint32_t &code);
    bool calibrationStop(uint32_t &code);
    bool calibrationRetrieve(std::vector<uint8_t> &blob, uint32_t &code);
    bool streaming() const;
    // Re-reads ~/.local/share/pimax/gaze-map.json. Called at startup and when a calibration session ends.
    void reloadGazeMap();
    // Whether the guided IPD tune may run: the config default, unless the panel has overridden it.
    // Filled in by the provider each frame, so the status file can carry controller state without the
    // driver and the providers both writing it.
    struct ControlSummary {
        unsigned batteryLeft = 0, batteryRight = 0;
        bool trackingLeft = false, trackingRight = false;
    };
    void setControlSummary(const ControlSummary &summary) { controlSummary_ = summary; }

    bool autoIpdEnabled() const;
    // index: 0 left, 1 right, -1 both. Returns whether the request reached the device; there is no
    // acknowledgement, so this says "asked", never "paired".
    bool pairController(int index, bool pair);
    // Asked, not polled: the headset knows each controller's serial and whether it is present, and both cost a
    // round trip. The dashboard asks when it needs them (on open, after a pair/unpair, when a controller appears
    // or goes), and the answer goes back on that connection rather than into the state region.
    bool queryControllerIdentities(std::string &leftSerial, bool &leftPresent, std::string &rightSerial,
                                   bool &rightPresent);
    // Asks for one guided tune. The guide calls this over the control socket; the result is published in the
    // state region as ipdTune/ipdTuneMessage, so neither side needs a trigger file.
    bool startIpdTune();
    // Abandons a running tune without touching the auto-IPD setting: the guide uses it when a cycle ends
    // before the tune did, and a person uses it when a tune is stuck waiting for eyes that are not coming.
    bool cancelIpdTune();   // true if there was a live request to cancel
    void setAutoIpdEnabled(bool on);
    bool calibrationWriteBlob(const std::vector<uint8_t> &blob, uint32_t &code);
    uint64_t calibrationDrained() const;

    // One haptic pulse on a controller (0 = left). See DirectXR2::sendControllerHaptic.
    bool sendControllerHaptic(int index, float amplitude, uint32_t effectMs) {
        return xr_.sendControllerHaptic(index, amplitude, effectMs);
    }

    // Powers the headset off: blank the panels, drop the controllers, then the device's own shutdown ioctl.
    // Only a person at the headset can switch it back on, so the caller must have asked first.
    bool shutdownHeadset();

    bool powerOffControllers() { return xr_.powerOffControllers(); }
    DirectXR2::Stats transportStats() const { return xr_.stats(); }
    bool latestController(int index, DirectXR2::ControllerSample &out, uint64_t *sequence) const {
        return xr_.latestController(index, out, sequence);
    }
    // The rotation that puts device-frame positions into the driver frame. The
    // controllers share the headset's tracking world, so their positions take exactly
    // the same transform the headset's own position does (measured: rotating the
    // headset 53 degrees leaves a stationary controller's pose unchanged).
    Quat controllerWorldRotation() const { return orientation_.worldRotation(); }
    // The full mapping the headset's own attitude gets, including the sensor-to-body fix that
    // composeDeviceAttitude applies before anything else. Controllers must take the same path:
    // their relayed quaternion carries the same sensor frame, so anything the headset needs to
    // reach world space, they need identically.
    Quat controllerWorldQuat(const Quat &rawSensor) const { return orientation_.deviceToDriver(rawSensor); }
    // The headset's own position in the DEVICE's tracking frame - the same frame the controllers
    // report their absolute position in. Anything expressed in that frame has to subtract this
    // before being placed in the world, or the device-frame baseline is added to the pose.
    Vec3 controllerFrameOrigin() const { return deviceMapPosSeen_ ? deviceMapPos_ : devicePos_; }
    // The map position that the wearer was standing at when tracking began; both the headset and
    // the controllers are placed relative to it, so the two cannot disagree about the origin.
    Vec3 mapAnchor() const { return mapAnchorSeen_ ? mapAnchor_ : Vec3{}; }
    // True once the map anchor exists, i.e. once both paths can be expressed in the device's own
    // frame. Controllers wait for this rather than publishing against a zero anchor and then
    // jumping the moment the anchor latches.
    bool mapReady() const { return mapAnchorSeen_; }
    // The source actually in use. One decision, made here, so the headset and the controllers
    // cannot disagree about which quantity they are placing.
    bool usingDeviceMapPosition() const { return mapAnchorSeen_ && deviceMapPosSeen_; }
    Quat mapToWorld() const { return orientation_.worldRotation(); }
    // The driver's frame relative to SteamVR's, in the form OpenVR expects. Identity unless the
    // device's up axis is not Y.
    vr::HmdQuaternion_t worldFromDriverQuat() const;
    float eyeHeight() const { return static_cast<float>(config_.tracking.eyeHeightMeters); }
    // True once the device position is actually authoritative rather than an integration that
    // has not started yet.
    bool controllerFrameOriginValid() const {
        std::lock_guard<std::mutex> lock(deviceStateMutex_);
        return deviceVelocitySeen_ || deviceMapPosSeen_;
    }
    // The headset's own device-frame -> driver-frame mapping, for the relayed controller
    // orientations. Same convention as the headset's attitude, by construction.
    Quat controllerOrientation(const Quat &device) const { return orientation_.deviceToDriver(device); }
    Quat controllerBodyFix() const { return orientation_.deviceBodyFix(); }
    // Recentre-only rotation for the controllers: their reports are already in world axes.
    Quat controllerRecenter() const { return orientation_.worldRecenter(); }
    float eyeHeightMeters() const { return static_cast<float>(config_.tracking.eyeHeightMeters); }
    // The PipeWire node behind the headset's DisplayPort sink, handed over by the audio thread.
    // Cheap to call every frame: it returns unless a field changed.
    void setAudioEndpoint(const audio::Endpoint &endpoint);
    // Dashboard toggle: whether SteamVR may make the headset the default output/input. Stored in the
    // user config layer like every other panel choice.
    bool audioAutoSwitch() const { return config_.audio.autoSwitch; }
    void setAudioAutoSwitch(bool on);
    // Universe offset the headset already publishes, so hands and HMD agree on which
    // way the room faces after a recentre.
    Quat worldFromDriver() const {
        return Quat{static_cast<float>(worldFromDriver_[1]), static_cast<float>(worldFromDriver_[2]),
                    static_cast<float>(worldFromDriver_[3]), static_cast<float>(worldFromDriver_[0])};
    }

private:
    void monitorLoop();
    void monitorLoopImpl();
    void applyProperties(vr::PropertyContainerHandle_t container);
    // Polls the headset's fuel gauge and republishes it as an OpenVR device property.
    void updateBattery(double now);
    void applyAudioProperties(vr::PropertyContainerHandle_t container);
    void publishPose();
    void maybeLevel(double now);
    void captureLevel();
    double hostSeconds() const;

    config::AppConfig config_;
    std::string driverRoot_;
    HeadsetDisplay display_;
    OrientationTracker orientation_;
    DirectXR2 xr_;


    std::atomic<bool> active_{false};
    std::atomic<bool> stopping_{false};
    // Asking for the transport to be torn down and rebuilt, without doing it on the frame thread: stop() joins
    // the relay and eye threads, so calling it from RunFrame stalls a frame for as long as they take to notice.
    std::atomic<bool> reopenRequested_{false};
    // The monitor loop's wait. Ten 20 ms sleeps per iteration meant fifty wakeups a second to perform five
    // iterations of work; a condition variable wakes once per period and falls out immediately on stop.
    std::mutex monitorWaitMutex_;
    std::condition_variable monitorWait_;
    bool monitorWait(double seconds);
    std::atomic<bool> shouldRun_{false};
    uint32_t objectId_ = 0;
    double lastIpdPoll_ = 0.0;
    // The device stops relaying controller reports unless the host keeps talking to it:
    // measured, reports stop after ~10 s and resume immediately after any host request.
    // Windows keeps up a stream of getSoftSN/getScreenBrightness/piPcSwicthIoctl chatter
    // for the same reason. Without this, controllers work for ten seconds and then freeze.
    double lastKeepalive_ = 0.0;
    // The controller relay stalls while the rest of the telemetry keeps flowing, and only
    // a fresh open of the node revives it. Watch the accepted-sample counter and reopen
    // when it stops advancing.
    uint64_t lastControllerAccepted_ = 0;
    // Samples already accepted when the last reopen was requested. A stall with no controllers paired
    // is not a stall: the counter is zero because nothing was ever sent, and reopening every 30 s for
    // that tore the HID connection (and with it the display link and the tracker's mux) down forever.
    uint64_t lastReopenAccepted_ = 0;
    double lastControllerProgress_ = 0.0;
    float lastRequestedIpdMm_ = 0.0f;
    float publishedIpdMm_ = 0.0f;
    float lastLoggedIpd_ = -1.0f;
    float lastRawIpdMm_ = 0.0f;
    double lastIpdChangeTime_ = 0.0;
    vr::VRInputComponentHandle_t proximityComponent_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t eyeComponent_ = vr::k_ulInvalidInputComponentHandle;
    double lastEyeEnable_ = 0.0;
    double eyeEnableBackoff_ = 0.0;
    // When the HID link last came up. The enable is only re-asserted once the link has been stable for a
    // while: a headset reset detaches and re-attaches that same interface, and poking the tracker's USB mux
    // in the middle of that is the one window where the two can collide.
    double hidUpSince_ = 0.0;
    int eyeReassertTries_ = 0;
    double lastEyeSampleLog_ = 0.0;
    double lastPlacementWrite_ = 0.0;
    double eyeLogUntil_ = 0.0;
    double lastValidEye_ = 0.0;
    bool eyeIdleLatched_ = false;
    bool eyeSawEyes_ = false;
    double eyeStreamStarted_ = 0.0;
    double eyeLastWakeAttempt_ = 0.0;
    double lastAutoIpdStep_ = 0.0;
    bool autoIpdDone_ = false;
    void updatePresence(double now);
    void enterWornState(const char *reason);
    // True while a calibration app holds the lock over the control socket, i.e. while the tracker is released.
    bool wearLockActive() const;
    // True while an app holds the override over the control socket (room setup, or a manual lease).
    bool wearOverrideActive() const;
    void updateWearState(double now);
    void updatePlacementMetrics(double now);
    int publishedPresence_ = -1;
    std::atomic<bool> ipdTuneRequested_{false};
    std::atomic<uint32_t> ipdTuneState_{0};
    std::atomic<uint32_t> ipdTuneId_{0};
    std::string ipdTuneMessage_;
    bool autoIpdActive_ = false;
    // -1 follows the config, 0 and 1 are a runtime override from the settings panel.
    int ipdReversals_ = 0;
    int lastIpdDirection_ = 0;
    float ipdAccL_[8] = {};
    float ipdAccR_[8] = {};
    float ipdAccDirX_[8] = {};
    float ipdAccDirY_[8] = {};
    int ipdAccCount_ = 0;
    double lastAutoIpdNote_ = 0.0;
    double lastWearNote_ = 0.0;

    // Written by the IMU callback (velocity integration, device map position) and read by the frame
    // thread. The vectors are three floats, so a torn read is a one-frame position jump rather than a
    // crash, but it is still the headset's published position; the mutex is uncontended in practice.
    mutable std::mutex deviceStateMutex_;

    std::array<float, 3> lastGazeDirection_{0.0f, 0.0f, -1.0f};
    // Gaze goes out once per frame, from the frame thread. The sample itself arrives at the tracker's rate; the
    // session work around it (enable, suspend, logging, auto IPD) stays in the monitor loop. These counters are
    // frame-thread only, which the shared ones are not.
    void publishGaze();          // from the tracker's reader thread, once per sample
    bool gazeCallbackBound_ = false;
    uint64_t gazePublished_ = 0;
    uint64_t gazeNewSamples_ = 0;      // publishes whose sample was newer than the last one
    uint64_t gazeNewSamplesAtLog_ = 0;
    double lastGazeSampleTime_ = 0.0;
    uint64_t gazePublishedAtLog_ = 0;
    double gazeLogAt_ = 0.0;

    uint64_t samplesDecodedAtLog_ = 0;
    uint64_t gazeSkipped_ = 0;          // samples dropped because nobody was wearing the headset
    uint64_t gazeSkippedAtLog_ = 0;
    bool gazeRateReported_ = false;
    double gazeWarnedAt_ = 0.0;
    // Hardware rocker, reported as HMD buttons.
    vr::VRInputComponentHandle_t buttonUpComponent_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t buttonDownComponent_ = vr::k_ulInvalidInputComponentHandle;
    uint8_t previousButtons_ = 0;
    // Linear acceleration for SteamVR's motion prediction: the measured acceleration with
    // a slowly-tracked gravity estimate removed. Raw acceleration would tell SteamVR the
    // headset is accelerating at 9.8 m/s^2 in whatever direction "up" currently is.
    std::atomic<float> accelX_{0.0f}, accelY_{0.0f}, accelZ_{0.0f};
    std::atomic<bool> accelValid_{false};
    // Applied-prediction instrumentation: over-prediction should be visible as a
    // number rather than felt as overshoot.
    double predSum_ = 0.0;
    double predMax_ = 0.0;
    uint64_t predCount_ = 0;
    uint64_t proximityStatusSeq_ = 0;
    // Read from the IMU thread to gate position integration, written from the monitor
    // thread, so it is atomic rather than a plain int.
    vr::PropertyContainerHandle_t propertyContainer_ = vr::k_ulInvalidPropertyContainer;
    // Guarded because Activate() (which applies the properties) and the frame thread (which
    // refreshes them when the graph changes) both touch these.
    std::mutex audioMutex_;
    audio::Endpoint audioEndpoint_;
    bool audioPublished_ = false;
    int batteryPercent_ = -1;
    ControlSummary controlSummary_;
    int publishedBatteryPercent_ = -1;
    // Universe offset: published as qWorldFromDriverRotation so SteamVR's
    // world becomes upright/forward relative to the attitude captured when
    // the headset was put on. Identity until the first levelling.
    double worldFromDriver_[4] = {1, 0, 0, 0};
    bool haveLevel_ = false;
    double wornSince_ = 0.0;
    bool leveledThisWear_ = false;
    bool standby_ = false;
    // Last pose handed to SteamVR. GetPose() must never return a zero-initialised
    // quaternion: SteamVR normalises it, and a zero quaternion produces NaN
    // transforms, which makes overlays (dashboard, system UI) get culled with
    // "has a non-finite distance or transform".
    void sendPose(const vr::DriverPose_t &pose);

    // Two slots and a sequence counter (seqlock): the frame thread writes the slot the reader is not
    // using, with the counter odd across the write. A reader that sees a stable even counter copies one
    // slot and re-checks; a plain two-slot ping-pong still lets a preempted reader pick up a slot the
    // writer has since reused, which is the torn 168-byte pose the slots were meant to prevent.
    // lastPose_ stays the writer's own copy for the internal reads that expect the newest pose.
    vr::DriverPose_t lastPose_ = makeRestingPose();
    vr::DriverPose_t poseSlots_[2] = {makeRestingPose(), makeRestingPose()};
    std::atomic<uint32_t> poseSeq_{0};
    // The pose published while unworn, so a headset being handled cannot look like activity.
    vr::DriverPose_t frozenPose_ = makeRestingPose();
    bool haveFrozenPose_ = false;
    std::atomic<bool> propertiesApplied_{false};

    std::atomic<bool> wearOverrideHeld_{false};
    std::atomic<bool> calibrationLockHeld_{false};
    pimax::shm::Header *stateRegion_ = nullptr;
    std::thread monitor_;
    mutable std::mutex stateMutex_;

    std::string serial_;
    // USB descriptor identity of the eye tracker. Read once when it first answers, retried at 5 s
    // intervals while absent; before this it rescanned all of sysfs at 5 Hz forever.
    std::string trackerProduct_, trackerVendor_, trackerSerial_;
    bool trackerDescriptorScanned_ = false;
    double nextTrackerDescriptorScan_ = 0.0;
    double lastConnectAttempt_ = 0.0;
    double lastStatusLog_ = 0.0;
    // Device-side 6DoF. `deviceTrackingSeen_` latches on once the telemetry carries a
    // non-zero position and drops out if it has been exactly zero for a while, which is
    // what an enabled VST stream looks like.
    bool vstCleared_ = false;
    // Cleared between a reconnect and the DisplayPort link coming up, so the pose reports
    // the HMD as absent instead of presenting into a dark output.
    std::atomic<bool> displayReady_{false};
    // Set while the DisplayPort output is gone; drives the restart-on-loss decision.
    std::atomic<double> displayLostAt_{0.0};
    // Set when the panel is told to wake; cleared once it is observed to leave DPMS off. The watch
    // exists because "the headset takes a while to display anything" had no measurement behind it.
    std::atomic<double> panelWakeStarted_{0.0};
    double panelWakeLastCheck_ = 0.0;
    double panelWakeLastNudge_ = 0.0;
    bool usedDevicePositionLog_ = false;
    // The headset reports a *velocity*; this integrates it into a position. Integration
    // happens in the IMU callback so it runs at the full rate rather than per frame.
    Vec3 devicePos_{};
    Vec3 deviceMapPos_{};
    bool deviceMapPosSeen_ = false;
    Vec3 mapAnchor_{};
    bool mapAnchorSeen_ = false;
    bool passthroughLogged_ = false;
    double devicePrevSampleTime_ = 0.0;
    bool deviceVelocitySeen_ = false;
    double lastDeviceVelocityTime_ = 0.0;
    uint64_t frameCount_ = 0;
    double lastGravityLog_ = 0.0;
    bool gravityLogged_ = false;
    bool recenteredThisWear_ = false;
    double lastPoseLog_ = 0.0;
};

} // namespace pimax
