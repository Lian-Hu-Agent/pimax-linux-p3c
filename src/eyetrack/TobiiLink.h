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

// The Tobii tracker built into the Crystal (2104:0220 "EyeChip"), as a reusable device layer.
//
// Everything that speaks the wire protocol lives here so that the driver (streaming gaze), the probe
// (diagnostics) and the calibration UI all use the same framing, the same handshake and the same
// interpretation of a reply. Getting any of those wrong is silent: a wrong magic filters out the very
// reply you are waiting for, and bytes 16-19 of a reply read 1 no matter what happened.
//
// Layout of a request:   [8-byte envelope][24-byte TTP header][payload]
//   envelope:  0 (4 bytes), inner length u32 LE
//   TTP head:  magic 0x51 at [11], seq u32 BE at [12], op u32 BE at [20], payload len u32 BE at [28]
// Layout of a response:  same header with magic 0x52, and
//   bytes 16-19: always 1, carries no meaning
//   bytes 24-27: the result code (0x20000500 ok, 0x20000503 unknown op/parameter,
//                0x20000502 no usable eye data for that calibration point)
//   bytes 28-31: announced payload length; the payload follows as bare chunks with no header
// Notifications (the gaze stream) use magic 0x53 and can interleave at any time.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pimax::tobii {

constexpr uint16_t kTobiiVendor = 0x2104;
constexpr uint16_t kTobiiPid = 0x0220;
constexpr uint8_t kEpOut = 0x05;
constexpr uint8_t kEpIn = 0x83;
constexpr size_t kFrameHeader = 32;   // 8-byte envelope + 24-byte TTP header
constexpr size_t kFrameCap = 1 << 16;
// A reply cannot announce an unbounded payload: the value comes off the wire and bounds the buffer
// the calibration retrieve grows.
constexpr uint32_t kMaxReplyPayload = 1u << 20;

// Operations.
constexpr uint32_t kOpHello = 0x3e8;
constexpr uint32_t kOpSubscribe = 0x4c4;
constexpr uint32_t kOpUnsubscribe = 0x4ce;
constexpr uint32_t kOpGetDisplayArea = 0x596;
constexpr uint32_t kOpSetDisplayArea = 0x5a0;
constexpr uint32_t kOpCalibrationStart = 0x3f2;
constexpr uint32_t kOpCalibrationStop = 0x3fc;
constexpr uint32_t kOpCalibrationAddPoint2D = 0x406;
constexpr uint32_t kOpCalibrationAddPoint3D = 0x407;
constexpr uint32_t kOpCalibrationApply = 0x42e;
constexpr uint32_t kOpCalibrationRetrieve = 0x44c;
constexpr uint32_t kOpCalibrationApplyBlob = 0x456;
constexpr uint32_t kOpCalibrationStimulus = 0x460;

// Result codes seen on this hardware.
constexpr uint32_t kCodeOk = 0x20000500;
constexpr uint32_t kCodeNoEyeData = 0x20000502;
constexpr uint32_t kCodeUnknownParameter = 0x20000503;
constexpr uint32_t kCodeCalibrationState = 0x20000508;

// Eye mask for a point: 1 = left, 2 = right, 3 = both.
constexpr uint32_t kEyeBoth = 3;

struct Reply {
    uint32_t code = 0;
    uint32_t announced = 0;          // payload length the device announced
    std::vector<uint8_t> payload;    // whatever arrived with the header
};

// Builds one request into `out` (at least kFrameCap bytes). Returns the bytes written.
size_t buildFrame(uint8_t *out, uint32_t seq, uint32_t op, const uint8_t *payload, size_t n);

// Appends a TLV. Type 4 carries a Q42 fixed-point value (v * 2^42, big-endian); type 2 a u32.
void appendQ42(uint8_t *&p, double v);
void appendU32(uint8_t *&p, uint32_t v);

// 50-byte add-point payload for the 3D form; 37 bytes for the 2D form.
size_t buildPoint3D(uint8_t *out, double x, double y, double z, uint32_t eyeMask = kEyeBoth);
size_t buildPoint2D(uint8_t *out, double x, double y, uint32_t eyeMask = kEyeBoth);

// One open tracker. Non-copyable; owns the fd.
class Link {
public:
    Link() = default;
    ~Link();
    Link(const Link &) = delete;
    Link &operator=(const Link &) = delete;

    // Finds the device on the bus and opens it (claiming interface 0). Returns false if absent.
    bool open(std::string &path);
    void close();
    bool isOpen() const { return fd_ >= 0; }
    int fd() const { return fd_; }

    // Vendor request 0x41 opens the TTP session, 0x42 closes it; the hello must follow 0x41.
    bool openSession();
    bool closeSession();

    // The eleven empty operations the runtime sends between hello and subscribe. Subscription is
    // ignored unless this has run first.
    bool initChain(uint32_t &seq);

    // Subscribe/unsubscribe to a stream id (1285 = 0x505 on this headset). The payload is the
    // runtime's own 20-byte template, which is the only encoding the device accepts.
    bool subscribe(uint16_t stream, uint32_t &seq);
    bool unsubscribe(uint16_t stream, uint32_t &seq);

    bool send(uint32_t op, const uint8_t *payload, size_t n, uint32_t &seq);
    int readRaw(uint8_t *buf, size_t cap, unsigned timeoutMs);

    // Sends and waits for the matching response (magic 0x52, op echoed), draining the gaze stream
    // meanwhile. `out` receives the code and any payload that arrived with the header.
    bool request(uint32_t op, const uint8_t *payload, size_t n, uint32_t &seq, Reply &out,
                 unsigned timeoutMs = 2000);

    // Drains whatever is pending, so a streaming device will accept a write.
    void drain(unsigned windowMs = 40);

    // Calibration. Each returns true when the device answered with kCodeOk. `code` is set to the
    // device's answer either way, so callers can distinguish "no eye data" from "rejected".
    // Opens the calibration realm. Must precede CALIBRATE_START: without it the device acks every
    // point and discards it, so a whole run reports success and changes nothing.
    //   0x640 query realm -> first u32 TLV is the realm type (0 on this headset)
    //   0x76c open realm  -> [00 00][u32 type][00]
    // A non-zero type would need the HMAC-MD5 challenge step (0x776); this device reports 0, so the
    // open is enough. Returns the realm id, or 0xffffffff on failure.
    bool openRealm(uint32_t &seq, uint32_t *realmType = nullptr, uint32_t *realmId = nullptr);
    // Display area (0x5a0 / 0x596): the plane the calibration is fitted against, three corners in mm.
    // Without one the device samples gaze happily and then fits nothing, which is what our sessions
    // have looked like all along.
    struct Point3 { double x, y, z; };
    bool setDisplayArea(const Point3 &tl, const Point3 &tr, const Point3 &bl, uint32_t &seq,
                        uint32_t *code = nullptr);
    // Returns false when the device has no area configured (all three corners zero).
    bool getDisplayArea(uint32_t &seq, Point3 &tl, Point3 &tr, Point3 &bl);
    // Lens configuration (0x5be): where the eyes sit, two points at +/- halfIpd along x, y = z = 0.
    // This is what the reference app sets via TobiiSetLensConfigurationExtended with (ipd - 3) / 2, and
    // Pimax's runtime sends it at every startup right after restoring the calibration. Without it the
    // device fits gaze against 3D targets while assuming a default eye origin.
    bool setLensConfiguration(double halfIpdMm, uint32_t &seq, uint32_t *code = nullptr);
    bool calibrationStart(uint32_t &seq, uint32_t *code = nullptr);
    bool calibrationStop(uint32_t &seq, uint32_t *code = nullptr);
    bool calibrationAddPoint3D(double x, double y, double z, uint32_t &seq,
                               uint32_t *code = nullptr, uint32_t eyeMask = kEyeBoth);
    bool calibrationAddPoint2D(double x, double y, uint32_t &seq, uint32_t *code = nullptr,
                               uint32_t eyeMask = kEyeBoth);
    bool calibrationApply(uint32_t &seq, uint32_t *code = nullptr);
    // Retrieves the stored calibration; the payload arrives in chunks after the header, so this
    // reassembles by the announced length.
    bool calibrationRetrieve(uint32_t &seq, std::vector<uint8_t> &blob, uint32_t *code = nullptr);
    // Writes a calibration model (op 0x456). The payload is tens of kilobytes, far past the 256-byte
    // command frames, so it goes out as a sequence of bulk transfers the way the Windows runtime sends
    // it: one TTP header announcing the whole length, then the bytes.
    bool calibrationWriteBlob(const std::vector<uint8_t> &blob, uint32_t &seq, uint32_t *code = nullptr);

private:
    int fd_ = -1;
};

// Finds the device path without opening it. The tracker only exists while the headset enables it
// (HID ioctl "setTobiiEyeDeviceEnable 1").
bool findDevice(std::string &path);

} // namespace pimax::tobii
