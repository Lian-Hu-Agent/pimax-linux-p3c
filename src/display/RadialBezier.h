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

#include <cstdint>
#include <vector>

namespace pimax {

struct Vec2 {
    float x = 0, y = 0;
};

// Radial "Bezier" lens model used by the Pimax Crystal family.
//
// The model is a monotone curve from viewing angle (degrees) to normalised
// display radius (percent), plus a per-channel chromatic-aberration curve and a
// vertical optical-centre offset. This is a clean reimplementation of the
// model documented in the reference material; the fitted Crystal OG numbers
// are measurement data and live in config/pimax.json.
class RadialBezierProfile {
public:
    struct Point {
        float degree = 0;
        float position = 0;
    };

    struct Settings {
        uint32_t resolutionX = 2880;
        uint32_t resolutionY = 2880;
        float maxFovX = 92.3f;
        float maxFovY = 93.1f;
        bool fovClamping = true;
        float fovZoom = 1.0f;
        float flatFovZoom = 1.0f;
        float offsetX = 0.0f; // percent, outward
        float offsetY = 0.0f; // percent, upward
        int mapSize = 2048;
        // Chromatic model selector. "percent" (default) is this project's own fit: a
        // percentage against viewing angle, nearly flat across the field. "poly" is
        // Pimax's: a ratio polynomial against normalised radius, which grows with radius
        // the way real dispersion does. The two disagree in shape and in sign, so both
        // stay available for an A/B.
        bool chromaPolynomial = false;
        // Pimax's per-channel chromatic polynomials, K0 + K1*r + ... + K6*r^6, with green
        // identically 1. Only used when chromaPolynomial is set.
        std::vector<float> chromaPolyRed;
        std::vector<float> chromaPolyBlue;
        // Per-channel sign and strength on top of chromaScale. The sign cannot be derived
        // from geometry - it depends on the lens dispersion and on which way the warp
        // samples - so each channel is independently invertable: seeing green appear
        // inward of a white edge means that channel is on the wrong side.
        float chromaRedScale = 1.0f;
        float chromaBlueScale = 1.0f;
        // Extra correction at the rim only. The fitted chroma curves stop at 50 degrees and
        // then stay flat, while the field reaches past 90, so the outer part of the lens gets
        // no additional correction even though dispersion keeps growing with radius. This
        // ramps from 1.0 at the centre to chromaEdgeBoost at the rim (weighted by r^2, so the
        // interior - which already looks right - is left alone).
        float chromaEdgeBoost = 1.0f;
        // Multiplier on the red/blue chromatic-aberration curves. 1 = use the
        // configured percentages verbatim, 0 = disable chroma correction
        // (all three channels sample identical UVs), negative = invert the
        // correction. Tuning aid: the sign cannot be settled from geometry, it
        // depends on the lens dispersion, so it has to be judged by eye.
        float chromaScale = 1.0f;
    };

    enum Channel { Green = 0, Red = 1, Blue = 2 };

    void configure(const Settings &settings, std::vector<Point> green,
                   std::vector<Point> redPercent, std::vector<Point> bluePercent);

    // Tangents of the half-angles as OpenVR expects them.
    void getProjectionRaw(int eye, float &left, float &right, float &top,
                          float &bottom) const;

    void getRecommendedRenderTargetSize(uint32_t &width, uint32_t &height) const;

    // Input/output are normalised to the smallest square that fits the panel:
    // panning coordinates are in [-1,1] on that square and may exceed it on the
    // longer axis. `distort` converts a display position to the render-texture
    // coordinate to sample; `undistort` is its inverse.
    Vec2 distort(int eye, int channel, float u, float v) const;
    Vec2 undistort(int eye, int channel, float u, float v) const;

    float horizontalFovDegrees() const { return fovX_; }
    float verticalFovDegrees() const { return fovY_; }
    float halfFovOuterDegrees() const { return halfFovOuterX_; }
    float halfFovInnerDegrees() const { return halfFovInnerX_; }
    float halfFovTopDegrees() const { return halfFovTopY_; }
    float halfFovBottomDegrees() const { return halfFovBottomY_; }
    bool valid() const { return valid_; }

private:
    struct Curve {
        std::vector<Point> points; // x ascending
        std::vector<float> slope;
        bool valid = false;
        float eval(float x) const;
        float invert(float y) const;
    };

    static void buildCurve(Curve &curve, std::vector<Point> points);
    float sampleMap(int channel, float radius) const;
    float sampleMapInverse(int channel, float radius) const;

    Settings settings_{};
    Curve green_;
    Curve red_;
    Curve blue_;
    std::vector<float> mapRed_;
    std::vector<float> mapGreen_;
    std::vector<float> mapBlue_;

    float fovX_ = 0, fovY_ = 0;
    float halfFovOuterX_ = 0, halfFovInnerX_ = 0;
    float halfFovTopY_ = 0, halfFovBottomY_ = 0;
    float maxHalfFovX_ = 0, maxHalfFovY_ = 0;
    uint32_t recommendedWidth_ = 0, recommendedHeight_ = 0;
    float mapConversion_ = 0;
    bool valid_ = false;
};

} // namespace pimax
