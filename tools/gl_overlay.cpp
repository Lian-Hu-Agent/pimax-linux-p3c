// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "gl_overlay.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>

#include <cstdio>
#include <cstring>

namespace gloverlay {
namespace {

void note(const char *msg) { std::fprintf(stderr, "overlay: gl %s\n", msg); }

// One context for the whole process. A context per texture would multiply driver state for no gain, and a
// guide owns half a dozen textures.
EGLDisplay gDisplay = EGL_NO_DISPLAY;
EGLContext gContext = EGL_NO_CONTEXT;
EGLSurface gSurface = EGL_NO_SURFACE;
bool gTried = false;
// Set by shutdown(): from then on texture destructors must not touch GL, because the context is going (or gone).
bool gTornDown = false;
bool gReady = false;
const char *gDescribe = "not initialised";

bool makeCurrent() {
    if (!gReady || gTornDown) return false;
    return eglMakeCurrent(gDisplay, gSurface, gSurface, gContext) == EGL_TRUE;
}

bool ensureContext() {
    if (gTried) return gReady;
    gTried = true;

    auto getPlatformDisplay =
        reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    EGLDisplay display = EGL_NO_DISPLAY;
    if (getPlatformDisplay != nullptr) {
        display = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    }
    if (display == EGL_NO_DISPLAY) display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY) {
        gDescribe = "no EGL display";
        note(gDescribe);
        return false;
    }

    EGLint major = 0, minor = 0;
    if (!eglInitialize(display, &major, &minor)) {
        gDescribe = "eglInitialize failed";
        note(gDescribe);
        return false;
    }

    if (!eglBindAPI(EGL_OPENGL_API) && !eglBindAPI(EGL_OPENGL_ES_API)) {
        gDescribe = "no usable EGL client API";
        note(gDescribe);
        return false;
    }

    const EGLint configAttribs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                    EGL_RED_SIZE,     8,                EGL_GREEN_SIZE,   8,
                                    EGL_BLUE_SIZE,    8,                EGL_ALPHA_SIZE,   8,
                                    EGL_NONE};
    EGLConfig config = nullptr;
    EGLint configs = 0;
    if (!eglChooseConfig(display, configAttribs, &config, 1, &configs) || configs == 0) {
        gDescribe = "no EGL config with RGBA8";
        note(gDescribe);
        return false;
    }

    const EGLint contextAttribs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttribs);
    if (context == EGL_NO_CONTEXT) {
        const EGLint legacy[] = {EGL_NONE};
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, legacy);
    }
    if (context == EGL_NO_CONTEXT) {
        gDescribe = "eglCreateContext failed";
        note(gDescribe);
        return false;
    }

    EGLSurface surface = EGL_NO_SURFACE;
    if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
        const EGLint pbAttribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        surface = eglCreatePbufferSurface(display, config, pbAttribs);
        if (surface == EGL_NO_SURFACE || !eglMakeCurrent(display, surface, surface, context)) {
            gDescribe = "cannot make a GL context current";
            note(gDescribe);
            return false;
        }
    }

    gDisplay = display;
    gContext = context;
    gSurface = surface;

    static char desc[192];
    std::snprintf(desc, sizeof desc, "EGL %d.%d, %s / %s", major, minor,
                  reinterpret_cast<const char *>(glGetString(GL_VENDOR)),
                  reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
    gDescribe = desc;
    gReady = true;
    note(gDescribe);
    return true;
}

}  // namespace

void shutdown() {
    if (gTornDown) return;
    gTornDown = true;
    if (gDisplay != EGL_NO_DISPLAY) {
        eglMakeCurrent(gDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (gSurface != EGL_NO_SURFACE) eglDestroySurface(gDisplay, gSurface);
        if (gContext != EGL_NO_CONTEXT) eglDestroyContext(gDisplay, gContext);
        eglTerminate(gDisplay);
        gSurface = EGL_NO_SURFACE;
        gContext = EGL_NO_CONTEXT;
        gDisplay = EGL_NO_DISPLAY;
        gReady = false;
    }
}

Texture::~Texture() {
    // makeCurrent() already refuses once the context is torn down, but a texture can also outlive a *failed*
    // context, and the whole point of this destructor is that it must never crash the process.
    if (!gTornDown && texture_ != 0 && makeCurrent()) glDeleteTextures(1, &texture_);
    texture_ = 0;
}

bool Texture::init(int width, int height) {
    width_ = width;
    height_ = height;
    if (!ensureContext() || !makeCurrent()) {
        describe_ = gDescribe;
        return false;
    }
    describe_ = gDescribe;

    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    return texture_ != 0;
}

bool Texture::upload(const void *rgba, int width, int height) {
    if (texture_ == 0) return false;
    if (!makeCurrent()) return false;

    glBindTexture(GL_TEXTURE_2D, texture_);
    if (width != width_ || height != height_) {
        width_ = width;
        height_ = height;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    glFinish();   // the compositor imports this texture next frame; it must be complete first
    return true;
}

vr::Texture_t Texture::handle() {
    vr::Texture_t t{};
    t.handle = reinterpret_cast<void *>(static_cast<uintptr_t>(texture_));
    t.eType = vr::TextureType_OpenGL;
    t.eColorSpace = vr::EColorSpace::ColorSpace_Auto;
    return t;
}

}  // namespace gloverlay
