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

#include "../display/RadialBezier.h"
#include "../driver/Config.h"

#include <cstdint>
#include <mutex>

namespace pimax {

struct DistortionUV {
    Vec2 red{};
    Vec2 green{};
    Vec2 blue{};
};

struct Mat34 {
    float m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
};

// The display half of an OpenVR HMD driver: panel geometry, per-eye viewport,
// projection, lens distortion and eye-to-head transforms. Kept free of the
// OpenVR headers so it can be unit-tested by the tools.
class HeadsetDisplay {
public:
    void configure(const config::AppConfig &config);
    const RadialBezierProfile &profile() const { return profile_; }

    void windowBounds(int32_t &x, int32_t &y, uint32_t &width, uint32_t &height) const;
    bool displayOnDesktop() const { return config_.display.displayOnDesktop; }
    bool displayIsReal() const { return config_.display.realDisplay && !config_.display.directMode; }

    void recommendedRenderTargetSize(uint32_t &width, uint32_t &height) const;

    void eyeOutputViewport(int eye, uint32_t &x, uint32_t &y, uint32_t &width,
                           uint32_t &height) const;

    // Tangents of the half-angles (OpenVR order: left, right, top, bottom).
    void projectionRaw(int eye, float &left, float &right, float &top,
                       float &bottom) const;

    // u,v are in [0,1] of the eye viewport; the result is the render-texture UV.
    DistortionUV computeDistortion(int eye, float u, float v) const;
    bool computeInverseDistortion(int eye, int channel, float u, float v, float &outU,
                                  float &outV) const;

    Mat34 eyeToHead(int eye) const;

    // Diagnostics: one block describing the geometry this configuration
    // resolves to. The point is that a change to the optics can be diffed from
    // the log instead of only felt through the lenses, so every tuning step has
    // a written before-and-after. Cheap enough to call whenever the profile is
    // rebuilt; repeated identical output is suppressed.
    void logGeometry(const char *context) const;
    // The same text, for tools that want to print or compare it.
    std::string describeGeometry() const;

    uint32_t panelWidth() const { return config_.display.resolutionX; }
    uint32_t panelHeight() const { return config_.display.resolutionY; }

private:
    void configureLocked(const config::AppConfig &config);
    std::string describeLocked() const;

    enum class EyeTransform { None, Rot90, Rot180, Rot270, FlipX, FlipY };
    static EyeTransform parseTransform(const std::string &name);
    static Vec2 applyTransform(EyeTransform t, Vec2 p);
    static Vec2 unapplyTransform(EyeTransform t, Vec2 p);
    EyeTransform transformForEye(int eye) const;

    // Maps viewport UV [0,1] to the profile's normalised square coordinates.
    Vec2 toProfileSpace(int eye, float u, float v) const;
    Vec2 fromProfileSpace(int eye, float u, float v) const;

    config::AppConfig config_{};
    RadialBezierProfile profile_{};
    // The profile can be reconfigured at runtime: the headset reports its real
    // IPD once connected, which changes the eye-to-head transforms. The
    // compositor may be sampling ComputeDistortion on another thread while that
    // happens, so the whole object is guarded.
    mutable std::mutex mutex_;
    bool valid_ = false;
    // Last geometry block logged, so an IPD update that changes nothing
    // geometric does not repeat it.
    mutable std::string lastGeometryLog_;
};

} // namespace pimax
