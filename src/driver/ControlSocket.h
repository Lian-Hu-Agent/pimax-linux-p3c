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

// A Unix socket the apps talk to the driver over.
//
// The driver owns the eye tracker (it is the only thing that can), so anything that needs the device -
// a calibration run, a diagnostic - asks the driver rather than opening it. A socket rather than a
// request file for one reason that matters: the connection *is* the lifetime. If the client dies, the
// read returns zero and the driver cleans up immediately. A stale request file would leave the tracker
// released and gaze dark until someone noticed.
//
// Protocol: one line per request, one line per reply, UTF-8, whitespace separated.
//   calib-start                     open a calibration session (pauses the gaze stream)
//   calib-point3d <x> <y> <z>       one fixation, in the device's display units
//   calib-apply                     fit and commit the model
//   calib-stop                      close the session
//   calib-retrieve <path>           write the stored calibration blob to <path>
//   calib-end                       resume the gaze stream
//   status                          what the driver is doing right now
// Replies: "ok", "code 0x20000502" (the device's own answer), or "error <what>".

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "common/StateShm.h"
#include <thread>

namespace pimax {

class ControlSocket {
public:
    using Handler = std::function<std::string(const std::string &request)>;
    using Notify = std::function<void()>;
    // The descriptor a subscriber is handed. The state itself never travels over this socket again.
    using FdSource = std::function<int()>;
    // Called when a client takes or releases a lease. `held` is true on acquire, false when the connection
    // ends - which is the only way a lease is released.
    using Watch = std::function<void(bool held)>;

    ControlSocket() = default;
    ~ControlSocket();
    ControlSocket(const ControlSocket &) = delete;
    ControlSocket &operator=(const ControlSocket &) = delete;

    // Creates the socket and starts accepting. Returns the path it listened on, or an empty string.
    std::string start(Handler handler, Notify onDisconnect, FdSource stateFd, Watch onWearOverride,
                      Watch onCalibLock);
    void stop();

private:
    void run();
    void handleSession(int fd);

    Handler handler_;
    Notify onDisconnect_;
    FdSource stateFd_;
    Watch onWearOverride_;
    Watch onCalibLock_;
    std::string path_;
    int listenFd_ = -1;
    std::atomic<bool> stop_{false};
    std::atomic<int> active_{0};
    static constexpr int kMaxClients = 6;
    std::thread thread_;
    // Client threads are owned, not detached: stop() must not return while one is still inside
    // handler_, which calls back into a HeadsetDevice that is about to be destroyed.
    std::mutex clientsMutex_;
    std::vector<std::thread> clients_;
    std::set<int> clientFds_;
};

// /tmp/pimax-<uid>/control.sock. Defined in common/Ipc.h so the apps and the driver cannot disagree
// about it; the directory is private to the user and the protocol is described at the top of this file.
std::string controlSocketPath();

} // namespace pimax
