// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdio>
#include <string>
#include <unistd.h>

#include <dirent.h>

namespace pimax {

// Where the driver listens.
//
// /tmp, deliberately and not $XDG_RUNTIME_DIR: vrserver runs inside Steam's pressure-vessel mount namespace,
// where /run/user/<uid> is its own - a socket created there is invisible to the apps and vice versa. /tmp is
// the one directory both sides see the same way. This was learned by changing it to the runtime dir and
// watching the driver report a socket path that did not exist on the other side.
//
// A per-uid directory rather than a bare file in /tmp: in a sticky world-writable directory another local user
// can create the name first, which either stops the driver binding at all or (before the chmod) lets them
// connect to a socket that hands out the state region. The directory is created 0700 and the socket 0600, and
// ControlSocket also checks SO_PEERCRED on every connection.
inline std::string controlSocketDir() { return "/tmp/pimax-" + std::to_string(::getuid()); }
inline std::string controlSocketPath() { return controlSocketDir() + "/control.sock"; }

// Is a process with this comm name running?
//
// Deliberately reads /proc instead of asking OpenVR. When vrserver dies, vrclient.so does not return an error
// from most entry points - it asserts and aborts the calling process, which is how Pimax Control used to die on
// a runtime crash: the first OpenVR call after the server went away took the whole app down with a SIGABRT
// inside SteamVR's own library. The process table answers the same question without touching the client library.
//
// A scan of /proc at a walking pace (once a second is plenty) costs nothing; the earlier file-probe problem was
// asking about *state* on every frame, which this is not.
inline bool processRunning(const char *comm) {
    const std::string target(comm);
    DIR *dir = opendir("/proc");
    if (dir == nullptr) return true;   // cannot tell: assume alive rather than exiting on a read failure
    bool found = false;
    while (dirent *entry = readdir(dir)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;
        char path[64];
        std::snprintf(path, sizeof path, "/proc/%s/comm", entry->d_name);
        if (FILE *f = std::fopen(path, "r")) {
            char line[64] = {0};
            const bool got = std::fgets(line, sizeof line, f) != nullptr;
            std::fclose(f);
            if (got) {
                std::string name(line);
                while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
                if (name == target) {
                    found = true;
                    break;
                }
            }
        }
    }
    closedir(dir);
    return found;
}

} // namespace pimax
