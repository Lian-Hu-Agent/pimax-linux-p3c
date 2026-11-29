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
#include "../audio/AudioRouter.h"
#include "common/StateShm.h"
#include "ControllerDevice.h"
#include "ControlSocket.h"
#include "HeadsetDevice.h"
#include "VirtualDisplayDevice.h"

#include <memory>

#include <openvr_driver.h>

namespace pimax {

class Provider : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext *driverContext) override;
    void Cleanup() override;
    const char *const *GetInterfaceVersions() override;
    void RunFrame() override;
    bool ShouldBlockStandbyMode() override;
    void EnterStandby() override;
    void LeaveStandby() override;

private:
    std::unique_ptr<HeadsetDevice> device_;
    std::unique_ptr<ControllerDevice> controllers_[2];
    std::unique_ptr<VirtualDisplayDevice> virtualDisplay_;
    // Finds the headset's DisplayPort sink in PipeWire on its own thread; RunFrame hands the node
    // ids to SteamVR. Null work when the build has no libpipewire or the config disables it.
    audio::Router audio_;
    std::string driverRoot_;
    // Kept so Cleanup() can act on the same configuration the devices were created with.
    config::AppConfig config_;
    // The apps talk to the driver over this; the driver owns the tracker, so it runs the requests.
    ControlSocket control_;
    // The state region every app is handed once, over that socket. RAM only, unnamed, sealed against resize.
    pimax::shm::Header *stateRegion_ = nullptr;
    int stateFd_ = -1;
    // shutdown-headset is one-way: the headset has to be switched on by hand afterwards. A single socket
    // line must not be able to do it, so the first request arms a short-lived token and the second carries
    // it. This is not a security boundary (the socket is same-uid only), it is a guard against a stray
    // command and a script that sends the verb without knowing the protocol.
    std::string shutdownArmToken_;
    double shutdownArmUntil_ = 0.0;
    std::string handleControl(const std::string &request);
    // Unmaps and closes the state region. Idempotent, and safe on the early-return path.
    void releaseStateRegion();
};

} // namespace pimax
