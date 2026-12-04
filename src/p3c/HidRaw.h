// SPDX-License-Identifier: GPL-3.0-or-later
//
// P3C USB transport: the 65-byte HID interface family used by Crystal Light,
// Crystal Super and the K10/K11 headsets (34a4:0018 and siblings).
//
// Unlike the Crystal OG, which multiplexes everything onto one 1024-byte
// interface, a P3C headset exposes four separate HID interfaces on the same
// USB device:
//
//   interface 0  command channel, 65-byte report id 0 + 'X' frames
//   interface 1  controller status stream, 64-byte reports
//   interface 2  HMD status stream (IMU), 64-byte reports
//   interface 3  MCU log text
//
// The display MCU is a second USB device (34a4:0016 on the Crystal Light) with
// its own single interface 0 carrying display logs. This file opens any one
// interface; Protocol and Device build on it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pimax::p3c {

// A hidraw node resolved back to the USB interface it belongs to.
struct HidNode {
    std::string path;      // /dev/hidrawN
    std::string sysfs;     // the /sys/class/hidraw/hidrawN/device path it came from
    uint16_t vendor = 0;
    uint16_t product = 0;
    int interface = -1;
    std::string name;
};

// Every hidraw node on the system, with vendor/product/interface filled in.
// Unreadable or non-USB nodes are skipped rather than reported.
std::vector<HidNode> enumerateHidNodes();

// The first node matching vendor/product/interface, or an empty path.
HidNode findHidNode(uint16_t vendor, uint16_t product, int interface);

// One opened HID interface. Reads are raw reports (no report-id byte, because
// the device uses unnumbered reports); writes must include the leading 0x00
// report-id byte, which is what hidraw passes through.
class HidChannel {
public:
    HidChannel() = default;
    ~HidChannel();
    HidChannel(const HidChannel &) = delete;
    HidChannel &operator=(const HidChannel &) = delete;
    HidChannel(HidChannel &&other) noexcept;
    HidChannel &operator=(HidChannel &&other) noexcept;

    bool open(const std::string &path, bool nonBlocking = false);
    void close();
    bool isOpen() const { return fd_ >= 0; }
    int fd() const { return fd_; }
    const std::string &path() const { return path_; }

    // Returns bytes written, or -1. The buffer is the report including its
    // report-id byte.
    int write(const uint8_t *data, size_t size);

    // Reads one report. Returns bytes read, 0 on timeout, -1 on error.
    int read(uint8_t *data, size_t size, int timeoutMs);

    // Discards whatever is queued without blocking. Used before a request so a
    // stale result from an earlier query cannot be mistaken for this one.
    void drain();

private:
    int fd_ = -1;
    std::string path_;
};

} // namespace pimax::p3c
