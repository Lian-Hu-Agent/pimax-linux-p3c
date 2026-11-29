// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "HeadsetDisplay.h"

#include "../common/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <numbers>

namespace pimax {

namespace {
constexpr float kPi = std::numbers::pi_v<float>;
}

HeadsetDisplay::EyeTransform HeadsetDisplay::parseTransform(const std::string &name) {
    if (name == "rot90") return EyeTransform::Rot90;
    if (name == "rot180") return EyeTransform::Rot180;
    if (name == "rot270") return EyeTransform::Rot270;
    if (name == "flipX") return EyeTransform::FlipX;
    if (name == "flipY") return EyeTransform::FlipY;
    return EyeTransform::None;
}

Vec2 HeadsetDisplay::applyTransform(EyeTransform t, Vec2 p) {
    switch (t) {
    case EyeTransform::Rot90: return {-p.y, p.x};
    case EyeTransform::Rot180: return {-p.x, -p.y};
    case EyeTransform::Rot270: return {p.y, -p.x};
    case EyeTransform::FlipX: return {-p.x, p.y};
    case EyeTransform::FlipY: return {p.x, -p.y};
    default: return p;
    }
}

Vec2 HeadsetDisplay::unapplyTransform(EyeTransform t, Vec2 p) {
    switch (t) {
    case EyeTransform::Rot90: return {p.y, -p.x};
    case EyeTransform::Rot180: return {-p.x, -p.y};
    case EyeTransform::Rot270: return {-p.y, p.x};
    case EyeTransform::FlipX: return {-p.x, p.y};
    case EyeTransform::FlipY: return {p.x, -p.y};
    default: return p;
    }
}

HeadsetDisplay::EyeTransform HeadsetDisplay::transformForEye(int eye) const {
    return parseTransform(eye == 0 ? config_.display.leftTransform
                                   : config_.display.rightTransform);
}

void HeadsetDisplay::configure(const config::AppConfig &config) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        configureLocked(config);
    }
    logGeometry("display");
}

void HeadsetDisplay::configureLocked(const config::AppConfig &config) {
    config_ = config;
    PMX_INFO("display: rotation=%d swapEyes=%d leftTransform='%s' rightTransform='%s'",
             config_.display.rotation, config_.display.swapEyes ? 1 : 0,
             config_.display.leftTransform.c_str(),
             config_.display.rightTransform.c_str());
    auto green = config.distortion.green;
    if (config.distortion.model == "linear" && green.size() >= 2) {
        // Straight-line mapping: display radius proportional to tan(angle), scaled so the
        // largest angle still lands on the same radius the real curve ends at. The
        // projection is unchanged, so what changes on screen is only the warp.
        float maxPosition = 0.0f;
        float maxDeg = 0.0f;
        for (const auto &p : green) {
            maxPosition = std::max(maxPosition, p.position);
            maxDeg = std::max(maxDeg, p.degree);
        }
        const double tanMax = std::tan(static_cast<double>(maxDeg) * M_PI / 180.0);
        if (maxDeg > 1.0f && tanMax > 1e-6) {
            for (auto &p : green) {
                const double t = std::tan(static_cast<double>(p.degree) * M_PI / 180.0);
                p.position = static_cast<float>(maxPosition * (t / tanMax));
            }
            PMX_INFO("distortion: LINEAR model (distortion correction disabled)");
        }
    }
    profile_.configure(config.distortion.settings, green, config.distortion.redPercent,
                       config.distortion.bluePercent);
    valid_ = profile_.valid();
    if (!valid_) {
        PMX_ERROR("display: distortion profile is invalid, using identity distortion");
    } else {
        uint32_t w = 0, h = 0;
        recommendedRenderTargetSize(w, h);
        PMX_INFO("display: fov %.2f x %.2f deg, recommended %ux%u",
                 profile_.horizontalFovDegrees(), profile_.verticalFovDegrees(), w, h);
    }
}

std::string HeadsetDisplay::describeLocked() const {
    const double rad2deg = 180.0 / std::numbers::pi;
    char line[512];
    std::string out;
    // The format is always a literal at the call sites below; the variadic lambda cannot carry a
    // printf attribute (there is no va_list), so silence the non-literal warning here.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-security"
    auto append = [&](const char *fmt, auto... args) {
        std::snprintf(line, sizeof(line), fmt, args...);
#pragma GCC diagnostic pop
        out += line;
        out += '\n';
    };

    append("panel %ux%u x%d rotation=%d ipd=%.4f m eyeRotation=%.2f deg",
           config_.display.resolutionX, config_.display.resolutionY,
           config_.display.panelCount, config_.display.rotation,
           config_.display.ipdMeters, config_.display.eyeRotationDeg);
    if (!valid_) {
        append("profile invalid - identity distortion");
        return out;
    }
    append("lens fov %.3f x %.3f deg, zoom %.4f/%.4f offset %.3f/%.3f%% "
           "chromaScale %.3f mesh %u",
           profile_.horizontalFovDegrees(), profile_.verticalFovDegrees(),
           config_.distortion.settings.fovZoom, config_.distortion.settings.flatFovZoom,
           config_.distortion.settings.offsetX, config_.distortion.settings.offsetY,
           config_.distortion.settings.chromaScale,
           config_.display.distortionMeshResolution);

    const float halfIpd = static_cast<float>(config_.display.ipdMeters) * 0.5f;
    const float halfRes = 0.5f * static_cast<float>(
        std::min(config_.display.resolutionX, config_.display.resolutionY));
    for (int eye = 0; eye < 2; ++eye) {
        float l = 0, r = 0, t = 0, b = 0;
        // Straight at the profile: the public projectionRaw() takes the same
        // mutex we already hold.
        profile_.getProjectionRaw(eye, l, r, t, b);
        uint32_t vx = 0, vy = 0, vw = 0, vh = 0;
        eyeOutputViewport(eye, vx, vy, vw, vh);
        append("eye %d viewport %u,%u %ux%u eye->head (%.5f, 0, 0)",
               eye, vx, vy, vw, vh, eye == 0 ? halfIpd : -halfIpd);
        // OpenVR's convention is top = -tan(up), bottom = +tan(down); the log
        // should read as angles, so undo the sign here rather than printing a
        // negative "up".
        append("      tan l=%.5f r=%.5f t=%.5f b=%.5f  angle %.2f outer / %.2f inner horiz, "
               "%.2f up / %.2f down",
               l, r, t, b, std::atan(-l) * rad2deg, std::atan(r) * rad2deg,
               std::atan(-t) * rad2deg, std::atan(b) * rad2deg);

        // The warp maps a display radius to a sampling radius in tangent space,
        // so the meaningful summary is the scale factor at a few radii: 1.0 is
        // the panel edge, 1.414 the corner. A change here means the picture
        // moved even when the FOV did not.
        auto scaleAt = [&](float r) {
            const Vec2 out = profile_.distort(eye, RadialBezierProfile::Green, r, 0.0f);
            const float mag = std::sqrt(out.x * out.x + out.y * out.y);
            return r > 0 ? mag / r : mag;
        };
        const Vec2 corner = profile_.distort(eye, RadialBezierProfile::Green, 1.0f, 1.0f);
        const float cornerAngle =
            std::atan(std::sqrt(corner.x * corner.x + corner.y * corner.y));
        append("      warp scale r0.5=%.4f r1.0=%.4f corner=%.4f (corner angle %.2f deg, "
               "%.1f px radius)",
               scaleAt(0.5f), scaleAt(1.0f), scaleAt(std::numbers::sqrt2_v<float>),
               cornerAngle * rad2deg, std::tan(cornerAngle) * halfRes);
    }
    return out;
}

std::string HeadsetDisplay::describeGeometry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return describeLocked();
}

void HeadsetDisplay::logGeometry(const char *context) const {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        text = describeLocked();
        if (text == lastGeometryLog_) {
            return;
        }
        lastGeometryLog_ = text;
    }
    PMX_INFO("geometry (%s):", context ? context : "display");
    size_t start = 0;
    while (start < text.size()) {
        const size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            break;
        }
        PMX_INFO("  %s", text.substr(start, end - start).c_str());
        start = end + 1;
    }
}

void HeadsetDisplay::windowBounds(int32_t &x, int32_t &y, uint32_t &width,
                                  uint32_t &height) const {
    x = config_.display.windowX;
    y = config_.display.windowY;
    if (config_.display.rotation == 1 || config_.display.rotation == 3) {
        width = config_.display.resolutionY * config_.display.panelCount;
        height = config_.display.resolutionX;
    } else {
        width = config_.display.resolutionX * config_.display.panelCount;
        height = config_.display.resolutionY;
    }
}

void HeadsetDisplay::recommendedRenderTargetSize(uint32_t &width,
                                                 uint32_t &height) const {
    uint32_t w = config_.display.resolutionX;
    uint32_t h = config_.display.resolutionY;
    if (valid_) {
        profile_.getRecommendedRenderTargetSize(w, h);
    }
    if (w == 0 || h == 0) {
        w = config_.display.resolutionX;
        h = config_.display.resolutionY;
    }
    // Keep the total pixel count equal to the panel's, changing only the aspect
    // ratio to match the 1:1 sampling requirement. This is the same convention
    // SteamVR uses for "100%".
    const double targetPixels =
        static_cast<double>(config_.display.resolutionX) * config_.display.resolutionY;
    const double renderPixels = static_cast<double>(w) * h;
    if (renderPixels > 0) {
        const double factor = std::sqrt(targetPixels / renderPixels);
        w = static_cast<uint32_t>(w * factor);
        h = static_cast<uint32_t>(h * factor);
    }
    w = std::min<uint32_t>(w, 16384);
    h = std::min<uint32_t>(h, 16384);
    const double scale = config_.display.renderScale > 0 ? config_.display.renderScale : 1.0;
    width = static_cast<uint32_t>(std::lround(w * scale));
    height = static_cast<uint32_t>(std::lround(h * scale));
}

void HeadsetDisplay::eyeOutputViewport(int eye, uint32_t &x, uint32_t &y,
                                       uint32_t &width, uint32_t &height) const {
    const bool rotated = config_.display.rotation == 1 || config_.display.rotation == 3;
    const uint32_t w = rotated ? config_.display.resolutionY : config_.display.resolutionX;
    const uint32_t h = rotated ? config_.display.resolutionX : config_.display.resolutionY;
    const bool left = (eye == 0) != config_.display.swapEyes;
    x = left ? 0 : w;
    y = 0;
    width = w;
    height = h;
}

void HeadsetDisplay::projectionRaw(int eye, float &left, float &right, float &top,
                                   float &bottom) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!valid_) {
        left = -1.0f;
        right = 1.0f;
        top = 1.0f;
        bottom = -1.0f;
        return;
    }
    // The EyeToHead transform carries the canting, but SteamVR on Linux
    // synthesises the eye transform from IPD. Fold the canting into the
    // projection too, so the frustum still points where the lens does.
    profile_.getProjectionRaw(eye, left, right, top, bottom);
}

Vec2 HeadsetDisplay::toProfileSpace(int eye, float u, float v) const {
    float x = (u - 0.5f) * 2.0f;
    float y = (v - 0.5f) * 2.0f;
    if (config_.display.rotation == 1 || config_.display.rotation == 3) {
        if (eye == 0) {
            const float tmp = x;
            x = -y;
            y = tmp;
        } else {
            const float tmp = x;
            x = y;
            y = -tmp;
        }
    }
    if (config_.display.rotation == 2 || config_.display.rotation == 3) {
        x = -x;
        y = -y;
    }
    const float minRes = static_cast<float>(
        std::min(config_.display.resolutionX, config_.display.resolutionY));
    x *= config_.display.resolutionX / minRes;
    y *= config_.display.resolutionY / minRes;
    const float zoom = config_.display.distortionZoom > 0
                           ? static_cast<float>(config_.display.distortionZoom)
                           : 1.0f;
    x /= zoom;
    y /= zoom;
    return applyTransform(transformForEye(eye), {x, y});
}

Vec2 HeadsetDisplay::fromProfileSpace(int eye, float x, float y) const {
    const float minRes = static_cast<float>(
        std::min(config_.display.resolutionX, config_.display.resolutionY));
    const Vec2 untransformed = unapplyTransform(transformForEye(eye), {x, y});
    x = untransformed.x;
    y = untransformed.y;
    const float zoom = config_.display.distortionZoom > 0
                           ? static_cast<float>(config_.display.distortionZoom)
                           : 1.0f;
    x *= zoom;
    y *= zoom;
    x /= config_.display.resolutionX / minRes;
    y /= config_.display.resolutionY / minRes;
    if (config_.display.rotation == 2 || config_.display.rotation == 3) {
        x = -x;
        y = -y;
    }
    if (config_.display.rotation == 1 || config_.display.rotation == 3) {
        if (eye == 0) {
            const float tmp = x;
            x = y;
            y = -tmp;
        } else {
            const float tmp = x;
            x = -y;
            y = tmp;
        }
    }
    return {(x * 0.5f) + 0.5f, (y * 0.5f) + 0.5f};
}

DistortionUV HeadsetDisplay::computeDistortion(int eye, float u, float v) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!valid_) {
        return {{u, v}, {u, v}, {u, v}};
    }
    const Vec2 p = toProfileSpace(eye, u, v);
    const Vec2 red = profile_.distort(eye, RadialBezierProfile::Red, p.x, p.y);
    const Vec2 green = profile_.distort(eye, RadialBezierProfile::Green, p.x, p.y);
    const Vec2 blue = profile_.distort(eye, RadialBezierProfile::Blue, p.x, p.y);
    return {{red.x * 0.5f + 0.5f, red.y * 0.5f + 0.5f},
            {green.x * 0.5f + 0.5f, green.y * 0.5f + 0.5f},
            {blue.x * 0.5f + 0.5f, blue.y * 0.5f + 0.5f}};
}

bool HeadsetDisplay::computeInverseDistortion(int eye, int channel, float u, float v,
                                              float &outU, float &outV) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!valid_) {
        outU = u;
        outV = v;
        return true;
    }
    // u,v here are the render-texture UV (the output of computeDistortion).
    // Invert the radial model in profile space, then undo the rotation/scale
    // that produced the profile-space screen coordinates.
    // OpenVR channels are 0=red, 1=green, 2=blue; the profile enum is
    // Green=0, Red=1, Blue=2.
    const int profileChannel = channel == 0 ? RadialBezierProfile::Red
                                            : (channel == 1 ? RadialBezierProfile::Green
                                                            : RadialBezierProfile::Blue);
    const Vec2 q{(u - 0.5f) * 2.0f, (v - 0.5f) * 2.0f};
    const Vec2 p = profile_.undistort(eye, profileChannel, q.x, q.y);
    const Vec2 out = fromProfileSpace(eye, p.x, p.y);
    outU = out.x;
    outV = out.y;
    return std::isfinite(outU) && std::isfinite(outV);
}

Mat34 HeadsetDisplay::eyeToHead(int eye) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Mat34 result;
    const float sign = eye == 0 ? 1.0f : -1.0f;
    const float halfIpd = static_cast<float>(config_.display.ipdMeters) * 0.5f;
    float angle = sign * static_cast<float>(config_.display.eyeRotationDeg) * kPi / 180.0f;
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    if (eye != 0 && config_.display.rightEyeRollDeg != 0.0) {
        // Rotate about the eye's forward (Z) axis on top of the canting.
        const float roll = static_cast<float>(config_.display.rightEyeRollDeg) * kPi / 180.0f;
        const float cr = std::cos(roll), sr = std::sin(roll);
        // R = Rz(roll) * Ry(angle)
        Mat34 result;
        result.m[0][0] = cr * c;
        result.m[0][1] = -sr;
        result.m[0][2] = cr * s;
        result.m[0][3] = 0.0f;
        result.m[1][0] = sr * c;
        result.m[1][1] = cr;
        result.m[1][2] = sr * s;
        result.m[1][3] = 0.0f;
        result.m[2][0] = -s;
        result.m[2][1] = 0;
        result.m[2][2] = c;
        result.m[2][3] = 0;
        return result;
    }
    // Rotation about +Y by `angle`, translation +/- half IPD.
    result.m[0][0] = c;
    result.m[0][1] = 0;
    result.m[0][2] = s;
    result.m[0][3] = -sign * halfIpd;
    result.m[1][0] = 0;
    result.m[1][1] = 1;
    result.m[1][2] = 0;
    result.m[1][3] = 0;
    result.m[2][0] = -s;
    result.m[2][1] = 0;
    result.m[2][2] = c;
    result.m[2][3] = 0;
    return result;
}

} // namespace pimax
