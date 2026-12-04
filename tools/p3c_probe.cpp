// SPDX-License-Identifier: GPL-3.0-or-later
//
// p3c-probe: the hardware check for the P3C protocol layer. Every offset the
// driver reads is printable here first, so a firmware change shows up as a
// diff in probe output rather than as a driver that stops tracking.
//
// Verbs:
//   devices            list the hidraw nodes the headset exposes
//   info               model, serial, firmware, IMU full scale
//   status [seconds]   HMD IMU stream, one line per report
//   controllers [s]    controller input and IMU stream
//   log [seconds]      the MCU log interface, verbatim
#include "p3c/Device.h"
#include "p3c/HidRaw.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {

using namespace pimax::p3c;

void printDevices() {
    const auto nodes = enumerateHidNodes();
    bool any = false;
    std::printf("%-14s %-9s %-9s %-3s %s\n", "node", "vendor", "product", "if", "name");
    for (const HidNode &node : nodes) {
        if (node.vendor != 0x34A4) {
            continue;
        }
        any = true;
        std::printf("%-14s %04x      %04x      %-3d %s\n", node.path.c_str(), node.vendor,
                    node.product, node.interface, node.name.c_str());
    }
    if (!any) {
        std::printf("no 34a4 devices found; is the headset plugged in and powered?\n");
    }
}

int probeInfo() {
    Device device;
    if (!device.open()) {
        std::printf("%s\n", device.error().c_str());
        return 1;
    }
    std::printf("model:         %s (pid %04x)\n", device.model().name, device.product());

    auto serial = device.command().readSerial(SubDevice::Hmd);
    std::printf("serial:        %s\n", serial ? serial->c_str() : "(no answer)");

    auto version = device.command().softVersion(SubDevice::Hmd);
    if (version) {
        std::printf("soft version:  ");
        for (const uint8_t byte : *version) {
            std::printf("%02x ", byte);
        }
        std::printf("\n");
    } else {
        std::printf("soft version:  (no answer)\n");
    }

    auto imu = device.command().readImuConfig(SubDevice::Hmd);
    if (imu) {
        std::printf("imu:           %u Hz, +-%u g, +-%u dps (%.1f / %.2f lsb)\n",
                    imu->sampleRateHz, imu->accelLimitG, imu->gyroLimitDps,
                    imu->accelLsbPerG(), imu->gyroLsbPerDps());
    } else {
        std::printf("imu:           (no answer, using defaults)\n");
    }

    auto imuLeft = device.command().readImuConfig(SubDevice::ControllerLeft);
    if (imuLeft) {
        std::printf("imu left:      %u Hz, +-%u g, +-%u dps\n", imuLeft->sampleRateHz,
                    imuLeft->accelLimitG, imuLeft->gyroLimitDps);
    }
    auto imuRight = device.command().readImuConfig(SubDevice::ControllerRight);
    if (imuRight) {
        std::printf("imu right:     %u Hz, +-%u g, +-%u dps\n", imuRight->sampleRateHz,
                    imuRight->accelLimitG, imuRight->gyroLimitDps);
    }
    return 0;
}

int probeStatus(int seconds) {
    Device device;
    if (!device.open()) {
        std::printf("%s\n", device.error().c_str());
        return 1;
    }
    device.start();
    std::printf("hmd status for %d s (accel g / gyro dps)\n", seconds);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    uint64_t lastTimestamp = 0;
    int printed = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        HmdStatus status;
        if (!device.latestHmd(status) || status.imu[0].timestampUs == lastTimestamp) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        lastTimestamp = status.imu[0].timestampUs;
        if (printed++ < 5 || printed % 100 == 0) {
            const ImuSample &a = status.imu[0];
            const ImuSample &b = status.imu[1];
            std::printf("t=%llu  a=%.3f %.3f %.3f  g=%.2f %.2f %.2f  |  "
                        "a2=%.3f %.3f %.3f  g2=%.2f %.2f %.2f  ipd=%.2f flags=0x%02x btn=0x%02x\n",
                        static_cast<unsigned long long>(a.timestampUs), a.accel[0], a.accel[1],
                        a.accel[2], a.gyro[0], a.gyro[1], a.gyro[2], b.accel[0], b.accel[1],
                        b.accel[2], b.gyro[0], b.gyro[1], b.gyro[2], status.ipdMm, status.flags,
                        status.buttons);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    device.stop();
    const StreamStats stats = device.hmdStats();
    std::printf("reports=%llu parsed=%llu\n", static_cast<unsigned long long>(stats.reports),
                static_cast<unsigned long long>(stats.parsed));
    return 0;
}

int probeControllers(int seconds) {
    Device device;
    if (!device.open()) {
        std::printf("%s\n", device.error().c_str());
        return 1;
    }
    device.start();
    std::printf("controller status for %d s\n", seconds);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    uint64_t lastStamp[2] = {0, 0};
    while (std::chrono::steady_clock::now() < deadline) {
        for (int hand = 0; hand < 2; ++hand) {
            ControllerStatus status;
            if (!device.latestController(hand, status)) {
                continue;
            }
            if (status.imu[0].timestampUs == lastStamp[hand]) {
                continue;
            }
            lastStamp[hand] = status.imu[0].timestampUs;
            std::printf("%s stick=%+.2f %+.2f trigger=%.2f grip=%.2f battery=%u%% "
                        "buttons=0x%02x touch=0x%02x pimax=%d gyro=%.1f %.1f %.1f\n",
                        hand == 0 ? "left " : "right", status.thumbstick[0], status.thumbstick[1],
                        status.trigger, status.grip, status.batteryPercent, status.buttons,
                        status.touch, status.pimaxButton ? 1 : 0, status.imu[0].gyro[0],
                        status.imu[0].gyro[1], status.imu[0].gyro[2]);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    device.stop();
    const StreamStats stats = device.controllerStats();
    std::printf("reports=%llu parsed=%llu\n", static_cast<unsigned long long>(stats.reports),
                static_cast<unsigned long long>(stats.parsed));
    return 0;
}

int probeLog(int seconds) {
    Device device;
    if (!device.open()) {
        std::printf("%s\n", device.error().c_str());
        return 1;
    }
    std::printf("mcu log for %d s\n", seconds);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    char buffer[512];
    while (std::chrono::steady_clock::now() < deadline) {
        const int got = device.readMcuLog(buffer, sizeof(buffer) - 1, 100);
        if (got > 0) {
            buffer[got] = '\0';
            std::fputs(buffer, stdout);
        }
    }
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    const std::string verb = argc > 1 ? argv[1] : "devices";
    if (verb == "devices") {
        printDevices();
        return 0;
    }
    if (verb == "info") {
        return probeInfo();
    }
    if (verb == "status") {
        return probeStatus(argc > 2 ? std::atoi(argv[2]) : 5);
    }
    if (verb == "controllers") {
        return probeControllers(argc > 2 ? std::atoi(argv[2]) : 10);
    }
    if (verb == "log") {
        return probeLog(argc > 2 ? std::atoi(argv[2]) : 5);
    }
    std::printf("usage: %s [devices|info|status [s]|controllers [s]|log [s]]\n", argv[0]);
    return 2;
}
