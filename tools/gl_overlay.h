// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// Overlay textures through OpenGL instead of a shared-memory copy.
//
// SetOverlayRaw copies the whole page into vrserver's shared memory every time the content changes, and the
// compositor can read that block while it is being written - which is what a visible flash during a status
// change is. A GL texture is handed over by handle instead: the compositor imports it and swaps per frame, so
// a change is either fully old or fully new, and there is no large copy at all.
//
// The context is surfaceless EGL. This runs headless over a DRM lease, so there is no window and no X11 or
// Wayland connection to borrow; EGL_PLATFORM_SURFACELESS_MESA exists exactly for that case, with a 1x1 pbuffer
// as the fallback for drivers that insist on a surface.

#pragma once

#include <openvr.h>

#include <cstdint>

namespace gloverlay {

class Texture {
public:
    Texture() = default;
    ~Texture();
    Texture(const Texture &) = delete;
    Texture &operator=(const Texture &) = delete;

    // Creates the texture in the process-wide context (created on first use). False means the caller should
    // fall back to SetOverlayRaw; nothing is fatal about a machine without a usable GL implementation.
    bool init(int width, int height);
    bool ready() const { return texture_ != 0; }

    // Replaces the pixels. The buffer must be width*height RGBA8, top row first.
    bool upload(const void *rgba, int width, int height);

    // The handle for IVROverlay::SetOverlayTexture.
    vr::Texture_t handle();

    const char *describe() const { return describe_; }

private:
    unsigned int texture_ = 0;
    int width_ = 0;
    int height_ = 0;
    const char *describe_ = "not initialised";
};

// Releases the process-wide GL context. Call this before the runtime shuts down: texture destructors issue GL
// calls, and if the static containers holding them are destroyed as part of process exit, those calls run
// against a context that GL has already torn down - a segfault in the destructor of a global. That is worse than
// untidy: a client that dies inside an OpenVR call leaves the runtime's robust mutexes with a dead owner, and
// the compositor aborts later with "pthreads futex robust_list is corrupt".
//
// Idempotent, and safe to call when no context was ever created.
void shutdown();

}  // namespace gloverlay
