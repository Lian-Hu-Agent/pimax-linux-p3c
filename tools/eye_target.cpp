// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// eye_target — a fixed fixation dot for eye-tracking measurements.
//
// Auto-IPD and the placement checks both read where each pupil sits in its own sensor image, and
// that moves whenever the eye rotates. Measuring them therefore requires the wearer to be fixating
// something, and the something has to be repeatable. This shows a dot straight ahead, locked to the
// headset 1.5 m away, so the eyes sit in the same position for every measurement.
//
//   eye_target [distance_m] [size_m] [seconds]
//
// Runs until the duration expires (or SIGINT), then removes the overlay. Nothing else in the
// session is touched.

#include <openvr.h>

#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> gStop{false};

void onSignal(int) { gStop = true; }

// A soft-edged dot with a small ring, so it is easy to fixate without being a glare source.
std::vector<uint8_t> makeDot(int size) {
    std::vector<uint8_t> px(static_cast<size_t>(size) * size * 4);
    const double c = (size - 1) / 2.0;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const double dx = x - c;
            const double dy = y - c;
            const double r = std::sqrt(dx * dx + dy * dy) / c;   // 0 centre, 1 edge
            double alpha = 0.0;
            if (r < 0.22) alpha = 1.0;
            else if (r < 0.30) alpha = (0.30 - r) / 0.08;
            else if (r > 0.72 && r < 0.80) alpha = 0.35 * ((r - 0.72) / 0.08);
            else if (r >= 0.80 && r < 0.88) alpha = 0.35 * ((0.88 - r) / 0.08);
            uint8_t *p = &px[(static_cast<size_t>(y) * size + x) * 4];
            p[0] = 90; p[1] = 240; p[2] = 120;                       // green, easy to see
            p[3] = static_cast<uint8_t>(alpha * 255.0);
        }
    }
    return px;
}

}  // namespace

int main(int argc, char **argv) {
    const double distance = argc > 1 ? std::atof(argv[1]) : 1.5;
    const double sizeM = argc > 2 ? std::atof(argv[2]) : 0.06;
    const double seconds = argc > 3 ? std::atof(argv[3]) : 120.0;

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    vr::EVRInitError err = vr::VRInitError_None;
    vr::VR_Init(&err, vr::VRApplication_Background);
    if (err != vr::VRInitError_None) {
        std::printf("VR_Init failed: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return 1;
    }
    vr::IVROverlay *ov = vr::VROverlay();
    if (ov == nullptr) {
        std::printf("VROverlay() returned null - is SteamVR running?\n");
        vr::VR_Shutdown();
        return 1;
    }

    const vr::VROverlayHandle_t handleKey = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayError e = ov->CreateOverlay("pimax.eye.target", "Eye Tracking Target", &overlay);
    if (e != vr::VROverlayError_None) {
        std::printf("CreateOverlay failed: %s\n", ov->GetOverlayErrorNameFromEnum(e));
        vr::VR_Shutdown();
        return 1;
    }

    const int texSize = 256;
    const std::vector<uint8_t> px = makeDot(texSize);
    e = ov->SetOverlayRaw(overlay, const_cast<uint8_t *>(px.data()), texSize, texSize, 4);
    if (e != vr::VROverlayError_None) {
        std::printf("SetOverlayRaw failed: %s\n", ov->GetOverlayErrorNameFromEnum(e));
    }
    ov->SetOverlayWidthInMeters(overlay, static_cast<float>(sizeM));
    ov->SetOverlayAlpha(overlay, 1.0f);
    ov->SetOverlaySortOrder(overlay, 16);

    // Locked to the headset, straight ahead: the eyes then hold one position for the whole
    // measurement, which is what the pupil-symmetry check needs.
    vr::HmdMatrix34_t m{};
    m.m[0][0] = 1; m.m[0][3] = 0;
    m.m[1][1] = 1; m.m[1][3] = 0;
    m.m[2][2] = 1; m.m[2][3] = static_cast<float>(-distance);
    const auto rel = ov->SetOverlayTransformTrackedDeviceRelative(
        overlay, vr::k_unTrackedDeviceIndex_Hmd, &m);
    if (rel != vr::VROverlayError_None) {
        std::printf("transform failed: %s\n", ov->GetOverlayErrorNameFromEnum(rel));
    }
    ov->ShowOverlay(overlay);
    std::printf("target shown %.2f m ahead, %.2f m wide, for %.0f s\n", distance, sizeM, seconds);
    std::fflush(stdout);

    const double end = static_cast<double>(time(nullptr)) + seconds;
    while (!gStop && static_cast<double>(time(nullptr)) < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    ov->HideOverlay(overlay);
    ov->DestroyOverlay(overlay);
    std::printf("target removed\n");
    (void)handleKey;
    vr::VR_Shutdown();
    return 0;
}
