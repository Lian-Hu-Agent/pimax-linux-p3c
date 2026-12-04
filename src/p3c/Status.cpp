// SPDX-License-Identifier: GPL-3.0-or-later
#include "p3c/Status.h"

#include <cstring>

namespace pimax::p3c {

namespace {

constexpr uint8_t kMagic = 0x53;
constexpr uint8_t kTypeHmd = 0x31;
constexpr uint8_t kTypeController = 0x32;
constexpr size_t kReportSize = 64;

uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint64_t le64(const uint8_t *p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
        value = (value << 8) | p[i];
    }
    return value;
}

int16_t be16(const uint8_t *p) {
    return static_cast<int16_t>(static_cast<uint16_t>((p[0] << 8) | p[1]));
}

// One 12-byte IMU block: three big-endian accel int16 then three big-endian
// gyro int16.
bool parseImu(uint64_t timestampUs, const uint8_t *block, const ImuFormat &format, ImuSample &out) {
    if (format.accelLsbPerG <= 0.0f || format.gyroLsbPerDps <= 0.0f) {
        return false;
    }
    out.timestampUs = timestampUs;
    for (int axis = 0; axis < 3; ++axis) {
        out.accel[axis] = static_cast<float>(be16(block + 2 * axis)) / format.accelLsbPerG;
        out.gyro[axis] = static_cast<float>(be16(block + 6 + 2 * axis)) / format.gyroLsbPerDps;
    }
    return true;
}

float axis(uint8_t raw) {
    const float value = (static_cast<float>(raw) - 128.0f) / 127.0f;
    return value < -1.0f ? -1.0f : (value > 1.0f ? 1.0f : value);
}

} // namespace

ImuFormat ImuFormat::hmd() { return ImuFormat{2048.0f, 32768.0f / 2000.0f}; }

ImuFormat ImuFormat::controller() { return ImuFormat{1024.0f, 32768.0f / 4000.0f}; }

bool parseHmdStatus(const uint8_t *report, size_t size, const ImuFormat &format, HmdStatus &out) {
    if (report == nullptr || size < kReportSize || report[0] != kMagic || report[1] != kTypeHmd) {
        return false;
    }
    const uint64_t timestamp = le64(report + 4);
    const uint16_t offset = le16(report + 26);

    out = HmdStatus{};
    out.temperature[0] = static_cast<int16_t>(le16(report + 12));
    out.temperature[1] = static_cast<int16_t>(le16(report + 28));
    out.ipdMm = static_cast<float>(le16(report + 45)) / 100.0f;
    out.radio = report[42];
    out.flags = report[47];
    out.buttons = report[49];
    if (!parseImu(timestamp, report + 14, format, out.imu[0])) {
        return false;
    }
    if (!parseImu(timestamp + offset, report + 30, format, out.imu[1])) {
        return false;
    }
    return true;
}

bool parseControllerStatus(const uint8_t *report, size_t size, const ImuFormat &left,
                           const ImuFormat &right, ControllerStatus &out) {
    if (report == nullptr || size < kReportSize || report[0] != kMagic || report[1] != kTypeController) {
        return false;
    }
    const uint8_t subDevice = report[3];
    const ImuFormat *format = nullptr;
    if (subDevice == 0x02) {
        format = &left;
    } else if (subDevice == 0x03) {
        format = &right;
    } else {
        return false;
    }
    const uint64_t timestamp = le64(report + 8);
    const uint16_t offset = le16(report + 28);

    out = ControllerStatus{};
    out.subDevice = subDevice;
    out.thumbstick[0] = axis(report[5]);
    out.thumbstick[1] = axis(report[6]);
    out.trigger = static_cast<float>(report[7]) / 255.0f;
    out.grip = static_cast<float>(report[44]) / 255.0f;
    out.batteryPercent = report[46];
    out.buttons = report[47];
    out.pimaxButton = report[48] != 0;

    // The touch bitfield has X/A and Y/B swapped relative to the buttons.
    const uint8_t rawTouch = report[49];
    out.touch = static_cast<uint8_t>((rawTouch & ~0b11u) | ((rawTouch & 0x01) << 1) |
                                     ((rawTouch & 0x02) >> 1));

    if (!parseImu(timestamp, report + 16, *format, out.imu[0])) {
        return false;
    }
    if (!parseImu(timestamp + offset, report + 30, *format, out.imu[1])) {
        return false;
    }
    return true;
}

} // namespace pimax::p3c
