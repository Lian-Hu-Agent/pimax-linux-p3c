// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "Log.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace pimax {

namespace {
std::atomic<Log::Sink> g_sink{nullptr};
std::atomic<LogLevel> g_level{LogLevel::Info};
std::mutex g_mutex;

const char *levelName(LogLevel l) {
    switch (l) {
    case LogLevel::Trace: return "trace";
    case LogLevel::Debug: return "debug";
    case LogLevel::Info: return "info";
    case LogLevel::Warn: return "warn";
    case LogLevel::Error: return "error";
    }
    return "?";
}
} // namespace

void Log::setSink(Sink sink) { g_sink.store(sink); }
void Log::setLevel(LogLevel level) { g_level.store(level); }
LogLevel Log::level() { return g_level.load(); }

void Log::vwrite(LogLevel level, const char *fmt, va_list args) {
    if (level < g_level.load()) {
        return;
    }
    char buffer[2048];
    va_list copy;
    va_copy(copy, args);
    const int n = std::vsnprintf(buffer, sizeof(buffer), fmt, copy);
    va_end(copy);
    if (n < 0) {
        return;
    }
    if (static_cast<size_t>(n) < sizeof(buffer)) {
        if (Sink sink = g_sink.load()) {
            sink(level, buffer);
        } else {
            std::lock_guard<std::mutex> lock(g_mutex);
            std::fprintf(stderr, "[pimax][%s] %s\n", levelName(level), buffer);
            std::fflush(stderr);
        }
        return;
    }
    std::string big(static_cast<size_t>(n) + 1, '\0');
    std::vsnprintf(big.data(), big.size(), fmt, args);
    if (Sink sink = g_sink.load()) {
        sink(level, big.c_str());
    } else {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::fprintf(stderr, "[pimax][%s] %s\n", levelName(level), big.c_str());
        std::fflush(stderr);
    }
}

void Log::write(LogLevel level, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vwrite(level, fmt, args);
    va_end(args);
}

#define PMX_LOG_WRAPPER(name, lvl)                       \
    void Log::name(const char *fmt, ...) {              \
        va_list args;                                   \
        va_start(args, fmt);                            \
        vwrite(LogLevel::lvl, fmt, args);               \
        va_end(args);                                   \
    }

PMX_LOG_WRAPPER(trace, Trace)
PMX_LOG_WRAPPER(debug, Debug)
PMX_LOG_WRAPPER(info, Info)
PMX_LOG_WRAPPER(warn, Warn)
PMX_LOG_WRAPPER(error, Error)
#undef PMX_LOG_WRAPPER

} // namespace pimax
