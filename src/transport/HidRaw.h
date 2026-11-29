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
#include <shared_mutex>
#include <string>
#include <vector>

namespace pimax {

// One hidraw node discovered under /sys/class/hidraw.
struct HidRawInfo {
    std::string path;      // "/dev/hidraw11"
    std::string sysfsName; // "hidraw11"
    uint16_t vendorId = 0;
    uint16_t productId = 0;
    uint16_t bus = 0;
    int interfaceNumber = -1;
    uint32_t maxInputReport = 0;  // bytes, excluding a leading report id
    uint32_t maxOutputReport = 0; // bytes, excluding a leading report id
    uint16_t usagePage = 0;
    std::string name;
};

// A thin, dependency-free Linux hidraw transport. We deliberately do not use
// hidapi: hidraw gives us exactly the un-numbered 1024-byte reports the
// DirectXR2 protocol uses, and removes a build dependency from the driver.
class HidRaw {
public:
    HidRaw() = default;
    ~HidRaw();
    HidRaw(const HidRaw &) = delete;
    HidRaw &operator=(const HidRaw &) = delete;
    HidRaw(HidRaw &&other) noexcept;
    HidRaw &operator=(HidRaw &&other) noexcept;

    // Enumerates every /sys/class/hidraw node. Never throws.
    static std::vector<HidRawInfo> enumerate();

    // Parses a HID report descriptor for the first vendor usage page and the
    // largest input/output report sizes.
    static bool parseReportDescriptor(const std::vector<uint8_t> &desc, HidRawInfo &info);

    bool open(const std::string &path, bool nonBlocking = true);
    void close();
    bool isOpen() const;
    int fd() const;

    // hidraw expects the leading report-id byte, so this writes payload.size()+1
    // bytes with a zero report id. Returns true only on a complete write.
    bool writeReport(const uint8_t *payload, size_t size);
    bool writeReport(const std::vector<uint8_t> &payload) {
        return writeReport(payload.data(), payload.size());
    }

    // Sends a HID feature report. payload[0] is the report id (HIDAPI
    // semantics): 0xF0 for the P3B panel-mode command, 0 for the fallback.
    bool sendFeatureReport(const uint8_t *payload, size_t size);
    bool sendFeatureReport(const std::vector<uint8_t> &payload) {
        return sendFeatureReport(payload.data(), payload.size());
    }

    // Reads a HID feature report. payload[0] must be the report id on entry and
    // receives the report id on return.
    bool getFeatureReport(uint8_t *payload, size_t size);
    bool getFeatureReport(std::vector<uint8_t> &payload) {
        return getFeatureReport(payload.data(), payload.size());
    }

    // Reads up to buffer.size() bytes. Returns the byte count, 0 when no data is
    // pending (non-blocking), or -1 on error/disconnect.
    int readReport(uint8_t *buffer, size_t size);

    // Blocks until at least one report is available or timeoutMs elapses.
    // Returns the byte count, 0 on timeout, -1 on error.
    int waitReadable(int timeoutMs);

    const HidRawInfo &info() const { return info_; }
    HidRawInfo &info() { return info_; }

private:
    // The read thread re-arms the device by closing and reopening it. Descriptor numbers are recycled,
    // so a writer that races that window can send a 1025-byte frame to whatever was opened next. Every
    // operation holds this lock, shared for I/O and exclusive for open/close: reads and writes still run
    // concurrently with each other, and close() waits for the one that is in flight.
    mutable std::shared_mutex mutex_;
    int fd_ = -1;
    HidRawInfo info_;
};

} // namespace pimax
