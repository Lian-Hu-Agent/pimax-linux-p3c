// SPDX-License-Identifier: GPL-3.0-or-later
//
// The two 64-byte status streams a P3C headset pushes: HMD IMU on interface 2
// and controller input/IMU on interface 1. Both start with 0x53 and carry the
// same IMU block layout, which is what lets one parser serve both.
//
//   byte 0     0x53 magic
//   byte 1     0x31 HMD / 0x32 controller
//   byte 3     sub-device (controller stream only: 0x02 left, 0x03 right)
//
// The IMU samples are big-endian int16 triples; the timestamps are
// little-endian. That asymmetry is in the firmware, not a mistake here.
#pragma once

#include <cstddef>
#include <cstdint>

namespace pimax::p3c {

struct ImuFormat {
    float accelLsbPerG = 2048.0f;
    float gyroLsbPerDps = 32768.0f / 2000.0f;

    // Defaults measured on a Crystal Light: the HMD IMU runs +-16 g and
    // +-2000 dps, the controllers +-32 g and +-4000 dps. readImuConfig()
    // overrides them when the MCU reports something else.
    static ImuFormat hmd();
    static ImuFormat controller();
};

struct ImuSample {
    uint64_t timestampUs = 0;
    float accel[3] = {}; // g
    float gyro[3] = {};  // degrees/second
};

struct HmdStatus {
    ImuSample imu[2];
    int16_t temperature[2] = {}; // raw device units, logged not interpreted
    uint8_t radio = 0;
    float ipdMm = 0.0f;
    uint8_t flags = 0;   // bit 1: proximity / panel on
    uint8_t buttons = 0; // bit 0 power, bit 1 volume up, bit 2 volume down

    bool proximity() const { return (flags & 0x02) != 0; }
    bool panelOn() const { return (flags & 0x02) != 0; }
};

struct ControllerStatus {
    uint8_t subDevice = 0; // 0x02 left, 0x03 right
    ImuSample imu[2];
    float thumbstick[2] = {}; // -1..1, +x right, +y up
    float trigger = 0.0f;     // 0..1
    float grip = 0.0f;        // 0..1
    uint8_t batteryPercent = 0;
    uint8_t buttons = 0; // 0x02 X/A, 0x01 Y/B, 0x04 menu, 0x08 stick, 0x10 trigger
    uint8_t touch = 0;   // same bits after the X/A-Y/B swap
    bool pimaxButton = false;
};

bool parseHmdStatus(const uint8_t *report, size_t size, const ImuFormat &format,
                    HmdStatus &out);
bool parseControllerStatus(const uint8_t *report, size_t size, const ImuFormat &left,
                           const ImuFormat &right, ControllerStatus &out);

} // namespace pimax::p3c
