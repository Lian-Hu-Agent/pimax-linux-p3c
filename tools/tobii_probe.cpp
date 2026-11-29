// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// tobii_probe — reach the Pimax Crystal's integrated Tobii tracker directly over USB.
//
// The tracker is not on the bus by default. The headset exposes it only after it is asked, over
// HID, with the 0x1C ioctl "setTobiiEyeDeviceEnable 1" (pimax-probe sends that). Once enabled it
// enumerates as 2104:0220 "EyeChip" with one vendor interface and three bulk endpoints.
//
// Raw usbfs is used on purpose: the shim in this repository keeps its dependency list short, and
// the driver will need the same calls without libusb.
//
//   tobii_probe info
//   tobii_probe listen [seconds]     drain the IN endpoint and hexdump whatever arrives
//   tobii_probe session [seconds]   handshake + poll, decoding the gaze reply
//   tobii_probe send <hexstring>     push one transfer out and read the reply, if any
//
// Endpoints come from the reference implementation (EP_OUT 0x05, EP_IN 0x83), which targets the
// same Tobii TTP framing on sibling hardware.

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <chrono>
#include <thread>

// Defined below, outside the anonymous namespace; the calibration helpers above it need it.
size_t buildVariant(uint8_t *pay, int variant, uint16_t id);
#include <cmath>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/usbdevice_fs.h>

#include "tobii_frames.h"

namespace {

constexpr uint16_t kVendor = 0x2104;
constexpr uint16_t kRuntimePid = 0x0220;
constexpr uint8_t kEpOut = 0x05;
constexpr uint8_t kEpIn = 0x83;

std::string readFile(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "r");
    if (!f) return {};
    char buf[512] = {};
    size_t n = std::fread(buf, 1, sizeof buf - 1, f);
    std::fclose(f);
    std::string s(buf, n);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// Walk sysfs for the tracker and return its /dev/bus/usb path.
std::string findDevice() {
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) return {};
    std::string result;
    while (dirent *e = readdir(d)) {
        std::string base = std::string("/sys/bus/usb/devices/") + e->d_name;
        if (readFile(base + "/idVendor") != "2104") continue;
        const std::string pid = readFile(base + "/idProduct");
        if (pid != "0220" && pid != "0102") continue;
        const std::string busnum = readFile(base + "/busnum");
        const std::string devnum = readFile(base + "/devnum");
        if (busnum.empty() || devnum.empty()) continue;
        char path[64];
        std::snprintf(path, sizeof path, "/dev/bus/usb/%03d/%03d", std::atoi(busnum.c_str()),
                      std::atoi(devnum.c_str()));
        result = path;
        std::printf("found %s  %s:%s  %s %s\n", path, readFile(base + "/idVendor").c_str(),
                    pid.c_str(), readFile(base + "/product").c_str(),
                    readFile(base + "/serial").c_str());
        break;
    }
    closedir(d);
    return result;
}

int openDevice(std::string &path, bool claim) {
    path = findDevice();
    if (path.empty()) {
        std::fprintf(stderr, "no Tobii device (2104:0220) on the bus\n"
                             "enable it first:  pimax-probe ioctl setTobiiEyeDeviceEnable 1\n");
        return -1;
    }
    int fd = open(path.c_str(), O_RDWR);
    if (fd < 0) {
        std::fprintf(stderr, "open %s: %s\n", path.c_str(), std::strerror(errno));
        if (errno == EACCES)
            std::fprintf(stderr, "permissions: install the udev rule (see scripts/99-pimax-tobii.rules)\n");
        return -1;
    }
    // Detach a kernel driver if one grabbed the vendor interface, then claim it.
    usbdevfs_ioctl disconnect{};
    disconnect.ifno = 0;
    disconnect.ioctl_code = USBDEVFS_DISCONNECT;
    disconnect.data = nullptr;
    ioctl(fd, USBDEVFS_IOCTL, &disconnect);
    int iface = 0;
    if (claim && ioctl(fd, USBDEVFS_CLAIMINTERFACE, &iface) < 0) {
        std::fprintf(stderr, "claim interface 0: %s\n", std::strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

int bulk(int fd, uint8_t ep, void *data, unsigned len, unsigned timeoutMs) {
    usbdevfs_bulktransfer t{};
    t.ep = ep;
    t.len = len;
    t.timeout = timeoutMs;
    t.data = data;
    return ioctl(fd, USBDEVFS_BULK, &t);
}

void hexdump(const uint8_t *p, int n) {
    for (int i = 0; i < n; i += 16) {
        std::printf("  %04x: ", i);
        for (int j = 0; j < 16; ++j)
            if (i + j < n) std::printf("%02x ", p[i + j]);
            else std::printf("   ");
        std::printf(" |");
        for (int j = 0; j < 16 && i + j < n; ++j) {
            const uint8_t c = p[i + j];
            std::printf("%c", c >= 0x20 && c < 0x7f ? c : '.');
        }
        std::printf("|\n");
    }
}

// Vendor control transfers: 0x41 opens the TTP session, 0x42 closes it.
int ctrl(int fd, uint8_t request) {
    usbdevfs_ctrltransfer t{};
    t.bRequestType = 0x41;
    t.bRequest = request;
    t.wValue = 0;
    t.wIndex = 0;
    t.wLength = 0;
    t.timeout = 1000;
    t.data = nullptr;
    return ioctl(fd, USBDEVFS_CONTROL, &t);
}

// The gaze reply is a TLV stream. A prolog (type 5, size 4, tag 0x031f41) starts a point3d,
// followed by three type-4 Q42 values (int64 / 2^42).
struct Gaze { double v[3][3]; int groups; };

bool parseGaze(const uint8_t *p, int n, Gaze &out) {
    out.groups = 0;
    const uint8_t prolog[9] = {0x05, 0, 0, 0, 0x04, 0, 0x03, 0x1f, 0x41};
    for (int i = 0; i + 9 < n && out.groups < 3; ++i) {
        bool match = true;
        for (int k = 0; k < 9; ++k) if (p[i + k] != prolog[k]) { match = false; break; }
        if (!match) continue;
        int q = i + 9;
        bool ok = true;
        for (int c = 0; c < 3 && ok; ++c) {
            if (q + 13 > n || p[q] != 0x04) { ok = false; break; }
            int64_t raw = 0;
            for (int b = 0; b < 8; ++b) raw = (raw << 8) | p[q + 5 + b];
            out.v[out.groups][c] = static_cast<double>(raw) / static_cast<double>(1ull << 42);  // Q42 fixed point
            q += 13;
        }
        if (ok) ++out.groups;
        i = q - 1;
    }
    return out.groups > 0;
}

// Build one TTP request frame: envelope [0,0,0,0][len u32 LE] then the 24-byte TTP header
// [magic 0x51][seq][0][op][0][payload_len] followed by the payload.
size_t buildFrame(uint8_t *out, uint32_t seq, uint32_t op, const uint8_t *payload, size_t n) {
    const uint32_t inner = static_cast<uint32_t>(24 + n);
    out[0] = out[1] = out[2] = out[3] = 0;
    out[4] = inner; out[5] = inner >> 8; out[6] = inner >> 16; out[7] = inner >> 24;
    std::memset(out + 8, 0, 24);
    out[11] = 0x51;
    out[12] = seq >> 24; out[13] = seq >> 16; out[14] = seq >> 8; out[15] = seq;
    // Header layout: magic @8, seq @12, status/reserved @16, op @20, reserved @24, len @28.
    out[20] = op >> 24; out[21] = op >> 16; out[22] = op >> 8; out[23] = op;
    out[28] = n >> 24; out[29] = n >> 16; out[30] = n >> 8; out[31] = n;
    if (n) std::memcpy(out + 32, payload, n);
    return 32 + n;
}

// 20-byte subscribe payload; the stream id sits at bytes 9-10 (big endian).
size_t buildSubscribe(uint8_t *pay, uint16_t stream) {
    static const uint8_t tmpl[20] = {0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
                                     0x00, 0x17, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00};
    std::memcpy(pay, tmpl, 20);
    pay[9] = static_cast<uint8_t>(stream >> 8);
    pay[10] = static_cast<uint8_t>(stream);
    return 20;
}

// Append a point3d (prolog + three Q42 values) the way the platform runtime lays it out.
static size_t tlvPoint(uint8_t *p, double x, double y, double z) {
    static const uint8_t prolog[9] = {0x05, 0, 0, 0, 0x04, 0, 0x03, 0x1f, 0x41};
    std::memcpy(p, prolog, 9);
    size_t n = 9;
    const double v[3] = {x, y, z};
    for (int i = 0; i < 3; ++i) {
        p[n++] = 0x04; p[n++] = 0; p[n++] = 0; p[n++] = 0; p[n++] = 0x08;
        const int64_t raw = static_cast<int64_t>(v[i] * static_cast<double>(1ull << 42));  // Q42 fixed point
        for (int b = 0; b < 8; ++b) p[n + b] = static_cast<uint8_t>(raw >> (56 - b * 8));
        n += 8;
    }
    return n;
}

// Set the display area to a 1500x1000 mm panel centred on the origin, as the runtime does.
static size_t buildDisplayArea(uint8_t *pay) {
    size_t n = 0;
    pay[n++] = 0x00;
    pay[n++] = 0x00;
    n += tlvPoint(&pay[n], -750.0, 500.0, 0.0);   // top left
    n += tlvPoint(&pay[n], 750.0, 500.0, 0.0);    // top right
    n += tlvPoint(&pay[n], -750.0, -500.0, 0.0);  // bottom left
    static const uint8_t tag[9] = {0x05, 0, 0, 0, 0x04, 0x00, 0x01, 0x01, 0x00};
    std::memcpy(&pay[n], tag, 9); n += 9;
    static const uint8_t unit[9] = {0x02, 0, 0, 0, 0x04, 0x00, 0x00, 0x30, 0x39};
    std::memcpy(&pay[n], unit, 9); n += 9;
    return n;
}

// Try a list of stream ids and report any that produce a notification frame (magic 0x53).
// Send every operation the platform runtime knows about, with an empty payload, and show what
// comes back. The ack payload carries a status word, so unsupported operations stand out.
int cmdOps() {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    if (bulk(fd, kEpOut, const_cast<unsigned char *>(kHandshake0), sizeof kHandshake0, 2000) < 0) return 1;
    bulk(fd, kEpIn, buf, sizeof buf, 1000);
    static const uint32_t ops[] = {0x3f3, 0x406, 0x407, 0x408, 0x438, 0x439, 0x456, 0x4ba,
                                   0x4ce, 0x51e, 0x5be, 0x5dc, 0x5e6, 0x67c, 0x654, 0x6ae,
                                   0x708, 0x78a, 0x7e4, 0x852, 0x1388, 0x4c4, 0x5a0, 0x76c};
    uint32_t seq = 2;
    for (uint32_t op : ops) {
        uint8_t frame[64];
        const size_t len = buildFrame(frame, seq++, op, nullptr, 0);
        if (bulk(fd, kEpOut, frame, static_cast<unsigned>(len), 2000) < 0) break;
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 400);
        std::printf("op 0x%04x -> %3d bytes", op, n);
        if (n >= 32) {
            std::printf("  status[%02x %02x %02x %02x  %02x %02x %02x %02x]",
                        buf[24], buf[25], buf[26], buf[27], buf[28], buf[29], buf[30], buf[31]);
            for (int i = 32; i < n && i < 44; ++i) std::printf(" %02x", buf[i]);
        }
        std::printf("\n");
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

// Full ET5-style handshake, then subscribe to 0x500 and simply listen. No polling, so anything
// that arrives is a genuine notification from the sensor.
// Open the session and then send nothing. Anything that arrives is unsolicited, which would mean
// the 32-byte "acks" seen earlier were a periodic status stream rather than replies.
// Calibration, following the session captured from Pimax Play:
//   0x3f2 start -> 0x407 add point (once per fixation) -> 0x42e apply -> 0x44c retrieve -> 0x3fc stop
// Each 0x407 payload is a TLV stream: two zero bytes, then type-4/len-8 Q42 x, y, z, then a type-2
// u32. The points below are the ones Pimax's own app sent, in the order it sent them, so this
// reproduces their session rather than inventing one.
void appendTlv4(uint8_t *&p, double v) {
    const int64_t q = static_cast<int64_t>(v * 4398046511104.0);  // v * 2^42
    *p++ = 0x04; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 8;
    for (int b = 7; b >= 0; --b) *p++ = static_cast<uint8_t>((static_cast<uint64_t>(q) >> (8 * b)) & 0xFF);
}

// 2D form (op 0x406): normalized display coordinates, no plane needed.
size_t buildCalibPoint2D(uint8_t *pay, double x, double y, uint32_t eyeMask) {
    uint8_t *p = pay;
    *p++ = 0; *p++ = 0;
    appendTlv4(p, x); appendTlv4(p, y);
    *p++ = 0x02; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 4;
    *p++ = static_cast<uint8_t>(eyeMask >> 24); *p++ = static_cast<uint8_t>(eyeMask >> 16);
    *p++ = static_cast<uint8_t>(eyeMask >> 8); *p++ = static_cast<uint8_t>(eyeMask);
    return static_cast<size_t>(p - pay);
}

size_t buildCalibPoint(uint8_t *pay, double x, double y, double z, uint32_t tail) {
    uint8_t *p = pay;
    *p++ = 0; *p++ = 0;
    appendTlv4(p, x); appendTlv4(p, y); appendTlv4(p, z);
    *p++ = 0x02; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 4;
    *p++ = static_cast<uint8_t>(tail >> 24); *p++ = static_cast<uint8_t>(tail >> 16);
    *p++ = static_cast<uint8_t>(tail >> 8); *p++ = static_cast<uint8_t>(tail);
    return static_cast<size_t>(p - pay);
}

// While the device streams, the IN side must be drained or the OUT endpoint refuses transfers.
static int drainIn(int fd, unsigned windowMs, uint8_t *buf, unsigned cap) {
    int last = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(windowMs);
    while (std::chrono::steady_clock::now() < deadline) {
        const int n = bulk(fd, kEpIn, buf, cap, 20);
        if (n > 0) last = n;
    }
    return last;
}

// One request/response. Reply layout: bytes 16-19 read 1 on every reply and mean nothing, 24-27 is
// the result code, 28-31 the announced payload length. The gaze stream (magic 0x53) interleaves
// freely once a calibration starts, so replies are matched by magic 0x52 *and* the echoed op.
int calibOp(int fd, uint32_t &seq, uint32_t op, const uint8_t *pay, size_t n, const char *label,
            unsigned replyTimeoutMs = 1500) {
    static uint8_t buf[1 << 16];
    uint8_t frame[128];
    const size_t fl = buildFrame(frame, seq++, op, pay, n);
    drainIn(fd, 30, buf, sizeof buf);
    if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) {
        drainIn(fd, 200, buf, sizeof buf);   // a streaming device refuses writes until drained
        if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) {
            std::printf("  %-18s op 0x%03x SEND FAILED\n", label, op);
            std::fflush(stdout);
            return -1;
        }
    }
    int got = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(replyTimeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        const int r = bulk(fd, kEpIn, buf, sizeof buf, 120);
        if (getenv("PIMAX_CALIB_TRACE") && r >= 24) {
            const uint32_t e = (uint32_t(buf[20]) << 24) | (uint32_t(buf[21]) << 16) |
                               (uint32_t(buf[22]) << 8) | uint32_t(buf[23]);
            std::printf("      [trace] %d bytes magic %02x echo 0x%03x\n", r, buf[11], e);
        }
        if (r <= 0 || r < 32 || buf[11] != 0x52) continue;
        const uint32_t echo = (uint32_t(buf[20]) << 24) | (uint32_t(buf[21]) << 16) |
                              (uint32_t(buf[22]) << 8) | uint32_t(buf[23]);
        if (echo != op) continue;
        got = r;
        break;
    }
    if (got < 32) {
        std::printf("  %-18s op 0x%03x no response\n", label, op);
        std::fflush(stdout);
        return 0;
    }
    const uint32_t code = (uint32_t(buf[24]) << 24) | (uint32_t(buf[25]) << 16) |
                          (uint32_t(buf[26]) << 8) | uint32_t(buf[27]);
    const uint32_t len = (uint32_t(buf[28]) << 24) | (uint32_t(buf[29]) << 16) |
                         (uint32_t(buf[30]) << 8) | uint32_t(buf[31]);
    std::printf("  %-18s op 0x%03x -> %3d bytes  code 0x%08x%s", label, op, got, code,
                code == 0x20000500 ? "  (ok)" : "");
    if (len > 0) std::printf("  payload %u", len);
    std::printf("\n");
    std::fflush(stdout);
    return got;
}

// Fetch the stored calibration (0x44c) and save it. The reply header announces the length and the
// bytes follow as bare chunks, so this reassembles by length rather than by frame boundaries.
int cmdRetrieve(const std::string &path, bool initChain) {
    std::string dev;
    const int fd = openDevice(dev, true);
    if (fd < 0) return 1;
    static uint8_t buf[1 << 16];
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 1000);
    }
    uint32_t seq = 200;
    if (initChain) {
        static const uint32_t initOps[] = {0x640, 0x58c, 0x532, 0x546, 0x547,
                                           0x5d2, 0x686, 0x4b0, 0x596, 0x578, 0x672};
        for (uint32_t op : initOps) calibOp(fd, seq, op, nullptr, 0, "init", 600);
    }
    uint8_t frame[64];
    const size_t fl = buildFrame(frame, seq++, 0x44c, nullptr, 0);
    if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) {
        std::fprintf(stderr, "send failed\n");
        return 1;
    }
    static uint8_t blob[1 << 20];
    size_t blobLen = 0, announced = 0;
    bool found = false;
    auto headerDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!found && std::chrono::steady_clock::now() < headerDeadline) {
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 300);
        if (n < 32 || buf[11] != 0x52) continue;
        const uint32_t echo = (uint32_t(buf[20]) << 24) | (uint32_t(buf[21]) << 16) |
                              (uint32_t(buf[22]) << 8) | uint32_t(buf[23]);
        if (echo != 0x44c) continue;
        found = true;
        announced = (uint32_t(buf[28]) << 24) | (uint32_t(buf[29]) << 16) |
                    (uint32_t(buf[30]) << 8) | uint32_t(buf[31]);
        std::printf("0x44c reply: %d bytes, announces %u payload bytes\n", n, announced);
        const size_t take = std::min<size_t>(static_cast<size_t>(n) - 32, announced);
        std::memcpy(blob, buf + 32, take);
        blobLen = take;
    }
    auto chunkDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (found && blobLen < announced && std::chrono::steady_clock::now() < chunkDeadline) {
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 400);
        if (n <= 0) continue;
        if (n >= 12 && buf[11] == 0x53) continue;   // gaze notification
        const size_t take = std::min<size_t>(static_cast<size_t>(n), announced - blobLen);
        std::memcpy(blob + blobLen, buf, take);
        blobLen += take;
    }
    std::printf("reassembled %zu of %zu announced bytes\n", blobLen, announced);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    if (!found || blobLen == 0) return 1;
    FILE *f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot write %s: %s\n", path.c_str(), std::strerror(errno));
        return 1;
    }
    std::fwrite(blob, 1, blobLen, f);
    std::fclose(f);
    std::printf("saved %zu bytes to %s\n", blobLen, path.c_str());
    return 0;
}

// Ask the device for its expected stimulus points (0x460). Read-only.
// Does the device answer a state-changing op (0x5a0 set display area) after the gaze stream has been
// subscribed and unsubscribed? The driver's session always has that history and gets silence, while a
// session that only does the handshake plus the init chain gets 0x20000501 (invalid parameter).
int cmdSetDisplayTest(bool cycleStream, int variant = 2) {
    std::string dev;
    const int fd = openDevice(dev, true);
    if (fd < 0) return 1;
    static uint8_t buf[1 << 16];
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 1000);
    }
    uint32_t seq = 300;
    static const uint32_t initOps[] = {0x640, 0x58c, 0x532, 0x546, 0x547,
                                       0x5d2, 0x686, 0x4b0, 0x596, 0x578, 0x672};
    for (uint32_t op : initOps) calibOp(fd, seq, op, nullptr, 0, "init", 600);

    if (cycleStream) {
        uint8_t pay[32];
        size_t pn = buildVariant(pay, 1, 0x0505);
        calibOp(fd, seq, 0x4c4, pay, pn, "subscribe", 1200);
        // Drain whatever the subscription produced, then unsubscribe with the same 20-byte payload.
        drainIn(fd, 400, buf, sizeof buf);
        calibOp(fd, seq, 0x4ce, pay, pn, "unsubscribe", 1200);
        drainIn(fd, 400, buf, sizeof buf);
    }

    // set display area: 00 00, three point TLVs (tag 0x31f41 + 3 x Q42), tag 0x10100, u32 0x3039
    uint8_t pay[256];
    uint8_t *p = pay;
    *p++ = 0; *p++ = 0;
    auto tag = [&](uint32_t v) {
        *p++ = 0x05; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 4;
        *p++ = static_cast<uint8_t>(v >> 24); *p++ = static_cast<uint8_t>(v >> 16);
        *p++ = static_cast<uint8_t>(v >> 8); *p++ = static_cast<uint8_t>(v);
    };
    auto q42 = [&](double v) {
        const int64_t q = static_cast<int64_t>(v * 4398046511104.0);
        *p++ = 0x04; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 8;
        for (int b = 7; b >= 0; --b) *p++ = static_cast<uint8_t>((static_cast<uint64_t>(q) >> (8 * b)) & 0xFF);
    };
    auto point = [&](double x, double y, double z) { tag(0x31f41); q42(x); q42(y); q42(z); };
    const double ySign = (variant == 6) ? -1.0 : 1.0;
    point(-1000, 1000 * ySign, 2000);   // TL
    point(1000, 1000 * ySign, 2000);    // TR
    point(-1000, -1000 * ySign, 2000);  // BL
    if (variant == 5) point(1000, -1000 * ySign, 2000);   // BR as a fourth corner
    if (variant == 2 || variant == 4 || variant == 5 || variant == 6) {
        tag(0x10100);
    }
    if (variant != 2 && variant != 3) {
        *p++ = 0x02; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 4;
        *p++ = 0x00; *p++ = 0x00; *p++ = 0x30; *p++ = 0x39;
    }
    std::printf("variant %d:\n", variant);

    const size_t n = static_cast<size_t>(p - pay);
    std::printf("== set display area, %s stream cycle ==\n", cycleStream ? "WITH" : "without");
    calibOp(fd, seq, 0x5a0, pay, n, "set-area", 3000);
    calibOp(fd, seq, 0x596, nullptr, 0, "readback", 2000);

    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdCalibStimulus() {
    std::string dev;
    const int fd = openDevice(dev, true);
    if (fd < 0) return 1;
    static uint8_t buf[1 << 16];
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 1000);
    }
    uint32_t seq = 100;
    calibOp(fd, seq, 0x460, nullptr, 0, "stimulus", 2000);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdCalib(bool subscribe, bool dryRun, uint32_t addOp = 0x407, bool clearFirst = false) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    static uint8_t buf[1 << 16];
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 1000);
    }

    uint32_t seq = 64;
    // The same opening chain the runtime sends; several of these are queries whose answers the
    // device expects to have given before it will consider a calibration.
    static const uint32_t initOps[] = {0x640, 0x58c, 0x532, 0x546, 0x547,
                                       0x5d2, 0x686, 0x4b0, 0x596, 0x578, 0x672};
    for (uint32_t op : initOps) calibOp(fd, seq, op, nullptr, 0, "init", 600);

    if (subscribe) {
        uint8_t pay[32];
        const size_t pn = buildVariant(pay, 1, 0x0505);  // engine TLV encoding, wearable stream
        calibOp(fd, seq, 0x4c4, pay, pn, "subscribe", 800);
    }

    // x, y, z in the device's display units, in Pimax's own order: centre, then four corners.
    static const double points[][3] = {
        {0.0, 0.0, 2000.0},
        {-536.0, 536.0, 2000.0},
        {536.0, -536.0, 2000.0},
        {536.0, 536.0, 2000.0},
        {-536.0, -536.0, 2000.0},
    };

    if (dryRun) {
        std::printf("would send: 0x3f2, %zu x 0x407, 0x42e, 0x44c, 0x3fc\n",
                    sizeof points / sizeof points[0]);
        ctrl(fd, 0x42);
        return 0;
    }

    const bool twoD = (addOp == 0x406);
    if (clearFirst) calibOp(fd, seq, 0x424, nullptr, 0, "clear");
    calibOp(fd, seq, 0x3f2, nullptr, 0, "start");
    for (size_t i = 0; i < sizeof points / sizeof points[0]; ++i) {
        uint8_t pay[64];
        // 2D uses normalized display coordinates; the 3D form uses the mm points.
        const size_t pn = twoD
            ? buildCalibPoint2D(pay, 0.5 + points[i][0] / 2000.0, 0.5 + points[i][1] / 2000.0, 3)
            : buildCalibPoint(pay, points[i][0], points[i][1], points[i][2], 3);
        char label[32];
        std::snprintf(label, sizeof label, "point %zu", i);
        // Collecting is slow: the SDK call blocks up to 3 s while the device gathers samples, so the
        // reply legitimately arrives after a couple of seconds of gaze notifications.
        calibOp(fd, seq, addOp, pay, pn, label, 4500);
        // The device needs time to collect gaze at the point; the runtime dwells before moving on,
        // and the stream has to keep being read while it does.
        drainIn(fd, 600, buf, sizeof buf);
    }
    calibOp(fd, seq, 0x42e, nullptr, 0, "apply");
    calibOp(fd, seq, 0x44c, nullptr, 0, "retrieve", 3000);
    calibOp(fd, seq, 0x3fc, nullptr, 0, "stop");

    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdIdle(double seconds) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    std::printf("session open, staying silent for %.0f s\n", seconds);
    static uint8_t buf[1 << 16];
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned frames = 0;
    while (time(nullptr) < deadline) {
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 400);
        if (n < 12) continue;
        ++frames;
        if (frames <= 8) {
            std::printf("unsolicited %d bytes:", n);
            for (int i = 0; i < n && i < 40; ++i) std::printf(" %02x", buf[i]);
            std::printf("\n");
        }
    }
    std::printf("idle done: %u unsolicited frames\n", frames);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdWatch(double seconds) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 1000);
        std::printf("handshake %d -> %d bytes\n", i, n);
    }
    {
        uint8_t pay[256];
        const size_t pn = buildDisplayArea(pay);
        uint8_t frame[512];
        const size_t flen = buildFrame(frame, 100, 0x5a0, pay, pn);
        const int s1 = bulk(fd, kEpOut, frame, static_cast<unsigned>(flen), 2000);
        int n = bulk(fd, kEpIn, buf, sizeof buf, 800);
        std::printf("set display area (%zu bytes, sent %d) -> %d bytes\n", pn, s1, n);
        // re-subscribe after the area is known
        uint8_t spay[20];
        const size_t sn = buildSubscribe(spay, 0x500);
        const size_t slen = buildFrame(frame, 101, 0x4c4, spay, sn);
        bulk(fd, kEpOut, frame, static_cast<unsigned>(slen), 2000);
        n = bulk(fd, kEpIn, buf, sizeof buf, 800);
        std::printf("resubscribe -> %d bytes\n", n);
    }
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned frames = 0, notif = 0;
    while (time(nullptr) < deadline) {
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 500);
        if (n < 12) continue;
        ++frames;
        const bool isNotif = buf[11] == 0x53;
        if (isNotif) ++notif;
        if (frames <= 10 || isNotif) {
            std::printf("%s %d bytes:", isNotif ? "NOTIFY" : "frame", n);
            for (int i = 8; i < n && i < 40; ++i) std::printf(" %02x", buf[i]);
            std::printf("\n");
        }
    }
    std::printf("watch done: %u frames, %u notifications\n", frames, notif);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdSweep() {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    if (bulk(fd, kEpOut, const_cast<unsigned char *>(kHandshake0), sizeof kHandshake0, 2000) < 0) {
        std::fprintf(stderr, "hello failed\n");
        return 1;
    }
    const int helloReply = bulk(fd, kEpIn, buf, sizeof buf, 1000);
    std::printf("hello -> %d bytes\n", helloReply);

    std::vector<uint16_t> ids;
    for (uint16_t id = 0x100; id <= 0x7f0; id += 0x10) ids.push_back(id);
    for (uint16_t id = 1; id <= 0x40; ++id) ids.push_back(id);

    uint32_t seq = 2;
    unsigned notified = 0, acks = 0;
    for (uint16_t id : ids) {
        uint8_t pay[20];
        size_t n = buildSubscribe(pay, id);
        uint8_t frame[64];
        const size_t len = buildFrame(frame, seq++, 0x4c4, pay, n);
        if (bulk(fd, kEpOut, frame, static_cast<unsigned>(len), 2000) < 0) break;
        const int a = bulk(fd, kEpIn, buf, sizeof buf, 300);
        if (a >= 32) ++acks;
        // notifications (magic 0x53 at bytes 8-11) may follow
        for (;;) {
            const int k = bulk(fd, kEpIn, buf, sizeof buf, 120);
            if (k < 32) break;
            if (buf[11] == 0x53) {
                uint16_t got = (uint16_t)((buf[12] << 8) | buf[13]);
                std::printf("  NOTIFICATION for stream 0x%04x (sub 0x%04x): %d bytes\n", got, id, k);
                ++notified;
            } else {
                break;
            }
        }
    }
    std::printf("sweep done: %zu ids, %u acks, %u notifications\n", ids.size(), acks, notified);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

// Send the hello frame on an arbitrary OUT endpoint and report any reply. The device exposes two.
int cmdHelloEp(uint8_t ep, double seconds) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const int sent = bulk(fd, ep, const_cast<unsigned char *>(kHandshake0), sizeof kHandshake0, 2000);
    std::printf("hello on EP 0x%02x -> %d\n", ep, sent);
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned frames = 0;
    while (time(nullptr) < deadline) {
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 400);
        if (n < 12) continue;
        ++frames;
        std::printf("  reply %d bytes:", n);
        for (int i = 8; i < n && i < 48; ++i) std::printf(" %02x", buf[i]);
        std::printf("\n");
    }
    std::printf("done: %u frames\n", frames);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdSession(double seconds) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) {
        std::fprintf(stderr, "session open: %s\n", std::strerror(errno));
        return 1;
    }
    static uint8_t buf[1 << 16];
    struct Frame { const unsigned char *p; unsigned len; };
    const Frame hs[4] = {{kHandshake0, sizeof kHandshake0}, {kHandshake1, sizeof kHandshake1},
                         {kHandshake2, sizeof kHandshake2}, {kHandshake3, sizeof kHandshake3}};
    for (const Frame &f : hs) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(f.p), f.len, 2000) < 0) {
            std::fprintf(stderr, "handshake send: %s\n", std::strerror(errno));
            return 1;
        }
        bulk(fd, kEpIn, buf, sizeof buf, 1000);
    }
    std::printf("handshake sent, polling for %.0f s\n", seconds);
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned polls = 0, frames = 0, withEyes = 0;
    uint32_t seq = 5;
    while (time(nullptr) < deadline) {
        uint8_t poll[sizeof kPoll];
        std::memcpy(poll, kPoll, sizeof kPoll);
        poll[12] = static_cast<uint8_t>(seq >> 24); poll[13] = static_cast<uint8_t>(seq >> 16);
        poll[14] = static_cast<uint8_t>(seq >> 8);  poll[15] = static_cast<uint8_t>(seq);
        ++seq;
        ++polls;
        if (bulk(fd, kEpOut, poll, sizeof poll, 2000) < 0) {
            std::fprintf(stderr, "poll send: %s\n", std::strerror(errno));
            break;
        }
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 1000);
        if (n < 40) continue;
        ++frames;
        Gaze g{};
        if (!parseGaze(buf + 32, n - 32, g)) continue;
        bool nonzero = false;
        for (int a = 0; a < g.groups; ++a)
            for (int c = 0; c < 3; ++c) if (std::fabs(g.v[a][c]) > 1e-9) nonzero = true;
        if (nonzero) ++withEyes;
        if (frames <= 12 || frames % 100 == 0) {
            std::printf("frame %u:", frames);
            for (int a = 0; a < g.groups; ++a)
                std::printf("  [%8.4f %8.4f %8.4f]", g.v[a][0], g.v[a][1], g.v[a][2]);
            std::printf("\n");
        }
        usleep(10000);  // 100 Hz
    }
    std::printf("done: %u polls, %u replies, %u with non-zero values\n", polls, frames, withEyes);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdListen(double seconds) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    std::printf("listening on %s (EP 0x%02x) for %.0f s\n", path.c_str(), kEpIn, seconds);
    static uint8_t buf[1 << 16];
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned frames = 0, bytes = 0;
    while (time(nullptr) < deadline) {
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 1000);
        if (n < 0) {
            if (errno == ETIMEDOUT || errno == EAGAIN) continue;
            std::fprintf(stderr, "bulk in: %s\n", std::strerror(errno));
            break;
        }
        if (n == 0) continue;
        ++frames;
        bytes += static_cast<unsigned>(n);
        if (frames <= 8) {
            std::printf("frame %u: %d bytes\n", frames, n);
            hexdump(buf, n < 256 ? n : 256);
        }
    }
    std::printf("done: %u frames, %u bytes\n", frames, bytes);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdSend(const std::string &hex) {
    std::string clean;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        if (hex[i] == ' ') { --i; continue; }
        clean.push_back(static_cast<char>(std::strtol(hex.substr(i, 2).c_str(), nullptr, 16)));
    }
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    const int sent = bulk(fd, kEpOut, clean.data(), static_cast<unsigned>(clean.size()), 2000);
    std::printf("sent %zu bytes on EP 0x%02x -> %d\n", clean.size(), kEpOut, sent);
    static uint8_t buf[1 << 16];
    const int n = bulk(fd, kEpIn, buf, sizeof buf, 1500);
    if (n > 0) {
        std::printf("reply %d bytes\n", n);
        hexdump(buf, n < 256 ? n : 256);
    } else {
        std::printf("no reply (%s)\n", std::strerror(errno));
    }
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

}  // namespace

// Subscribe to an explicit list of wire stream ids and dump everything that arrives.
// Build one of several plausible subscribe payloads for a wire stream id. The reference's 20-byte
// template was captured from an ET5; this sensor may expect a different shape, so try them all.
size_t buildVariant(uint8_t *pay, int variant, uint16_t id) {
    const uint8_t hi = static_cast<uint8_t>(id >> 8), lo = static_cast<uint8_t>(id);
    switch (variant) {
        case 0: return buildSubscribe(pay, id);                       // ET5 template, id at 9-10
        case 1: {                                                     // TLV u32, big endian
            // Exactly what the engine's writer emits: byte type=2, u32 size=4, u32 value BE.
            const uint8_t v[] = {0x02, 0, 0, 0, 0x04,
                                 static_cast<uint8_t>(id >> 24), static_cast<uint8_t>(id >> 16), hi, lo};
            std::memcpy(pay, v, 9); return 9;
        }
        case 2: {                                                     // TLV u32 + trailing zero tag
            const uint8_t v[] = {0x02, 0, 0, 0, 0x04, hi, lo, 0, 0, 0x04, 0, 0, 0, 0};
            std::memcpy(pay, v, 14); return 14;
        }
        case 3: {                                                     // raw big-endian u32
            pay[0] = 0; pay[1] = 0; pay[2] = hi; pay[3] = lo; return 4;
        }
        case 4: {                                                     // ET5 template, id at 8-11
            const uint8_t v[20] = {0, 0, 2, 0, 0, 0, 4, 0, 0, hi, lo, 0x17, 0, 0, 0, 4, 0, 0, 0, 0};
            std::memcpy(pay, v, 20); return 20;
        }
        default: {                                                    // ET5 template, id at 6-9
            const uint8_t v[20] = {0, 0, 2, 0, hi, lo, 0, 0, 0, 0, 0x17, 0, 0, 0, 4, 0, 0, 0, 0, 0};
            std::memcpy(pay, v, 20); return 20;
        }
    }
}

// Sweep payload variants against each stream id, listening after each attempt.
// One comprehensive pass: hello, then a protocol mode via op 0x3f3 (1/2/3), then subscribe to each
// candidate stream id in two payload shapes, listening briefly after each. Covers the remaining
// space in a single wearing session.
// Property get (op 0xc08): payload is the property id as a TLV u32. Read-only.
// Try the candidate "start stream" operations after subscribing: 0x51e and 0xc58 both take a
// single u32, which in the engine is the stream id.
// tracker_usb_ttp_t::get_configuration_key (op 0x51e) takes a u32 key and returns a large blob.
// Configuration keys are addressed by *name*, encoded as TLV type 0x14:
// [type=0x14][size = strlen+5][count = strlen+1][bytes...]
// Encode a TLV string exactly as the engine does: type 0x14, size = len+4, count = len+1, body + NUL.
static size_t tlvString(uint8_t *p, const std::string &sv) {
    const size_t n = sv.size();
    size_t k = 0;
    p[k++] = 0x14;
    const uint32_t size = static_cast<uint32_t>(n + 4);
    p[k++] = size >> 24; p[k++] = size >> 16; p[k++] = size >> 8; p[k++] = size;
    const uint32_t count = static_cast<uint32_t>(n + 1);
    p[k++] = count >> 24; p[k++] = count >> 16; p[k++] = count >> 8; p[k++] = count;
    std::memcpy(p + k, sv.data(), n);
    k += n;
    p[k++] = 0x00;
    return k;
}

// Property get is op 0xc08 addressed by *name* (string TLV), not by numeric id.
// Gaze output frequency: 0x64a returns a u32, 0x65e sets it (payload: TLV u32).
// The device can enumerate its own streams: 0x4b0 (no payload) lists stream types,
// 0x4ba (u32 payload) lists the columns of one type. This removes all guessing.
// Send one frame and wait for the reply carrying its sequence number, reassembling multi-transfer
// frames. The engine does the same (send_and_retrieve_response) because replies can be overtaken by
// notifications or delayed handshake responses.
static int xfer(std::string &pathOut, uint8_t *out, int outCap, const uint8_t *frame, size_t flen,
                uint32_t seq, int fd, unsigned char *rx, int rxCap) {
    (void)pathOut; (void)out; (void)outCap;
    if (bulk(fd, kEpOut, const_cast<uint8_t *>(frame), static_cast<unsigned>(flen), 2000) < 0)
        return -1;
    static uint8_t acc[1 << 20];
    const time_t deadline = time(nullptr) + 2;
    while (time(nullptr) < deadline) {
        int n = bulk(fd, kEpIn, rx, rxCap, 300);
        if (n < 32) continue;
        uint32_t need = rx[4] | (rx[5] << 8) | (rx[6] << 16) | (static_cast<uint32_t>(rx[7]) << 24);
        int total = n;
        if (need > static_cast<uint32_t>(n) && need <= sizeof acc) {
            std::memcpy(acc, rx, n);
            while (static_cast<uint32_t>(total) < need) {
                const int m = bulk(fd, kEpIn, acc + total, static_cast<unsigned>(need - total), 300);
                if (m <= 0) break;
                total += m;
            }
            if (static_cast<uint32_t>(total) < need) continue;
            std::memcpy(rx, acc, total);
            n = total;
        }
        const uint32_t gotSeq = (rx[12] << 24) | (rx[13] << 16) | (rx[14] << 8) | rx[15];
        if (gotSeq == seq) return n;
    }
    return -2;
}

// Generic op runner: raw <op> [u32] [seconds]. Prints the reply header fields and payload.
int cmdRaw(uint32_t op, int hasVal, uint32_t val, double listen) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[512];
    uint8_t pay[64];
    size_t pn = 0;
    if (hasVal) {
        pay[0] = 0x02; pay[1] = 0; pay[2] = 0; pay[3] = 0; pay[4] = 0x04;
        pay[5] = val >> 24; pay[6] = val >> 16; pay[7] = val >> 8; pay[8] = val;
        pn = 9;
    }
    const size_t fl = buildFrame(frame, 1600, op, hasVal ? pay : nullptr, pn);
    std::string dummy;
    const int r = xfer(dummy, nullptr, 0, frame, fl, 1600, fd, buf, sizeof buf);
    if (r >= 32) {
        const uint32_t status = (buf[16] << 24) | (buf[17] << 16) | (buf[18] << 8) | buf[19];
        const uint32_t opEcho = (buf[20] << 24) | (buf[21] << 16) | (buf[22] << 8) | buf[23];
        const uint32_t reserved = (buf[24] << 24) | (buf[25] << 16) | (buf[26] << 8) | buf[27];
        const uint32_t len = (buf[28] << 24) | (buf[29] << 16) | (buf[30] << 8) | buf[31];
        std::printf("op 0x%03x status=0x%08x echo=0x%03x reserved=0x%08x len=%u total=%d\n",
                    op, status, opEcho, reserved, len, r);
        for (int i = 32; i < r && i < 32 + 96; ++i) std::printf("%02x ", buf[i]);
        if (r > 32) std::printf("\n");
    } else {
        std::printf("op 0x%03x -> %d bytes\n", op, r);
    }
    if (listen > 0) {
        const time_t deadline = time(nullptr) + static_cast<time_t>(listen);
        unsigned got = 0;
        while (time(nullptr) < deadline) {
            const int n = bulk(fd, kEpIn, buf, sizeof buf, 300);
            if (n < 12) continue;
            ++got;
            if (got <= 4) {
                std::printf("  frame %d:", n);
                for (int i = 8; i < n && i < 40; ++i) std::printf(" %02x", buf[i]);
                std::printf("\n");
            }
        }
        std::printf("  follow-up frames: %u\n", got);
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

// Subscribe variants: try the single-u32, single-element array, and index forms.
// Send an op whose payload is a single TLV string (type 0x14).
// Read the display area with 0x596, then send that exact payload back with 0x5a0 and report the
// status. Isolates whether the setter rejects our format or our values.
// After subscribing, poll vendor control-IN requests. Some Tobii transports deliver notifications
// this way rather than over bulk (the engine logs a "ctrl1 timestamp method").
// Replay the exact session sequence captured from Pimax Play on Windows:
//   hello, then 0x640 0x58c 0x532 0x546 0x547 0x5d2 0x686 0x4b0 0x596 0x578 0x672,
//   then subscribe (0x4c4) with the 20-byte template carrying the stream id.
// Subscribe, count frames, send a candidate "stop" frame, count again. Tells us which form the
// device honours without guessing.
int cmdStopTest(const char *kind) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    std::string dummy;
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        (void)hs; // hello comes from the captured sequence below
    }
    if (bulk(fd, kEpOut, const_cast<unsigned char *>(kHandshake0), sizeof kHandshake0, 2000) < 0) return 1;
    bulk(fd, kEpIn, buf, sizeof buf, 800);
    static const uint32_t initOps[] = {0x640, 0x58c, 0x532, 0x546, 0x547, 0x5d2, 0x686, 0x4b0, 0x596, 0x578, 0x672};
    uint32_t seq = 2;
    uint8_t frame[512];
    for (uint32_t op : initOps) {
        const size_t fl = buildFrame(frame, seq, op, nullptr, 0);
        xfer(dummy, nullptr, 0, frame, fl, seq, fd, buf, sizeof buf);
        ++seq;
    }
    uint8_t pay[20];
    size_t pn = buildSubscribe(pay, 0x509);
    size_t fl = buildFrame(frame, seq++, 0x4c4, pay, pn);
    xfer(dummy, nullptr, 0, frame, fl, seq - 1, fd, buf, sizeof buf);

    auto count = [&](double secs) {
        unsigned n = 0;
        const time_t end = time(nullptr) + static_cast<time_t>(secs);
        while (time(nullptr) < end) {
            const int r = bulk(fd, kEpIn, buf, sizeof buf, 250);
            if (r >= 12) ++n;
        }
        return n;
    };
    const unsigned before = count(3.0);
    std::printf("frames before stop: %u\n", before);

    const char *k = kind ? kind : "short";
    if (!strcmp(k, "short")) {                 // capture form: 2 header bytes + u32 TLV
        const uint8_t p11[11] = {0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x05, 0x09, 0x00};
        fl = buildFrame(frame, seq++, 0x4ce, p11, 11);
    } else if (!strcmp(k, "long")) {           // same template as subscribe
        pn = buildSubscribe(pay, 0x509);
        fl = buildFrame(frame, seq++, 0x4ce, pay, pn);
    } else if (!strcmp(k, "505")) {
        pn = buildSubscribe(pay, 0x505);
        fl = buildFrame(frame, seq++, 0x4ce, pay, pn);
    } else {
        const uint8_t p11[11] = {0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x05, 0x05, 0x00};
        fl = buildFrame(frame, seq++, 0x4ce, p11, 11);
    }
    xfer(dummy, nullptr, 0, frame, fl, seq - 1, fd, buf, sizeof buf);
    const unsigned after = count(4.0);
    std::printf("kind '%s': frames after stop: %u\n", k, after);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdWinSession(double seconds, uint16_t stream, const char *dumpPath = nullptr) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    std::string dummy;
    // hello, verbatim from the Windows capture (sequence 1)
    if (bulk(fd, kEpOut, const_cast<unsigned char *>(kHandshake0), sizeof kHandshake0, 2000) < 0)
        return 1;
    bulk(fd, kEpIn, buf, sizeof buf, 1000);
    static const uint32_t initOps[] = {0x640, 0x58c, 0x532, 0x546, 0x547, 0x5d2,
                                       0x686, 0x4b0, 0x596, 0x578, 0x672};
    uint32_t seq = 2;
    uint8_t frame[600];
    for (uint32_t op : initOps) {
        const size_t fl = buildFrame(frame, seq, op, nullptr, 0);
        const int r = xfer(dummy, nullptr, 0, frame, fl, seq, fd, buf, sizeof buf);
        std::printf("  op 0x%03x -> %d bytes\n", op, r);
        ++seq;
    }
    uint8_t pay[20];
    const size_t pn = buildSubscribe(pay, stream);
    const size_t fl = buildFrame(frame, seq, 0x4c4, pay, pn);
    const int r = xfer(dummy, nullptr, 0, frame, fl, seq, fd, buf, sizeof buf);
    std::printf("  subscribe 0x%04x -> %d bytes\n", stream, r);
    std::fflush(stdout);
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned frames = 0, bySize1242 = 0, notif = 0;
    FILE *dump = dumpPath ? std::fopen(dumpPath, "wb") : nullptr;
    static uint8_t acc[1 << 20];
    while (time(nullptr) < deadline) {
        int n = bulk(fd, kEpIn, buf, sizeof buf, 300);
        if (n < 12) continue;
        uint32_t need = buf[4] | (buf[5] << 8) | (buf[6] << 16) | (static_cast<uint32_t>(buf[7]) << 24);
        int total = n;
        if (need > static_cast<uint32_t>(n) && need <= sizeof acc) {
            std::memcpy(acc, buf, n);
            while (static_cast<uint32_t>(total) < need) {
                const int m = bulk(fd, kEpIn, acc + total, static_cast<unsigned>(need - total), 300);
                if (m <= 0) break;
                total += m;
            }
            if (static_cast<uint32_t>(total) < need) continue;
            std::memcpy(buf, acc, total);
            n = total;
        }
        ++frames;
        if (n == 1242) {
            ++bySize1242;
            if (dump) std::fwrite(buf + 32, 1, static_cast<size_t>(n - 32), dump);
        }
        if (n >= 12 && buf[11] == 0x53) ++notif;
        if (frames <= 6) {
            std::printf("  data frame %d bytes (magic %02x):", n, buf[11]);
            for (int i = 8; i < n && i < 48; ++i) std::printf(" %02x", buf[i]);
            std::printf("\n");
            std::fflush(stdout);
        }
    }
    std::printf("RESULT: %u frames, %u of 1242 bytes, %u notifications\n", frames, bySize1242, notif);
    if (dump) std::fclose(dump);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdCtrlPoll(double seconds) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[64];
    uint8_t pay[20];
    const size_t pn = buildSubscribe(pay, 0x509);
    const size_t fl = buildFrame(frame, 2000, 0x4c4, pay, pn);
    bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
    bulk(fd, kEpIn, buf, sizeof buf, 500);
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned hits = 0;
    for (int req = 1; req <= 8; ++req) {
        usbdevfs_ctrltransfer t{};
        t.bRequestType = 0xC0;      // vendor, device-to-host
        t.bRequest = static_cast<uint8_t>(req);
        t.wValue = 0; t.wIndex = 0; t.wLength = 64; t.timeout = 800; t.data = buf;
        const int r = ioctl(fd, USBDEVFS_CONTROL, &t);
        std::printf("ctrl-in bRequest %d -> %d", req, r);
        if (r > 0) {
            ++hits;
            std::printf(":");
            for (int i = 0; i < r && i < 32; ++i) std::printf(" %02x", buf[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    std::printf("ctrl poll finished (%u responses)\n", hits);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdSetDispEcho() {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    static uint8_t payload[1024];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[1200];
    std::string dummy;
    size_t fl = buildFrame(frame, 1900, 0x596, nullptr, 0);
    int r = xfer(dummy, nullptr, 0, frame, fl, 1900, fd, buf, sizeof buf);
    if (r < 32) { std::printf("get display area failed\n"); return 1; }
    const uint32_t len = (buf[28] << 24) | (buf[29] << 16) | (buf[30] << 8) | buf[31];
    std::memcpy(payload, buf + 32, len);
    std::printf("read %u-byte display area; echoing it back with 0x5a0\n", len);
    fl = buildFrame(frame, 1901, 0x5a0, payload, len);
    r = xfer(dummy, nullptr, 0, frame, fl, 1901, fd, buf, sizeof buf);
    if (r >= 32) {
        const uint32_t reserved = (buf[24] << 24) | (buf[25] << 16) | (buf[26] << 8) | buf[27];
        std::printf("set display area (echoed) -> reserved=0x%08x\n", reserved);
    } else {
        std::printf("set display area -> no reply\n");
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdRawStr(uint32_t op, const std::string &nm, double listen) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[512];
    uint8_t pay[256];
    const size_t pn = tlvString(pay, nm);
    const size_t fl = buildFrame(frame, 1800, op, pay, pn);
    std::string dummy;
    int r = xfer(dummy, nullptr, 0, frame, fl, 1800, fd, buf, sizeof buf);
    if (r >= 32) {
        const uint32_t reserved = (buf[24] << 24) | (buf[25] << 16) | (buf[26] << 8) | buf[27];
        const uint32_t len = (buf[28] << 24) | (buf[29] << 16) | (buf[30] << 8) | buf[31];
        std::printf("op 0x%03x str '%s' -> reserved=0x%08x len=%u total=%d\n", op, nm.c_str(), reserved, len, r);
        if (r > 32) {
            for (int i = 32; i < r && i < 128; ++i) std::printf("%02x ", buf[i]);
            std::printf("\n");
        }
    } else {
        std::printf("op 0x%03x str '%s' -> no reply\n", op, nm.c_str());
    }
    if (listen > 0) {
        const time_t deadline = time(nullptr) + static_cast<time_t>(listen);
        unsigned got = 0;
        while (time(nullptr) < deadline) {
            const int n = bulk(fd, kEpIn, buf, sizeof buf, 300);
            if (n < 12) continue;
            ++got;
            if (got <= 3) {
                std::printf("  frame %d:", n);
                for (int i = 8; i < n && i < 44; ++i) std::printf(" %02x", buf[i]);
                std::printf("\n");
            }
        }
        std::printf("  frames after: %u\n", got);
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdSubVar(uint32_t op, int kind, uint32_t val) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[128];
    uint8_t pay[32];
    size_t pn = 0;
    auto be = [](uint8_t *d, uint32_t v) { d[0]=v>>24; d[1]=v>>16; d[2]=v>>8; d[3]=v; };
    if (kind == 0) {                      // one u32 TLV
        pay[0]=0x02; be(pay+1,4); be(pay+5,val); pn=9;
    } else if (kind == 1) {               // one-element u32 array (type 0x17)
        pay[0]=0x17; be(pay+1,8); be(pay+5,1); be(pay+9,val); pn=13;
    } else if (kind == 2) {               // two u32 TLVs
        pay[0]=0x02; be(pay+1,4); be(pay+5,val); pay[9]=0x02; be(pay+10,4); be(pay+14,0); pn=18;
    } else if (kind == 3) {               // empty array only
        pay[0]=0x17; be(pay+1,4); be(pay+5,0); pn=9;
    } else {                              // u32 TLV followed by an empty array TLV (what the
        pay[0]=0x02; be(pay+1,4); be(pay+5,val);   // engine's builders actually emit)
        pay[9]=0x17; be(pay+10,4); be(pay+14,0); pn=18;
    }
    const size_t fl = buildFrame(frame, 1700, op, pay, pn);
    std::string dummy;
    const int r = xfer(dummy, nullptr, 0, frame, fl, 1700, fd, buf, sizeof buf);
    if (r >= 32) {
        const uint32_t reserved = (buf[24] << 24) | (buf[25] << 16) | (buf[26] << 8) | buf[27];
        const uint32_t len = (buf[28] << 24) | (buf[29] << 16) | (buf[30] << 8) | buf[31];
        std::printf("op 0x%03x kind %d val 0x%x -> reserved=0x%08x len=%u\n", op, kind, val, reserved, len);
    } else {
        std::printf("op 0x%03x kind %d val 0x%x -> no reply (%d)\n", op, kind, val, r);
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdStreams(int type) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[256];
    uint32_t seq = 1400;
    size_t fl = buildFrame(frame, seq++, 0x4b0, nullptr, 0);
    bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
    int r = bulk(fd, kEpIn, buf, sizeof buf, 1200);
    std::printf("enumerate stream types (0x4b0) -> %d bytes\n", r);
    if (r > 0) {
        for (int i = 0; i < r; i += 16) {
            std::printf("  %04x:", i);
            for (int j = 0; j < 16 && i + j < r; ++j) std::printf(" %02x", buf[i + j]);
            std::printf("\n");
        }
    }
    if (type >= 0) {
        const uint8_t pay[9] = {0x02, 0, 0, 0, 0x04, 0, 0, static_cast<uint8_t>(type >> 8),
                                static_cast<uint8_t>(type)};
        fl = buildFrame(frame, seq++, 0x4ba, pay, 9);
        bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
        r = bulk(fd, kEpIn, buf, sizeof buf, 1200);
        std::printf("columns for type 0x%x (0x4ba) -> %d bytes\n", type, r);
        for (int i = 0; i < r; i += 16) {
            std::printf("  %04x:", i);
            for (int j = 0; j < 16 && i + j < r; ++j) std::printf(" %02x", buf[i + j]);
            std::printf("\n");
        }
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdFreq(int setHz) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[128];
    uint32_t seq = 1200;
    size_t fl = buildFrame(frame, seq++, 0x64a, nullptr, 0);
    bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
    int r = bulk(fd, kEpIn, buf, sizeof buf, 900);
    std::printf("get_output_frequency (0x64a) -> %d bytes:", r);
    for (int i = 0; i < r && i < 80; ++i) std::printf(" %02x", buf[i]);
    std::printf("\n");

    if (setHz > 0) {
        const uint32_t hz = static_cast<uint32_t>(setHz);
        const uint8_t pay[9] = {0x02, 0, 0, 0, 0x04, static_cast<uint8_t>(hz >> 24),
                                static_cast<uint8_t>(hz >> 16), static_cast<uint8_t>(hz >> 8),
                                static_cast<uint8_t>(hz)};
        fl = buildFrame(frame, seq++, 0x65e, pay, 9);
        bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
        r = bulk(fd, kEpIn, buf, sizeof buf, 900);
        std::printf("set_output_frequency (0x65e) = %d -> %d bytes:", setHz, r);
        for (int i = 0; i < r && i < 48; ++i) std::printf(" %02x", buf[i]);
        std::printf("\n");
        fl = buildFrame(frame, seq++, 0x64a, nullptr, 0);
        bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
        r = bulk(fd, kEpIn, buf, sizeof buf, 900);
        std::printf("re-get (0x64a) -> %d bytes:", r);
        for (int i = 0; i < r && i < 80; ++i) std::printf(" %02x", buf[i]);
        std::printf("\n");
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdPropName(const std::vector<std::string> &names) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[512];
    uint32_t seq = 1000;
    for (const std::string &nm : names) {
        uint8_t pay[300];
        const size_t pn = tlvString(pay, nm);
        const size_t fl = buildFrame(frame, seq++, 0xc08, pay, pn);
        if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) break;
        const int r = bulk(fd, kEpIn, buf, sizeof buf, 900);
        std::printf("prop '%s' -> %d bytes", nm.c_str(), r);
        if (r > 32) {
            std::printf("  payload:");
            for (int i = 24; i < r && i < 72; ++i) std::printf(" %02x", buf[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdCfgKeyName(const std::vector<std::string> &keys) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[512];
    uint32_t seq = 900;
    for (const std::string &key : keys) {
        uint8_t pay[256];
        const size_t n = key.size();
        size_t k = 0;
        pay[k++] = 0x14;
        const uint32_t size = static_cast<uint32_t>(n + 4);      // len + 4, per the engine writer
        pay[k++] = size >> 24; pay[k++] = size >> 16; pay[k++] = size >> 8; pay[k++] = size;
        const uint32_t count = static_cast<uint32_t>(n + 1);     // includes the terminator
        pay[k++] = count >> 24; pay[k++] = count >> 16; pay[k++] = count >> 8; pay[k++] = count;
        std::memcpy(pay + k, key.data(), n);
        k += n;
        pay[k++] = 0x00;                                         // the writer emits the NUL too
        const size_t fl = buildFrame(frame, seq++, 0x51e, pay, k);
        if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) break;
        const int r = bulk(fd, kEpIn, buf, sizeof buf, 900);
        std::printf("key '%s' -> %d bytes", key.c_str(), r);
        if (r > 32) {
            std::printf("  payload:");
            for (int i = 32; i < r && i < 80; ++i) std::printf(" %02x", buf[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdCfgKey(int first, int last) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[64];
    uint32_t seq = 700;
    for (int key = first; key <= last; ++key) {
        const uint8_t pay[9] = {0x02, 0, 0, 0, 0x04, static_cast<uint8_t>(key >> 24),
                                static_cast<uint8_t>(key >> 16), static_cast<uint8_t>(key >> 8),
                                static_cast<uint8_t>(key)};
        const size_t fl = buildFrame(frame, seq++, 0x51e, pay, 9);
        if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) break;
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 900);
        std::printf("key %3d -> %4d bytes", key, n);
        if (n > 32) {
            std::printf("  payload:");
            for (int i = 32; i < n && i < 72; ++i) std::printf(" %02x", buf[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdTryStart(double per) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[128];
    uint32_t seq = 800;
    const uint16_t ids[6] = {0x505, 0x509, 0x50b, 0x511, 0x50a, 0x500};
    const uint32_t starts[3] = {0x51e, 0xc58, 0xbfe};
    unsigned wins = 0;
    for (uint32_t stop : starts) {
        for (uint16_t id : ids) {
            uint8_t pay[9] = {0x02, 0, 0, 0, 0x04, 0, static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id), 0};
            uint8_t sf[64];
            size_t fl = buildFrame(sf, seq++, 0x4c4, pay, 9);
            bulk(fd, kEpOut, sf, static_cast<unsigned>(fl), 2000);
            bulk(fd, kEpIn, buf, sizeof buf, 400);
            fl = buildFrame(frame, seq++, stop, pay, 9);
            bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
            bulk(fd, kEpIn, buf, sizeof buf, 400);
            const time_t deadline = time(nullptr) + static_cast<time_t>(per);
            unsigned got = 0;
            while (time(nullptr) < deadline) {
                const int n = bulk(fd, kEpIn, buf, sizeof buf, 200);
                if (n < 12) continue;
                ++got;
                if (got <= 2) {
                    std::printf("    op 0x%03x id 0x%04x frame %d:", stop, id, n);
                    for (int k = 8; k < n && k < 32; ++k) std::printf(" %02x", buf[k]);
                    std::printf("\n");
                }
            }
            std::printf("op 0x%03x id 0x%04x -> %u frames%s\n", stop, id, got, got ? "   <== DATA" : "");
            if (got) ++wins;
            std::fflush(stdout);
        }
    }
    std::printf("trystart done: %u combinations produced data\n", wins);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdGetProp(int first, int last) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 800);
    }
    uint8_t frame[128];
    uint32_t seq = 600;
    for (int id = first; id <= last; ++id) {
        const uint8_t pay[9] = {0x02, 0, 0, 0, 0x04, 0, 0, 0, static_cast<uint8_t>(id)};
        const size_t fl = buildFrame(frame, seq++, 0xc08, pay, 9);
        if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) break;
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 700);
        std::printf("property %2d -> %3d bytes", id, n);
        if (n > 0) {
            std::printf(" :");
            for (int i = 0; i < n && i < 56; ++i) std::printf(" %02x", buf[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdFull(double per) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    uint8_t frame[256];
    uint32_t seq = 400;
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    const uint16_t ids[5] = {0x505, 0x509, 0x50b, 0x511, 0x500};
    unsigned wins = 0;
    for (int mode = 0; mode <= 3; ++mode) {
        for (int i = 0; i < 4; ++i) {
            if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
            bulk(fd, kEpIn, buf, sizeof buf, 800);
        }
        if (mode) {
            const uint8_t pay[9] = {0x02, 0, 0, 0, 0x04, 0, 0, 0, static_cast<uint8_t>(mode)};
            const size_t fl = buildFrame(frame, seq++, 0x3f3, pay, 9);
            bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
            const int n = bulk(fd, kEpIn, buf, sizeof buf, 600);
            std::printf("mode %d (op 0x3f3) -> %d bytes\n", mode, n);
        }
        for (uint16_t id : ids) {
            for (int variant = 0; variant < 2; ++variant) {
                uint8_t pay[32];
                const size_t pn = buildVariant(pay, variant, id);
                const size_t fl = buildFrame(frame, seq++, 0x4c4, pay, pn);
                bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
                bulk(fd, kEpIn, buf, sizeof buf, 400);
                const time_t deadline = time(nullptr) + static_cast<time_t>(per);
                unsigned got = 0;
                while (time(nullptr) < deadline) {
                    const int n = bulk(fd, kEpIn, buf, sizeof buf, 200);
                    if (n < 12) continue;
                    ++got;
                    if (got <= 2) {
                        std::printf("    mode %d id 0x%04x var %d frame %d:", mode, id, variant, n);
                        for (int k = 8; k < n && k < 30; ++k) std::printf(" %02x", buf[k]);
                        std::printf("\n");
                    }
                }
                if (got) { ++wins; std::printf("  DATA: mode %d id 0x%04x variant %d -> %u frames\n", mode, id, variant, got); }
                std::fflush(stdout);
            }
        }
        std::printf("mode %d done\n", mode);
    }
    std::printf("full sweep done: %u data combinations\n", wins);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdVariants(const std::vector<uint16_t> &ids, double per) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 1000);
    }
    uint8_t frame[256];
    uint32_t seq = 300;
    unsigned wins = 0;
    for (int variant = 0; variant < 6; ++variant) {
        for (uint16_t id : ids) {
            uint8_t pay[32];
            const size_t pn = buildVariant(pay, variant, id);
            const size_t fl = buildFrame(frame, seq++, 0x4c4, pay, pn);
            if (bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000) < 0) break;
            bulk(fd, kEpIn, buf, sizeof buf, 400);
            const time_t deadline = time(nullptr) + static_cast<time_t>(per);
            unsigned got = 0;
            while (time(nullptr) < deadline) {
                const int n = bulk(fd, kEpIn, buf, sizeof buf, 250);
                if (n < 12) continue;
                ++got;
                if (got <= 2) {
                    std::printf("    frame %d bytes:", n);
                    for (int i = 8; i < n && i < 32; ++i) std::printf(" %02x", buf[i]);
                    std::printf("\n");
                }
            }
            std::printf("variant %d id 0x%04x -> %u frames%s\n", variant, id, got, got ? "   <== DATA" : "");
            if (got) ++wins;
            std::fflush(stdout);
        }
    }
    std::printf("variant sweep done: %u combinations produced data\n", wins);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int cmdListenIds(double seconds, const std::vector<uint16_t> &ids) {
    std::string path;
    const int fd = openDevice(path, true);
    if (fd < 0) return 1;
    if (ctrl(fd, 0x41) < 0) { std::fprintf(stderr, "session open failed\n"); return 1; }
    static uint8_t buf[1 << 16];
    const unsigned char *hs[4] = {kHandshake0, kHandshake1, kHandshake2, kHandshake3};
    const size_t hl[4] = {sizeof kHandshake0, sizeof kHandshake1, sizeof kHandshake2, sizeof kHandshake3};
    for (int i = 0; i < 4; ++i) {
        if (bulk(fd, kEpOut, const_cast<unsigned char *>(hs[i]), hl[i], 2000) < 0) return 1;
        bulk(fd, kEpIn, buf, sizeof buf, 1000);
    }
    uint8_t frame[256];
    uint32_t seq = 50;
    for (uint16_t id : ids) {
        uint8_t pay[32];
        const size_t pn = buildVariant(pay, 1, id);   // engine TLV encoding
        const size_t fl = buildFrame(frame, seq++, 0x4c4, pay, pn);
        bulk(fd, kEpOut, frame, static_cast<unsigned>(fl), 2000);
        const int n = bulk(fd, kEpIn, buf, sizeof buf, 600);
        std::printf("subscribed 0x%04x -> ack %d bytes\n", id, n);
    }
    const time_t deadline = time(nullptr) + static_cast<time_t>(seconds);
    unsigned frames = 0, notif = 0;
    // An IN envelope is [01 00 00 00][total len u32 LE]; a reply may span several transfers, so
    // reassemble until the announced length is satisfied.
    static uint8_t acc[1 << 20];
    while (time(nullptr) < deadline) {
        int n = bulk(fd, kEpIn, buf, sizeof buf, 400);
        if (n < 12) continue;
        uint32_t need = 0;
        if (n >= 8) need = buf[4] | (buf[5] << 8) | (buf[6] << 16) | (static_cast<uint32_t>(buf[7]) << 24);
        int total = n;
        if (need > static_cast<uint32_t>(n) && need <= sizeof acc) {
            std::memcpy(acc, buf, n);
            while (static_cast<uint32_t>(total) < need) {
                const int m = bulk(fd, kEpIn, acc + total, static_cast<unsigned>(need - total), 400);
                if (m <= 0) break;
                total += m;
            }
            if (static_cast<uint32_t>(total) < need) {
                std::printf("  short frame: %d of %u bytes\n", total, need);
                continue;
            }
            ++frames;
            std::printf("  frame %u bytes (magic %02x%02x%02x%02x):", total,
                        acc[8], acc[9], acc[10], acc[11]);
            for (int i = 8; i < total && i < 56; ++i) std::printf(" %02x", acc[i]);
            std::printf("\n");
            std::fflush(stdout);
            continue;
        }
        ++frames;
        if (buf[11] == 0x53) ++notif;
        if (frames <= 6 || buf[11] == 0x53) {
            std::printf("%s %3d bytes:", buf[11] == 0x53 ? "NOTIFY" : "frame ", n);
            for (int i = 8; i < n && i < 36; ++i) std::printf(" %02x", buf[i]);
            std::printf("\n");
            std::fflush(stdout);
        }
    }
    std::printf("listen done: %u frames, %u notifications\n", frames, notif);
    ctrl(fd, 0x42);
    int iface = 0;
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
    close(fd);
    return 0;
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string cmd = argc > 1 ? argv[1] : "info";
    if (cmd == "info") {
        std::string path;
        const int fd = openDevice(path, false);
        if (fd < 0) return 1;
        close(fd);
        return 0;
    }
    if (cmd == "listen") return cmdListen(argc > 2 ? std::atof(argv[2]) : 5.0);
    if (cmd == "session") return cmdSession(argc > 2 ? std::atof(argv[2]) : 5.0);
    if (cmd == "sweep") return cmdSweep();
    if (cmd == "ops") return cmdOps();
    if (cmd == "watch") return cmdWatch(argc > 2 ? std::atof(argv[2]) : 10.0);
    if (cmd == "idle") return cmdIdle(argc > 2 ? std::atof(argv[2]) : 3.0);
    if (cmd == "retrieve") {
        return cmdRetrieve(argc > 2 ? argv[2] : "pimax-eyecalib-backup.bin",
                           getenv("PIMAX_RETRIEVE_INIT") != nullptr);
    }
    if (cmd == "setdisp") {
        const bool cycle = argc > 3 && std::strcmp(argv[3], "--after-stream") == 0;
        const int variant = argc > 2 ? std::atoi(argv[2]) : 2;
        return cmdSetDisplayTest(cycle, variant);
    }
    if (cmd == "stimulus") return cmdCalibStimulus();
    if (cmd == "calib") {
        bool subscribe = true, dry = false, clear = false;
        uint32_t addOp = 0x407;
        for (int i = 2; i < argc; ++i) {
            if (std::strcmp(argv[i], "--no-subscribe") == 0) subscribe = false;
            else if (std::strcmp(argv[i], "--dry") == 0) dry = true;
            else if (std::strcmp(argv[i], "--clear") == 0) clear = true;
            else if (std::strcmp(argv[i], "--add-op") == 0 && i + 1 < argc) addOp = static_cast<uint32_t>(std::strtol(argv[++i], nullptr, 0));
        }
        return cmdCalib(subscribe, dry, addOp, clear);
    }
    if (cmd == "helloep") {
        const uint8_t ep = static_cast<uint8_t>(std::strtol(argv[2], nullptr, 0));
        return cmdHelloEp(ep, argc > 3 ? std::atof(argv[3]) : 2.0);
    }
    if (cmd == "stoptest") return cmdStopTest(argc > 2 ? argv[2] : "short");
    if (cmd == "winsession") {
        const double secs = argc > 2 ? std::atof(argv[2]) : 10.0;
        const uint16_t stream = argc > 3 ? static_cast<uint16_t>(std::strtol(argv[3], nullptr, 0)) : 0x505;
        const char *dump = argc > 4 ? argv[4] : nullptr;
        return cmdWinSession(secs, stream, dump);
    }
    if (cmd == "ctrlpoll") return cmdCtrlPoll(argc > 2 ? std::atof(argv[2]) : 1.0);
    if (cmd == "setdispecho") return cmdSetDispEcho();
    if (cmd == "raws") {
        const uint32_t op = static_cast<uint32_t>(std::strtol(argv[2], nullptr, 0));
        const double listen = argc > 4 ? std::atof(argv[4]) : 0.0;
        return cmdRawStr(op, argv[3], listen);
    }
    if (cmd == "subvar") {
        const uint32_t op = static_cast<uint32_t>(std::strtol(argv[2], nullptr, 0));
        const int kind = std::atoi(argv[3]);
        const uint32_t val = static_cast<uint32_t>(std::strtol(argv[4], nullptr, 0));
        return cmdSubVar(op, kind, val);
    }
    if (cmd == "raw") {
        const uint32_t op = static_cast<uint32_t>(std::strtol(argv[2], nullptr, 0));
        const bool hasVal = argc > 3;
        const uint32_t val = hasVal ? static_cast<uint32_t>(std::strtol(argv[3], nullptr, 0)) : 0;
        const double listen = argc > 4 ? std::atof(argv[4]) : 0.0;
        return cmdRaw(op, hasVal, val, listen);
    }
    if (cmd == "streams") return cmdStreams(argc > 2 ? std::atoi(argv[2]) : -1);
    if (cmd == "freq") return cmdFreq(argc > 2 ? std::atoi(argv[2]) : 0);
    if (cmd == "prop") {
        std::vector<std::string> names;
        for (int i = 2; i < argc; ++i) names.emplace_back(argv[i]);
        if (names.empty()) names = {"enabled_eye", "display_area", "display_id", "calibration_active",
                                    "calibration_id", "advanced_gaze_output_frequency"};
        return cmdPropName(names);
    }
    if (cmd == "cfgname") {
        std::vector<std::string> keys;
        for (int i = 2; i < argc; ++i) keys.emplace_back(argv[i]);
        if (keys.empty()) keys = {"/fw/fwversion", "/fw/t2serverversion", "sub platform type",
                                  "lot id", "integration id", "streams", "capabilities"};
        return cmdCfgKeyName(keys);
    }
    if (cmd == "cfgkey") return cmdCfgKey(argc > 2 ? std::atoi(argv[2]) : 0, argc > 3 ? std::atoi(argv[3]) : 15);
    if (cmd == "trystart") return cmdTryStart(argc > 2 ? std::atof(argv[2]) : 2.0);
    if (cmd == "getprop") return cmdGetProp(argc > 2 ? std::atoi(argv[2]) : 0, argc > 3 ? std::atoi(argv[3]) : 12);
    if (cmd == "full") return cmdFull(argc > 2 ? std::atof(argv[2]) : 2.0);
    if (cmd == "variants") {
        std::vector<uint16_t> ids = {0x505, 0x509, 0x50b, 0x511};
        double per = 2.0;
        for (int i = 2; i < argc; ++i) {
            const long v = std::strtol(argv[i], nullptr, 0);
            if (v > 0 && v < 20 && i == 2) per = static_cast<double>(v);
            else ids.push_back(static_cast<uint16_t>(v));
        }
        return cmdVariants(ids, per);
    }
    if (cmd == "subs") {
        const double secs = argc > 2 ? std::atof(argv[2]) : 5.0;
        std::vector<uint16_t> ids;
        for (int i = 3; i < argc; ++i) ids.push_back(static_cast<uint16_t>(std::strtol(argv[i], nullptr, 0)));
        if (ids.empty()) ids = {0x505, 0x509, 0x50b, 0x511};
        return cmdListenIds(secs, ids);
    }
    if (cmd == "send") {
        if (argc < 3) {
            std::fprintf(stderr, "usage: tobii_probe send <hexstring>\n");
            return 1;
        }
        return cmdSend(argv[2]);
    }
    std::fprintf(stderr, "usage: tobii_probe [info|listen [seconds]|session [seconds]|send <hex>]\n");
    return 1;
}
