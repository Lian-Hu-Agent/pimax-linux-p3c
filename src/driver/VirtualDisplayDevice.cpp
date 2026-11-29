// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "VirtualDisplayDevice.h"

#include "../common/Log.h"

#include <chrono>
#include <cstdio>
#include <cstring>

namespace pimax {

namespace {
double hostSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
} // namespace

vr::EVRInitError VirtualDisplayDevice::Activate(uint32_t objectId) {
    objectId_ = objectId;
    active_.store(true);
    const auto container = vr::VRProperties()->TrackedDeviceToPropertyContainer(objectId);
    vr::VRProperties()->SetStringProperty(container, vr::Prop_ModelNumber_String,
                                         "Pimax Virtual Display");
    vr::VRProperties()->SetFloatProperty(container, vr::Prop_SecondsFromVsyncToPhotons_Float,
                                         0.008f);
    vr::VRProperties()->SetUint64Property(container, vr::Prop_GraphicsAdapterLuid_Uint64, 0);
    PMX_INFO("virtual display: redirect device activated (object %u)", objectId);
    return vr::VRInitError_None;
}

void VirtualDisplayDevice::Deactivate() { active_.store(false); }
void VirtualDisplayDevice::EnterStandby() {}

void *VirtualDisplayDevice::GetComponent(const char *componentNameAndVersion) {
    if (std::strcmp(componentNameAndVersion, vr::IVRVirtualDisplay_Version) == 0) {
        PMX_INFO("virtual display: interface requested");
        return static_cast<vr::IVRVirtualDisplay *>(this);
    }
    return nullptr;
}

void VirtualDisplayDevice::DebugRequest(const char *request, char *responseBuffer,
                                       uint32_t responseBufferSize) {
    if (responseBuffer && responseBufferSize) {
        std::snprintf(responseBuffer, responseBufferSize, "frames=%llu",
                      static_cast<unsigned long long>(frames_.load()));
    }
}

vr::DriverPose_t VirtualDisplayDevice::GetPose() {
    vr::DriverPose_t pose{};
    pose.poseIsValid = true;
    pose.result = vr::TrackingResult_Running_OK;
    pose.deviceIsConnected = true;
    pose.qWorldFromDriverRotation = {1, 0, 0, 0};
    pose.qDriverFromHeadRotation = {1, 0, 0, 0};
    return pose;
}

void VirtualDisplayDevice::runFrame() {
    if (!active_.load() || objectId_ == 0) {
        return;
    }
    if (vr::VRServerDriverHost()) {
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(objectId_, GetPose(),
                                                           sizeof(vr::DriverPose_t));
    }
}

void VirtualDisplayDevice::Present(const vr::PresentInfo_t *info, uint32_t infoSize) {
    ++frames_;
    const double now = hostSeconds();
    if (now - lastLog_ >= 1.0) {
        lastLog_ = now;
        PMX_INFO("virtual display: Present frames=%llu handle=0x%llx size=%u vsync=%d "
                 "frameId=%llu t=%.6f",
                 static_cast<unsigned long long>(frames_.load()),
                 info ? static_cast<unsigned long long>(info->backbufferTextureHandle) : 0ULL,
                 infoSize, info ? static_cast<int>(info->vsync) : -1,
                 info ? static_cast<unsigned long long>(info->nFrameId) : 0ULL,
                 info ? info->flVSyncTimeInSeconds : 0.0);
    }
}

void VirtualDisplayDevice::WaitForPresent() {}

bool VirtualDisplayDevice::GetTimeSinceLastVsync(float *seconds, uint64_t *frameCounter) {
    if (seconds) {
        *seconds = 1.0f / static_cast<float>(config_.display.refreshHz);
    }
    if (frameCounter) {
        *frameCounter = frames_.load();
    }
    return true;
}

} // namespace pimax
