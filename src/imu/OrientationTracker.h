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

#include "Quat.h"

#include <cstdint>
#include <mutex>

namespace pimax {

// Turns raw headset IMU samples into an OpenVR orientation pose.
//
// The headset already delivers a unit quaternion and a body-frame angular rate
// at ~700-950 Hz, so no integration or SLAM is needed for 3DoF. Positional
// tracking is a separate source (see tracking/), which can supply a position
// that this class forwards unchanged.
class OrientationTracker {
public:
    struct Settings {
        // Change of basis from device axes to OpenVR (Y-up, -Z forward) axes.
        // Identity by default; the hardware is believed to be Y-up already.
        float axisBasis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        // Capture the first sample (or an explicit recenter request) as the
        // identity orientation, including pitch and roll. A 3DoF headset's IMU
        // world frame is boot-relative, so yaw-only recentering leaves the
        // horizon pitched if the device booted face-up.
        bool recenterOnActivate = false;
        // How far ahead of the newest sample to predict, in seconds. One frame at
        // 90 Hz is ~11 ms; prediction is clamped to +/-50 ms of sample age.
        double predictionSeconds = 0.0;
        double maxPredictionSeconds = 0.030;
        // QVR's own timing budget, used instead of a guess: the sensor pose refers
        // to a point half a millisecond before it is stamped, and the frame being
        // displayed represents the middle of a 10 ms exposure, 5 ms after that
        // point. Total horizon is sample age + these two + predictionSeconds.
        double imuSensorDelaySeconds = 0.0005;
        double halfExposureSeconds = 0.005;

        // Gravity fusion. The headset's attitude is boot-relative: seeded level
        // at start and integrated from the gyro alone, so whatever pitch and roll
        // it had when the driver started - plus any bias error since - banks the
        // world. The accelerometer is already in every telemetry packet, so the
        // world's vertical can be measured rather than assumed. This is the same
        // correction Pimax's own 3DoF tracker makes (a Mahony AHRS, whose
        // ahrs_twoKpDef of 0.2 is 2*Kp with Kp = 0.1).
        bool gravityFusion = true;
        // QVR runs 0.1, which takes ~10 s to remove a few degrees. With the
        // reference being the headset's own AHRS rather than a raw accelerometer it
        // can be firmer without feeling like the world is being dragged: this is
        // the gain that hides a stale bias instead of integrating it.
        float gravityKp = 0.3f;
        // Fast initial level, mirroring QVR's ahrs_twoKpInitDef of 20.0 against
        // the steady ahrs_twoKpDef of 0.2: converge in seconds, then track slowly.
        float gravityKpInit = 1.0f;
        double gravityInitSeconds = 3.0;
        // Integral trim, in 1/s^2. Small: it exists to remove a slow attitude
        // offset, not to chase the accelerometer.
        float gravityKi = 0.0f;
        // Accelerometer polarity: +1 if the device reports gravity as an upward
        // vector at rest, -1 if it reports it downward.
        float gravitySign = 1.0f;
        // Relative window around the resting magnitude in which the accelerometer
        // is believed to be measuring gravity rather than being accelerated.
        float gravityTolerance = 0.15f;
        // Safety clamp on the angular rate the correction may contribute.
        float gravityMaxCorrectionDegPerSec = 20.0f;
        // The telemetry carries no accelerometer (every sample reads a=(0,0,0)),
        // but it does carry the headset's own fused quaternion. Its up direction
        // is an equally valid reference: if that quaternion is gravity-referenced
        // then this is Pimax's own AHRS doing the levelling, which is the purest
        // available answer. Used only when no accelerometer is present.
        bool gravityFromDeviceAttitude = true;
        // The IMU is mounted rotated within the headset - QVR's own config says
        // gSensorOrientationCorrectZ = 90.0 - so its quaternion is in the sensor
        // frame, not the headset frame. Degrees to rotate about the body Z axis
        // before using it as a reference.
        // Neutral by default: this struct is mechanical, and the numbers that describe this hardware
        // live in config/pimax.json and Config.h. It used to carry 90 here and 180 for the body Y
        // rotation, which meant every caller that constructed Settings directly - pimax-probe track,
        // the self-test - applied corrections the running driver did not, and reported a world
        // rotated 90 degrees from the one the wearer saw.
        float deviceAttitudeZRotateDeg = 0.0f;
        // Pimax's own QVR-to-6DOF conversion (libpxrcore, ConvertQVRto6DOF) adds pi
        // to yaw and negates pitch and roll, which is a 180 degree rotation about
        // the vertical. Applied to the world side of the transform.
        float deviceYawOffsetDeg = 0.0f;
        // World-frame rotation about X. If the headset's quaternion is expressed in a
        // frame whose up axis is not ours, a level headset reads pitched and the room
        // stands on end while the head-locked UI still looks right - which is the
        // signature to look for.
        float deviceWorldXOffsetDeg = 0.0f;
        // Additional world rotation about Z (roll). With X and Y these are the three
        // knobs for placing the world; all are constants, so none can affect whether
        // motion is correct.
        float deviceWorldZOffsetDeg = 0.0f;
        // A measured world-frame correction, w,x,y,z. Solved once from a known pose
        // rather than guessed axis by axis: place the headset flat, lenses up, record
        // the attitude it reports, and the correction is whatever takes that attitude
        // to "looking straight up". A constant world rotation cannot affect whether
        // motion is correct, so this only fixes which way the world sits.
        float deviceWorldQuat[4] = {1.0f, 0.0f, 0.0f, 0.0f};
        // Body-frame rotation about the sensor's Y axis. The hardware-derived values live in
        // config/pimax.json and Config.h; this struct is mechanical and starts neutral. It used to
        // carry 180 degrees here, which meant anything constructing Settings directly - pimax-probe
        // track, the self-test - applied a correction the running driver did not, and reported a
        // world that was 180 degrees from the one the wearer saw.
        float deviceBodyYRotateDeg = 0.0f;
        // Above this angular rate the reference is not trusted: the headset's
        // fused attitude has its own latency, and correcting towards a lagging
        // reference during a fast turn reads as the world snapping back
        // afterwards. Zero disables the gate.
        float gravityMaxRateDegPerSec = 120.0f;
        // Publish the headset's own attitude verbatim - every axis, no integration
        // and no extrapolation. The headset's AHRS is the reference Pimax themselves
        // use; anything we compute on top of it is a second opinion that can only
        // disagree. This is the faithful configuration, and the one to compare
        // against when something looks wrong.
        //
        // The gyro is still consumed for the published angular velocity, and the
        // gravitometer paths are left in place for when this is switched off.
        bool attitudeFromDevice = true;
    };

    struct Pose {
        Quat rotation;
        Vec3 angularVelocity{};
        Vec3 position{};
        Vec3 velocity{};
        double sampleHostTime = 0.0;
        // How far ahead of the newest sample this pose was extrapolated, for
        // instrumentation. Zero when the attitude is published as received.
        double appliedPrediction = 0.0; // steady-clock seconds of the newest sample
        bool valid = false;
    };

    void configure(const Settings &settings);
    const Settings &settings() const { return settings_; }

    // hostTimeSeconds is a monotonic host clock. The first sample establishes
    // the device-to-host clock offset; later samples update it slowly to track
    // drift without letting a single late report jump the mapping.
    void update(const Quat &rawRotation, const Vec3 &angularVelocity, const Vec3 &accel,
                uint64_t deviceTimeNs, double hostTimeSeconds);

    // Calls from places with no accelerometer (tools, tests) simply skip gravity
    // fusion, which is what a zero vector means to it.
    void update(const Quat &rawRotation, const Vec3 &angularVelocity, uint64_t deviceTimeNs,
                double hostTimeSeconds) {
        update(rawRotation, angularVelocity, Vec3{0.0f, 0.0f, 0.0f}, deviceTimeNs,
               hostTimeSeconds);
    }

    // The headset's attitude with the sensor-mount rotation removed. Used as the
    // pitch/roll source when attitudeFromDevice is set.
    Quat deviceAttitude() const;

    // The world-frame part of the published orientation: the offsets and any
    // recentring, without the body-frame mount rotations. Positions arriving from a
    // separate process are expressed in the sensor's start frame and have to be
    // rotated by exactly this, or the room slides sideways when you walk forward.
    Quat worldRotation() const;

    // Applies exactly the mapping the headset's own attitude gets - the fixed mount
    // rotations and the world offsets - to an orientation expressed in the same device
    // frame. Used for poses the device relays about other bodies (the controllers),
    // which arrive in the same convention as the headset's own quaternion.
    Quat deviceToDriver(const Quat &rawDevice) const;

    // The fixed body-frame part of that mapping on its own: the sensor mount rotations,
    // without the world offsets or the recentring. Positions reported in the device's
    // sensor frame need this before the world rotation, exactly as the headset's attitude
    // needs it - the raw frame is rotated relative to the world SteamVR is told about.
    Quat deviceBodyFix() const;

    // Only the recentring yaw - none of the sensor-frame mount rotations. Poses that the
    // device reports about other bodies arrive already in world axes (measured: a
    // controller in front of the headset reads -Z, on the desk reads y ~ 0, to the right
    // reads +X), so the sensor->world conversion that the headset's own IMU needs would
    // rotate them 120 degrees out of place. They still have to follow a recentre.
    Quat worldRecenter() const;

    // Applies the world and mount transforms to a raw sensor attitude. Shared by
    // update() and by prediction, which must extrapolate in the raw frame: the
    // published attitude has constant world and body offsets composed onto it, and
    // a body rate does not mean the same thing after a body offset.
    Quat composeDeviceAttitude(const Quat &raw) const;

    // Diagnostics: the last gravity measurement and how much it is correcting.
    struct GravityState {
        bool active = false;
        bool fromDeviceAttitude = false;
        float accelMagnitude = 0.0f;
        float referenceMagnitude = 0.0f;
        float tiltErrorDeg = 0.0f;      // angle between measured and predicted up
        float correctionDegPerSec = 0.0f;
        float biasX = 0.0f;
        float biasY = 0.0f;
        float biasZ = 0.0f;
    };
    GravityState gravityState() const;

    // Clears the recenter offset; the next pose becomes the forward direction.
    void recenter();

    // True if the tracking-space Y axis should be treated as up.
    Pose poseAt(double hostTimeSeconds) const;

    bool hasSample() const { return hasSample_; }
    uint64_t sequence() const { return sequence_; }

    // Positional tracking is supplied by an external source (SLAM daemon). The
    // values are in OpenVR absolute tracking space, metres.
    void setExternalPosition(const Vec3 &position, const Vec3 &velocity);

private:
    Settings settings_{};
    Quat rawRotation_{};
    Vec3 angularVelocity_{};
    Quat attitude_{};
    Vec3 gyroBias_{};
    // Gravity fusion state: the trimmed integral, the learned resting
    // accelerometer magnitude (so m/s^2 and g both work), and the last
    // measurement for the diagnostic accessor.
    Vec3 gravityIntegral_{};
    Quat deviceAttitude_{};
    bool haveDeviceAttitude_ = false;
    float gravityReference_ = 0.0f;
    GravityState gravityState_{};
    Quat recenterReference_{};
    bool recenterEnabled_ = true;
    bool hasSample_ = false;
    // Sets recenterReference_ so the heading of the pose that poseAt() publishes becomes forward.
    // Yaw only: pitch and roll come from the headset's gravity-referenced attitude and must survive.
    void applyRecenterLocked();
    bool recenterPending_ = true;
    bool recenterRequested_ = false;
    uint64_t sequence_ = 0;
    double deviceToHostOffset_ = 0.0;
    double lastHostTime_ = 0.0;
    double firstHostTime_ = 0.0;
    uint64_t lastDeviceTimeNs_ = 0;
    Vec3 position_{};
    Vec3 velocity_{};
    mutable std::mutex mutex_;
};

} // namespace pimax
