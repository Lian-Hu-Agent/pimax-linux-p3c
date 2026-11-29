// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// guide_art.h — the wearing-guide cards.
//
// One card per state, drawn procedurally at startup and uploaded exactly once. Nothing here runs at
// frame rate; the runtime only shows and hides finished textures, which is what keeps the compositor
// happy (see the crash notes in docs/EYE-TRACKING.md).
//
// The six cards follow the design brief: a glowing ring whose colour carries the message, a side view
// of the head wearing the headset, and one unambiguous mark on top.
//
//   1 correct      green ring, check, the acceptance band drawn across the face
//   2 too low      amber ring, large up arrow, dashed reference line above the head
//   3 too high     amber ring, large down arrow, dashed reference line below the head
//   4 slightly low amber ring, small up arrow inside the lens - a nudge, not a shove
//   5 slightly high
//   6 waiting      pale ring, dotted tracker ring at the lens - no eyes yet, or not settled
//   7 ipd          blue ring, front view with both lenses lit and a slider - tuning in progress
//
// Shapes are painted through signed distance fields, so every edge is antialiased and the glow bands
// are just repeated strokes at low opacity.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>
#include <numbers>

namespace guideart {

struct Rgba {
    double r, g, b, a;
};

constexpr Rgba kAmber{1.00, 0.76, 0.28, 1.0};
constexpr Rgba kGreen{0.18, 0.90, 0.42, 1.0};
constexpr Rgba kPale{0.92, 0.96, 1.00, 1.0};
constexpr Rgba kBlue{0.27, 0.71, 1.00, 1.0};
constexpr Rgba kIcon{0.42, 0.62, 0.74, 0.34};     // head silhouette
constexpr Rgba kIconEdge{0.62, 0.80, 0.90, 0.55};
constexpr Rgba kShell{0.55, 0.78, 0.90, 0.50};    // headset body
constexpr Rgba kCard{0.10, 0.15, 0.20, 0.93};
constexpr Rgba kCardEdge{0.22, 0.32, 0.42, 0.85};

struct Canvas {
    int w = 0, h = 0;
    std::vector<uint8_t> px;

    Canvas(int width, int height) : w(width), h(height), px(static_cast<size_t>(width) * height * 4, 0) {}

    void blend(int x, int y, const Rgba &c) {
        if (x < 0 || y < 0 || x >= w || y >= h || c.a <= 0.0) return;
        uint8_t *p = &px[(static_cast<size_t>(y) * w + x) * 4];
        const double a = std::min(1.0, c.a);
        const double sa = a + p[3] / 255.0 * (1.0 - a);
        if (sa <= 0.0) return;
        auto mix = [&](uint8_t dst, double src) {
            return static_cast<uint8_t>(std::lround((src * a + dst / 255.0 * (p[3] / 255.0) * (1.0 - a)) / sa * 255.0));
        };
        p[0] = mix(p[0], c.r);
        p[1] = mix(p[1], c.g);
        p[2] = mix(p[2], c.b);
        p[3] = static_cast<uint8_t>(std::lround(sa * 255.0));
    }
};

using Sdf = std::function<double(double, double)>;   // negative inside

// Paint a shape from its signed distance field, with one pixel of edge softening.
inline void paint(Canvas &c, const Sdf &d, const Rgba &color, double feather = 1.2) {
    for (int y = 0; y < c.h; ++y)
        for (int x = 0; x < c.w; ++x) {
            const double v = d(x + 0.5, y + 0.5);
            if (v > feather) continue;
            const double cov = v <= 0.0 ? 1.0 : (1.0 - v / feather);
            if (cov > 0.002) c.blend(x, y, Rgba{color.r, color.g, color.b, color.a * cov});
        }
}

// An outline, not a fill: paint() fills the region inside the field, which is wrong for rims.
inline void stroke(Canvas &c, const Sdf &d, const Rgba &color, double width = 2.0) {
    paint(c, [&](double x, double y) { return std::fabs(d(x, y)) - width * 0.5; }, color, 1.2);
}

inline void glow(Canvas &c, const Sdf &d, const Rgba &color, double width, double strength) {
    const int bands = 6;
    for (int i = bands; i >= 1; --i) {
        const double t = static_cast<double>(i) / bands;
        paint(c, [&](double x, double y) { return std::fabs(d(x, y)) - width * t; },
              Rgba{color.r, color.g, color.b, color.a * strength * (1.0 - t) * 0.5});
    }
}

inline Sdf sdCircle(double cx, double cy, double r) {
    return [=](double x, double y) { return std::hypot(x - cx, y - cy) - r; };
}

inline Sdf sdRing(double cx, double cy, double r, double w) {
    return [=](double x, double y) { return std::fabs(std::hypot(x - cx, y - cy) - r) - w * 0.5; };
}

inline Sdf sdRoundRect(double cx, double cy, double hx, double hy, double r) {
    return [=](double x, double y) {
        const double qx = std::fabs(x - cx) - (hx - r);
        const double qy = std::fabs(y - cy) - (hy - r);
        const double ox = std::max(qx, 0.0), oy = std::max(qy, 0.0);
        return std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0) - r;
    };
}

inline Sdf sdSegment(double x0, double y0, double x1, double y1, double w) {
    return [=](double px, double py) {
        const double vx = x1 - x0, vy = y1 - y0;
        const double wx = px - x0, wy = py - y0;
        const double len2 = vx * vx + vy * vy;
        double t = len2 > 0 ? (wx * vx + wy * vy) / len2 : 0.0;
        t = std::clamp(t, 0.0, 1.0);
        return std::hypot(wx - vx * t, wy - vy * t) - w * 0.5;
    };
}

inline Sdf sdPolygon(const std::vector<std::pair<double, double>> &pts) {
    return [pts](double x, double y) {
        double dist = 1e9;
        bool inside = false;
        for (size_t i = 0, j = pts.size() - 1; i < pts.size(); j = i++) {
            const auto &a = pts[i];
            const auto &b = pts[j];
            const double ex = b.first - a.first, ey = b.second - a.second;
            const double wx = x - a.first, wy = y - a.second;
            const double len2 = ex * ex + ey * ey;
            double t = len2 > 0 ? (wx * ex + wy * ey) / len2 : 0.0;
            t = std::clamp(t, 0.0, 1.0);
            dist = std::min(dist, std::hypot(wx - ex * t, wy - ey * t));
            if (((a.second > y) != (b.second > y)) &&
                (x < (b.first - a.first) * (y - a.second) / (b.second - a.second) + a.first))
                inside = !inside;
        }
        return inside ? -dist : dist;
    };
}

inline void dashed(Canvas &c, double x0, double y0, double x1, double y1, double w, const Rgba &color,
                   int dashes, double duty = 0.55) {
    for (int i = 0; i < dashes; ++i) {
        const double t0 = static_cast<double>(i) / dashes;
        const double t1 = t0 + duty / dashes;
        paint(c, sdSegment(x0 + (x1 - x0) * t0, y0 + (y1 - y0) * t0,
                           x0 + (x1 - x0) * t1, y0 + (y1 - y0) * t1, w), color);
    }
}

// The head, side view, wearing the headset: forehead, nose, lips, chin, jaw. It is identity, not
// information, but a lumpy silhouette reads as a mistake.
inline void drawHead(Canvas &c) {
    paint(c, sdRoundRect(216, 330, 33, 46, 14), kIcon);                 // neck, behind the head
    const std::vector<std::pair<double, double>> profile = {
        {156, 258}, {150, 206}, {164, 170}, {191, 148}, {226, 142}, {259, 152}, {279, 176},
        {287, 200}, {302, 212}, {326, 231}, {299, 243}, {303, 259}, {291, 277}, {268, 289},
        {240, 294}, {211, 292}, {191, 272}};
    paint(c, sdPolygon(profile), kIcon);
    stroke(c, sdPolygon(profile), Rgba{kIconEdge.r, kIconEdge.g, kIconEdge.b, 0.40}, 1.8);

    // strap around the back, band to the visor, then the visor itself
    paint(c, sdSegment(236, 232, 104, 246, 20), Rgba{kShell.r, kShell.g, kShell.b, 0.7});
    paint(c, sdSegment(250, 230, 312, 230, 22), kShell);
    paint(c, sdRoundRect(333, 228, 33, 31, 12), Rgba{kShell.r, kShell.g, kShell.b, 0.9});
    stroke(c, sdRoundRect(333, 228, 33, 31, 12), kIconEdge, 1.6);
}

inline void drawCard(Canvas &c, const Rgba &ring, double ringWidth = 8.0, double strength = 1.0) {
    const Sdf card = sdRoundRect(256, 256, 244, 244, 74);
    paint(c, card, kCard);
    stroke(c, card, kCardEdge, 2.2);
    glow(c, sdRing(256, 256, 192, ringWidth), ring, 12, strength);
    paint(c, sdRing(256, 256, 192, ringWidth), ring);
}

inline Canvas correct() {
    Canvas c(512, 512);
    drawCard(c, kGreen);
    drawHead(c);
    // the acceptance band, drawn where the eyes actually have to sit
    paint(c, sdSegment(148, 204, 336, 204, 6), kGreen);
    paint(c, sdSegment(148, 272, 336, 272, 6), kGreen);
    const std::vector<std::pair<double, double>> tick = {
        {190, 252}, {226, 290}, {330, 186}, {348, 204}, {226, 326}, {172, 270}};
    glow(c, sdPolygon(tick), kGreen, 9, 0.85);
    paint(c, sdPolygon(tick), kGreen);
    return c;
}

inline Canvas arrowCard(bool up) {
    Canvas c(512, 512);
    drawCard(c, kAmber);
    drawHead(c);
    const double tipY = up ? 74.0 : 438.0;
    const double shaftY = tipY + (up ? 74.0 : -74.0);
    const double tailY = tipY + (up ? 132.0 : -132.0);
    const double dir = up ? 1.0 : -1.0;
    const std::vector<std::pair<double, double>> arrow = {
        {256, tipY}, {196, shaftY}, {231, shaftY},
        {231, tailY}, {281, tailY}, {281, shaftY}, {316, shaftY}};
    glow(c, sdPolygon(arrow), kAmber, 14, 1.0);
    paint(c, sdPolygon(arrow), kAmber);
    // reference line on the side the head needs to move towards
    const double y = up ? 138.0 : 374.0;
    dashed(c, 104, y, 408, y, 5.5, Rgba{kAmber.r, kAmber.g, kAmber.b, 0.5}, 9);
    return c;
}

inline Canvas nudgeCard(bool up) {
    Canvas c(512, 512);
    drawCard(c, kAmber);
    drawHead(c);
    const double tipY = up ? 206.0 : 262.0;
    const double dir = up ? 1.0 : -1.0;
    const std::vector<std::pair<double, double>> arrow = {
        {330, tipY}, {310, tipY + 34 * dir}, {322, tipY + 34 * dir}, {322, tipY + 62 * dir},
        {338, tipY + 62 * dir}, {338, tipY + 34 * dir}, {350, tipY + 34 * dir}};
    glow(c, sdPolygon(arrow), kAmber, 9, 1.0);
    paint(c, sdPolygon(arrow), kAmber);
    const double y = up ? 300.0 : 176.0;
    dashed(c, 170, y, 330, y, 5, Rgba{kAmber.r, kAmber.g, kAmber.b, 0.45}, 6);
    return c;
}

inline Canvas waiting() {
    Canvas c(512, 512);
    drawCard(c, kPale, 6.0, 0.6);
    drawHead(c);
    // dotted tracker ring at the lens, with rays going out - "looking for your eyes"
    const Rgba orange{1.0, 0.62, 0.22, 1.0};
    for (int i = 0; i < 18; ++i) {
        const double a = i * 2.0 * std::numbers::pi / 18.0;
        paint(c, sdCircle(333 + std::cos(a) * 42, 228 + std::sin(a) * 42, 4.0), orange);
    }
    glow(c, sdCircle(333, 228, 42), orange, 8, 0.5);
    for (int i = 0; i < 3; ++i) {
        const double a = -0.36 + i * 0.36;
        dashed(c, 333 + std::cos(a) * 56, 228 + std::sin(a) * 56,
               333 + std::cos(a) * 112, 228 + std::sin(a) * 112, 4.5, orange, 3);
    }
    return c;
}

inline Canvas ipd() {
    Canvas c(512, 512);
    drawCard(c, kBlue, 8.0, 0.9);
    // front view of the visor: dark glass, blue rim
    const Sdf visor = sdRoundRect(256, 234, 156, 84, 42);
    paint(c, visor, Rgba{0.06, 0.12, 0.18, 0.92});
    glow(c, visor, kBlue, 9, 0.7);
    stroke(c, visor, kBlue, 2.8);
    // nose cut through the bottom edge
    paint(c, sdPolygon({{224, 316}, {288, 316}, {256, 286}}), Rgba{0.05, 0.09, 0.13, 1.0});
    // lenses: concentric rings that read as optics rather than a slab
    for (const double lx : {200.0, 312.0}) {
        for (const double r : {48.0, 34.0, 20.0})
            paint(c, sdRing(lx, 230, r, 2.6), Rgba{kBlue.r, kBlue.g, kBlue.b, r > 40 ? 0.35 : 0.8});
        glow(c, sdCircle(lx, 230, 14), Rgba{0.80, 0.95, 1.0, 1.0}, 14, 1.0);
        paint(c, sdCircle(lx, 230, 14), Rgba{0.86, 0.97, 1.0, 1.0});
        glow(c, sdCircle(lx, 230, 30), kBlue, 12, 0.5);
    }
    // slider: the lenses are being driven apart or together
    paint(c, sdRoundRect(256, 402, 92, 6, 6), Rgba{kBlue.r, kBlue.g, kBlue.b, 0.4});
    paint(c, sdRoundRect(256, 402, 15, 14, 7), Rgba{0.86, 0.97, 1.0, 1.0});
    for (const int sgn : {-1, 1}) {
        const double x = 256 + sgn * 126;
        paint(c, sdPolygon({{x + sgn * 14.0, 402}, {x - sgn * 8.0, 386}, {x - sgn * 8.0, 418}}),
              Rgba{0.86, 0.97, 1.0, 0.9});
    }
    return c;
}

enum class State { Waiting, Correct, Up, Down, NudgeUp, NudgeDown, Ipd };

inline Canvas render(State s) {
    switch (s) {
        case State::Correct:   return correct();
        case State::Up:        return arrowCard(true);
        case State::Down:      return arrowCard(false);
        case State::NudgeUp:   return nudgeCard(true);
        case State::NudgeDown: return nudgeCard(false);
        case State::Waiting:   return waiting();
        case State::Ipd:       return ipd();
    }
    return correct();
}

}  // namespace guideart
