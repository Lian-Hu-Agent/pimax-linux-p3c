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

#include <pthread.h>

namespace pimax {

// Names the calling thread for /proc, ps and profilers.
//
// Without this every thread this driver creates inherits the host process's name ("vrserver"), so a thread list
// shows four anonymous copies of vrserver and no way to tell the HID relay from the eye reader - which is exactly
// the question you ask when the frame time moves. Names are capped at 15 characters by the kernel.
template <size_t N>
inline void nameThread(const char (&name)[N]) {
    static_assert(N <= 16, "thread names are limited to 15 characters");
    pthread_setname_np(pthread_self(), name);
}

} // namespace pimax
