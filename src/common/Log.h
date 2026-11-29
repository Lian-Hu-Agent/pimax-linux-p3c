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

#include <cstdarg>
#include <string>

namespace pimax {

enum class LogLevel { Trace = 0, Debug, Info, Warn, Error };

// A minimal logger. The OpenVR driver cannot use stdout, so the driver routes
// lines through IVRDriverLog. The daemon and tools write to stderr / a file.
class Log {
public:
    using Sink = void (*)(LogLevel, const char *);

    static void setSink(Sink sink);
    static void setLevel(LogLevel level);
    static LogLevel level();

    static void write(LogLevel level, const char *fmt, ...)
#if defined(__GNUC__)
        __attribute__((format(printf, 2, 3)))
#endif
        ;
    static void vwrite(LogLevel level, const char *fmt, va_list args);

    static void trace(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
    static void debug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
    static void info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
    static void warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
    static void error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
};

} // namespace pimax

#define PMX_TRACE(...) ::pimax::Log::trace(__VA_ARGS__)
#define PMX_DEBUG(...) ::pimax::Log::debug(__VA_ARGS__)
#define PMX_INFO(...) ::pimax::Log::info(__VA_ARGS__)
#define PMX_WARN(...) ::pimax::Log::warn(__VA_ARGS__)
#define PMX_ERROR(...) ::pimax::Log::error(__VA_ARGS__)
