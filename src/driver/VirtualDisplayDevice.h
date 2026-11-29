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

#include "Config.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include <openvr_driver.h>

namespace pimax {

// A TrackedDeviceClass_DisplayRedirect device that receives the final composited
// backbuffer from SteamVR. This is the hook that lets the driver present the
// image itself (and rotate the right eye) instead of SteamVR's DRM direct-mode
// path.
class VirtualDisplayDevice : public vr::ITrackedDeviceServerDriver,
                             public vr::IVRVirtualDisplay {
public:
    explicit VirtualDisplayDevice(const config::AppConfig &config) : config_(config) {}
    virtual ~VirtualDisplayDevice() = default;

    // ITrackedDeviceServerDriver
    vr::EVRInitError Activate(uint32_t objectId) override;
    void Deactivate() override;
    void EnterStandby() override;
    void *GetComponent(const char *componentNameAndVersion) override;
    void DebugRequest(const char *request, char *responseBuffer,
                      uint32_t responseBufferSize) override;
    vr::DriverPose_t GetPose() override;

    // IVRVirtualDisplay
    void Present(const vr::PresentInfo_t *info, uint32_t infoSize) override;
    void WaitForPresent() override;
    bool GetTimeSinceLastVsync(float *seconds, uint64_t *frameCounter) override;

    void runFrame();

private:
    config::AppConfig config_;
    std::atomic<bool> active_{false};
    std::atomic<uint64_t> frames_{0};
    uint32_t objectId_ = 0;
    double lastLog_ = 0.0;
};

} // namespace pimax
