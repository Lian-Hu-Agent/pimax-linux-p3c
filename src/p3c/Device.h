// SPDX-License-Identifier: GPL-3.0-or-later
//
// A P3C headset as one object: the command channel plus the two status
// streams, each on its own thread, with the latest parsed sample available to
// whoever needs it. The OpenVR device classes sit on top of this; so does
// p3c-probe, which is what makes the probe a test of the same code the driver
// runs rather than of a copy of it.
#pragma once

#include "p3c/HidRaw.h"
#include "p3c/Protocol.h"
#include "p3c/Status.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace pimax::p3c {

// USB identity of the headset families this driver knows. The display MCU is
// a second device with its own product id and a single interface.
struct ModelInfo {
    const char *name;
    uint16_t mainProduct;
    uint16_t displayProduct;
};

const ModelInfo *modelForProduct(uint16_t product);
const ModelInfo *detectModel();

struct StreamStats {
    uint64_t reports = 0;
    uint64_t parsed = 0;
    uint64_t badMagic = 0;
};

class Device {
public:
    Device();
    ~Device();
    Device(const Device &) = delete;
    Device &operator=(const Device &) = delete;

    // Finds and opens the headset. Fails when the main MCU is absent; a
    // missing controller interface is not fatal (a headset can be used with
    // no controllers paired), and is reported through controllerStreamOpen().
    bool open();
    void close();

    bool isOpen() const { return command_.isOpen(); }
    // Why open() failed, for the probe to print instead of a bare "not found".
    const std::string &error() const { return error_; }
    const ModelInfo &model() const { return *model_; }
    uint16_t product() const { return product_; }

    CommandChannel &command() { return command_; }

    // Status streams. start() spawns the reader threads; stop() joins them.
    void start();
    void stop();

    // Latest sample, copied under the lock. The bool says whether a sample has
    // arrived at all, which is different from "the stream is running".
    bool latestHmd(HmdStatus &out) const;
    bool latestController(int hand, ControllerStatus &out) const; // 0 left, 1 right

    StreamStats hmdStats() const;
    StreamStats controllerStats() const;

    // Blocking read of the MCU log interface, mainly for the probe. Returns
    // the number of bytes read (0 on timeout).
    int readMcuLog(char *out, size_t size, int timeoutMs);

private:
    void hmdLoop();
    void controllerLoop();

    CommandChannel command_;
    HidChannel hmdHid_;
    HidChannel controllerHid_;
    HidChannel logHid_;

    ImuFormat hmdFormat_ = ImuFormat::hmd();
    ImuFormat leftFormat_ = ImuFormat::controller();
    ImuFormat rightFormat_ = ImuFormat::controller();

    const ModelInfo *model_ = nullptr;
    std::string error_;
    uint16_t product_ = 0;

    mutable std::mutex mutex_;
    HmdStatus hmd_{};
    ControllerStatus controllers_[2]{};
    bool haveHmd_ = false;
    bool haveController_[2] = {false, false};

    std::atomic<bool> running_{false};
    std::thread hmdThread_;
    std::thread controllerThread_;

    mutable std::mutex statsMutex_;
    StreamStats hmdStats_;
    StreamStats controllerStats_;
};

} // namespace pimax::p3c
