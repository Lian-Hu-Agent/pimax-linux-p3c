// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
//
// warp_compare - score two distortion configurations against each other.
//
// This is the accept/reject gate for every optics change described in
// docs/PORTING-PLAN.md. Building a profile is pure computation, so a lens model
// can be swapped, a FOV changed or a warp scale replaced and the difference
// measured in degrees and pixels before anyone puts the headset on.
//
//   warp_compare <baseline.json> <candidate.json> [--samples N] [--tolerance DEG]
//   warp_compare <config.json> --describe
//
// The sampled quantity is the warp itself: for a grid of display positions the
// tool asks each configuration which render-texture coordinate it would sample,
// and reports how far apart the two answers are. Because the coordinates are in
// tangent space, the angular error at the eye is directly atan(|a|) - atan(|b|),
// which is what the eye actually sees.
//
// Exit status: 0 when the worst angular error is within tolerance, 1 when it is
// not, 2 on usage or load errors. That makes it usable as a check.

#include "common/Log.h"
#include "display/HeadsetDisplay.h"
#include "driver/Config.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <numbers>

namespace {

constexpr double kRadToDeg = 180.0 / std::numbers::pi;

struct Sample {
    int eye = 0;
    float u = 0, v = 0;      // display position in [0,1] viewport space
    pimax::Vec2 a{}, b{};    // sampled render-texture coordinate per config
    float angleDeltaDeg = 0; // angular difference at the eye
    float pixelDelta = 0;    // difference at the panel's native resolution
    // Chromatic aberration is a property of one configuration, not a difference between
    // two: it is how far the red and blue channels land from green at the panel.
    float chromaRedPx = 0;
    float chromaBluePx = 0;
    float chromaRedPxB = 0;
    float chromaBluePxB = 0;
};

struct Report {
    int samples = 0;
    float maxAngleDeg = 0;
    float rmsAngleDeg = 0;
    float maxPixel = 0;
    float p99Pixel = 0;
    float maxChromaRedPx = 0;
    float maxChromaBluePx = 0;
    float maxChromaRedPxB = 0;
    float maxChromaBluePxB = 0;
    int worstEye = 0;
    float worstU = 0, worstV = 0;
};

Report compare(const pimax::HeadsetDisplay &a, const pimax::HeadsetDisplay &b, int grid) {
    std::vector<Sample> samples;
    samples.reserve(static_cast<size_t>(grid) * grid * 2);
    for (int eye = 0; eye < 2; ++eye) {
        for (int iy = 0; iy < grid; ++iy) {
            for (int ix = 0; ix < grid; ++ix) {
                Sample s;
                s.eye = eye;
                s.u = static_cast<float>(ix) / static_cast<float>(grid - 1);
                s.v = static_cast<float>(iy) / static_cast<float>(grid - 1);
                const auto da = a.computeDistortion(eye, s.u, s.v);
                const auto db = b.computeDistortion(eye, s.u, s.v);
                s.a = da.green;
                s.b = db.green;
                // Tangent-space coordinates: the included angle between the two
                // directions is what the eye sees shift, and it stays meaningful
                // even where the radii differ a lot (which is the whole point).
                const float ra = std::sqrt(s.a.x * s.a.x + s.a.y * s.a.y);
                const float rb = std::sqrt(s.b.x * s.b.x + s.b.y * s.b.y);
                s.angleDeltaDeg = static_cast<float>(
                    std::fabs(std::atan(static_cast<double>(ra)) -
                              std::atan(static_cast<double>(rb))) * kRadToDeg);
                const float halfRes = 0.5f * static_cast<float>(
                    std::min(a.panelWidth(), a.panelHeight()));
                const float dx = (s.a.x - s.b.x) * halfRes;
                const float dy = (s.a.y - s.b.y) * halfRes;
                s.pixelDelta = std::sqrt(dx * dx + dy * dy);
                const float halfResC = 0.5f * static_cast<float>(
                    std::min(a.panelWidth(), a.panelHeight()));
                auto sep = [halfResC](const pimax::Vec2 &c, const pimax::Vec2 &g) {
                    const float ex = (c.x - g.x) * halfResC;
                    const float ey = (c.y - g.y) * halfResC;
                    return std::sqrt(ex * ex + ey * ey);
                };
                s.chromaRedPx = sep(da.red, da.green);
                s.chromaBluePx = sep(da.blue, da.green);
                s.chromaRedPxB = sep(db.red, db.green);
                s.chromaBluePxB = sep(db.blue, db.green);
                samples.push_back(s);
            }
        }
    }

    Report r;
    r.samples = static_cast<int>(samples.size());
    for (const auto &s : samples) {
        r.maxChromaRedPx = std::max(r.maxChromaRedPx, s.chromaRedPx);
        r.maxChromaBluePx = std::max(r.maxChromaBluePx, s.chromaBluePx);
        r.maxChromaRedPxB = std::max(r.maxChromaRedPxB, s.chromaRedPxB);
        r.maxChromaBluePxB = std::max(r.maxChromaBluePxB, s.chromaBluePxB);
    }
    double sumSq = 0;
    std::vector<float> pixels;
    pixels.reserve(samples.size());
    for (const auto &s : samples) {
        if (s.angleDeltaDeg > r.maxAngleDeg) {
            r.maxAngleDeg = s.angleDeltaDeg;
            r.worstEye = s.eye;
            r.worstU = s.u;
            r.worstV = s.v;
        }
        sumSq += static_cast<double>(s.angleDeltaDeg) * s.angleDeltaDeg;
        r.maxPixel = std::max(r.maxPixel, s.pixelDelta);
        pixels.push_back(s.pixelDelta);
    }
    r.rmsAngleDeg = samples.empty()
                        ? 0.0f
                        : static_cast<float>(std::sqrt(sumSq / samples.size()));
    if (!pixels.empty()) {
        std::sort(pixels.begin(), pixels.end());
        const size_t idx = std::min(pixels.size() - 1,
                                    static_cast<size_t>(0.99 * (pixels.size() - 1)));
        r.p99Pixel = pixels[idx];
    }
    return r;
}

void usage() {
    std::fprintf(stderr,
                 "usage: warp_compare <baseline.json> <candidate.json> [options]\n"
                 "       warp_compare <config.json> --describe\n"
                 "\n"
                 "options:\n"
                 "  --samples N       grid resolution per eye (default 65)\n"
                 "  --tolerance DEG   max allowed angular error (default 0.1)\n"
                 "  --json            machine-readable output\n"
                 "  --verbose         let the geometry log through\n");
}

} // namespace

int main(int argc, char **argv) {
    std::vector<std::string> files;
    int grid = 65;
    double tolerance = 0.1;
    bool describe = false;
    bool json = false;
    bool verbose = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--describe") {
            describe = true;
        } else if (arg == "--json") {
            json = true;
        } else if (arg == "--verbose" || arg == "-v") {
            verbose = true;
        } else if (arg == "--samples" && i + 1 < argc) {
            grid = std::max(3, std::atoi(argv[++i]));
        } else if (arg == "--tolerance" && i + 1 < argc) {
            tolerance = std::atof(argv[++i]);
        } else if (arg == "--help" || arg == "-h") {
            usage();
            return 0;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "warp_compare: unknown option %s\n", arg.c_str());
            usage();
            return 2;
        } else {
            files.push_back(arg);
        }
    }

    // Building a display logs its geometry; the tool has its own output format.
    pimax::Log::setLevel(verbose ? pimax::LogLevel::Info : pimax::LogLevel::Warn);

    if (describe && files.size() == 1) {
        bool loaded = false;
        const auto config = pimax::config::load(files[0], &loaded);
        if (!loaded) {
            std::fprintf(stderr, "warp_compare: could not load %s\n", files[0].c_str());
            return 2;
        }
        pimax::HeadsetDisplay display;
        display.configure(config);
        std::fputs(display.describeGeometry().c_str(), stdout);
        return 0;
    }

    if (files.size() != 2) {
        usage();
        return 2;
    }

    bool loadedA = false, loadedB = false;
    const auto configA = pimax::config::load(files[0], &loadedA);
    const auto configB = pimax::config::load(files[1], &loadedB);
    if (!loadedA || !loadedB) {
        std::fprintf(stderr, "warp_compare: could not load %s\n",
                     !loadedA ? files[0].c_str() : files[1].c_str());
        return 2;
    }

    pimax::HeadsetDisplay a;
    pimax::HeadsetDisplay b;
    a.configure(configA);
    b.configure(configB);

    const Report r = compare(a, b, grid);

    if (json) {
        std::printf("{\"samples\":%d,\"maxAngleDeg\":%.6f,\"rmsAngleDeg\":%.6f,"
                    "\"maxPixel\":%.3f,\"p99Pixel\":%.3f,\"worstEye\":%d,"
                    "\"worstU\":%.4f,\"worstV\":%.4f,\"tolerance\":%.4f}\n",
                    r.samples, r.maxAngleDeg, r.rmsAngleDeg, r.maxPixel, r.p99Pixel,
                    r.worstEye, r.worstU, r.worstV, tolerance);
    } else {
        std::printf("baseline   %s\n", files[0].c_str());
        std::printf("           fov %.3f x %.3f deg\n", a.profile().horizontalFovDegrees(),
                    a.profile().verticalFovDegrees());
        std::printf("candidate  %s\n", files[1].c_str());
        std::printf("           fov %.3f x %.3f deg\n", b.profile().horizontalFovDegrees(),
                    b.profile().verticalFovDegrees());
        std::printf("samples    %d per eye, %d total\n", grid, r.samples);
        std::printf("angle      max %.4f deg, rms %.4f deg (worst at eye %d, u=%.3f v=%.3f)\n",
                    r.maxAngleDeg, r.rmsAngleDeg, r.worstEye, r.worstU, r.worstV);
        std::printf("pixels     max %.2f px, p99 %.2f px at %ux%u\n", r.maxPixel,
                    r.p99Pixel, a.panelWidth(), a.panelHeight());
        std::printf("chroma     baseline red %.2f px blue %.2f px | candidate red %.2f px blue %.2f px\n",
                    r.maxChromaRedPx, r.maxChromaBluePx, r.maxChromaRedPxB, r.maxChromaBluePxB);
        std::printf("verdict    %s (tolerance %.4f deg)\n",
                    r.maxAngleDeg <= tolerance ? "within tolerance" : "OUT OF TOLERANCE",
                    tolerance);
    }

    return r.maxAngleDeg <= tolerance ? 0 : 1;
}
