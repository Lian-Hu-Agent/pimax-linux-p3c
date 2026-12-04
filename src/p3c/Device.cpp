// SPDX-License-Identifier: GPL-3.0-or-later
#include "p3c/Device.h"

#include <chrono>
#include <cstring>
#include <vector>

namespace pimax::p3c {

namespace {

constexpr uint16_t kVendorPimax = 0x34A4;

// Product ids are the headset's main MCU; the display MCU has its own pid next
// to it. Only the families the protocol crate documents are listed.
const ModelInfo kModels[] = {
    {"Pimax Crystal Light (P3C9)", 0x0018, 0x0016},
    {"Pimax Crystal Super (P3C10)", 0x0040, 0x0041},
    {"Pimax Dream Air SE (K10)", 0x0042, 0x0047},
    {"Pimax Dream Air (K11)", 0x0044, 0x0043},
};

} // namespace

const ModelInfo *modelForProduct(uint16_t product) {
    for (const ModelInfo &model : kModels) {
        if (model.mainProduct == product) {
            return &model;
        }
    }
    return nullptr;
}

const ModelInfo *detectModel() {
    for (const HidNode &node : enumerateHidNodes()) {
        if (node.vendor != kVendorPimax) {
            continue;
        }
        if (const ModelInfo *model = modelForProduct(node.product)) {
            return model;
        }
    }
    return nullptr;
}

Device::Device() = default;

Device::~Device() { close(); }

bool Device::open() {
    model_ = detectModel();
    if (model_ == nullptr) {
        error_ = "no P3C headset on USB (no 34a4 device with a known product id)";
        return false;
    }
    product_ = model_->mainProduct;
    if (!command_.open(product_, 0)) {
        const HidNode node = findHidNode(kVendorPimax, product_, 0);
        error_ = node.path.empty() ? "command interface (0) is missing on the USB device"
                                   : "cannot open " + node.path +
                                         " (permission denied? install the udev rule, or run as root)";
        return false;
    }

    if (const HidNode node = findHidNode(kVendorPimax, product_, 2); !node.path.empty()) {
        hmdHid_.open(node.path);
    }
    if (const HidNode node = findHidNode(kVendorPimax, product_, 1); !node.path.empty()) {
        controllerHid_.open(node.path);
    }
    if (const HidNode node = findHidNode(kVendorPimax, product_, 3); !node.path.empty()) {
        logHid_.open(node.path, /*nonBlocking=*/true);
    }

    // The IMU scales are a property of the firmware, not of the model: ask the
    // MCU. The defaults stand when the command is not answered.
    if (auto config = command_.readImuConfig(SubDevice::Hmd)) {
        hmdFormat_ = ImuFormat{config->accelLsbPerG(), config->gyroLsbPerDps()};
    }
    if (auto config = command_.readImuConfig(SubDevice::ControllerLeft)) {
        leftFormat_ = ImuFormat{config->accelLsbPerG(), config->gyroLsbPerDps()};
    }
    if (auto config = command_.readImuConfig(SubDevice::ControllerRight)) {
        rightFormat_ = ImuFormat{config->accelLsbPerG(), config->gyroLsbPerDps()};
    }
    return hmdHid_.isOpen() || controllerHid_.isOpen();
}

void Device::close() {
    stop();
    command_ = CommandChannel{};
    hmdHid_.close();
    controllerHid_.close();
    logHid_.close();
}

void Device::start() {
    if (running_.exchange(true)) {
        return;
    }
    if (hmdHid_.isOpen()) {
        hmdThread_ = std::thread(&Device::hmdLoop, this);
    }
    if (controllerHid_.isOpen()) {
        controllerThread_ = std::thread(&Device::controllerLoop, this);
    }
}

void Device::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (hmdThread_.joinable()) {
        hmdThread_.join();
    }
    if (controllerThread_.joinable()) {
        controllerThread_.join();
    }
}

void Device::hmdLoop() {
    uint8_t report[128];
    while (running_.load()) {
        const int got = hmdHid_.read(report, sizeof(report), 50);
        if (got <= 0) {
            continue;
        }
        HmdStatus status;
        const bool ok = parseHmdStatus(report, static_cast<size_t>(got), hmdFormat_, status);
        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            hmdStats_.reports++;
            if (ok) {
                hmdStats_.parsed++;
            } else if (got >= 2 && report[0] == 0x53) {
                hmdStats_.badMagic++;
            }
        }
        if (!ok) {
            continue;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        hmd_ = status;
        haveHmd_ = true;
    }
}

void Device::controllerLoop() {
    uint8_t report[128];
    while (running_.load()) {
        const int got = controllerHid_.read(report, sizeof(report), 50);
        if (got <= 0) {
            continue;
        }
        ControllerStatus status;
        const bool ok = parseControllerStatus(report, static_cast<size_t>(got), leftFormat_,
                                              rightFormat_, status);
        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            controllerStats_.reports++;
            if (ok) {
                controllerStats_.parsed++;
            } else if (got >= 2 && report[0] == 0x53) {
                controllerStats_.badMagic++;
            }
        }
        if (!ok) {
            continue;
        }
        const int hand = status.subDevice == 0x02 ? 0 : 1;
        std::lock_guard<std::mutex> lock(mutex_);
        controllers_[hand] = status;
        haveController_[hand] = true;
    }
}

bool Device::latestHmd(HmdStatus &out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!haveHmd_) {
        return false;
    }
    out = hmd_;
    return true;
}

bool Device::latestController(int hand, ControllerStatus &out) const {
    if (hand < 0 || hand > 1) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!haveController_[hand]) {
        return false;
    }
    out = controllers_[hand];
    return true;
}

StreamStats Device::hmdStats() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return hmdStats_;
}

StreamStats Device::controllerStats() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return controllerStats_;
}

int Device::readMcuLog(char *out, size_t size, int timeoutMs) {
    if (!logHid_.isOpen()) {
        return -1;
    }
    return logHid_.read(reinterpret_cast<uint8_t *>(out), size, timeoutMs);
}

} // namespace pimax::p3c
