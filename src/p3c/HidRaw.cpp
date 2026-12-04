// SPDX-License-Identifier: GPL-3.0-or-later
#include "p3c/HidRaw.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace pimax::p3c {

namespace {

// Reads "<name>=<value>" out of a sysfs uevent file.
bool readUeventValue(const std::string &uevent, const char *key, std::string &out) {
    FILE *f = std::fopen(uevent.c_str(), "r");
    if (f == nullptr) {
        return false;
    }
    char line[512];
    const size_t keyLen = std::strlen(key);
    bool found = false;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, key, keyLen) == 0 && line[keyLen] == '=') {
            std::string value = line + keyLen + 1;
            while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
                value.pop_back();
            }
            out = value;
            found = true;
            break;
        }
    }
    std::fclose(f);
    return found;
}

// bInterfaceNumber lives on the USB interface node, some levels above the
// hidraw device node. Walk up until it is found.
int interfaceNumberFor(const std::string &deviceLink) {
    char resolved[PATH_MAX];
    if (::realpath(deviceLink.c_str(), resolved) == nullptr) {
        return -1;
    }
    std::string dir = resolved;
    for (int depth = 0; depth < 8 && dir.size() > 1; ++depth) {
        const std::string candidate = dir + "/bInterfaceNumber";
        FILE *f = std::fopen(candidate.c_str(), "r");
        if (f != nullptr) {
            unsigned value = 0;
            const int got = std::fscanf(f, "%x", &value);
            std::fclose(f);
            return got == 1 ? static_cast<int>(value) : -1;
        }
        const auto slash = dir.find_last_of('/');
        if (slash == std::string::npos || slash == 0) {
            break;
        }
        dir.resize(slash);
    }
    return -1;
}

} // namespace

std::vector<HidNode> enumerateHidNodes() {
    std::vector<HidNode> nodes;
    DIR *dir = ::opendir("/sys/class/hidraw");
    if (dir == nullptr) {
        return nodes;
    }
    while (const dirent *entry = ::readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.rfind("hidraw", 0) != 0) {
            continue;
        }
        HidNode node;
        node.sysfs = "/sys/class/hidraw/" + name + "/device";
        const std::string uevent = node.sysfs + "/uevent";

        std::string hidId;
        if (!readUeventValue(uevent, "HID_ID", hidId)) {
            continue;
        }
        // BUS:VID:PID, each field in hex, usually zero padded to 8 digits.
        unsigned bus = 0, vendor = 0, product = 0;
        if (std::sscanf(hidId.c_str(), "%x:%x:%x", &bus, &vendor, &product) != 3) {
            continue;
        }
        if (bus != 0x0003) { // USB only
            continue;
        }
        node.vendor = static_cast<uint16_t>(vendor);
        node.product = static_cast<uint16_t>(product);
        node.interface = interfaceNumberFor(node.sysfs);
        readUeventValue(uevent, "HID_NAME", node.name);
        node.path = "/dev/" + name;
        nodes.push_back(std::move(node));
    }
    ::closedir(dir);

    // A stable order makes "the first matching node" deterministic.
    for (size_t i = 0; i < nodes.size(); ++i) {
        for (size_t j = i + 1; j < nodes.size(); ++j) {
            if (nodes[j].path < nodes[i].path) {
                std::swap(nodes[i], nodes[j]);
            }
        }
    }
    return nodes;
}

HidNode findHidNode(uint16_t vendor, uint16_t product, int interface) {
    for (const HidNode &node : enumerateHidNodes()) {
        if (node.vendor == vendor && node.product == product && node.interface == interface) {
            return node;
        }
    }
    return {};
}

HidChannel::~HidChannel() { close(); }

HidChannel::HidChannel(HidChannel &&other) noexcept : fd_(other.fd_), path_(std::move(other.path_)) {
    other.fd_ = -1;
}

HidChannel &HidChannel::operator=(HidChannel &&other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        path_ = std::move(other.path_);
        other.fd_ = -1;
    }
    return *this;
}

bool HidChannel::open(const std::string &path, bool nonBlocking) {
    close();
    const int flags = O_RDWR | (nonBlocking ? O_NONBLOCK : 0);
    fd_ = ::open(path.c_str(), flags);
    if (fd_ < 0) {
        return false;
    }
    path_ = path;
    return true;
}

void HidChannel::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    path_.clear();
}

int HidChannel::write(const uint8_t *data, size_t size) {
    if (fd_ < 0) {
        return -1;
    }
    ssize_t written;
    do {
        written = ::write(fd_, data, size);
    } while (written < 0 && errno == EINTR);
    return written < 0 ? -1 : static_cast<int>(written);
}

int HidChannel::read(uint8_t *data, size_t size, int timeoutMs) {
    if (fd_ < 0) {
        return -1;
    }
    if (timeoutMs > 0) {
        pollfd pfd{fd_, POLLIN, 0};
        int ready;
        do {
            ready = ::poll(&pfd, 1, timeoutMs);
        } while (ready < 0 && errno == EINTR);
        if (ready == 0) {
            return 0;
        }
        if (ready < 0 || (pfd.revents & POLLIN) == 0) {
            return -1;
        }
    }
    ssize_t got;
    do {
        got = ::read(fd_, data, size);
    } while (got < 0 && errno == EINTR);
    return got < 0 ? -1 : static_cast<int>(got);
}

void HidChannel::drain() {
    if (fd_ < 0) {
        return;
    }
    uint8_t scratch[256];
    // Non-blocking drain: only call on a descriptor opened non-blocking, or
    // after poll says more data is queued.
    while (true) {
        const int got = read(scratch, sizeof(scratch), 0);
        if (got <= 0) {
            break;
        }
    }
}

} // namespace pimax::p3c
