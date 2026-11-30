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

#include <cstddef>
#include <cstdint>
#include <cstring>

// Byte-for-byte views of the DirectXR2 wire records.
//
// Every offset in this file is a measurement recorded in docs/PROTOCOL.md (§4 for telemetry,
// §5 for the announcement) or docs/CONTROLLERS.md ("Report layout"). The static_assert below each
// struct is the point of the file: change a member's type and the build fails here instead of a
// float silently arriving from the wrong four bytes. The comments cite the document row, and the
// document is the authority - if these disagree, the document is right and this file is the bug.
//
// These are views, not storage. Cast into one with wireView() and read fields directly; nothing is
// copied out of the report buffer. Two properties make that legitimate, and both are checked below:
//
//   * the host is little-endian, like the wire - enforced by the #error;
//   * the structs are packed, so a u64 at 0x72 is read unaligned. x86-64 is the only host this
//     driver runs on and tolerates that, but it is why these types carry may_alias and why they
//     must never be passed by value or used as the target of an atomic.
//
// This replaces the "never reinterpret_cast a packet pointer" rule that used to send every field
// through memcpy (src/common/Bytes.h). The rule was there to stop exactly this kind of code being
// written carelessly; what makes it safe now is the static_asserts and the single cast in
// wireView(). Anything that reads a packet still goes through here, not through a cast at the use
// site.
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "transport/Layouts.h maps wire bytes straight onto host fields; the host must be little-endian"
#endif

namespace pimax::layouts {

#pragma pack(push, 1)

// Reply to a 0x1C ioctl or a 0x2C get, and the shape of a 0x0C property push:
// [type][len1][pad3][len2 u32 LE][name][value]. PROTOCOL.md §3.
struct [[gnu::may_alias]] ReplyHeader {
    static constexpr size_t kPayloadOffset = 9;
    uint8_t type = 0;
    uint8_t nameLen = 0;
    uint8_t _pad[3] = {};
    uint32_t valueLen = 0;
};
static_assert(offsetof(ReplyHeader, nameLen) == 0x01);
static_assert(offsetof(ReplyHeader, valueLen) == 0x05);
static_assert(sizeof(ReplyHeader) == 0x09);

// The write direction, same framing as ReplyHeader. The old code spelled the offsets as the
// literals 1, 5 and 9 in nine separate places; the names here are the only copy of them.
struct [[gnu::may_alias]] RequestHeader {
    static constexpr size_t kPayloadOffset = 9;
    uint8_t type = 0;
    uint8_t len1 = 0;
    uint8_t _pad[3] = {};
    uint32_t len2 = 0;
};
static_assert(offsetof(RequestHeader, len1) == 0x01);
static_assert(offsetof(RequestHeader, len2) == 0x05);
static_assert(sizeof(RequestHeader) == 0x09);

// 0x0C property push. Same name/value framing as ReplyHeader, but the firmware puts a u32 name
// length at 0x01 where a command reply carries one byte; the decoder has always read four bytes
// here, and this names that instead of "fixing" it without a capture to prove the other reading.
struct [[gnu::may_alias]] Property0C {
    static constexpr size_t kPayloadOffset = 9;
    uint8_t type = 0;       // 0x00
    uint32_t nameLen = 0;   // 0x01
    uint32_t valueLen = 0;  // 0x05
};
static_assert(offsetof(Property0C, nameLen) == 0x01);
static_assert(offsetof(Property0C, valueLen) == 0x05);
static_assert(sizeof(Property0C) == 0x09);

// The 0x0E camera/VST text channel is framed differently from every command: the text starts at
// offset 5, not 9, and there is no second length. That difference is the whole reason it has never
// shared writeFrame().
struct [[gnu::may_alias]] TextHeader {
    static constexpr size_t kPayloadOffset = 5;
    uint8_t type = 0;
    uint8_t len = 0;
    uint8_t _pad[3] = {};
};
static_assert(sizeof(TextHeader) == 0x05);

// Telemetry, PROTOCOL.md §4. Field names in the 0x49..0x8F tail come from the producer, not from
// guessing: `uploadHead()` and its writer set in libVrWiredMode.so (the APK on the headset is the
// one decompiled - see the note under the table in PROTOCOL.md).
struct [[gnu::may_alias]] Stream31 {
    uint8_t type = 0;               // 0x00  0x31
    uint64_t sampleTimestampNs = 0; // 0x01  device clock, superseded by the 0x72 stamp below
    // 0x09. POLYMORPHIC: with VST on this is the gravity direction in body axes, with SLAM running
    // it is the headset's position in the tracking map, metres. Same bytes, two meanings - measured
    // both ways on hardware, see PROTOCOL.md §4 and the ImuSample comment in DirectXR2.h.
    float posOrGravity[3] = {};
    float quat[4] = {};             // 0x15  orientation x, y, z, w
    // 0x25. The same position a second time, from a different stage of the headset's pipeline: over
    // 229 570 captured reports it agrees with 0x09 to 1.00000 correlation and at most 2.2 mm, and its
    // difference is not the position derivative, so it is not a prediction or a time-shifted copy.
    float positionAgain[3] = {};
    // 0x31. Linear velocity, m/s: correlation +0.98 with the numeric derivative of 0x09 over a
    // moving capture, and exactly zero whenever VST is enabled.
    float velocity[3] = {};
    float gyro[3] = {};             // 0x3D  rad/s
    // 0x49. Angular acceleration in rad/s², in the gyro's axes: each component tracks the numeric
    // derivative of the matching gyro axis (correlation +0.80; slope 1.2 against a +-4-sample centred
    // difference). Measured on 6 984 still-desk and 20 250 moving reports; see PROTOCOL.md §4.
    // The name is a working label: the correlations are ours, Pimax's PC runtime does not read the
    // field at all (checked in the Pimax Play 1.43 binaries - see the same section).
    float angularAccel[3] = {};
    // 0x55. The same angular acceleration a second time, scaled: `0x55 = 30.8 x 0x49` with R² 0.985
    // and a 12-19 % residual, which is what two different differentiators of the same signal look
    // like. The 30.8 factor is unexplained and is not a radians/degrees conversion.
    float angularAccelAlt[3] = {};
    // 0x61. The time derivative of `0x55` (slope 1.01-1.03, R² 0.63-0.69), i.e. angular jerk. Its
    // lag-1 autocorrelation is -0.02 - white - because differentiating a noisy signal is.
    float angularJerk[3] = {};
    uint8_t batteryPercent = 0;     // 0x6D  single byte, 0..100 - NOT the first byte of a u32
    uint8_t proximity = 0;          // 0x6E  1 = worn. The Java P-sensor callback, not derived from 0x89
    uint16_t reserved6F = 0;        // 0x6F  no writer in the producer; always 0
    uint8_t unknown71 = 0;          // 0x71  u8 from a global the producer only reads; 3 and 0 observed
    uint64_t timestampNs = 0;       // 0x72  assembly/send time, ~1.55 ms after the 0x01 stamp
    // 0x7A. The IPD in millimetres as an IEEE binary16 value, not a fixed-point integer: 0x5468
    // decodes to 70.5 mm, and a live capture read 0x5446 (68.375 mm) while the 0x1B exchange
    // answered 68.406 mm - one half-float step apart. So the IPD is available in every telemetry
    // frame and does not need the request/response exchange.
    uint16_t ipdHalf = 0;
    uint16_t trackingState = 0;     // 0x7C  qvr pos state +0x6c; 4 observed while tracking
    uint16_t trackingWarningFlags = 0; // 0x7E  qvr pos state +0x6e
    float poseQuality = 0.0f;       // 0x80  1.0 when the pose is good
    int32_t volume = 0;             // 0x84  the headset's media volume, 0..100
    uint8_t lensType = 0;           // 0x88
    uint8_t screenState = 0;        // 0x89  the headset's Android screen on/off, NOT a sensor
    // 0x8A. Bit 0 volume-down, bit 1 volume-up, bit 2 double-tap (the producer's 
    // `volumeDownKeyPressed & 1 | volumeUpKeyPressed << 1 | doubleTap << 2`).
    uint8_t keys = 0;
    int32_t lensNewType = 0;        // 0x8B  gLensNewType; 34 observed on the Crystal OG
    uint16_t runtimeNeedRestart = 0; // 0x8F  the headset asks the runtime to restart
    // 0x91..0xFF are zero: `uploadHead()` zero-fills a 0x100-byte buffer and stops writing at 0x90.
};
static_assert(offsetof(Stream31, posOrGravity) == 0x09);
static_assert(offsetof(Stream31, quat) == 0x15);
static_assert(offsetof(Stream31, positionAgain) == 0x25);
static_assert(offsetof(Stream31, velocity) == 0x31);
static_assert(offsetof(Stream31, gyro) == 0x3D);
static_assert(offsetof(Stream31, angularAccel) == 0x49);
static_assert(offsetof(Stream31, angularAccelAlt) == 0x55);
static_assert(offsetof(Stream31, angularJerk) == 0x61);
static_assert(offsetof(Stream31, batteryPercent) == 0x6D);
static_assert(offsetof(Stream31, proximity) == 0x6E);
static_assert(offsetof(Stream31, reserved6F) == 0x6F);
static_assert(offsetof(Stream31, unknown71) == 0x71);
static_assert(offsetof(Stream31, timestampNs) == 0x72);
static_assert(offsetof(Stream31, ipdHalf) == 0x7A);
static_assert(offsetof(Stream31, trackingState) == 0x7C);
static_assert(offsetof(Stream31, trackingWarningFlags) == 0x7E);
static_assert(offsetof(Stream31, poseQuality) == 0x80);
static_assert(offsetof(Stream31, volume) == 0x84);
static_assert(offsetof(Stream31, lensType) == 0x88);
static_assert(offsetof(Stream31, screenState) == 0x89);
static_assert(offsetof(Stream31, keys) == 0x8A);
static_assert(offsetof(Stream31, lensNewType) == 0x8B);
static_assert(offsetof(Stream31, runtimeNeedRestart) == 0x8F);
// dispatch() rejects a 0x31 report below this size, so the struct and the guard are the same fact.
static_assert(sizeof(Stream31) == 0x91);

// Controller relay 0x52/0x53/0x72/0x73, docs/CONTROLLERS.md "Report layout". The type byte already
// selected the hand before this view is used, so it is not repeated here. The three 0x25/0x2B/0x31
// groups are three vectors of three IEEE 754 binary16 values (the producer writes each with a
// float->half conversion), not integers - the old "Q15 accelerometer / wrapping i16" reading came
// from reading half-float bit patterns as int16.
struct [[gnu::may_alias]] Controller72 {
    // 0x00. `0x40 | (hand ? 1 : 0) | cVar6 << 4` in the producer: low bit 0 = left, 1 = right; the
    // 0x10/0x30 part is the pose mode (0 when the state has no pose, either of the two when it has),
    // which is the bit ``docs/CONTROLLERS.md`` used to call "0x20 toggles, meaning unknown".
    uint8_t type = 0;
    // 0x01. The upper dword at 0x05 is part of this stamp, not a second field: across 26 986 reports
    // in tmp/ctrl_axes.raw it equals timestampNs >> 32 every time. An earlier note read a constant
    // 1172 there; docs/CONTROLLERS.md is corrected and no report in that capture contains it.
    uint64_t timestampNs = 0;      // 0x01..0x08
    float position[3] = {};        // 0x09  metres, headset SLAM map, no coordinate conversion
    float quat[4] = {};            // 0x15
    uint16_t velocityHalf[3] = {}; // 0x25  binary16 x3, from qvr controller state +0x90
    uint16_t accelHalf[3] = {};    // 0x2B  binary16 x3, from +0x28
    uint16_t gyroHalf[3] = {};     // 0x31  binary16 x3, from +0x1c
    // The three names above are the ones the sibling 59-byte uploader prints for the same three
    // qvr vectors ("-velocity", "-acceleration", "-angleVelocity"); nothing has yet captured a
    // controller report with a known motion to confirm the order here.
    int8_t stickX = 0;             // 0x37  + right
    int8_t stickY = 0;             // 0x38  + up
    uint8_t trigger = 0;           // 0x39  analog travel
    uint8_t grip = 0;              // 0x3A  analog travel
    uint8_t buttons = 0;           // 0x3B  0x01 A/X, 0x02 B/Y, 0x04 menu, 0x08 stick, 0x40 pi
    uint8_t touch = 0;             // 0x3C  capacitive companion to 0x3B
    uint8_t battery = 0;           // 0x3D  percent
    // 0x3E. The producer writes four bytes; the low u16 is the measured grip force (range 0..32768,
    // see CONTROLLERS.md "Grip force") and the upper two read 0 in every capture.
    int32_t gripForce = 0;
    uint16_t fourthHalf[3] = {};   // 0x42  binary16 x3, from +0xc0
};
static_assert(offsetof(Controller72, position) == 0x09);
static_assert(offsetof(Controller72, quat) == 0x15);
static_assert(offsetof(Controller72, velocityHalf) == 0x25);
static_assert(offsetof(Controller72, accelHalf) == 0x2B);
static_assert(offsetof(Controller72, gyroHalf) == 0x31);
static_assert(offsetof(Controller72, stickX) == 0x37);
static_assert(offsetof(Controller72, stickY) == 0x38);
static_assert(offsetof(Controller72, trigger) == 0x39);
static_assert(offsetof(Controller72, grip) == 0x3A);
static_assert(offsetof(Controller72, buttons) == 0x3B);
static_assert(offsetof(Controller72, touch) == 0x3C);
static_assert(offsetof(Controller72, battery) == 0x3D);
static_assert(offsetof(Controller72, gripForce) == 0x3E);
static_assert(offsetof(Controller72, fourthHalf) == 0x42);
// 0x48 is the last byte the producer writes. dispatch()'s guard is 0x3E because that is all it reads.
static_assert(sizeof(Controller72) == 0x48);

// Second motion stream (0x43/0x53, low nibble 3). The field semantics are still being verified on
// hardware; `pimax-probe raw` exposes the seven floats raw rather than guessing at them.
struct [[gnu::may_alias]] SecondStream3 {
    uint8_t type = 0;          // 0x00
    uint64_t timestampNs = 0;  // 0x01  device monotonic clock
    float values[7] = {};      // 0x09..0x24
};
static_assert(offsetof(SecondStream3, timestampNs) == 0x01);
static_assert(offsetof(SecondStream3, values) == 0x09);
static_assert(sizeof(SecondStream3) == 0x25);

// 0x19 device status: a bare u32 word. The bit the driver wants is still unconfirmed, so the view
// exists only to name the offset.
struct [[gnu::may_alias]] Status19 {
    uint8_t type = 0;   // 0x00
    uint32_t word = 0;  // 0x01
};
static_assert(offsetof(Status19, word) == 0x01);
static_assert(sizeof(Status19) == 0x05);

// 0x1B IPD reply, and the 0x2B/0x2E write forms share the shape: float32 millimetres at offset 1.
struct [[gnu::may_alias]] Ipd1B {
    uint8_t type = 0;    // 0x00
    float millimetres = 0.0f; // 0x01
};
static_assert(offsetof(Ipd1B, millimetres) == 0x01);
static_assert(sizeof(Ipd1B) == 0x05);

// 0x36 controller announcement, PROTOCOL.md §5. Fixed-size names, not NUL-terminated in the packet.
struct [[gnu::may_alias]] Announce06 {
    static constexpr size_t kModelOffset = 3;
    static constexpr size_t kSerialOffset = 9;
    static constexpr size_t kProductOffset = 0x1D;
    uint8_t type = 0;        // 0x00
    uint8_t flag = 0;        // 0x01
    uint8_t index = 0;       // 0x02  1 or 2
    char model[6] = {};      // 0x03
    char serial[20] = {};    // 0x09
    char product[20] = {};   // 0x1D
    uint8_t _pad31[0x40 - 0x31] = {};
};
static_assert(offsetof(Announce06, model) == Announce06::kModelOffset);
static_assert(offsetof(Announce06, serial) == Announce06::kSerialOffset);
static_assert(offsetof(Announce06, product) == Announce06::kProductOffset);
static_assert(sizeof(Announce06) == 0x40);

#pragma pack(pop)

// The one cast in the transport. A view does not own the bytes and must not outlive the buffer it
// was taken from - dispatch() is the only user, and it holds the read thread's buffer for the
// duration of one report.
template <typename T> inline const T &wireView(const uint8_t *data) {
    return *reinterpret_cast<const T *>(data);
}
template <typename T> inline T &wireView(uint8_t *data) {
    return *reinterpret_cast<T *>(data);
}

// IEEE 754 binary16 -> float. Several fields in these records are halves rather than integers -
// the IPD at 0x7A and the controller's vector groups - and the producer's own converter is a
// hand-rolled half encoder, so a plain integer read of those bytes is meaningless.
inline float f16ToF32(uint16_t half) {
    const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16;
    uint32_t exponent = (half >> 10) & 0x1Fu;
    uint32_t mantissa = half & 0x3FFu;
    uint32_t bits = 0;
    if (exponent == 0) {
        if (mantissa != 0) { // subnormal: renormalise into a float exponent
            exponent = 127 - 15 + 1;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FFu;
            bits = sign | (exponent << 23) | (mantissa << 13);
        } else {
            bits = sign;
        }
    } else if (exponent == 0x1F) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent - 15 + 127) << 23) | (mantissa << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof out);
    return out;
}

} // namespace pimax::layouts
