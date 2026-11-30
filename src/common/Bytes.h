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

#include <cstdint>
#include <cstring>

// Little-endian, unaligned field readers, for bytes that are not described by a layout struct and for
// tests that check a layout against a hand-written offset. Reading a packet's fields goes through
// src/transport/Layouts.h (packed views with static_assert'd offsets) rather than through these; the old
// "never reinterpret_cast a packet pointer" rule was there to stop that being done carelessly, and the
// assertions plus the single cast in layouts::wireView() are what replaced it. Keep these for tools and
// for the selftest's second opinion, not for the decode path.
namespace pimax {

template <typename T> inline T readLE(const uint8_t *p) {
    T value{};
    std::memcpy(&value, p, sizeof(T));
    return value;
}

template <typename T> inline void writeLE(uint8_t *p, T value) {
    std::memcpy(p, &value, sizeof(T));
}

inline float readF32(const uint8_t *p) { return readLE<float>(p); }
inline uint16_t readU16(const uint8_t *p) { return readLE<uint16_t>(p); }
inline uint32_t readU32(const uint8_t *p) { return readLE<uint32_t>(p); }
inline int32_t readI32(const uint8_t *p) { return readLE<int32_t>(p); }
inline uint64_t readU64(const uint8_t *p) { return readLE<uint64_t>(p); }

} // namespace pimax
