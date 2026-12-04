// SPDX-License-Identifier: GPL-3.0-or-later
//
// Offline checks for the P3C parsers: synthetic reports with known field
// values, so a change to an offset fails here before it reaches hardware.
// This is not a substitute for p3c-probe on a real headset - it cannot catch a
// firmware revision that moves a field - but it does catch a typo in this tree.
#include "p3c/Protocol.h"
#include "p3c/Status.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using namespace pimax::p3c;

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

void putLe16(uint8_t *p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFF);
    p[1] = static_cast<uint8_t>(value >> 8);
}

void putLe64(uint8_t *p, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFF);
    }
}

void putBe16(uint8_t *p, int16_t value) {
    p[0] = static_cast<uint8_t>((static_cast<uint16_t>(value) >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(value & 0xFF);
}

void putImu(uint8_t *block, float accelG[3], float gyroDps[3], const ImuFormat &format) {
    for (int i = 0; i < 3; ++i) {
        putBe16(block + 2 * i, static_cast<int16_t>(std::lround(accelG[i] * format.accelLsbPerG)));
        putBe16(block + 6 + 2 * i, static_cast<int16_t>(std::lround(gyroDps[i] * format.gyroLsbPerDps)));
    }
}

void testCrc() {
    // CRC-8/ATM (poly 0x07, init 0) of "123456789" is 0xF4.
    const char *text = "123456789";
    expect(crc8(reinterpret_cast<const uint8_t *>(text), 9) == 0xF4, "crc8 of 123456789");
    expect(crc8(nullptr, 0) == 0x00, "crc8 of empty input");
}

void testHmdReport() {
    uint8_t report[64] = {};
    report[0] = 0x53;
    report[1] = 0x31;
    putLe64(report + 4, 1234567);
    putLe16(report + 12, 300);  // temperature
    putLe16(report + 26, 500);  // second sample 500 us later
    putLe16(report + 28, 301);
    report[42] = 3;             // radio
    putLe16(report + 45, 6350); // 63.50 mm
    report[47] = 0x02;          // proximity
    report[49] = 0x01;          // power button

    const ImuFormat format = ImuFormat::hmd();
    float accel[3] = {0.0f, 1.0f, 0.0f};
    float gyro[3] = {0.0f, 0.0f, 90.0f};
    putImu(report + 14, accel, gyro, format);
    float accel2[3] = {0.0f, 1.0f, 0.0f};
    float gyro2[3] = {1.0f, 2.0f, 3.0f};
    putImu(report + 30, accel2, gyro2, format);

    HmdStatus status;
    expect(parseHmdStatus(report, sizeof(report), format, status), "hmd report parses");
    expect(status.imu[0].timestampUs == 1234567, "hmd timestamp");
    expect(status.imu[1].timestampUs == 1235067, "hmd second timestamp uses the offset");
    expect(std::fabs(status.imu[0].accel[1] - 1.0f) < 0.001f, "hmd accel y");
    expect(std::fabs(status.imu[0].gyro[2] - 90.0f) < 0.1f, "hmd gyro z");
    expect(std::fabs(status.ipdMm - 63.5f) < 0.01f, "hmd ipd");
    expect(status.proximity(), "hmd proximity flag");
    expect(status.buttons == 0x01, "hmd buttons");

    // A report with the wrong magic must be rejected, not partially decoded.
    report[0] = 0x52;
    expect(!parseHmdStatus(report, sizeof(report), format, status), "hmd wrong magic rejected");
}

void testControllerReport() {
    uint8_t report[64] = {};
    report[0] = 0x53;
    report[1] = 0x32;
    report[3] = 0x03; // right
    report[5] = 255;  // stick x full right
    report[6] = 128;  // stick y centre
    report[7] = 128;  // trigger half
    putLe64(report + 8, 987654);
    putLe16(report + 28, 250);
    report[44] = 255; // grip
    report[46] = 87;  // battery
    report[47] = 0x12; // X/A + trigger
    report[48] = 1;
    report[49] = 0x01; // touch Y/B, which swaps to X/A

    const ImuFormat left = ImuFormat::controller();
    const ImuFormat right = ImuFormat::controller();
    float accel[3] = {0.0f, 1.0f, 0.0f};
    float gyro[3] = {0.0f, 0.0f, 0.0f};
    putImu(report + 16, accel, gyro, right);
    putImu(report + 30, accel, gyro, right);

    ControllerStatus status;
    expect(parseControllerStatus(report, sizeof(report), left, right, status),
           "controller report parses");
    expect(status.subDevice == 0x03, "controller hand");
    expect(status.thumbstick[0] > 0.99f, "controller stick x");
    expect(std::fabs(status.thumbstick[1]) < 0.01f, "controller stick y centre");
    expect(std::fabs(status.trigger - 128.0f / 255.0f) < 0.001f, "controller trigger");
    expect(status.grip == 1.0f, "controller grip");
    expect(status.batteryPercent == 87, "controller battery");
    expect(status.buttons == 0x12, "controller buttons");
    expect(status.pimaxButton, "controller pimax button");
    expect((status.touch & 0x02) != 0, "controller touch bit swap");

    report[3] = 0x07; // not a hand
    expect(!parseControllerStatus(report, sizeof(report), left, right, status),
           "controller unknown sub-device rejected");
}

void testImuConfig() {
    ImuConfig config;
    config.accelLimitG = 16;
    config.gyroLimitDps = 2000;
    expect(std::fabs(config.accelLsbPerG() - 2048.0f) < 0.01f, "accel scale");
    expect(std::fabs(config.gyroLsbPerDps() - 16.384f) < 0.01f, "gyro scale");
}

} // namespace

int main() {
    testCrc();
    testHmdReport();
    testControllerReport();
    testImuConfig();
    if (failures == 0) {
        std::printf("p3c selftest: ok\n");
        return 0;
    }
    std::printf("p3c selftest: %d failure(s)\n", failures);
    return 1;
}
