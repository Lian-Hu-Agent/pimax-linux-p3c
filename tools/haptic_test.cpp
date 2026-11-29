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
// haptic_test - trigger controller haptics through SteamVR, so the driver's own path is what is being
// tested rather than a message posted straight at the headset.
//
// This is an application-side check: it calls IVRSystem::TriggerHapticPulse, vrserver routes the pulse
// to this driver's /output/haptic component, and the driver sends the HID message. If the motors run,
// the whole chain works.
//
//   ./haptic_test              left three short pulses, then right one long one
//   ./haptic_test --both       both hands, alternating
//   ./haptic_test --sweep      rising amplitude on the left, 10% to 100%
//
// Needs SteamVR running with the headset on. Ctrl-C to stop early.

#include <openvr.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// Controllers are only present once SteamVR has assigned their roles, which happens after the app
// starts, so wait for them rather than assuming.
bool waitForControllers(vr::IVRSystem *system, vr::TrackedDeviceIndex_t &left,
                        vr::TrackedDeviceIndex_t &right, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        left = vr::k_unTrackedDeviceIndexInvalid;
        right = vr::k_unTrackedDeviceIndexInvalid;
        for (vr::TrackedDeviceIndex_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
            if (system->GetTrackedDeviceClass(i) != vr::TrackedDeviceClass_Controller) {
                continue;
            }
            const auto role = system->GetControllerRoleForTrackedDeviceIndex(i);
            if (role == vr::TrackedControllerRole_LeftHand) {
                left = i;
            } else if (role == vr::TrackedControllerRole_RightHand) {
                right = i;
            }
        }
        if (left != vr::k_unTrackedDeviceIndexInvalid && right != vr::k_unTrackedDeviceIndexInvalid) {
            return true;
        }
        sleepMs(200);
    }
    return false;
}

void pulse(vr::IVRSystem *system, vr::TrackedDeviceIndex_t device, int amplitudePercent, int ms) {
    if (device == vr::k_unTrackedDeviceIndexInvalid) {
        return;
    }
    // The API has no amplitude: it takes a duration in microseconds. SteamVR turns that into
    // fAmplitude for the driver, which is why short pulses read as stronger hits than long ones.
    const unsigned short duration = static_cast<unsigned short>(amplitudePercent * 10 * (ms / 100.0));
    system->TriggerHapticPulse(device, 0, duration);
    std::printf("  pulse %s: %d ms at %d%%\n", device == 0 ? "?" : "controller", ms, amplitudePercent);
    std::fflush(stdout);
}

} // namespace

int main(int argc, char **argv) {
    bool both = false;
    bool sweep = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--both") == 0) {
            both = true;
        } else if (std::strcmp(argv[i], "--sweep") == 0) {
            sweep = true;
        } else {
            std::fprintf(stderr, "usage: %s [--both|--sweep]\n", argv[0]);
            return 2;
        }
    }

    vr::EVRInitError error = vr::VRInitError_None;
    vr::IVRSystem *system = vr::VR_Init(&error, vr::VRApplication_Scene);
    if (system == nullptr) {
        std::fprintf(stderr, "VR_Init failed: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(error));
        return 1;
    }

    vr::TrackedDeviceIndex_t left = vr::k_unTrackedDeviceIndexInvalid;
    vr::TrackedDeviceIndex_t right = vr::k_unTrackedDeviceIndexInvalid;
    std::printf("waiting for both controllers...\n");
    if (!waitForControllers(system, left, right, 15000)) {
        std::fprintf(stderr, "did not see both controllers; is the headset on and are they awake?\n");
        vr::VR_Shutdown();
        return 1;
    }
    std::printf("left index %u, right index %u\n", left, right);

    if (sweep) {
        std::printf("sweep on the left: rising amplitude\n");
        for (int percent = 10; percent <= 100; percent += 10) {
            pulse(system, left, percent, 120);
            sleepMs(250);
        }
        std::printf("sweep on the right: rising amplitude\n");
        for (int percent = 10; percent <= 100; percent += 10) {
            pulse(system, right, percent, 120);
            sleepMs(250);
        }
    } else if (both) {
        std::printf("both hands, alternating\n");
        for (int i = 0; i < 6; ++i) {
            pulse(system, (i % 2) ? right : left, 100, 200);
            sleepMs(500);
        }
    } else {
        std::printf("left: three short pulses\n");
        for (int i = 0; i < 3; ++i) {
            pulse(system, left, 100, 150);
            sleepMs(400);
        }
        std::printf("pause 2 s, then right: one long pulse\n");
        sleepMs(2000);
        pulse(system, right, 100, 1500);
    }

    sleepMs(300);
    vr::VR_Shutdown();
    return 0;
}
