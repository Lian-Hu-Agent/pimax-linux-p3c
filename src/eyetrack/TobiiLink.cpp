// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "TobiiLink.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>

namespace pimax::tobii {
namespace {

// The Windows capture's hello, verbatim (79 bytes, sequence 1).
const uint8_t kHello[] = {
    0x00, 0x00, 0x00, 0x00, 0x47, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x51, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2f,
    0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x09, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x03, 0x00, 0x01, 0x00, 0x04, 0x00,
    0x01, 0x00, 0x05, 0x00, 0x01, 0x00, 0x06, 0x00, 0x01, 0x00, 0x07, 0x00, 0x01, 0x00, 0x08,
};

const uint32_t kInitOps[] = {0x640, 0x58c, 0x532, 0x546, 0x547,
                             0x5d2, 0x686, 0x4b0, 0x596, 0x578, 0x672};

std::string readFile(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "r");
    if (!f) return {};
    char buf[256] = {};
    const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
    std::fclose(f);
    std::string s(buf, n);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

int bulk(int fd, uint8_t ep, void *data, unsigned len, unsigned timeoutMs) {
    usbdevfs_bulktransfer t{};
    t.ep = ep;
    t.len = len;
    t.timeout = timeoutMs;
    t.data = data;
    return ::ioctl(fd, USBDEVFS_BULK, &t);
}

int control(int fd, uint8_t request) {
    usbdevfs_ctrltransfer t{};
    t.bRequestType = 0x41;
    t.bRequest = request;
    t.timeout = 1000;
    return ::ioctl(fd, USBDEVFS_CONTROL, &t);
}

uint32_t readBe32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

}  // namespace

size_t buildFrame(uint8_t *out, uint32_t seq, uint32_t op, const uint8_t *payload, size_t n) {
    const uint32_t inner = static_cast<uint32_t>(24 + n);
    out[0] = out[1] = out[2] = out[3] = 0;
    out[4] = static_cast<uint8_t>(inner);
    out[5] = static_cast<uint8_t>(inner >> 8);
    out[6] = static_cast<uint8_t>(inner >> 16);
    out[7] = static_cast<uint8_t>(inner >> 24);
    std::memset(out + 8, 0, 24);
    out[11] = 0x51;                                   // magic, request
    out[12] = static_cast<uint8_t>(seq >> 24);
    out[13] = static_cast<uint8_t>(seq >> 16);
    out[14] = static_cast<uint8_t>(seq >> 8);
    out[15] = static_cast<uint8_t>(seq);
    out[20] = static_cast<uint8_t>(op >> 24);
    out[21] = static_cast<uint8_t>(op >> 16);
    out[22] = static_cast<uint8_t>(op >> 8);
    out[23] = static_cast<uint8_t>(op);
    out[28] = static_cast<uint8_t>(n >> 24);
    out[29] = static_cast<uint8_t>(n >> 16);
    out[30] = static_cast<uint8_t>(n >> 8);
    out[31] = static_cast<uint8_t>(n);
    if (n) std::memcpy(out + kFrameHeader, payload, n);
    return kFrameHeader + n;
}

void appendQ42(uint8_t *&p, double v) {
    const int64_t q = static_cast<int64_t>(v * 4398046511104.0);  // v * 2^42
    *p++ = 0x04; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 8;
    for (int b = 7; b >= 0; --b) *p++ = static_cast<uint8_t>((static_cast<uint64_t>(q) >> (8 * b)) & 0xFF);
}

void appendU32(uint8_t *&p, uint32_t v) {
    *p++ = 0x02; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 4;
    *p++ = static_cast<uint8_t>(v >> 24); *p++ = static_cast<uint8_t>(v >> 16);
    *p++ = static_cast<uint8_t>(v >> 8); *p++ = static_cast<uint8_t>(v);
}

size_t buildPoint3D(uint8_t *out, double x, double y, double z, uint32_t eyeMask) {
    uint8_t *p = out;
    *p++ = 0; *p++ = 0;
    appendQ42(p, x); appendQ42(p, y); appendQ42(p, z);
    appendU32(p, eyeMask);
    return static_cast<size_t>(p - out);
}

size_t buildPoint2D(uint8_t *out, double x, double y, uint32_t eyeMask) {
    uint8_t *p = out;
    *p++ = 0; *p++ = 0;
    appendQ42(p, x); appendQ42(p, y);
    appendU32(p, eyeMask);
    return static_cast<size_t>(p - out);
}

bool findDevice(std::string &path) {
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) return false;
    bool found = false;
    while (dirent *e = readdir(d)) {
        const std::string base = std::string("/sys/bus/usb/devices/") + e->d_name;
        if (readFile(base + "/idVendor") != "2104") continue;
        if (readFile(base + "/idProduct") != "0220") continue;
        char buf[64];
        std::snprintf(buf, sizeof buf, "/dev/bus/usb/%03d/%03d",
                      std::atoi(readFile(base + "/busnum").c_str()),
                      std::atoi(readFile(base + "/devnum").c_str()));
        path = buf;
        found = true;
        break;
    }
    closedir(d);
    return found;
}

Link::~Link() { close(); }

bool Link::open(std::string &path) {
    if (!findDevice(path)) return false;
    fd_ = ::open(path.c_str(), O_RDWR);
    if (fd_ < 0) return false;
    // The kernel's usbhid may have claimed the vendor interface; take it over.
    usbdevfs_ioctl disconnect{};
    disconnect.ifno = 0;
    disconnect.ioctl_code = USBDEVFS_DISCONNECT;
    disconnect.data = nullptr;
    ::ioctl(fd_, USBDEVFS_IOCTL, &disconnect);
    int iface = 0;
    if (::ioctl(fd_, USBDEVFS_CLAIMINTERFACE, &iface) < 0) {
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    return true;
}

void Link::close() {
    if (fd_ < 0) return;
    int iface = 0;
    ::ioctl(fd_, USBDEVFS_RELEASEINTERFACE, &iface);
    ::close(fd_);
    fd_ = -1;
}

bool Link::openSession() {
    if (fd_ < 0) return false;
    if (control(fd_, 0x41) < 0) return false;
    if (bulk(fd_, kEpOut, const_cast<uint8_t *>(kHello), sizeof kHello, 2000) < 0) return false;
    uint8_t buf[kFrameCap];
    bulk(fd_, kEpIn, buf, sizeof buf, 800);
    return true;
}

bool Link::closeSession() {
    if (fd_ < 0) return false;
    return control(fd_, 0x42) >= 0;
}

bool Link::initChain(uint32_t &seq) {
    uint8_t frame[256];
    uint8_t buf[kFrameCap];
    for (uint32_t op : kInitOps) {
        const size_t len = buildFrame(frame, seq++, op, nullptr, 0);
        if (bulk(fd_, kEpOut, frame, static_cast<unsigned>(len), 2000) < 0) return false;
        bulk(fd_, kEpIn, buf, sizeof buf, 800);
    }
    return true;
}

bool Link::subscribe(uint16_t stream, uint32_t &seq) {
    // The runtime's own 20-byte template; the stream id sits big-endian in bytes 9-10. No other
    // encoding was ever accepted.
    uint8_t payload[20] = {0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
                           0x00, 0x17, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00};
    payload[9] = static_cast<uint8_t>(stream >> 8);
    payload[10] = static_cast<uint8_t>(stream);
    return send(kOpSubscribe, payload, sizeof payload, seq);
}

bool Link::unsubscribe(uint16_t stream, uint32_t &seq) {
    uint8_t payload[20] = {0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
                           0x00, 0x17, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00};
    payload[9] = static_cast<uint8_t>(stream >> 8);
    payload[10] = static_cast<uint8_t>(stream);
    return send(kOpUnsubscribe, payload, sizeof payload, seq);
}

bool Link::send(uint32_t op, const uint8_t *payload, size_t n, uint32_t &seq) {
    if (fd_ < 0) return false;
    uint8_t frame[kFrameHeader + 256];
    if (n > 256) return false;
    const size_t len = buildFrame(frame, seq++, op, payload, n);
    return bulk(fd_, kEpOut, frame, static_cast<unsigned>(len), 2000) >= 0;
}

int Link::readRaw(uint8_t *buf, size_t cap, unsigned timeoutMs) {
    if (fd_ < 0) return -1;
    return bulk(fd_, kEpIn, buf, static_cast<unsigned>(cap), timeoutMs);
}

void Link::drain(unsigned windowMs) {
    uint8_t buf[4096];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(windowMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (readRaw(buf, sizeof buf, 10) <= 0) break;
    }
}

bool Link::request(uint32_t op, const uint8_t *payload, size_t n, uint32_t &seq, Reply &out,
                   unsigned timeoutMs) {
    out = Reply{};
    drain(30);   // a streaming device refuses writes until it has been read from
    if (!send(op, payload, n, seq)) {
        drain(200);
        if (!send(op, payload, n, seq)) return false;
    }
    uint8_t buf[kFrameCap];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        const int r = readRaw(buf, sizeof buf, 120);
        if (r < 32) continue;
        if (buf[11] != 0x52) continue;                      // 0x53 = gaze stream
        if (readBe32(buf + 20) != op) continue;             // some other response
        out.code = readBe32(buf + 24);
        out.announced = readBe32(buf + 28);
        if (out.announced > kMaxReplyPayload) return false;
        const size_t take = static_cast<size_t>(r) - kFrameHeader;
        out.payload.assign(buf + kFrameHeader, buf + kFrameHeader + take);
        return true;
    }
    return false;
}

namespace {

// The device's TLVs: a two-byte prefix, then [type u8][0,0,0][size u8][data]. Type 2 carries a u32,
// big-endian (any other layout was tried at length and refused).
bool firstU32(const std::vector<uint8_t> &p, size_t index, uint32_t &out) {
    size_t i = 2;
    size_t seen = 0;
    while (i + 5 <= p.size()) {
        const uint8_t type = p[i];
        const uint8_t size = p[i + 4];
        if (i + 5 + size > p.size()) return false;
        if (type == 2 && size == 4) {
            if (seen == index) {
                out = (uint32_t(p[i + 5]) << 24) | (uint32_t(p[i + 6]) << 16) |
                      (uint32_t(p[i + 7]) << 8) | uint32_t(p[i + 8]);
                return true;
            }
            ++seen;
        }
        i += 5 + size;
    }
    return false;
}

}  // namespace

namespace {

// A tagged TLV: [05][len u32 BE = 4][tag u32 BE].
void appendTag(uint8_t *&p, uint32_t tag) {
    *p++ = 0x05; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 4;
    *p++ = static_cast<uint8_t>(tag >> 24); *p++ = static_cast<uint8_t>(tag >> 16);
    *p++ = static_cast<uint8_t>(tag >> 8); *p++ = static_cast<uint8_t>(tag);
}

void appendPoint(uint8_t *&p, const Link::Point3 &v) {
    appendTag(p, 0x31f41);
    appendQ42(p, v.x);
    appendQ42(p, v.y);
    appendQ42(p, v.z);
}

// Collects the type-4 Q42 triples in a display-area reply: TL, TR, BL.
bool decodePoints(const std::vector<uint8_t> &p, Link::Point3 &tl, Link::Point3 &tr,
                  Link::Point3 &bl) {
    double vals[9];
    int found = 0;
    size_t i = 2;
    while (i + 5 <= p.size() && found < 9) {
        const uint8_t type = p[i];
        const uint8_t size = p[i + 4];
        if (i + 5 + size > p.size()) break;
        if (type == 4 && size == 8) {
            int64_t raw = 0;
            for (int b = 0; b < 8; ++b) raw = (raw << 8) | p[i + 5 + b];
            vals[found++] = static_cast<double>(raw) / 4398046511104.0;
        }
        i += 5 + size;
    }
    if (found < 9) return false;
    tl = {vals[0], vals[1], vals[2]};
    tr = {vals[3], vals[4], vals[5]};
    bl = {vals[6], vals[7], vals[8]};
    return true;
}

}  // namespace

bool Link::setLensConfiguration(double halfIpdMm, uint32_t &seq, uint32_t *code) {
    uint8_t pay[128];
    uint8_t *p = pay;
    *p++ = 0; *p++ = 0;
    for (double sign : {1.0, -1.0}) {
        appendTag(p, 0x31f41);
        appendQ42(p, sign * halfIpdMm);
        appendQ42(p, 0.0);
        appendQ42(p, 0.0);
    }
    Reply r;
    const size_t n = static_cast<size_t>(p - pay);
    if (!request(0x5be, pay, n, seq, r, 3000)) return false;
    if (code) *code = r.code;
    return r.code == kCodeOk || r.code == 0;
}

bool Link::setDisplayArea(const Point3 &tl, const Point3 &tr, const Point3 &bl, uint32_t &seq,
                          uint32_t *code) {
    uint8_t pay[256];
    uint8_t *p = pay;
    *p++ = 0; *p++ = 0;
    appendPoint(p, tl);
    appendPoint(p, tr);
    appendPoint(p, bl);
    appendTag(p, 0x10100);
    appendU32(p, 0x3039);
    Reply r;
    const size_t n = static_cast<size_t>(p - pay);
    if (!request(kOpSetDisplayArea, pay, n, seq, r, 3000)) return false;
    if (code) *code = r.code;
    return r.code == kCodeOk || r.code == 0;
}

bool Link::getDisplayArea(uint32_t &seq, Point3 &tl, Point3 &tr, Point3 &bl) {
    static const uint8_t kNoArgs[2] = {0, 0};
    Reply r;
    if (!request(kOpGetDisplayArea, kNoArgs, sizeof kNoArgs, seq, r, 3000)) return false;
    return decodePoints(r.payload, tl, tr, bl);
}

bool Link::openRealm(uint32_t &seq, uint32_t *realmType, uint32_t *realmId) {
    static const uint8_t kNoArgs[2] = {0, 0};
    Reply query;
    if (!request(0x640, kNoArgs, sizeof kNoArgs, seq, query)) return false;
    uint32_t type = 0;
    if (!firstU32(query.payload, 0, type)) type = 0;   // no TLVs at all means "no realm"

    uint8_t pay[64];
    uint8_t *p = pay;
    *p++ = 0; *p++ = 0;
    appendU32(p, type);
    *p++ = 0x00;                                        // 1-byte choice 0: raw, no TLV header
    Reply open;
    const size_t n = static_cast<size_t>(p - pay);
    // No reply is not a failure. With realm type 0 there is nothing to authenticate, and the reference
    // implementation carries on with realm id 0 when the answer is short or absent.
    const bool answered = request(0x76c, pay, n, seq, open);
    uint32_t id = 0;
    if (answered && !firstU32(open.payload, 0, id)) id = 0;
    if (!answered) id = 0;
    if (realmType) *realmType = type;
    if (realmId) *realmId = id;
    return true;
}

bool Link::calibrationStart(uint32_t &seq, uint32_t *code) {
    // Two zero bytes, not an empty payload. tobiifree - the only implementation of this that works on
    // real hardware - sends 00 00 for every "no arguments" calibration command, and a zero-length
    // command is acked and ignored: the session never opens, every point is discarded, and the stored
    // calibration stays byte-identical while every step reports success.
    static const uint8_t kNoArgs[2] = {0, 0};
    Reply r;
    if (!request(kOpCalibrationStart, kNoArgs, sizeof kNoArgs, seq, r)) return false;
    if (code) *code = r.code;
    return r.code == kCodeOk || r.code == 0;
}

bool Link::calibrationStop(uint32_t &seq, uint32_t *code) {
    static const uint8_t kNoArgs[2] = {0, 0};
    Reply r;
    if (!request(kOpCalibrationStop, kNoArgs, sizeof kNoArgs, seq, r)) return false;
    if (code) *code = r.code;
    return r.code == kCodeOk || r.code == 0;
}

bool Link::calibrationAddPoint3D(double x, double y, double z, uint32_t &seq, uint32_t *code,
                                 uint32_t eyeMask) {
    uint8_t pay[64];
    const size_t n = buildPoint3D(pay, x, y, z, eyeMask);
    // Collecting blocks while the device samples the eyes, which is why this timeout is generous.
    Reply r;
    if (!request(kOpCalibrationAddPoint3D, pay, n, seq, r, 4500)) return false;
    if (code) *code = r.code;
    return r.code == kCodeOk;
}

bool Link::calibrationAddPoint2D(double x, double y, uint32_t &seq, uint32_t *code,
                                 uint32_t eyeMask) {
    uint8_t pay[64];
    const size_t n = buildPoint2D(pay, x, y, eyeMask);
    Reply r;
    if (!request(kOpCalibrationAddPoint2D, pay, n, seq, r, 4500)) return false;
    if (code) *code = r.code;
    return r.code == kCodeOk;
}

bool Link::calibrationApply(uint32_t &seq, uint32_t *code) {
    static const uint8_t kNoArgs[2] = {0, 0};
    Reply r;
    if (!request(kOpCalibrationApply, kNoArgs, sizeof kNoArgs, seq, r, 4500)) return false;
    if (code) *code = r.code;
    return r.code == kCodeOk;
}

bool Link::calibrationWriteBlob(const std::vector<uint8_t> &blob, uint32_t &seq, uint32_t *code) {
    if (fd_ < 0 || blob.empty()) return false;
    std::vector<uint8_t> frame(kFrameHeader + blob.size());
    buildFrame(frame.data(), seq++, kOpCalibrationApplyBlob, blob.data(), blob.size());

    drain(50);
    // 4095 bytes per transfer, matching the Windows session (USBPcap showed exactly that), and small
    // enough that every chunk is a single USB transfer rather than something the kernel splits.
    const size_t kChunk = 4095;
    size_t off = 0;
    while (off < frame.size()) {
        const size_t n = std::min(kChunk, frame.size() - off);
        if (bulk(fd_, kEpOut, frame.data() + off, static_cast<unsigned>(n), 3000) < 0) {
            return false;
        }
        off += n;
    }

    uint8_t buf[kFrameCap];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8000);
    while (std::chrono::steady_clock::now() < deadline) {
        const int r = readRaw(buf, sizeof buf, 200);
        if (r < 32 || buf[11] != 0x52) continue;
        if (readBe32(buf + 20) != kOpCalibrationApplyBlob) continue;
        if (code) *code = readBe32(buf + 24);
        return true;
    }
    return false;
}

bool Link::calibrationRetrieve(uint32_t &seq, std::vector<uint8_t> &blob, uint32_t *code) {
    blob.clear();
    static const uint8_t kNoArgs[2] = {0, 0};
    Reply r;
    if (!request(kOpCalibrationRetrieve, kNoArgs, sizeof kNoArgs, seq, r, 3000)) return false;
    if (code) *code = r.code;
    if (r.code != kCodeOk || r.announced == 0) return false;
    blob = r.payload;
    // The rest of the payload arrives as bare chunks with no header.
    uint8_t buf[kFrameCap];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (blob.size() < r.announced && std::chrono::steady_clock::now() < deadline) {
        const int n = readRaw(buf, sizeof buf, 400);
        if (n <= 0) continue;
        if (n >= 12 && buf[11] == 0x53) continue;
        const size_t take = std::min<size_t>(static_cast<size_t>(n), r.announced - blob.size());
        blob.insert(blob.end(), buf, buf + take);
    }
    return blob.size() == r.announced;
}

} // namespace pimax::tobii
