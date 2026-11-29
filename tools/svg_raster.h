// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// svg_raster.h — turn an SVG file into straight RGBA pixels for an overlay texture.
//
// SteamVR has no vector toolkit for overlay content: an overlay is a flat RGBA buffer, so the vector
// has to be rasterised on our side. librsvg is the natural tool - it is what every GTK desktop
// already has - and cairo gives us the surface to render into.
//
// Two details that bite:
//   * cairo's ARGB32 is premultiplied; OpenVR wants straight alpha, so the pixels are un-premultiplied
//     on the way out, otherwise every soft edge shows a dark fringe.
//   * An SVG without an explicit width/height still has a viewBox; rsvg can render it into whatever
//     viewport we ask for, which is why the size is passed in rather than read from the file.

#pragma once

#include <cairo/cairo.h>
#include <librsvg/rsvg.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace svg {

// Renders `path` into an RGBA8 buffer of width x height. Returns false if the file cannot be parsed
// or rendered; the caller falls back to built-in art.
inline bool rasterise(const std::string &path, int width, int height, std::vector<uint8_t> &out) {
    GError *error = nullptr;
    RsvgHandle *handle = rsvg_handle_new_from_file(path.c_str(), &error);
    if (!handle) {
        if (error) {
            std::printf("svg: %s: %s\n", path.c_str(), error->message);
            g_error_free(error);
        }
        return false;
    }

    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_t *cr = cairo_create(surface);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
    cairo_paint(cr);

    const RsvgRectangle viewport{0.0, 0.0, static_cast<double>(width), static_cast<double>(height)};
    const bool ok = rsvg_handle_render_document(handle, cr, &viewport, &error) != 0;
    if (!ok && error) {
        std::printf("svg: %s: %s\n", path.c_str(), error->message);
        g_error_free(error);
        error = nullptr;
    }

    cairo_surface_flush(surface);
    if (ok) {
        const unsigned char *src = cairo_image_surface_get_data(surface);
        const int stride = cairo_image_surface_get_stride(surface);
        out.assign(static_cast<size_t>(width) * height * 4, 0);
        for (int y = 0; y < height; ++y) {
            const uint32_t *row = reinterpret_cast<const uint32_t *>(src + static_cast<size_t>(y) * stride);
            uint8_t *dst = &out[static_cast<size_t>(y) * width * 4];
            for (int x = 0; x < width; ++x) {
                const uint32_t p = row[x];           // little endian: 0xAARRGGBB
                const double a = ((p >> 24) & 0xFF) / 255.0;
                dst[x * 4 + 0] = a > 0.0 ? static_cast<uint8_t>(std::lround(std::min(255.0, ((p >> 16) & 0xFF) / a))) : 0;
                dst[x * 4 + 1] = a > 0.0 ? static_cast<uint8_t>(std::lround(std::min(255.0, ((p >> 8) & 0xFF) / a))) : 0;
                dst[x * 4 + 2] = a > 0.0 ? static_cast<uint8_t>(std::lround(std::min(255.0, (p & 0xFF) / a))) : 0;
                dst[x * 4 + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
            }
        }
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    g_object_unref(handle);
    return ok;
}

}  // namespace svg
