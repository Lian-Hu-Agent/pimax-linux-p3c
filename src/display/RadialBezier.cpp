// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "RadialBezier.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pimax {

namespace {
constexpr float kPi = std::numbers::pi_v<float>;

float lerp(float a, float b, float t) { return a + (b - a) * t; }
float degToRad(float d) { return d * kPi / 180.0f; }
float radToDeg(float r) { return r * 180.0f / kPi; }

void computeTangents(const std::vector<RadialBezierProfile::Point> &p,
                     std::vector<float> &m) {
    const size_t n = p.size();
    m.assign(n, 0.0f);
    if (n < 2) {
        return;
    }
    std::vector<float> delta(n, 0.0f);
    for (size_t i = 0; i + 1 < n; ++i) {
        const float dx = p[i + 1].degree - p[i].degree;
        delta[i] = dx != 0 ? (p[i + 1].position - p[i].position) / dx : 0.0f;
    }
    m[0] = delta[0];
    m[n - 1] = delta[n - 2];
    for (size_t i = 1; i + 1 < n; ++i) {
        if (delta[i - 1] * delta[i] <= 0.0f) {
            m[i] = 0.0f;
        } else {
            m[i] = (delta[i - 1] + delta[i]) * 0.5f;
        }
    }
    // Fritsch-Carlson limiter: guarantees monotonicity, so inverse lookup below
    // is well-defined.
    for (size_t i = 0; i + 1 < n; ++i) {
        if (delta[i] == 0.0f) {
            m[i] = m[i + 1] = 0.0f;
            continue;
        }
        const float alpha = m[i] / delta[i];
        const float beta = m[i + 1] / delta[i];
        const float s = alpha * alpha + beta * beta;
        if (s > 9.0f) {
            const float tau = 3.0f / std::sqrt(s);
            m[i] = tau * alpha * delta[i];
            m[i + 1] = tau * beta * delta[i];
        }
    }
}
} // namespace

float RadialBezierProfile::Curve::eval(float x) const {
    if (!valid || points.size() < 2) {
        return 0.0f;
    }
    if (x <= points.front().degree) {
        return points.front().position;
    }
    if (x >= points.back().degree) {
        // Linear extrapolation matches the reference's behaviour past the last
        // fitted point instead of clamping, which keeps the corners covered.
        const size_t i = points.size() - 2;
        const float dx = points[i + 1].degree - points[i].degree;
        if (dx == 0) {
            return points.back().position;
        }
        return points[i].position + (x - points[i].degree) /
                                        dx * (points[i + 1].position - points[i].position);
    }
    size_t lo = 0, hi = points.size() - 1;
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if (points[mid].degree <= x) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    const float h = points[hi].degree - points[lo].degree;
    if (h == 0) {
        return points[lo].position;
    }
    const float t = (x - points[lo].degree) / h;
    const float t2 = t * t;
    const float t3 = t2 * t;
    const float h00 = 2 * t3 - 3 * t2 + 1;
    const float h10 = t3 - 2 * t2 + t;
    const float h01 = -2 * t3 + 3 * t2;
    const float h11 = t3 - t2;
    return h00 * points[lo].position + h10 * h * slope[lo] +
           h01 * points[hi].position + h11 * h * slope[hi];
}

float RadialBezierProfile::Curve::invert(float y) const {
    if (!valid || points.size() < 2) {
        return 0.0f;
    }
    if (y <= points.front().position) {
        return points.front().degree;
    }
    if (y >= points.back().position) {
        const size_t i = points.size() - 2;
        const float dy = points[i + 1].position - points[i].position;
        if (dy == 0) {
            return points.back().degree;
        }
        return points[i].degree + (y - points[i].position) /
                                      dy * (points[i + 1].degree - points[i].degree);
    }
    size_t lo = 0, hi = points.size() - 1;
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if (points[mid].position <= y) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    // Bisection inside the bracketing segment; the curve is smooth and the
    // function is only evaluated a handful of times at initialisation.
    float xlo = points[lo].degree, xhi = points[hi].degree;
    for (int i = 0; i < 48; ++i) {
        const float mid = (xlo + xhi) * 0.5f;
        if (eval(mid) < y) {
            xlo = mid;
        } else {
            xhi = mid;
        }
    }
    return (xlo + xhi) * 0.5f;
}

void RadialBezierProfile::buildCurve(Curve &curve, std::vector<Point> points) {
    curve.valid = false;
    if (points.size() < 2) {
        return;
    }
    curve.points = std::move(points);
    std::sort(curve.points.begin(), curve.points.end(),
              [](const Point &a, const Point &b) { return a.degree < b.degree; });
    computeTangents(curve.points, curve.slope);
    curve.valid = curve.points.size() >= 2;
}

void RadialBezierProfile::configure(const Settings &settings, std::vector<Point> green,
                                    std::vector<Point> redPercent,
                                    std::vector<Point> bluePercent) {
    settings_ = settings;
    valid_ = false;
    if (green.size() < 2) {
        return;
    }

    Curve redPctCurve, bluePctCurve;
    buildCurve(redPctCurve, std::move(redPercent));
    buildCurve(bluePctCurve, std::move(bluePercent));

    // Chromatic aberration is evaluated at the green curve's original degrees,
    // then all channels share the same (flatFovZoom/fovZoom adjusted) angles.
    //
    // Pimax's model is a ratio against normalised radius rather than a percentage
    // against angle, so the radius has to be normalised by the largest radius the curve
    // reaches. The ratio is what matters and it is near 1.0, which is why it survives the
    // normalisation question that the distortion polynomial itself does not.
    float maxPosition = 0.0f;
    for (const auto &p : green) {
        maxPosition = std::max(maxPosition, p.position);
    }
    auto polyEval = [](const std::vector<float> &k, float r) {
        float v = 0.0f;
        float rp = 1.0f;
        for (float c : k) {
            v += c * rp;
            rp *= r;
        }
        return v;
    };
    const bool usePoly = settings_.chromaPolynomial &&
                         settings_.chromaPolyRed.size() >= 2 &&
                         settings_.chromaPolyBlue.size() >= 2;
    std::vector<Point> redPoints, bluePoints;
    redPoints.reserve(green.size());
    bluePoints.reserve(green.size());
    for (const auto &p : green) {
        float redScale = 1.0f;
        float blueScale = 1.0f;
        if (usePoly) {
            const float r = maxPosition > 0.0f ? std::min(1.0f, p.position / maxPosition) : 0.0f;
            redScale = 1.0f + settings_.chromaScale * settings_.chromaRedScale *
                                   (polyEval(settings_.chromaPolyRed, r) - 1.0f);
            blueScale = 1.0f + settings_.chromaScale * settings_.chromaBlueScale *
                                    (polyEval(settings_.chromaPolyBlue, r) - 1.0f);
        } else {
            const float r = maxPosition > 0.0f ? std::min(1.0f, p.position / maxPosition) : 0.0f;
            const float boost =
                1.0f + (settings_.chromaEdgeBoost - 1.0f) * r * r;
            redScale = 1.0f + settings_.chromaScale * settings_.chromaRedScale *
                                   redPctCurve.eval(p.degree) / 100.0f * boost;
            blueScale = 1.0f + settings_.chromaScale * settings_.chromaBlueScale *
                                    bluePctCurve.eval(p.degree) / 100.0f * boost;
        }
        redPoints.push_back({p.degree, p.position * redScale});
        bluePoints.push_back({p.degree, p.position * blueScale});
    }

    const float fovZoom = settings_.fovZoom != 0 ? settings_.fovZoom : 1.0f;
    const float flatZoom = settings_.flatFovZoom != 0 ? settings_.flatFovZoom : 1.0f;
    auto transformDegrees = [&](std::vector<Point> &points) {
        for (auto &p : points) {
            if (flatZoom != 1.0f) {
                p.degree = radToDeg(std::atan(std::tan(degToRad(p.degree)) / flatZoom));
            }
            p.degree /= fovZoom;
        }
    };
    transformDegrees(green);
    transformDegrees(redPoints);
    transformDegrees(bluePoints);

    buildCurve(green_, std::move(green));
    buildCurve(red_, std::move(redPoints));
    buildCurve(blue_, std::move(bluePoints));

    const float res = static_cast<float>(
        std::min(settings_.resolutionX, settings_.resolutionY));
    if (res <= 0) {
        return;
    }

    const float radiusOuter = settings_.resolutionX / res * 100.0f - settings_.offsetX;
    const float radiusInner = settings_.resolutionX / res * 100.0f + settings_.offsetX;
    const float radiusTop = settings_.resolutionY / res * 100.0f - settings_.offsetY;
    const float radiusBottom = settings_.resolutionY / res * 100.0f + settings_.offsetY;

    auto minInverse = [&](float radius) {
        return std::min({red_.invert(radius), green_.invert(radius), blue_.invert(radius)});
    };
    halfFovOuterX_ = minInverse(radiusOuter);
    halfFovInnerX_ = minInverse(radiusInner);
    halfFovTopY_ = minInverse(radiusTop);
    halfFovBottomY_ = minInverse(radiusBottom);

    const float rawFovX = halfFovOuterX_ + halfFovInnerX_;
    const float rawFovY = halfFovTopY_ + halfFovBottomY_;
    fovX_ = settings_.fovClamping ? std::min(rawFovX, settings_.maxFovX) : settings_.maxFovX;
    fovY_ = settings_.fovClamping ? std::min(rawFovY, settings_.maxFovY) : settings_.maxFovY;
    if (rawFovX > 0) {
        const float m = fovX_ / rawFovX;
        halfFovOuterX_ *= m;
        halfFovInnerX_ *= m;
    }
    if (rawFovY > 0) {
        const float m = fovY_ / rawFovY;
        halfFovTopY_ *= m;
        halfFovBottomY_ *= m;
    }

    maxHalfFovX_ = std::max(halfFovOuterX_, halfFovInnerX_);
    maxHalfFovY_ = std::max(halfFovTopY_, halfFovBottomY_);
    const float edgeTanX = std::tan(degToRad(maxHalfFovX_));
    const float edgeTanY = std::tan(degToRad(maxHalfFovY_));

    // Build tangent-space sample tables: output position percent -> input tangent.
    auto toTangent = [&](const Curve &curve, std::vector<Point> &out) {
        out.clear();
        out.reserve(curve.points.size());
        for (const auto &p : curve.points) {
            out.push_back({std::tan(degToRad(p.degree)), p.position});
        }
    };
    std::vector<Point> greenTan, redTan, blueTan;
    toTangent(green_, greenTan);
    toTangent(red_, redTan);
    toTangent(blue_, blueTan);
    Curve greenTanCurve, redTanCurve, blueTanCurve;
    buildCurve(greenTanCurve, greenTan);
    buildCurve(redTanCurve, redTan);
    buildCurve(blueTanCurve, blueTan);

    // Recommended input resolution for 1:1 sampling at the most distorted spot.
    const float maxOutputPercentageX = greenTanCurve.eval(edgeTanX);
    const float maxOutputPercentageY = greenTanCurve.eval(edgeTanY);
    float maxRatioX = 0.0f, maxRatioY = 0.0f;
    auto ratios = [&](const Curve &curve, float edgeTan, float maxOutput,
                      float &maxRatio) {
        for (size_t i = 0; i + 1 < curve.points.size(); ++i) {
            const auto &a = curve.points[i];
            const auto &b = curve.points[i + 1];
            if (b.degree == a.degree || maxOutput <= 0) {
                continue;
            }
            const float ratio = (b.position - a.position) / maxOutput /
                                ((b.degree - a.degree) / edgeTan);
            maxRatio = std::max(maxRatio, ratio);
        }
    };
    ratios(greenTanCurve, edgeTanX, maxOutputPercentageX, maxRatioX);
    ratios(greenTanCurve, edgeTanY, maxOutputPercentageY, maxRatioY);
    const float usedOutputX = maxOutputPercentageX / 100.0f * res;
    const float usedOutputY = maxOutputPercentageY / 100.0f * res;
    recommendedWidth_ = static_cast<uint32_t>(std::max(0.0f, maxRatioX * usedOutputX));
    recommendedHeight_ = static_cast<uint32_t>(std::max(0.0f, maxRatioY * usedOutputY));

    // Radial maps: index is output radius in percent, value is the input tangent
    // radius to sample.
    const size_t mapSize = static_cast<size_t>(std::max(64, settings_.mapSize));
    float distancePastOne = std::max(settings_.resolutionX, settings_.resolutionY) / res;
    distancePastOne *= std::numbers::sqrt2_v<float>;
    mapConversion_ = static_cast<float>(mapSize) / distancePastOne;
    mapRed_.resize(mapSize);
    mapGreen_.resize(mapSize);
    mapBlue_.resize(mapSize);
    for (size_t i = 0; i < mapSize; ++i) {
        const float outputRadius =
            static_cast<float>(i) / mapConversion_ * 100.0f;
        mapRed_[i] = redTanCurve.invert(outputRadius);
        mapGreen_[i] = greenTanCurve.invert(outputRadius);
        mapBlue_[i] = blueTanCurve.invert(outputRadius);
    }
    valid_ = true;
}

float RadialBezierProfile::sampleMap(int channel, float radius) const {
    const std::vector<float> *map = &mapGreen_;
    if (channel == Red) {
        map = &mapRed_;
    } else if (channel == Blue) {
        map = &mapBlue_;
    }
    if (map->size() < 2) {
        return radius;
    }
    const float indexFloat = radius * mapConversion_;
    int index = static_cast<int>(std::floor(indexFloat));
    if (index < 0) {
        index = 0;
    } else if (index >= static_cast<int>(map->size()) - 1) {
        index = static_cast<int>(map->size()) - 2;
    }
    return lerp((*map)[index], (*map)[index + 1], indexFloat - index);
}

float RadialBezierProfile::sampleMapInverse(int channel, float radius) const {
    const std::vector<float> *map = &mapGreen_;
    if (channel == Red) {
        map = &mapRed_;
    } else if (channel == Blue) {
        map = &mapBlue_;
    }
    if (map->size() < 2) {
        return radius;
    }
    // Binary search for radius in map, then return the output percent that
    // produced it (expressed in the same normalised units as the map).
    size_t lo = 0, hi = map->size() - 1;
    if (radius <= (*map)[0]) {
        return 0.0f;
    }
    if (radius >= (*map)[hi]) {
        const size_t i = map->size() - 2;
        const float d = (*map)[hi] - (*map)[i];
        const float outputIndex = d != 0 ? static_cast<float>(i) + (radius - (*map)[i]) / d
                                         : static_cast<float>(hi);
        return outputIndex / mapConversion_;
    }
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if ((*map)[mid] <= radius) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    const float d = (*map)[hi] - (*map)[lo];
    const float t = d != 0 ? (radius - (*map)[lo]) / d : 0.0f;
    return (static_cast<float>(lo) + t) / mapConversion_;
}

void RadialBezierProfile::getProjectionRaw(int eye, float &left, float &right,
                                           float &top, float &bottom) const {
    const float outer = std::tan(degToRad(halfFovOuterX_));
    const float inner = std::tan(degToRad(halfFovInnerX_));
    const float up = std::tan(degToRad(halfFovTopY_));
    const float down = std::tan(degToRad(halfFovBottomY_));
    if (eye == 0) {
        left = -outer;
        right = inner;
    } else {
        left = -inner;
        right = outer;
    }
    // SteamVR's documented convention has pfTop negative and pfBottom positive
    // (both reference drivers do it this way: top=-tan(up), bottom=+tan(down)).
    // We had it inverted, which the scene tolerates because the scanout applies
    // a 180 degree rotation, but SteamVR also uses this frustum to place and
    // cull overlays.
    top = -up;
    bottom = down;
}

void RadialBezierProfile::getRecommendedRenderTargetSize(uint32_t &width,
                                                         uint32_t &height) const {
    width = recommendedWidth_;
    height = recommendedHeight_;
}

Vec2 RadialBezierProfile::distort(int eye, int channel, float u, float v) const {
    if (!valid_) {
        return {u, v};
    }
    if (eye == 0) {
        u += settings_.offsetX / 100.0f;
    } else {
        u -= settings_.offsetX / 100.0f;
    }
    v += settings_.offsetY / 100.0f;

    float radius = std::sqrt(u * u + v * v);
    float unitU = radius > 0 ? u / radius : 0.0f;
    float unitV = radius > 0 ? v / radius : 0.0f;
    if (!std::isfinite(unitU) || !std::isfinite(unitV)) {
        unitU = unitV = 0;
    }
    radius = sampleMap(channel, radius);
    Vec2 out{unitU * radius, unitV * radius};

    const float outer = std::tan(degToRad(halfFovOuterX_));
    const float inner = std::tan(degToRad(halfFovInnerX_));
    const float top = std::tan(degToRad(halfFovTopY_));
    const float bottom = std::tan(degToRad(halfFovBottomY_));
    out.x /= (outer + inner) / 2.0f;
    out.y /= (top + bottom) / 2.0f;
    // Vertical counterpart of the horizontal centring term above. Without it a
    // non-zero `offsetY` makes the frustum (which shifts by (up-down)) disagree
    // with the UV normalisation (which ignores the shift), so the image is
    // displaced vertically and warps as the head pitches. Derived the same way
    // as the x term: NDC y = (y - t)/(b - t) * 2 - 1 with t = -up, b = +down.
    out.y += (top - bottom) / (top + bottom);
    if (eye == 0) {
        out.x += (outer - inner) / (outer + inner);
    } else {
        out.x -= (outer - inner) / (outer + inner);
    }
    return out;
}

Vec2 RadialBezierProfile::undistort(int eye, int channel, float u, float v) const {
    if (!valid_) {
        return {u, v};
    }
    const float outer = std::tan(degToRad(halfFovOuterX_));
    const float inner = std::tan(degToRad(halfFovInnerX_));
    const float top = std::tan(degToRad(halfFovTopY_));
    const float bottom = std::tan(degToRad(halfFovBottomY_));
    if (eye == 0) {
        u -= (outer - inner) / (outer + inner);
    } else {
        u += (outer - inner) / (outer + inner);
    }
    v -= (top - bottom) / (top + bottom);
    u *= (outer + inner) / 2.0f;
    v *= (top + bottom) / 2.0f;

    float radius = std::sqrt(u * u + v * v);
    float unitU = radius > 0 ? u / radius : 0.0f;
    float unitV = radius > 0 ? v / radius : 0.0f;
    if (!std::isfinite(unitU) || !std::isfinite(unitV)) {
        unitU = unitV = 0;
    }
    radius = sampleMapInverse(channel, radius);
    float outU = unitU * radius;
    float outV = unitV * radius;
    if (eye == 0) {
        outU -= settings_.offsetX / 100.0f;
    } else {
        outU += settings_.offsetX / 100.0f;
    }
    outV -= settings_.offsetY / 100.0f;
    return {outU, outV};
}

} // namespace pimax
