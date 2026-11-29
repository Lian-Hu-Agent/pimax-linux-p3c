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

// Tobii tracker built into the Crystal (2104:0220 "EyeChip").
//
// The headset exposes it on demand: the HID ioctl "setTobiiEyeDeviceEnable 1" muxes its USB lines to
// the PC, and it then enumerates as a vendor-class device with bulk endpoints 0x05 out / 0x83 in.
//
// Talking to it is a fixed ritual captured from Pimax Play on Windows: a hello, then a chain of
// eleven empty operations, then a subscribe. Streaming starts immediately after the subscribe and
// runs at ~90 Hz. The frames are column tables (row prolog 0x020bb8, column prolog 0x020bb9) and
// carry eye origins in millimetres, gaze directions as unit vectors, and pupil diameters.
//
// This class owns the device and keeps the newest sample under a mutex. It is deliberately separate
// from the HID relay: the tracker is a second USB device, not a report on the headset's interface.

#include "../eyetrack/TobiiLink.h"

#include <array>
#include <atomic>
#include <functional>
#include <cstdint>
#include <mutex>
#include <thread>

namespace pimax {

class EyeTracker {
public:
    struct Sample {
        bool valid = false;         // at least one eye tracked in this frame
        bool leftValid = false;
        bool rightValid = false;
        float pupilLeftMm = -1.0f;
        float pupilRightMm = -1.0f;
        // Eye positions in the tracker's frame, millimetres.
        std::array<float, 3> originLeft{0.0f, 0.0f, 0.0f};
        std::array<float, 3> originRight{0.0f, 0.0f, 0.0f};
        // Combined gaze direction, unit vector in the tracker's frame.
        std::array<float, 3> direction{0.0f, 0.0f, -1.0f};
        // Normalised 2D gaze points (display-area relative, 0..1). Their offset from centre is what
        // tells us whether the headset is sitting where the optics expect.
        std::array<float, 2> gaze2dLeft{0.0f, 0.0f};
        std::array<float, 2> gaze2dRight{0.0f, 0.0f};
        // Tobii's user-position guide: each eye's normalised position inside the trackbox, 0.5 being
        // the ideal. This is the same quantity Pimax's "wear position reminder" is built on, and it
        // is the sensor's own answer rather than our geometry.
        std::array<float, 2> guide2dRight{0.5f, 0.5f};
        std::array<float, 2> guide2dLeft{0.5f, 0.5f};
        uint32_t counter = 0;
        int64_t deviceTimeUs = 0;
        double hostTime = 0.0;      // seconds, host clock at receipt
    };

    EyeTracker();
    ~EyeTracker();

    EyeTracker(const EyeTracker &) = delete;
    EyeTracker &operator=(const EyeTracker &) = delete;

    // Called after every sample the device delivers, on the reader thread and with no lock held. The driver
    // publishes gaze from here: the tracker hands over 120 samples a second, and publishing at the frame rate
    // instead would spend a fifth of them for nothing.
    using SampleCallback = std::function<void()>;
    void setSampleCallback(SampleCallback callback) {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        sampleCallback_ = std::move(callback);
    }

    // Starts the reader thread. Safe to call when the device is absent: it keeps retrying.
    void start(uint16_t stream);
    void stop();
    bool running() const { return running_.load(); }
    // Host time the tracker's USB device was last present, 0 if never. A headset reset clears the USB mux
    // that carries the tracker, so this going stale is how the driver learns it must re-assert the enable.
    double deviceSeenAt() const { return deviceSeenAt_.load(); }

    // Starts or stops the data stream without touching the USB link. Stopping sends the device's
    // own unsubscribe, which is what Pimax's runtime does; the tracker stays attached and re-arms
    // with a fresh subscribe when the headset is worn again.
    void setStreaming(bool on);
    void holdStreaming(bool on);
    bool streaming() const { return streaming_.load(); }
    bool desiredStreaming() const { return desired_.load(); }

    // Calibration. The driver owns the tracker, so these run here rather than in the app: the app asks
    // over the control socket. The device refuses calibration while it is streaming (0x20000508), so
    // begin() pauses the stream; end() restores whatever the caller wanted before.
    // keepStreaming: leave the gaze subscription in place for the run. Pimax's own runtime was
    // subscribed throughout its calibration; unsubscribing first was our invention.
    bool calibrationBegin(bool keepStreaming = false);
    void calibrationEnd();
    bool setLensConfiguration(double halfIpdMm, uint32_t &code);
    bool calibrationOpenRealm(uint32_t &realmType, uint32_t &realmId);
    using Point3 = tobii::Link::Point3;
    bool setDisplayArea(const Point3 &tl, const Point3 &tr, const Point3 &bl, uint32_t &code);
    bool getDisplayArea(Point3 &tl, Point3 &tr, Point3 &bl);
    bool calibrationStart(uint32_t &code);
    bool calibrationPoint3D(double x, double y, double z, uint32_t &code);
    bool calibrationApply(uint32_t &code);
    bool calibrationStop(uint32_t &code);
    bool calibrationRetrieve(std::vector<uint8_t> &blob, uint32_t &code);
    bool calibrationWriteBlob(const std::vector<uint8_t> &blob, uint32_t &code);
    uint64_t calibrationDrained() const { return calibDrained_.load(); }
    // How many samples the device has actually handed us, so a publish rate can be compared against the source
    // instead of against itself.
    uint64_t samplesDecoded() const { return samplesDecoded_.load(); }

    // Copies the newest sample. Returns false until the first frame has been decoded.
    bool latest(Sample &out) const;

    // Inter-eye distance in millimetres from the last frame that tracked both eyes, or a negative
    // value when the two origins are not usable.
    float measuredIpd() const;

private:
    void run();
    bool openDevice(std::string &path);
    bool sessionInit(int fd, uint16_t stream);
    void readLoop(int fd);
    bool handleFrame(const uint8_t *frame, int length, double hostTime);
    bool sendSimple(uint32_t op, uint8_t *payload, size_t n);
    // Subscribes or unsubscribes to match desired_ over streaming_, with bounded lock waits. Called by
    // whoever holds the endpoint next: the caller of setStreaming(), or the reader when the lock was busy.
    bool applyStreaming();
    void closeDevice(int fd);

    std::thread thread_;
    // The wire protocol and the device handle live in TobiiLink, shared with the probe and the
    // calibration UI: three copies of a framing format is three chances to get a magic byte wrong.
    mutable std::mutex sendMutex_;
    // The IN endpoint has exactly one reader at a time. The reader thread owns it while streaming; a
    // request takes it from just after the write until its reply has been read, so a reply cannot be
    // consumed as if it were a gaze frame. Lock order is sendMutex_ then inMutex_, never the reverse.
    std::mutex inMutex_;
    tobii::Link link_;
    uint32_t seq_ = 2;
    std::atomic<bool> streaming_{false};
    // Host time of the last notification frame. A subscribe can be accepted and still produce no
    // data - the tracker keeps the link and says nothing - so this is the only evidence the stream
    // is alive.
    std::atomic<double> lastFrameAt_{0.0};
    // Host time of the last frame that actually decoded into a sample. Receipt alone is not enough:
    // after a re-subscribe the device can keep sending notifications that no longer parse, and the
    // wearer is then stuck on "looking for eyes" with nothing reported anywhere.
    std::atomic<double> lastParsedAt_{0.0};
    std::atomic<bool> desired_{true};   // what the caller wants; survives a late session open
    std::atomic<bool> calibrating_{false};
    // While held, the wear/idle gating cannot suspend the stream. A calibration or a calibration write
    // needs the device actually subscribed for its duration - Pimax's runtime writes the stored model
    // immediately after subscribing, and our gating killed the subscription 87 ms into the write.
    std::atomic<bool> holdStream_{false};
    std::atomic<bool> requestInFlight_{false};
    std::atomic<uint64_t> samplesDecoded_{0};   // every sample stored into sample_
    SampleCallback sampleCallback_;
    mutable std::mutex callbackMutex_;   // the reader thread calls it; anything may set it
    std::atomic<uint64_t> calibDrained_{0};   // frames discarded during a calibration
    bool streamingBeforeCalibration_ = false;
    std::atomic<bool> running_{false};
    std::atomic<double> deviceSeenAt_{0.0};
    std::atomic<bool> stop_{false};
    uint16_t stream_ = 0x0505;

    mutable std::mutex mutex_;
    Sample sample_;
    bool haveSample_ = false;
    float ipdMm_ = -1.0f;
};

}  // namespace pimax
