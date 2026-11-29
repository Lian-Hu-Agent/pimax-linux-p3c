// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "OrientationTracker.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pimax {

namespace {
constexpr double kNanosecondsToSeconds = 1e-9;
// Gyro rate magnitude below which the headset counts as still (rad/s); used to
// refine the gyro bias. Same value as the CustomHeadsetOpenVR reference for
// this headset.
constexpr float kStillThreshold = 0.06f;
// First-order time constant for the gyro bias estimate, in seconds.
constexpr float kBiasTimeConstant = 0.8f;
// Degrees, written once rather than as 0.017453293 and 57.29578 in fourteen places.
constexpr float kDegToRad = static_cast<float>(std::numbers::pi) / 180.0f;
constexpr float kRadToDeg = static_cast<float>(180.0 / std::numbers::pi);
}

void OrientationTracker::configure(const Settings &settings) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = settings;
}

void OrientationTracker::update(const Quat &rawRotation, const Vec3 &angularVelocity,
                                const Vec3 &accel, uint64_t deviceTimeNs,
                                double hostTimeSeconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    const double deviceTime = static_cast<double>(deviceTimeNs) * kNanosecondsToSeconds;
    const double sampleHostTime = hostTimeSeconds;

    if (!hasSample_) {
        deviceToHostOffset_ = sampleHostTime - deviceTime;
        firstHostTime_ = sampleHostTime;
        hasSample_ = true;
    } else {
        // Re-estimate the offset each sample but move towards it slowly so a
        // dropped report cannot move the pose in time.
        const double measuredOffset = sampleHostTime - deviceTime;
        double error = measuredOffset - deviceToHostOffset_;
        if (error > 0.5) {
            error -= 1.0;
        } else if (error < -0.5) {
            error += 1.0;
        }
        if (std::fabs(error) < 0.25) {
            deviceToHostOffset_ += error * 0.02;
        } else {
            deviceToHostOffset_ = measuredOffset;
        }
    }

    rawRotation_ = rawRotation.normalized();
    angularVelocity_ = angularVelocity;
    lastHostTime_ = sampleHostTime;

    double dt = 0.0;
    if (lastDeviceTimeNs_ != 0 && deviceTimeNs > lastDeviceTimeNs_) {
        dt = static_cast<double>(deviceTimeNs - lastDeviceTimeNs_) * kNanosecondsToSeconds;
        dt = std::min(dt, 0.05);
    }
    lastDeviceTimeNs_ = deviceTimeNs;

    // Computed before the first-sample early return below: the headset's attitude
    // is usable immediately, and one frame of integrated identity in its place is a
    // visible jolt at startup.
    deviceAttitude_ = composeDeviceAttitude(rawRotation_);
    haveDeviceAttitude_ = true;

    if (sequence_ == 0) {
        // Seed the fallback integrator level and facing forward. It is unused while
        // attitudeFromDevice is set, but the path is kept for comparison.
        attitude_ = Quat::identity();
        // Seeded to zero rather than to the current rate. The rate is only bias if
        // the head happens to be still, and guessing wrong here suppresses
        // prediction until the next standstill; the still-gate below learns the real
        // bias, and nothing integrates the gyro any more, so there is no drift to
        // trade against.
        gyroBias_ = Vec3{};
        // Recentring on activate used to be impossible: this line cleared the pending flag and
        // returned, so the block further down that acts on it was never reached on the only sample
        // where the flag was still set.
        if (settings_.recenterOnActivate) {
            applyRecenterLocked();
        }
        recenterPending_ = false;
        recenterRequested_ = false;
        ++sequence_;
        return;
    }

    const float rateMagnitude = std::sqrt(angularVelocity.x * angularVelocity.x +
                                          angularVelocity.y * angularVelocity.y +
                                          angularVelocity.z * angularVelocity.z);
    const bool still = rateMagnitude < kStillThreshold;
    // Learning the bias from the raw rate is only safe while genuinely still: a
    // widened gate would learn a slow head turn as bias. A stale bias is instead
    // trimmed by the gravity integral, which measures the error rather than
    // assuming the rate is bias.
    if (still) {
        const float alpha = std::min(1.0f, static_cast<float>(dt / kBiasTimeConstant));
        gyroBias_.x += (angularVelocity.x - gyroBias_.x) * alpha;
        gyroBias_.y += (angularVelocity.y - gyroBias_.y) * alpha;
        gyroBias_.z += (angularVelocity.z - gyroBias_.z) * alpha;
    }

    Vec3 corrected{angularVelocity.x - gyroBias_.x,
                   angularVelocity.y - gyroBias_.y,
                   angularVelocity.z - gyroBias_.z};

    // Gravity. The accelerometer measures the world's vertical in the body frame,
    // so a Mahony-style correction pulls the attitude's pitch and roll onto it.
    // The correction axis is the cross product of the two up vectors, which is
    // horizontal, so yaw is untouched - gravity cannot constrain it and must not.
    const float rateLimit = settings_.gravityMaxRateDegPerSec * kDegToRad;
    const bool referenceTrusted = rateLimit <= 0.0f || rateMagnitude <= rateLimit;
    // Redundant when the device attitude is copied directly: that path has no
    // feedback loop and therefore no steady-state error to trim.
    if (settings_.gravityFusion && referenceTrusted && !settings_.attitudeFromDevice) {
        const float accelMagnitude =
            std::sqrt(accel.x * accel.x + accel.y * accel.y + accel.z * accel.z);
        // Reference selection. The accelerometer is preferred when it exists; on
        // this headset it never does, so fall back to the up direction implied by
        // the headset's own quaternion.
        bool fromDevice = false;
        Vec3 measured{};
        if (accelMagnitude > 1e-4f) {
            const float scale = settings_.gravitySign / accelMagnitude;
            measured = Vec3{accel.x * scale, accel.y * scale, accel.z * scale};
        } else if (settings_.gravityFromDeviceAttitude) {
            const Vec3 raw = deviceAttitude_.conjugate().rotate(Vec3{0.0f, 1.0f, 0.0f});
            const float magnitude = std::sqrt(raw.x * raw.x + raw.y * raw.y + raw.z * raw.z);
            if (magnitude > 1e-4f) {
                measured = Vec3{raw.x / magnitude, raw.y / magnitude, raw.z / magnitude};
                fromDevice = true;
            }
        }
        if (fromDevice || accelMagnitude > 1e-4f) {
            if (fromDevice) {
                gravityReference_ = 1.0f;
            } else if (gravityReference_ <= 0.0f) {
                // Learn the resting magnitude rather than assuming units: some
                // firmware reports m/s^2, some reports g.
                gravityReference_ = accelMagnitude;
            } else if (still) {
                const float alpha =
                    std::min(1.0f, static_cast<float>(dt / kBiasTimeConstant));
                gravityReference_ += (accelMagnitude - gravityReference_) * alpha;
            }
            // The accelerometer is only trusted while its magnitude says it is
            // measuring gravity; the headset's own attitude needs no such gate.
            if (fromDevice || std::fabs(accelMagnitude - gravityReference_) <=
                                  settings_.gravityTolerance * gravityReference_) {
                const Vec3 predicted = attitude_.conjugate().rotate(Vec3{0.0f, 1.0f, 0.0f});
                const Vec3 error{measured.y * predicted.z - measured.z * predicted.y,
                                 measured.z * predicted.x - measured.x * predicted.z,
                                 measured.x * predicted.y - measured.y * predicted.x};
                // Integral trim with a slow leak so a long acceleration cannot
                // wind it up.
                const float leak = std::max(0.0f, 1.0f - static_cast<float>(dt) * 0.05f);
                gravityIntegral_.x = gravityIntegral_.x * leak + error.x * settings_.gravityKi * static_cast<float>(dt);
                gravityIntegral_.y = gravityIntegral_.y * leak + error.y * settings_.gravityKi * static_cast<float>(dt);
                gravityIntegral_.z = gravityIntegral_.z * leak + error.z * settings_.gravityKi * static_cast<float>(dt);

                const float elapsed = sampleHostTime - firstHostTime_;
                const float kp = (elapsed < settings_.gravityInitSeconds) ? settings_.gravityKpInit
                                                                          : settings_.gravityKp;
                Vec3 correction{error.x * kp + gravityIntegral_.x,
                                error.y * kp + gravityIntegral_.y,
                                error.z * kp + gravityIntegral_.z};
                const float magnitude = std::sqrt(correction.x * correction.x +
                                                  correction.y * correction.y +
                                                  correction.z * correction.z);
                const float limit = settings_.gravityMaxCorrectionDegPerSec * kDegToRad;
                if (magnitude > limit && magnitude > 0.0f) {
                    const float k = limit / magnitude;
                    correction.x *= k;
                    correction.y *= k;
                    correction.z *= k;
                }
                corrected.x += correction.x;
                corrected.y += correction.y;
                corrected.z += correction.z;

                const float cosine = std::fmin(1.0f, std::fmax(-1.0f, measured.x * predicted.x +
                                                               measured.y * predicted.y +
                                                               measured.z * predicted.z));
                gravityState_.active = true;
                gravityState_.fromDeviceAttitude = fromDevice;
                gravityState_.biasX = gyroBias_.x;
                gravityState_.biasY = gyroBias_.y;
                gravityState_.biasZ = gyroBias_.z;
                gravityState_.accelMagnitude = accelMagnitude;
                gravityState_.referenceMagnitude = gravityReference_;
                gravityState_.tiltErrorDeg = std::acos(cosine) * kRadToDeg;
                gravityState_.correctionDegPerSec = magnitude * kRadToDeg;
            } else {
                gravityState_.active = false;
            }
        }
    }

    // A parked headset must not integrate: the residual gyro error is tiny but
    // non-zero, and integrating it continuously walks the attitude - visible as
    // the world turning a few degrees while sitting still. The gravity correction
    // is still applied while parked, which is what lets a headset that was already
    // resting at an angle level itself.
    const Vec3 gravityOnly{corrected.x - (still ? (angularVelocity.x - gyroBias_.x) : 0.0f),
                           corrected.y - (still ? (angularVelocity.y - gyroBias_.y) : 0.0f),
                           corrected.z - (still ? (angularVelocity.z - gyroBias_.z) : 0.0f)};
    corrected = still ? gravityOnly : corrected;
    const float mag = std::sqrt(corrected.x * corrected.x + corrected.y * corrected.y +
                                corrected.z * corrected.z);
    if (mag > 1e-6f && dt > 0.0) {
        const float half = 0.5f * mag * static_cast<float>(dt);
        const float s = std::sin(half) / mag;
        const Quat delta{corrected.x * s, corrected.y * s, corrected.z * s, std::cos(half)};
        attitude_ = (attitude_ * delta).normalized();
    }

    if (recenterPending_ &&
        (settings_.recenterOnActivate || recenterRequested_)) {
        applyRecenterLocked();
        recenterPending_ = false;
        recenterRequested_ = false;
    }

    ++sequence_;
}

Quat OrientationTracker::worldRotation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Quat yawOffset = Quat::fromAxisAngle(Vec3{0.0f, 1.0f, 0.0f},
                                               settings_.deviceYawOffsetDeg * kDegToRad);
    const Quat pitchOffset = Quat::fromAxisAngle(Vec3{1.0f, 0.0f, 0.0f},
                                                 settings_.deviceWorldXOffsetDeg * kDegToRad);
    const Quat rollOffset = Quat::fromAxisAngle(Vec3{0.0f, 0.0f, 1.0f},
                                                settings_.deviceWorldZOffsetDeg * kDegToRad);
    const Quat measured{settings_.deviceWorldQuat[1], settings_.deviceWorldQuat[2],
                        settings_.deviceWorldQuat[3], settings_.deviceWorldQuat[0]};
    return (recenterReference_ * measured * rollOffset * pitchOffset * yawOffset).normalized();
}

Quat OrientationTracker::worldRecenter() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return recenterReference_;
}

Quat OrientationTracker::deviceBodyFix() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Quat sensorToHead =
        Quat::fromAxisAngle(Vec3{0.0f, 0.0f, 1.0f},
                            settings_.deviceAttitudeZRotateDeg * kDegToRad);
    const Quat bodyY = Quat::fromAxisAngle(Vec3{0.0f, 1.0f, 0.0f},
                                           settings_.deviceBodyYRotateDeg * kDegToRad);
    return (sensorToHead * bodyY).normalized();
}

Quat OrientationTracker::deviceToDriver(const Quat &rawDevice) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (recenterReference_ * composeDeviceAttitude(rawDevice)).normalized();
}

Quat OrientationTracker::deviceAttitude() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return deviceAttitude_;
}

OrientationTracker::GravityState OrientationTracker::gravityState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return gravityState_;
}

void OrientationTracker::applyRecenterLocked() {
    // Yaw only. Pitch and roll come from the headset's own gravity-referenced attitude, so resetting
    // them here would throw away the vertical that was just established - which is exactly the
    // mistake the old full reset made. The world is turned about its up axis instead, so the current
    // heading becomes forward and nothing tilts.
    //
    // The heading is taken from whatever poseAt() will publish. With attitudeFromDevice set that is
    // the device's attitude, not the fallback integrator, so recentring against attitude_ cancelled
    // nothing and the view kept its old heading.
    const Quat &reference = settings_.attitudeFromDevice ? deviceAttitude_ : attitude_;
    const float yaw = std::atan2(2.0f * (reference.w * reference.y + reference.x * reference.z),
                                 1.0f - 2.0f * (reference.y * reference.y +
                                                reference.x * reference.x));
    recenterReference_ = Quat::fromAxisAngle(Vec3{0.0f, 1.0f, 0.0f}, -yaw);
}

void OrientationTracker::recenter() {
    std::lock_guard<std::mutex> lock(mutex_);
    recenterPending_ = true;
    recenterRequested_ = true;
}

Quat OrientationTracker::composeDeviceAttitude(const Quat &raw) const {
    const Quat sensorToHead =
        Quat::fromAxisAngle(Vec3{0.0f, 0.0f, 1.0f},
                            settings_.deviceAttitudeZRotateDeg * kDegToRad);
    const Quat bodyY = Quat::fromAxisAngle(Vec3{0.0f, 1.0f, 0.0f},
                                           settings_.deviceBodyYRotateDeg * kDegToRad);
    const Quat yawOffset = Quat::fromAxisAngle(Vec3{0.0f, 1.0f, 0.0f},
                                               settings_.deviceYawOffsetDeg * kDegToRad);
    const Quat pitchOffset = Quat::fromAxisAngle(Vec3{1.0f, 0.0f, 0.0f},
                                                 settings_.deviceWorldXOffsetDeg * kDegToRad);
    const Quat measured{settings_.deviceWorldQuat[1], settings_.deviceWorldQuat[2],
                        settings_.deviceWorldQuat[3], settings_.deviceWorldQuat[0]};
    const Quat rollOffset = Quat::fromAxisAngle(Vec3{0.0f, 0.0f, 1.0f},
                                                settings_.deviceWorldZOffsetDeg * kDegToRad);
    return (measured * rollOffset * pitchOffset * yawOffset * (raw * sensorToHead * bodyY))
        .normalized();
}

OrientationTracker::Pose OrientationTracker::poseAt(double hostTimeSeconds) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Pose pose;
    if (!hasSample_) {
        return pose;
    }

    const double age = std::clamp(hostTimeSeconds - lastHostTime_, 0.0,
                                  settings_.maxPredictionSeconds);
    const double horizon =
        std::clamp(age + settings_.imuSensorDelaySeconds + settings_.halfExposureSeconds +
                       settings_.predictionSeconds,
                   0.0, settings_.maxPredictionSeconds);
    const Vec3 corrected{angularVelocity_.x - gyroBias_.x,
                         angularVelocity_.y - gyroBias_.y,
                         angularVelocity_.z - gyroBias_.z};
    Quat rotation;
    if (settings_.attitudeFromDevice && haveDeviceAttitude_) {
        // The headset's attitude, extrapolated forward over the display horizon by
        // the measured body rate. This rotates Pimax's own estimate rather than
        // integrating anything ourselves, so there is no second integrator to drift
        // or lag; over a horizon of a few milliseconds the error is bounded by how
        // fast the rate itself changes.
        rotation = composeDeviceAttitude(
            rawRotation_.integrateBodyRate(corrected, static_cast<float>(horizon)));
    } else {
        rotation = attitude_.integrateBodyRate(corrected, static_cast<float>(horizon));
    }
    rotation = (recenterReference_ * rotation).normalized();

    pose.rotation = rotation;
    // Match the CustomHeadsetOpenVR reference: publish the body-frame gyro
    // rate directly (SteamVR applies its own tracking-space conversion).
    pose.angularVelocity = angularVelocity_;
    pose.position = position_;
    pose.velocity = velocity_;
    pose.sampleHostTime = lastHostTime_;
    pose.appliedPrediction = horizon;
    pose.valid = true;
    return pose;
}

void OrientationTracker::setExternalPosition(const Vec3 &position, const Vec3 &velocity) {
    std::lock_guard<std::mutex> lock(mutex_);
    position_ = position;
    velocity_ = velocity;
}

} // namespace pimax
