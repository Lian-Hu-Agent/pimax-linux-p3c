// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "HidRaw.h"

#include "../common/Log.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <climits>
#include <fstream>
#include <linux/hidraw.h>
#include <mutex>
#include <poll.h>
#include <shared_mutex>
#include <sstream>
#include <sys/ioctl.h>
#include <unistd.h>

namespace pimax {

namespace {

std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::vector<uint8_t> readBinaryFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
}

uint16_t parseHex16(const std::string &s) {
    if (s.size() < 4) {
        return 0;
    }
    // stoul throws on malformed input, and this parses a kernel-provided sysfs attribute: a bad value
    // must not take the driver down. from_chars also has no locale.
    const std::string tail = s.substr(s.size() - 4);
    unsigned value = 0;
    const auto result = std::from_chars(tail.data(), tail.data() + tail.size(), value, 16);
    return result.ec == std::errc() ? static_cast<uint16_t>(value) : 0;
}

uint32_t saturatingAdd(uint32_t &slot, uint64_t add) {
    const uint32_t capped = add > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(add);
    slot = slot > UINT32_MAX - capped ? UINT32_MAX : slot + capped;
    return slot;
}

struct DescriptorState {
    uint32_t usagePage = 0;
    uint32_t reportSize = 0;
    uint32_t reportCount = 0;
    uint32_t reportId = 0;
    // bits[reportId] for input and output
    uint32_t inputBits[256] = {};
    uint32_t outputBits[256] = {};
};

// Returns the number of data bytes consumed by one short/long item.
size_t itemDataSize(uint8_t prefix) {
    switch (prefix & 0x03) {
    case 0: return 0;
    case 1: return 1;
    case 2: return 2;
    default: return 4;
    }
}

} // namespace

HidRaw::~HidRaw() { close(); }

HidRaw::HidRaw(HidRaw &&other) noexcept {
    std::unique_lock<std::shared_mutex> lock(other.mutex_);
    fd_ = other.fd_;
    info_ = std::move(other.info_);
    other.fd_ = -1;
}

HidRaw &HidRaw::operator=(HidRaw &&other) noexcept {
    if (this != &other) {
        std::scoped_lock lock(mutex_, other.mutex_);
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = other.fd_;
        info_ = std::move(other.info_);
        other.fd_ = -1;
    }
    return *this;
}

bool HidRaw::parseReportDescriptor(const std::vector<uint8_t> &desc, HidRawInfo &info) {
    if (desc.empty()) {
        return false;
    }
    DescriptorState st;
    bool sawVendorPage = false;
    size_t i = 0;
    while (i < desc.size()) {
        const uint8_t prefix = desc[i];
        if (prefix == 0xFE) {
            // Long item: prefix, data size, tag, data...
            if (i + 3 > desc.size()) {
                break;
            }
            const size_t dataSize = desc[i + 1];
            i += 3 + dataSize;
            continue;
        }
        const size_t dataSize = itemDataSize(prefix);
        if (i + 1 + dataSize > desc.size()) {
            break;
        }
        uint32_t value = 0;
        for (size_t b = 0; b < dataSize; ++b) {
            value |= static_cast<uint32_t>(desc[i + 1 + b]) << (8 * b);
        }
        const uint8_t type = (prefix >> 2) & 0x03;
        const uint8_t tag = (prefix >> 4) & 0x0F;
        switch (type) {
        case 0: // Main
            if (tag == 0x8) { // Input
                const uint64_t bytes =
                    (static_cast<uint64_t>(st.reportSize) * st.reportCount + 7) / 8;
                saturatingAdd(st.inputBits[st.reportId], bytes);
            } else if (tag == 0x9) { // Output
                const uint64_t bytes =
                    (static_cast<uint64_t>(st.reportSize) * st.reportCount + 7) / 8;
                saturatingAdd(st.outputBits[st.reportId], bytes);
            }
            break;
        case 1: // Global
            if (tag == 0x0) {
                st.usagePage = value;
                if (value >= 0xFF00) {
                    sawVendorPage = true;
                }
            } else if (tag == 0x7) {
                st.reportSize = value;
            } else if (tag == 0x8) {
                st.reportId = value & 0xFF;
            } else if (tag == 0x9) {
                st.reportCount = value;
            }
            break;
        case 2: // Local
            if (tag == 0x0 && st.usagePage >= 0xFF00 && !sawVendorPage) {
                sawVendorPage = true;
            }
            if (tag == 0x0) {
                info.usagePage = static_cast<uint16_t>(st.usagePage);
            }
            break;
        default:
            break;
        }
        i += 1 + dataSize;
    }

    uint32_t maxIn = 0;
    uint32_t maxOut = 0;
    bool usesReportIds = false;
    for (int id = 0; id < 256; ++id) {
        if (st.inputBits[id]) {
            maxIn = std::max(maxIn, st.inputBits[id]);
        }
        if (st.outputBits[id]) {
            maxOut = std::max(maxOut, st.outputBits[id]);
        }
    }
    for (int id = 1; id < 256; ++id) {
        if (st.inputBits[id] || st.outputBits[id]) {
            usesReportIds = true;
        }
    }
    // A numbered top-level collection adds one report-id byte to each transfer.
    info.maxInputReport = maxIn + (usesReportIds ? 1u : 0u);
    info.maxOutputReport = maxOut + (usesReportIds ? 1u : 0u);
    return sawVendorPage;
}

std::vector<HidRawInfo> HidRaw::enumerate() {
    std::vector<HidRawInfo> out;
    const std::string base = "/sys/class/hidraw";
    // std::filesystem is avoided on purpose: the driver is built for old glibc
    // runtimes inside SteamVR. Scan the class directory rather than hidraw0..63:
    // the node number is not a limit, and a headset that enumerated above 63
    // would otherwise look absent.
    DIR *dir = opendir(base.c_str());
    if (dir == nullptr) {
        return out;
    }
    while (dirent *entry = readdir(dir)) {
        const std::string sysName = entry->d_name;
        if (sysName.rfind("hidraw", 0) != 0) {
            continue;
        }
        const std::string sysPath = base + "/" + sysName;
        const std::string uevent = readFile(sysPath + "/device/uevent");
        if (uevent.empty()) {
            continue;
        }
        HidRawInfo info;
        info.sysfsName = sysName;
        info.path = "/dev/" + sysName;
        std::istringstream lines(uevent);
        std::string line;
        while (std::getline(lines, line)) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) {
                continue;
            }
            const std::string key = line.substr(0, eq);
            const std::string value = line.substr(eq + 1);
            if (key == "HID_ID") {
                // 0003:000034A4:00000012
                const auto first = value.find(':');
                const auto second = value.find(':', first + 1);
                if (first != std::string::npos && second != std::string::npos) {
                    info.bus = parseHex16(value.substr(0, first));
                    info.vendorId = parseHex16(value.substr(first + 1, second - first - 1));
                    info.productId = parseHex16(value.substr(second + 1));
                }
            } else if (key == "HID_NAME") {
                info.name = value;
            } else if (key == "HID_PHYS") {
                // The trailing "/inputN" suffix is the USB interface number.
                const auto marker = value.rfind("/input");
                if (marker != std::string::npos) {
                    info.interfaceNumber = std::atoi(value.c_str() + marker + 6);
                }
            }
        }

        // Fallback when HID_PHYS is absent: the sysfs device path contains the
        // USB interface as ":1.N". The HID instance suffix is not the interface
        // number, so do not use it.
        if (info.interfaceNumber < 0) {
            char resolved[PATH_MAX] = {};
            const std::string deviceLink = sysPath + "/device";
            if (::realpath(deviceLink.c_str(), resolved)) {
                const std::string devPath(resolved);
                const auto ifaceMarker = devPath.rfind(":1.");
                if (ifaceMarker != std::string::npos) {
                    info.interfaceNumber = std::atoi(devPath.c_str() + ifaceMarker + 3);
                }
            }
        }

        const auto descriptor =
            readBinaryFile(sysPath + "/device/report_descriptor");
        parseReportDescriptor(descriptor, info);

        out.push_back(std::move(info));
    }
    closedir(dir);
    return out;
}

bool HidRaw::open(const std::string &path, bool nonBlocking) {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    int flags = O_RDWR | O_CLOEXEC;
    if (nonBlocking) {
        flags |= O_NONBLOCK;
    }
    fd_ = ::open(path.c_str(), flags);
    if (fd_ < 0) {
        PMX_WARN("hidraw: open(%s) failed: %s", path.c_str(), std::strerror(errno));
        return false;
    }
    struct hidraw_devinfo devInfo {};
    if (::ioctl(fd_, HIDIOCGRAWINFO, &devInfo) == 0) {
        info_.vendorId = static_cast<uint16_t>(devInfo.vendor);
        info_.productId = static_cast<uint16_t>(devInfo.product);
        info_.bus = static_cast<uint16_t>(devInfo.bustype);
    }
    char name[256] = {};
    if (::ioctl(fd_, HIDIOCGRAWNAME(sizeof(name) - 1), name) >= 0) {
        info_.name = name;
    }
    info_.path = path;
    PMX_INFO("hidraw: opened %s (%04x:%04x) '%s' iface=%d in=%u out=%u", path.c_str(),
             info_.vendorId, info_.productId, info_.name.c_str(),
             info_.interfaceNumber, info_.maxInputReport, info_.maxOutputReport);
    return true;
}

void HidRaw::close() {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool HidRaw::isOpen() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return fd_ >= 0;
}

int HidRaw::fd() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return fd_;
}

bool HidRaw::writeReport(const uint8_t *payload, size_t size) {
    if (payload == nullptr || size == 0 || size > (1u << 20)) {
        return false;
    }
    std::vector<uint8_t> frame(size + 1);
    frame[0] = 0x00; // report id: the DirectXR2 device is un-numbered
    std::memcpy(frame.data() + 1, payload, size);
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (fd_ < 0) {
        return false;
    }
    size_t written = 0;
    while (written < frame.size()) {
        const ssize_t n = ::write(fd_, frame.data() + written, frame.size() - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = {fd_, POLLOUT, 0};
                if (::poll(&pfd, 1, 100) > 0) {
                    continue;
                }
            }
            PMX_WARN("hidraw: write failed: %s", std::strerror(errno));
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool HidRaw::sendFeatureReport(const uint8_t *payload, size_t size) {
    if (payload == nullptr || size == 0) {
        return false;
    }
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (fd_ < 0) {
        return false;
    }
    // payload[0] is the report id, matching hidapi's hid_send_feature_report.
    if (::ioctl(fd_, HIDIOCSFEATURE(size), payload) < 0) {
        PMX_WARN("hidraw: HIDIOCSFEATURE(%zu) failed: %s", size, std::strerror(errno));
        return false;
    }
    return true;
}

bool HidRaw::getFeatureReport(uint8_t *payload, size_t size) {
    if (payload == nullptr || size == 0) {
        return false;
    }
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (fd_ < 0) {
        return false;
    }
    if (::ioctl(fd_, HIDIOCGFEATURE(size), payload) < 0) {
        PMX_WARN("hidraw: HIDIOCGFEATURE(%zu) failed: %s", size, std::strerror(errno));
        return false;
    }
    return true;
}

int HidRaw::readReport(uint8_t *buffer, size_t size) {
    if (buffer == nullptr) {
        return -1;
    }
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (fd_ < 0) {
        return -1;
    }
    for (;;) {
        const ssize_t n = ::read(fd_, buffer, size);
        if (n >= 0) {
            return static_cast<int>(n);
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        return -1;
    }
}

int HidRaw::waitReadable(int timeoutMs) {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (fd_ < 0) {
        return -1;
    }
    struct pollfd pfd = {fd_, POLLIN, 0};
    const int rc = ::poll(&pfd, 1, timeoutMs);
    if (rc < 0) {
        if (errno == EINTR) {
            return 0;
        }
        return -1;
    }
    if (rc == 0) {
        return 0;
    }
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        return -1;
    }
    return 1;
}

} // namespace pimax
