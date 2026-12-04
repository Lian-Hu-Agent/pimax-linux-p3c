// SPDX-License-Identifier: GPL-3.0-or-later
//
// The P3C command channel: 65-byte report-id 0 frames carrying a framed
// request/response conversation with the headset MCU.
//
// Request (host -> device), always written as exactly 65 bytes:
//
//   00 58 LEN CMD OPT PAYLOAD...                  (LEN = 3 + payload size)
//
// Response (device -> host), read as 64 bytes because the report id is not
// returned for unnumbered reports:
//
//   4C LEN CMD OPT PAYLOAD... CRC8
//
// LEN counts the command id, the option byte, the payload and the CRC, so
// payload size is LEN - 3. CRC8 is over the payload only, polynomial 0x07.
#pragma once

#include "p3c/HidRaw.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pimax::p3c {

// Command option byte for the sub-device a command is addressed to.
enum class SubDevice : uint8_t {
    Hmd = 0x00,
    ControllerLeft = 0x02,
    ControllerRight = 0x03,
    Vision = 0x05,
    Mcu = 0x08,
};

constexpr uint8_t kFrameStart = 0x00;
constexpr uint8_t kPacketExecute = 'X'; // 0x58
constexpr uint8_t kPacketResult = 'L';  // 0x4C
constexpr size_t kCommandReportSize = 0x41;
constexpr size_t kMaxCommandPayload = 59;

uint8_t crc8(const uint8_t *data, size_t size);

struct CmdResult {
    uint8_t cmd = 0;
    uint8_t opt = 0;
    std::vector<uint8_t> payload;
    uint8_t crc = 0;
    bool crcOk = false;
};

// IMU full-scale configuration, from command 0x50. The scales are derived:
// 32768 / full-scale, which is how the status stream's int16 samples convert
// to g and degrees/second.
struct ImuConfig {
    uint16_t sampleRateHz = 0;
    uint8_t accelLimitG = 0;
    uint16_t gyroLimitDps = 0;

    float accelLsbPerG() const;
    float gyroLsbPerDps() const;
};

class CommandChannel {
public:
    bool open(uint16_t product, int interface = 0);
    bool isOpen() const { return hid_.isOpen(); }

    // Sends one command frame. Returns false if the write did not complete.
    bool execute(uint8_t cmd, uint8_t opt, const std::vector<uint8_t> &payload);

    // Waits for the next result frame. Returns nullopt on timeout; a frame
    // with a bad CRC is still returned, with crcOk false, so the caller can
    // log it rather than retry forever.
    std::optional<CmdResult> readResult(int timeoutMs);

    // execute() followed by readResult(), retried until a result with the same
    // command id arrives or the deadline passes. Some commands (notably key
    // value reads) share an id across requests, so callers that need stronger
    // matching use the predicate overload.
    std::optional<CmdResult> query(uint8_t cmd, uint8_t opt, const std::vector<uint8_t> &payload,
                                   int timeoutMs);

    // Typed queries used by the driver and probe.
    std::optional<std::string> readSerial(SubDevice device);
    std::optional<std::vector<uint8_t>> softVersion(SubDevice device);
    std::optional<ImuConfig> readImuConfig(SubDevice device);
    // 0x0A: read one chunk of a named document. `want` is capped at 48 bytes
    // by the protocol; the reply carries [doc_type, offset, len, bytes...].
    std::optional<std::vector<uint8_t>> readDocument(SubDevice device, uint8_t docType,
                                                     uint16_t offset, uint8_t want);

private:
    HidChannel hid_;
};

} // namespace pimax::p3c
