// SPDX-License-Identifier: GPL-3.0-or-later
#include "p3c/Protocol.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace pimax::p3c {

namespace {
constexpr uint16_t kVendorPimax = 0x34A4;
}

uint8_t crc8(const uint8_t *data, size_t size) {
    uint8_t crc = 0x00;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) != 0 ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                                    : static_cast<uint8_t>(crc << 1);
        }
    }
    return crc;
}

float ImuConfig::accelLsbPerG() const {
    return accelLimitG == 0 ? 0.0f : 32768.0f / static_cast<float>(accelLimitG);
}

float ImuConfig::gyroLsbPerDps() const {
    return gyroLimitDps == 0 ? 0.0f : 32768.0f / static_cast<float>(gyroLimitDps);
}

bool CommandChannel::open(uint16_t product, int interface) {
    const HidNode node = findHidNode(kVendorPimax, product, interface);
    if (node.path.empty()) {
        return false;
    }
    return hid_.open(node.path, /*nonBlocking=*/false);
}

bool CommandChannel::execute(uint8_t cmd, uint8_t opt, const std::vector<uint8_t> &payload) {
    if (!hid_.isOpen() || payload.size() > kMaxCommandPayload) {
        return false;
    }
    uint8_t frame[kCommandReportSize] = {};
    frame[0] = kFrameStart;
    frame[1] = kPacketExecute;
    frame[2] = static_cast<uint8_t>(3 + payload.size());
    frame[3] = cmd;
    frame[4] = opt;
    if (!payload.empty()) {
        std::memcpy(frame + 5, payload.data(), payload.size());
    }
    return hid_.write(frame, sizeof(frame)) == static_cast<int>(sizeof(frame));
}

std::optional<CmdResult> CommandChannel::readResult(int timeoutMs) {
    uint8_t report[64];
    const int got = hid_.read(report, sizeof(report), timeoutMs);
    if (got < 5 || report[0] != kPacketResult) {
        return std::nullopt;
    }
    const size_t declared = report[1];
    if (declared < 3) {
        return std::nullopt;
    }
    const size_t payloadSize = declared - 3;
    if (4 + payloadSize + 1 > static_cast<size_t>(got) || payloadSize > kMaxCommandPayload) {
        return std::nullopt;
    }
    CmdResult result;
    result.cmd = report[2];
    result.opt = report[3];
    result.payload.assign(report + 4, report + 4 + payloadSize);
    result.crc = report[4 + payloadSize];
    result.crcOk = crc8(result.payload.data(), result.payload.size()) == result.crc;
    return result;
}

std::optional<CmdResult> CommandChannel::query(uint8_t cmd, uint8_t opt,
                                               const std::vector<uint8_t> &payload,
                                               int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    if (!execute(cmd, opt, payload)) {
        return std::nullopt;
    }
    while (std::chrono::steady_clock::now() < deadline) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                              deadline - std::chrono::steady_clock::now())
                              .count();
        auto result = readResult(static_cast<int>(left));
        if (result && result->cmd == cmd && result->opt == opt) {
            return result;
        }
    }
    return std::nullopt;
}

std::optional<std::string> CommandChannel::readSerial(SubDevice device) {
    // Payload is one byte: the maximum length to return.
    auto result = query(0x16, static_cast<uint8_t>(device), {0x1E}, 1500);
    if (!result || result->payload.empty()) {
        return std::nullopt;
    }
    const size_t count = std::min<size_t>(result->payload[0], result->payload.size() - 1);
    return std::string(reinterpret_cast<const char *>(result->payload.data() + 1), count);
}

std::optional<std::vector<uint8_t>> CommandChannel::softVersion(SubDevice device) {
    auto result = query(0x03, static_cast<uint8_t>(device), {}, 1500);
    if (!result) {
        return std::nullopt;
    }
    return result->payload;
}

std::optional<ImuConfig> CommandChannel::readImuConfig(SubDevice device) {
    auto result = query(0x50, static_cast<uint8_t>(device), {}, 1500);
    if (!result || result->payload.size() < 5) {
        return std::nullopt;
    }
    const auto &p = result->payload;
    ImuConfig config;
    config.sampleRateHz = static_cast<uint16_t>(p[0] | (p[1] << 8));
    config.accelLimitG = static_cast<uint8_t>(p[2] & 0x7F);
    config.gyroLimitDps = static_cast<uint16_t>((p[3] | (p[4] << 8)) & 0x7FFF);
    return config;
}

std::optional<std::vector<uint8_t>> CommandChannel::readDocument(SubDevice device, uint8_t docType,
                                                                 uint16_t offset, uint8_t want) {
    want = std::min<uint8_t>(want, 48);
    std::vector<uint8_t> payload = {docType, static_cast<uint8_t>(offset & 0xFF),
                                    static_cast<uint8_t>(offset >> 8), want};
    auto result = query(0x0A, static_cast<uint8_t>(device), payload, 2000);
    if (!result || result->payload.size() < 4) {
        return std::nullopt;
    }
    const size_t count = std::min<size_t>(result->payload[3], result->payload.size() - 4);
    return std::vector<uint8_t>(result->payload.begin() + 4, result->payload.begin() + 4 + count);
}

} // namespace pimax::p3c
