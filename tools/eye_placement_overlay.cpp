// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// Pimax Control — the wearing-position guide, and the fixation target for IPD tuning.
//
// The driver publishes what the eye tracker sees into a shared memory region about five times a
// second. This turns that into a single card in front of the wearer: a glowing ring whose colour
// carries the message, plus one unambiguous mark.
//
// Shape of a wear session:
//
//   worn, no eyes        waiting card (pale ring, dotted tracker) - persists if the tracker never
//                        finds eyes at all, which is what dirty lenses or a dead tracker look like
//   too low / too high   amber card with a large arrow
//   nearly there         amber card with a small nudge arrow inside the lens
//   inside the window    green card with a check, held for --stable seconds
//   tuning               blue card with lit lenses and a slider; its centre is the fixation point
//   done                 nothing, until the headset comes off
//
// Everything is drawn once at startup and uploaded exactly once. At runtime this only fades, shows
// and hides finished textures: repeated SetOverlayRaw calls exhausted vrserver's memory blocks and,
// in a later form, crashed the compositor (vulkanrenderer.cpp:3698). Do not reintroduce them.
//
//   pimax-control [distance_m] [card_m] [seconds] [--no-ipd] [--stable seconds] [--window half]

#include <openvr.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <limits>
#include <map>
#include <memory>

#include "gl_overlay.h"
#include "guide_art.h"
#include "../src/common/Number.h"

#ifndef PIMAX_VERSION
#define PIMAX_VERSION "dev"
#endif
#include "../src/common/Ipc.h"
#include "../src/common/StateShm.h"
#include "settings_panel.h"

#if defined(PIMAX_HAVE_RSVG)
#include "svg_raster.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <sys/wait.h>
#include <vector>


namespace {

std::atomic<bool> gStop{false};
FILE *gLog = nullptr;

void onSignal(int) { gStop = true; }

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// SteamVR launches this app itself, so its stdout goes nowhere we can read. Mirror the flow events
// to a file as well - they are few, and without them a silent failure is undiagnosable.
void note(const char *fmt, ...) {
    char stamp[32];
    const time_t t = time(nullptr);
    std::tm tm_buf{};
    localtime_r(&t, &tm_buf);
    std::strftime(stamp, sizeof stamp, "%H:%M:%S ", &tm_buf);
    std::fputs(stamp, stdout);
    if (gLog) std::fputs(stamp, gLog);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stdout, fmt, ap);
    va_end(ap);
    va_start(ap, fmt);
    if (gLog) std::vfprintf(gLog, fmt, ap);
    va_end(ap);
    std::fflush(stdout);
    if (gLog) std::fflush(gLog);
}

// One texture per overlay, in the process-wide GL context. Cards, the calibration target and the gaze cursor
// all end up here: a shared-memory copy per change is what starves the compositor's block pool, and the guide
// is no longer a once-per-appearance uploader.
static std::map<vr::VROverlayHandle_t, std::unique_ptr<gloverlay::Texture>> gOverlayTextures;

// Called before VR_Shutdown on every exit path. Textures are destroyed here, while the GL context is alive and
// while the overlay handles are still valid.
void releaseOverlayTextures() {
    gOverlayTextures.clear();
    gloverlay::shutdown();
}

// Uploads RGBA pixels (top row first) to an overlay. `viaGl` reports which path was taken, because the two
// prove acceptance in different ways.
bool uploadOverlayPixels(vr::IVROverlay *ov, vr::VROverlayHandle_t handle, const void *rgba, int w,
                         int h, bool &viaGl) {
    viaGl = false;
    auto &slot = gOverlayTextures[handle];
    if (!slot) {
        slot = std::make_unique<gloverlay::Texture>();
        if (slot->init(w, h)) {
            note("overlay %u textures via GL (%s)\n", static_cast<unsigned>(handle), slot->describe());
        } else {
            note("overlay %u textures via SetOverlayRaw (no GL context)\n", static_cast<unsigned>(handle));
            slot.reset();
        }
    }

    if (slot) {
        // A GL texture's origin is bottom-left; painted pixels are top row first.
        const auto *src = static_cast<const uint8_t *>(rgba);
        const size_t stride = static_cast<size_t>(w) * 4;
        std::vector<uint8_t> flipped(stride * static_cast<size_t>(h));
        for (int y = 0; y < h; ++y) {
            std::memcpy(&flipped[static_cast<size_t>(y) * stride],
                        src + static_cast<size_t>(h - 1 - y) * stride, stride);
        }
        if (slot->upload(flipped.data(), w, h)) {
            vr::Texture_t texture = slot->handle();
            if (ov->SetOverlayTexture(handle, &texture) == vr::VROverlayError_None) {
                viaGl = true;
                return true;
            }
            note("overlay %u: SetOverlayTexture refused, falling back to SetOverlayRaw\n",
                 static_cast<unsigned>(handle));
        }
        slot.reset();   // never retry a texture that failed
    }
    return ov->SetOverlayRaw(handle, const_cast<void *>(rgba), w, h, 4) == vr::VROverlayError_None;
}


struct Metrics {
    bool valid = false;
    bool worn = false;
    // SteamVR's own opinion: it calls LeaveStandby when it wants the display live. That is a second,
    // independent "someone is here" cue, and the one the runtime itself acts on.
    bool awake = false;

    double ly = 0.5, ry = 0.5;      // eyes' height in the capture volume, 0..1
    double gazeX = 0.5, gazeY = 0.5;
    bool autoIpd = true;   // the driver's guided IPD tune is enabled
    // The tune's progress, published by the driver: 0 idle, 1 running, 2 finished (message says how).
    unsigned ipdTune = 0;
    std::string ipdTuneMessage;
    // Which tune ipdTune describes. TuneRunning/TuneFinished are levels: without the id a watcher sees the
    // *previous* tune's TuneFinished and decides it is done, which hid the card five seconds early.
    unsigned ipdTuneId = 0;
};

// A missing graphic draws a red box. There is deliberately no built-in fallback art: a card that quietly
// shows the previous design is worse than one that says, visibly, that its art is gone.
void placeholderArt(std::vector<uint8_t> &pixels, int size) {
    pixels.assign(static_cast<size_t>(size) * size * 4, 0);
    const int border = std::max(3, size / 40);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const bool edge = x < border || y < border || x >= size - border || y >= size - border;
            uint8_t *px = &pixels[(static_cast<size_t>(y) * size + x) * 4];
            px[0] = edge ? 230 : 120;
            px[1] = edge ? 40 : 20;
            px[2] = edge ? 40 : 20;
            px[3] = edge ? 255 : 170;
        }
    }
}

// Loads an SVG from the first directory that has it, or a red box when none does.
bool loadArt(const char *file, const std::vector<std::string> &dirs, int size,
             std::vector<uint8_t> &pixels, std::string &source) {
    pixels.clear();
#if defined(PIMAX_HAVE_RSVG)
    for (const std::string &dir : dirs) {
        const std::string path = dir + "/" + file;
        if (access(path.c_str(), R_OK) != 0) continue;
        if (svg::rasterise(path, size, size, pixels)) {
            source = path;
            return true;
        }
    }
#else
    (void)dirs;
#endif
    placeholderArt(pixels, size);
    source = std::string("MISSING: ") + file;
    return false;
}

std::string gLogPath;
std::string gGuideDir;      // set by --guide-dir, else searched
std::string gDumpArt;       // --dump-art DIR: render the cards and exit, no VR needed

std::vector<std::string> guideDirs(const char *argv0) {
    std::vector<std::string> dirs;
    if (!gGuideDir.empty()) dirs.push_back(gGuideDir);
    if (const char *env = std::getenv("PIMAX_GUIDE_DIR")) dirs.emplace_back(env);
    // A checkout in the current directory wins: editing art and previewing it is the common case,
    // and silently rendering the installed copy instead wastes a great deal of confusion.
    dirs.emplace_back("resources/guide");
    if (const char *home = std::getenv("HOME"))
        dirs.push_back(std::string(home) + "/.local/share/pimax/guide");
    if (const char *slash = argv0 ? std::strrchr(argv0, '/') : nullptr) {
        const std::string exeDir(argv0, static_cast<size_t>(slash - argv0));
        dirs.push_back(exeDir + "/../resources/guide");
        dirs.push_back(exeDir + "/../../resources/guide");
    }
    return dirs;
}

bool readMetrics(Metrics &m) {
    // Straight out of the driver's shared region: no file to be stale, no text to parse, no precision or
    // locale to lose. The attachment is the lifetime - if the region is gone, so is the state.
    static pimax::shm::Client link;
    static std::string lastLinkError;
    static uint64_t lastGeneration = 0;
    static double lastGenerationAt = 0;
    const double now = nowSeconds();
    if (!link.attached()) {
        if (!link.attach(pimax::controlSocketPath())) {
            if (!link.lastError().empty() && link.lastError() != lastLinkError) {
                lastLinkError = link.lastError();
                note("state: %s\n", lastLinkError.c_str());
            }
            return false;
        }
        note("state: attached to the driver's shared region\n");
    }
    pimax::shm::State raw;
    if (!link.read(raw)) {
        link.detach();
        return false;
    }
    if (raw.generation != lastGeneration) {
        lastGeneration = raw.generation;
        lastGenerationAt = now;
    } else if (now - lastGenerationAt > 3.0) {
        // The region is there but the driver has not published for three seconds: treat it exactly like the
        // stale file this replaced, rather than showing a guide based on last night's wear. Detach as well,
        // because a mapping outlives the driver that made it - the next attach is what finds a new one.
        link.detach();
        return false;
    }
    m.valid = raw.valid != 0;
    m.worn = raw.worn != 0;
    m.awake = raw.awake != 0;
    m.ly = raw.gLy;
    m.ry = raw.gRy;
    m.gazeX = raw.gaze2dX;
    m.gazeY = raw.gaze2dY;
    m.autoIpd = raw.autoipd != 0;
    m.ipdTune = raw.ipdTune;
    m.ipdTuneMessage = raw.ipdTuneMessage;
    m.ipdTuneId = raw.ipdTuneId;
    return true;
}

struct Card {
    vr::VROverlayHandle_t handle = vr::k_ulOverlayHandleInvalid;
    double alpha = 0.0;
    double target = 0.0;
    bool shown = false;
    bool uploaded = false;
    // Held until the card is first shown. Uploading at startup does not work: when SteamVR autolaunches
    // this app nobody is wearing the headset yet, the runtime is in standby, and overlay texture
    // uploads are silently dropped - the overlay is created, shown, reports itself visible, and has no
    // pixels at all. That is what "the guide never comes up" was.
    std::vector<uint8_t> pixels;
    int artW = 0, artH = 0;
    double lastAttempt = -1e9;   // rate limit: a failing card must not retry on every switch
};

}  // namespace



namespace {

// A lease held over the control socket: the driver applies the condition while this connection is open and
// drops it the moment the connection closes. That is strictly better than the heartbeat files it replaces - a
// crashed holder closes its socket, so the condition cannot outlive the process that asked for it, and nobody
// has to write a timestamp every few seconds to prove they are alive.
class Lease {
public:
    ~Lease() { release(); }

    void hold(const char *verb) {
        if (fd_ >= 0) return;
        const std::string path = pimax::controlSocketPath();
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd_ < 0) return;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof addr.sun_path - 1);
        if (::connect(fd_, reinterpret_cast<sockaddr *>(&addr), sizeof addr) < 0) {
            note("lease: cannot reach the driver for %s\n", verb);
            release();
            return;
        }
        const std::string line = std::string(verb) + "\n";
        if (::write(fd_, line.data(), line.size()) != static_cast<ssize_t>(line.size())) {
            release();
            return;
        }
        char reply[128] = {};
        const ssize_t n = ::read(fd_, reply, sizeof reply - 1);
        note("lease: %s -> %.*s\n", verb, static_cast<int>(n > 0 ? n - 1 : 0), reply);
    }

    void release() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
};

// SteamVR runs its room-setup UI and asks the wearer to put the headset down, which is exactly when the
// driver would otherwise freeze the pose - room setup then has nothing to track and cannot be completed.
// The driver cannot see events (no chaperone API in the driver context), so this app relays the two that
// matter: a wear-override lease while setup runs, released when it commits.
Lease gWearOverrideLease;

void setWearOverride(bool active) {
    if (active) {
        gWearOverrideLease.hold("wear-override");
    } else {
        gWearOverrideLease.release();
    }
}

// Returns true while room setup is in progress. Called every loop iteration; the file is rewritten so
// the driver can expire it if this app dies mid-setup.
// True while SteamVR says its play space is not usable. This is the signal that matters: when it is set,
// room setup cannot complete unless the driver keeps publishing a live pose, and the wearer may well be
// standing in the middle of it with the headset on the desk. Warnings are ignored - "seated bounds invalid"
// and friends are benign - only the error range means nothing has been calibrated.
bool chaperoneNeedsSetup() {
    static double nextCheck = 0.0;
    static bool needs = false;
    static int lastState = -1;
    const double now = nowSeconds();
    if (now < nextCheck) return needs;
    nextCheck = now + 1.0;
    if (vr::VRChaperone() == nullptr) return needs;
    const vr::ChaperoneCalibrationState state = vr::VRChaperone()->GetCalibrationState();
    if (static_cast<int>(state) != lastState) {
        lastState = static_cast<int>(state);
        note("chaperone state %d (%s)\n", lastState,
             state == vr::ChaperoneCalibrationState_OK ? "calibrated"
                                                       : "needs room setup");
    }
    needs = static_cast<int>(state) >= vr::ChaperoneCalibrationState_Error;
    return needs;
}

bool pumpRoomSetupEvents() {
    static bool inSetup = false;
    static uint32_t setupPid = 0;
    static bool traceChecked = false;
    static bool tracing = false;
    if (!traceChecked) {
        traceChecked = true;
        tracing = access("/tmp/pimax-event-trace", F_OK) == 0;
    }
    if (vr::VRSystem() == nullptr) return inSetup;
    vr::VREvent_t event{};
    while (vr::VRSystem()->PollNextEvent(&event, sizeof event)) {
        if (tracing) {
            note("event %u (%s)\n", event.eventType,
                 vr::VRSystem()->GetEventTypeNameFromEnum(
                     static_cast<vr::EVREventType>(event.eventType)));
        }
        switch (event.eventType) {
        // VREvent_ChaperoneRoomSetupStarting is not delivered to background apps - measured, zero of them
        // across a full room setup - so the trigger is the setup app's own process lifecycle, which is
        // delivered and names the app.
        case vr::VREvent_ProcessConnected:
        case vr::VREvent_ProcessDisconnected: {
            const uint32_t pid = event.data.process.pid;
            if (pid == 0) break;
            // Ask the process itself. SteamVR's pid-to-appkey lookup answers from a cache, and a recycled
            // pid can come back naming an app that is not running - which latches this flag with nothing
            // left to clear it.
            char cmdline[256] = {};
            char path[64];
            std::snprintf(path, sizeof path, "/proc/%u/cmdline", pid);
            bool isSetup = false;
            if (FILE *proc = std::fopen(path, "rb")) {
                const size_t n = std::fread(cmdline, 1, sizeof cmdline - 1, proc);
                std::fclose(proc);
                cmdline[n] = 0;
                for (size_t i = 0; i + 1 < n; ++i) {
                    if (cmdline[i] == 0) cmdline[i] = ' ';  // argv is NUL separated
                }
                isSetup = std::strstr(cmdline, "steamvr_room_setup") != nullptr;
            }
            if (!isSetup) break;
            if (event.eventType == vr::VREvent_ProcessConnected) {
                setupPid = pid;
                if (!inSetup) {
                    inSetup = true;
                    note("room setup started - reporting worn so the pose is tracked\n");
                }
            } else if (pid == setupPid || setupPid == 0) {
                setupPid = 0;
                if (inSetup) {
                    inSetup = false;
                    note("room setup finished\n");
                }
            }
            break;
        }
        case vr::VREvent_ChaperoneRoomSetupCommitted:
            if (inSetup) {
                inSetup = false;
                note("room setup committed\n");
            }
            break;
        default:
            break;
        }
    }
    if (inSetup && setupPid != 0) {
        char proc[64];
        std::snprintf(proc, sizeof proc, "/proc/%u", setupPid);
        if (access(proc, F_OK) != 0) {
            inSetup = false;
            setupPid = 0;
            note("room setup process is gone\n");
        }
    }
    const bool needs = chaperoneNeedsSetup();
    setWearOverride(inSetup || needs);
    return inSetup || needs;
}

} // namespace


// ---- calibration -------------------------------------------------------------------------------
//
// The wearer sees a green dot on black, then the same on white. Each fixation is one calib-point3d
// request to the driver, which owns the eye tracker: the driver pauses the gaze stream, asks the
// device to collect, and reports the device's own result code.
//
// The device answers 0x20000502 when it has no usable eye data for that point - a blink, a glance
// away. That is not a failure worth interrupting for: the dot turns amber for a moment and the point
// is collected again, up to three times, so a blink costs a second rather than the whole run. A
// rejection changes colour only, because the point itself must not move while the device samples it.

namespace {

struct CalibPoint {
    double x, y;   // metres in headset space: +x right, +y up, at kCalibDistance ahead
};

// Pimax's own point sets, in their order. The device's display frame has x mirrored relative to the
// wearer's, so the x sent to the device is negated (see the calibration section of EYE-TRACKING.md).
const CalibPoint kDarkPoints[] = {
    {0.0, 0.0},        // centre
    {0.536, 0.536},    // top right
    {-0.536, -0.536},  // bottom left
    {-0.536, 0.536},   // top left
    {0.536, -0.536},   // bottom right
};
const CalibPoint kWhitePoints[] = {
    {0.932, 0.0},      // right
    {-0.932, 0.0},     // left
    {0.0, 0.840},      // up
    {0.0, -0.932},     // down
};
// The *device* wants its points on a plane 2 m away; the *dot* is drawn much closer. Overlays are
// depth sorted, so a dot at 2 m sits behind the black background quad at 1.2 m and is never seen - the
// first version of this showed exactly that: dark screen, no dot. Drawing at 1.0 m puts it in front,
// and the offsets are scaled by the same factor so the angle the eye sees is unchanged, which is the
// only thing the calibration actually depends on.
// Everything has to sit inside the dashboard plane at 1 m: an overlay beyond it is drawn behind the
// dashboard and is invisible whenever the dashboard is up. So the background is at 0.8 m (2.6 m wide,
// about 116 degrees) and the dot at 0.6 m, both well inside.
const double kCalibDistance = 2.0;      // mm sent to the device
const double kDotRenderDistance = 0.6;  // metres in front of the headset
const double kBgRenderDistance = 0.8;
const double kBgWidth = 2.6;
const double kDotWidth = 0.014;         // about 1.3 degrees at 0.6 m

// One line in, one line out, over the driver's control socket. The connection is the lifetime: if
// this process dies, the driver sees EOF and resumes streaming on its own.
class ControlLink {
public:
    ~ControlLink() { close(); }

    bool connectToDriver() {
        const std::string path = pimax::controlSocketPath();
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd_ < 0) return false;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof addr.sun_path - 1);
        if (::connect(fd_, reinterpret_cast<sockaddr *>(&addr), sizeof addr) < 0) {
            note("calibrate: cannot connect to %s: %s\n", path.c_str(), std::strerror(errno));
            close();
            return false;
        }
        return true;
    }

    std::string request(const std::string &line) {
        if (fd_ < 0) return {};
        const std::string out = line + "\n";
        if (::write(fd_, out.data(), out.size()) != static_cast<ssize_t>(out.size())) return {};
        for (;;) {
            const auto nl = pending_.find('\n');
            if (nl != std::string::npos) {
                std::string reply = pending_.substr(0, nl);
                pending_.erase(0, nl + 1);
                return reply;
            }
            char buf[512];
            const ssize_t n = ::read(fd_, buf, sizeof buf);
            if (n <= 0) return {};
            pending_.append(buf, static_cast<size_t>(n));
        }
    }

    void close() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

private:
    int fd_ = -1;
    std::string pending_;
};

// --- head placement composite ---------------------------------------------------------------------
//
// A backdrop (the head and its neutral ring) with the headset drawn over it, moved by however far the
// headset actually sits from where it should. The element is blended on the CPU and handed to the
// compositor as one texture, so the two graphics always agree on geometry; layering them as two overlays
// would be cheaper, but cannot be masked, and later passes (arrows, ring highlights) need masking.
//
// Only redrawn when the offset moves by a whole pixel: at rest this costs nothing, and while the wearer is
// adjusting it is one texture update per frame of a 512-pixel square.
struct PlacementComposite {
    int size = 0;
    std::vector<uint8_t> backdrop;   // head.svg, straight RGBA
    std::vector<uint8_t> element;    // headset.svg, straight RGBA, transparent around the headset
    std::vector<uint8_t> frame;
    // One stationary ring per stage, loaded once. Order matches Ring below.
    std::vector<std::vector<uint8_t>> rings;
    // The stage overlays: arrows and lines showing the movement expected of the wearer. They travel with the
    // headset graphic, because they point at what the headset should do relative to where it is.
    std::vector<std::vector<uint8_t>> overlays;
    vr::VROverlayHandle_t handle = vr::k_ulOverlayHandleInvalid;
    int lastOffset = std::numeric_limits<int>::max();
    int lastRing = -2;
    int lastOverlay = -2;
    int lastOverlayOffset = std::numeric_limits<int>::max();
    bool showing = false;

    enum Ring { RingCorrect = 0, RingMove = 1, RingWaiting = 2, RingNone = -1 };
    enum Overlay {
        OverlayCorrect = 0,
        OverlayNudgeUp = 1,
        OverlayNudgeDown = 2,
        OverlayMoveUp = 3,
        OverlayMoveDown = 4,
        OverlayWaiting = 5,
        OverlayNone = -1
    };

    // Art and overlay are separate questions: the overlay is created only once the art has loaded, so
    // asking ready() before that is always false and the overlay would never exist at all.
    bool hasArt() const { return size > 0; }
    bool ready() const { return hasArt() && handle != vr::k_ulOverlayHandleInvalid; }

    bool load(const std::vector<std::string> &dirs, int sizePx) {
        std::vector<uint8_t> head, headset;
        std::string usedHead, usedHeadset;
        loadArt("head.svg", dirs, sizePx, head, usedHead);
        loadArt("headset.svg", dirs, sizePx, headset, usedHeadset);
        // Rings are stationary: composited after the headset so they sit over it, and never moved.
        rings.assign(3, {});
        const char *names[3] = {"correct-ring.svg", "move-ring.svg", "waiting-ring.svg"};
        std::string usedRings;
        for (int i = 0; i < 3; ++i) {
            std::string source;
            loadArt(names[i], dirs, sizePx, rings[i], source);
            usedRings += " " + source;
        }
        // Stage overlays. A missing one is not fatal - the indicator still works without its arrows - so
        // these are noted and skipped rather than refusing the whole compositor.
        overlays.assign(6, {});
        const char *overlayNames[6] = {"correct-overlay.svg",     "nudge-up-overlay.svg",
                                       "nudge-down-overlay.svg",  "move-up-overlay.svg",
                                       "move-down-overlay.svg",   "waiting-overlay.svg"};
        std::string usedOverlays;
        for (int i = 0; i < 6; ++i) {
            std::string source;
            loadArt(overlayNames[i], dirs, sizePx, overlays[i], source);
            usedOverlays += " " + source;
        }
        note("composite: %dx%d\n  head     %s\n  headset  %s\n  rings   %s\n  overlays %s\n", sizePx,
             sizePx, usedHead.c_str(), usedHeadset.c_str(), usedRings.c_str(), usedOverlays.c_str());
        size = sizePx;
        backdrop = std::move(head);
        element = std::move(headset);
        frame.assign(static_cast<size_t>(size) * size * 4, 0);
        lastOffset = std::numeric_limits<int>::max();
        return true;
    }

    // Straight (non-premultiplied) RGBA source over destination, with a vertical shift.
    void blend(const std::vector<uint8_t> &src, int shift) {
        if (src.empty()) return;
        for (int y = 0; y < size; ++y) {
            const int sy = y - shift;
            if (sy < 0 || sy >= size) continue;
            const uint8_t *s = &src[static_cast<size_t>(sy) * size * 4];
            uint8_t *dst = &frame[static_cast<size_t>(y) * size * 4];
            for (int x = 0; x < size; ++x) {
                const unsigned a = s[x * 4 + 3];
                if (a == 0) continue;
                uint8_t *d = &dst[x * 4];
                if (a == 255) {
                    d[0] = s[x * 4 + 0];
                    d[1] = s[x * 4 + 1];
                    d[2] = s[x * 4 + 2];
                    d[3] = 255;
                    continue;
                }
                for (int c = 0; c < 3; ++c) {
                    d[c] = static_cast<uint8_t>((s[x * 4 + c] * a + d[c] * (255 - a)) / 255);
                }
                d[3] = static_cast<uint8_t>(a + d[3] * (255 - a) / 255);
            }
        }
    }

    // Composes one frame and uploads it: backdrop, then the headset at `offsetPx` (positive = down), then the
    // stationary ring, then the stage overlay travelling with the headset. Any input changing is a redraw;
    // nothing changing costs nothing.
    bool compose(vr::IVROverlay *ov, int offsetPx, int ring, int overlay, int overlayOffset) {
        if (!ready()) return false;
        if (offsetPx == lastOffset && ring == lastRing && overlay == lastOverlay &&
            overlayOffset == lastOverlayOffset) {
            return false;
        }
        lastOffset = offsetPx;
        lastRing = ring;
        lastOverlay = overlay;
        lastOverlayOffset = overlayOffset;

        frame = backdrop;
        blend(element, std::clamp(offsetPx, -size, size));
        if (ring >= 0 && ring < static_cast<int>(rings.size())) blend(rings[ring], 0);
        if (overlay >= 0 && overlay < static_cast<int>(overlays.size())) {
            blend(overlays[overlay], std::clamp(overlayOffset, -size, size));
        }

        bool viaGl = false;
        uploadOverlayPixels(ov, handle, frame.data(), size, size, viaGl);
        return true;
    }

};


// "code 0x20000502" -> 0x20000502; "ok ..." -> 0. Anything else is treated as a failure code.
uint32_t parseReplyCode(const std::string &reply) {
    const auto at = reply.find("0x");
    if (at == std::string::npos) return reply.rfind("ok", 0) == 0 ? 0 : 0xffffffffu;
    return static_cast<uint32_t>(std::strtoul(reply.c_str() + at, nullptr, 16));
}

bool makeOverlay(vr::IVROverlay *ov, const std::string &key, const char *name, float widthM,
                 float distanceM, uint32_t sortOrder, vr::VROverlayHandle_t &handle) {
    if (ov->CreateOverlay(key.c_str(), name, &handle) != vr::VROverlayError_None) {
        note("calibrate: cannot create overlay %s\n", key.c_str());
        return false;
    }
    ov->SetOverlayWidthInMeters(handle, widthM);
    ov->SetOverlaySortOrder(handle, sortOrder);
    vr::HmdMatrix34_t m{};
    m.m[0][0] = 1; m.m[1][1] = 1; m.m[2][2] = 1;
    m.m[2][3] = -distanceM;
    ov->SetOverlayTransformTrackedDeviceRelative(handle, vr::k_unTrackedDeviceIndex_Hmd, &m);
    return true;
}

void placeDot(vr::IVROverlay *ov, vr::VROverlayHandle_t handle, double x, double y) {
    const double scale = kDotRenderDistance / kCalibDistance;
    vr::HmdMatrix34_t m{};
    m.m[0][0] = 1; m.m[1][1] = 1; m.m[2][2] = 1;
    m.m[0][3] = static_cast<float>(x * scale);
    m.m[1][3] = static_cast<float>(y * scale);
    m.m[2][3] = static_cast<float>(-kDotRenderDistance);
    ov->SetOverlayTransformTrackedDeviceRelative(handle, vr::k_unTrackedDeviceIndex_Hmd, &m);
}

void tint(vr::IVROverlay *ov, vr::VROverlayHandle_t handle, float r, float g, float b) {
    ov->SetOverlayColor(handle, r, g, b);
}

// The wear latch is held by a lease: while the calibration connection is open the driver treats the headset
// as worn, and a process that dies mid-calibration simply closes its socket.
Lease gCalibrationLease;

void holdWearLatch() { gCalibrationLease.hold("calib-lock"); }

double easeInOut(double t) {
    if (t < 0.0) return 0.0;
    if (t > 1.0) return 1.0;
    return t < 0.5 ? 2 * t * t : 1 - 2 * (1 - t) * (1 - t);
}

}  // namespace

// Returns 0 when the sequence completed and the device accepted a fit, 1 otherwise. The caller has
// already initialised OpenVR as a background app, so the HMD belongs to whoever is running SteamVR.
int runCalibration(vr::IVROverlay *ov, vr::IVRSystem *system, bool keepStream) {
    (void)system;
    ControlLink link;
    if (!link.connectToDriver()) {
        note("calibrate: the driver is not listening; is SteamVR running?\n");
        return 1;
    }

    const std::string keyBase = "pimax.calib." + std::to_string(static_cast<long>(getpid()));
    vr::VROverlayHandle_t bgBlack = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayHandle_t bgWhite = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayHandle_t dot = vr::k_ulOverlayHandleInvalid;
    if (!makeOverlay(ov, keyBase + ".black", "CalibBlack", static_cast<float>(kBgWidth),
                     static_cast<float>(kBgRenderDistance), 100, bgBlack) ||
        !makeOverlay(ov, keyBase + ".white", "CalibWhite", static_cast<float>(kBgWidth),
                     static_cast<float>(kBgRenderDistance), 101, bgWhite) ||
        !makeOverlay(ov, keyBase + ".dot", "CalibDot", static_cast<float>(kDotWidth),
                     static_cast<float>(kDotRenderDistance), 110, dot)) {
        return 1;
    }

    // Three textures, uploaded once each: a background has no animation, and the dot's colour changes
    // with SetOverlayColor and its size with the width, so nothing is re-uploaded mid-run. Repeated
    // SetOverlayRaw is what took the compositor down before.
    std::vector<uint8_t> black(4 * 4 * 4, 0);
    for (size_t i = 3; i < black.size(); i += 4) black[i] = 255;
    std::vector<uint8_t> white = black;
    for (size_t i = 0; i < white.size(); i += 4) {
        white[i] = white[i + 1] = white[i + 2] = 255;
    }
    const int dotSize = 128;
    std::vector<uint8_t> disc(static_cast<size_t>(dotSize) * dotSize * 4, 0);
    for (int y = 0; y < dotSize; ++y) {
        for (int x = 0; x < dotSize; ++x) {
            const double dx = x - dotSize / 2.0 + 0.5, dy = y - dotSize / 2.0 + 0.5;
            const double d = std::sqrt(dx * dx + dy * dy);
            const double cover = std::clamp((dotSize * 0.46 - d) / 2.0, 0.0, 1.0);
            uint8_t *px = &disc[(static_cast<size_t>(y) * dotSize + x) * 4];
            px[0] = 40; px[1] = 255; px[2] = 90;
            px[3] = static_cast<uint8_t>(cover * 255.0);
        }
    }
    bool viaGl = false;
    uploadOverlayPixels(ov, bgBlack, black.data(), 4, 4, viaGl);
    uploadOverlayPixels(ov, bgWhite, white.data(), 4, 4, viaGl);
    uploadOverlayPixels(ov, dot, disc.data(), dotSize, dotSize, viaGl);
    ov->SetOverlayAlpha(bgWhite, 0.0f);
    ov->SetOverlayColor(dot, 1.0f, 1.0f, 1.0f);   // a white tint under a green texture is the green dot
    ov->SetOverlaySortOrder(bgBlack, 100);
    ov->SetOverlaySortOrder(bgWhite, 101);
    ov->SetOverlaySortOrder(dot, 110);
    ov->ShowOverlay(bgBlack);
    ov->ShowOverlay(bgWhite);
    ov->ShowOverlay(dot);
    holdWearLatch();

    note("calibrate: dot %.0f mm at %.1f m, %d + %d points\n", kDotWidth * 1000.0,
         kDotRenderDistance,
         static_cast<int>(sizeof kDarkPoints / sizeof kDarkPoints[0]),
         static_cast<int>(sizeof kWhitePoints / sizeof kWhitePoints[0]));

    // The device sometimes refuses a fit (0x20000508) for data it has just accepted point by point.
    // Settling for a second while the driver drains, then retrying, turns that from a failed run into
    // a slower one. Returns the device's final code.
    auto applyWithRetries = [&](const char *when) -> uint32_t {
        uint32_t code = 0xffffffffu;
        for (int attempt = 0; attempt < 3 && !gStop; ++attempt) {
            const double settle = nowSeconds();
            while (!gStop && nowSeconds() - settle < 1.0) {
                holdWearLatch();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            code = parseReplyCode(link.request("calib-apply"));
            note("calibrate: apply %s attempt %d -> 0x%08x\n", when, attempt + 1, code);
            if (code == 0) break;
        }
        return code;
    };

    // The realm has to be open before a session will really start: without it the device acks every
    // point and discards it, and the whole run reports success while changing nothing.
    {
        const std::string realm = link.request("calib-open-realm");
        note("calibrate: realm %s\n", realm.c_str());
    }

    auto startSession = [&]() {
        const std::string reply = link.request(keepStream ? "calib-start stream" : "calib-start");
        note("calibrate: start (%s) -> %s\n", keepStream ? "stream kept" : "stream paused",
             reply.c_str());
        return parseReplyCode(reply);
    };

    auto runCycle = [&](const CalibPoint *points, int count, const char *label) -> bool {
        for (int i = 0; i < count && !gStop; ++i) {
            // Move, then pulse: a wearer tracks a moving target far better than one that teleports.
            const double startX = (i == 0) ? 0.0 : points[i - 1].x;
            const double startY = (i == 0) ? 0.0 : points[i - 1].y;
            const double moveStart = nowSeconds();
            while (!gStop && nowSeconds() - moveStart < 0.5) {
                holdWearLatch();
                const double t = easeInOut((nowSeconds() - moveStart) / 0.5);
                placeDot(ov, dot, startX + (points[i].x - startX) * t,
                         startY + (points[i].y - startY) * t);
                std::this_thread::sleep_for(std::chrono::milliseconds(11));
            }
            placeDot(ov, dot, points[i].x, points[i].y);
            // A brief grow-and-settle, the same cue their app uses, to say "look here, now".
            for (int step = 0; step <= 10 && !gStop; ++step) {
                const double k = step <= 5 ? step / 5.0 : (10 - step) / 5.0;
                ov->SetOverlayWidthInMeters(dot, static_cast<float>(kDotWidth * (1.0 + 0.5 * k)));
                holdWearLatch();
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            ov->SetOverlayWidthInMeters(dot, static_cast<float>(kDotWidth));

            // Collect. 0x20000502 means the device had no eye data; amber and again, quietly.
            char cmd[128];
            std::snprintf(cmd, sizeof cmd, "calib-point3d %.3f %.3f %.1f", -points[i].x, points[i].y,
                          kCalibDistance * 1000.0);
            uint32_t code = 0xffffffffu;
            int attempts = 0;
            for (; attempts < 3 && !gStop; ++attempts) {
                holdWearLatch();
                // Time it. The Windows SDK blocked for up to 3 s per point because the device is
                // sampling for that long; an ack that comes back in milliseconds means nothing was
                // collected, and every later step then "succeeds" with no model behind it.
                const double collectStart = nowSeconds();
                code = parseReplyCode(link.request(cmd));
                const double collectSeconds = nowSeconds() - collectStart;
                note("calibrate: %s point %d collect took %.3f s\n", label, i, collectSeconds);
                if (code == 0) break;
                tint(ov, dot, 1.0f, 0.72f, 0.15f);      // amber: "hold still, trying again"
                std::this_thread::sleep_for(std::chrono::milliseconds(350));
                tint(ov, dot, 1.0f, 1.0f, 1.0f);
            }
            if (code == 0) {
                tint(ov, dot, 1.0f, 1.0f, 1.0f);        // white tint = full green, "got it"
                note("calibrate: %s point %d accepted after %d attempt(s)\n", label, i, attempts);
            } else {
                note("calibrate: %s point %d NOT collected (code 0x%08x)\n", label, i, code);
            }
            tint(ov, dot, 1.0f, 0.55f, 0.55f);
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            tint(ov, dot, 1.0f, 1.0f, 1.0f);
            // Dwell, as their app does: the device keeps sampling for a moment after the request.
            const double dwellStart = nowSeconds();
            while (!gStop && nowSeconds() - dwellStart < 0.6) {
                holdWearLatch();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        return !gStop;
    };

    bool ok = true;
    ok = ok && runCycle(kDarkPoints, static_cast<int>(sizeof kDarkPoints / sizeof kDarkPoints[0]), "dark");
    uint32_t applyCode = applyWithRetries("dark");

    if (ok && applyCode == 0) {
        // Back to centre before anything else happens. The dark cycle ends on a corner, and turning the
        // screen white with the dot still out there reads as "carry on" - their app returns the dot to
        // the middle first, and it gives the eye somewhere neutral to rest while the light changes.
        const double backStart = nowSeconds();
        const CalibPoint last = kDarkPoints[(sizeof kDarkPoints / sizeof kDarkPoints[0]) - 1];
        while (!gStop && nowSeconds() - backStart < 0.5) {
            holdWearLatch();
            const double t = easeInOut((nowSeconds() - backStart) / 0.5);
            placeDot(ov, dot, last.x * (1.0 - t), last.y * (1.0 - t));
            std::this_thread::sleep_for(std::chrono::milliseconds(11));
        }
        placeDot(ov, dot, 0.0, 0.0);

        // Fade to white: the pupils constrict, so the second pass samples a different pupil size.
        note("calibrate: fading to white over 2 s\n");
        const double fadeStart = nowSeconds();
        while (!gStop && nowSeconds() - fadeStart < 2.0) {
            holdWearLatch();
            const double t = std::min(1.0, (nowSeconds() - fadeStart) / 2.0);
            ov->SetOverlayAlpha(bgWhite, static_cast<float>(t));
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        ov->SetOverlayAlpha(bgWhite, 1.0f);

        const uint32_t startCode = startSession();
        if (startCode == 0) {
            ok = runCycle(kWhitePoints, static_cast<int>(sizeof kWhitePoints / sizeof kWhitePoints[0]),
                          "white");
            applyCode = applyWithRetries("white");
        }
    }

    // Read the stored calibration back *before* stopping: the capture from Pimax's own runtime is
    // apply -> retrieve -> stop, and retrieving after the stop returns an empty blob.
    const std::string retrieve =
        link.request("calib-retrieve " + pimax::controlSocketDir() + "/calibration-after.bin");
    const uint32_t stopCode = parseReplyCode(link.request("calib-stop"));
    note("calibrate: retrieve %s, stop 0x%08x\n", retrieve.c_str(), stopCode);
    link.request("calib-end");
    link.close();

    ov->DestroyOverlay(dot);
    ov->DestroyOverlay(bgWhite);
    ov->DestroyOverlay(bgBlack);
    gCalibrationLease.release();
    note("calibrate: %s\n", (ok && applyCode == 0) ? "complete" : "finished with failures");
    return (ok && applyCode == 0) ? 0 : 1;
}


// ---- gaze measurement --------------------------------------------------------------------------
//
// Does the calibration actually change what the tracker reports? Comparing the stored blob did not
// answer it (byte-identical after a run that reported success), so this measures behaviour instead:
// the wearer looks at targets whose angles we know exactly, and we record what the device says.
//
// Reported per target: the angle, the mean reported 2D gaze, its standard deviation (how steady the
// reading is), and sample count. Then a least-squares line per axis between angle and reported gaze,
// whose residual says how well the readings follow the targets - comparable between runs without
// assuming any projection, which is what makes a before/after comparison meaningful.

namespace {

struct GazeSample {
    double x = 0.5, y = 0.5;
    bool valid = false;
};

// Reads the driver's published gaze from the shared region: the same source the guide uses, so a measurement
// and the thing it measures cannot disagree about what the driver published.
bool readGaze(GazeSample &out) {
    static pimax::shm::Client link;
    if (!link.attached() && !link.attach(pimax::controlSocketPath())) return false;
    pimax::shm::State raw;
    if (!link.read(raw)) {
        link.detach();
        return false;
    }
    out.x = raw.gaze2dX;
    out.y = raw.gaze2dY;
    out.valid = raw.valid != 0;
    return true;
}

}  // namespace

int runMeasurement(vr::IVROverlay *ov, double dwellSeconds) {
    const std::string keyBase = "pimax.measure." + std::to_string(static_cast<long>(getpid()));
    vr::VROverlayHandle_t bg = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayHandle_t dot = vr::k_ulOverlayHandleInvalid;
    if (!makeOverlay(ov, keyBase + ".bg", "MeasureBg", static_cast<float>(kBgWidth),
                     static_cast<float>(kBgRenderDistance), 100, bg) ||
        !makeOverlay(ov, keyBase + ".dot", "MeasureDot", static_cast<float>(kDotWidth),
                     static_cast<float>(kDotRenderDistance), 110, dot)) {
        return 1;
    }
    std::vector<uint8_t> black(4 * 4 * 4, 0);
    for (size_t i = 3; i < black.size(); i += 4) black[i] = 255;
    const int dotSize = 128;
    std::vector<uint8_t> disc(static_cast<size_t>(dotSize) * dotSize * 4, 0);
    for (int y = 0; y < dotSize; ++y) {
        for (int x = 0; x < dotSize; ++x) {
            const double dx = x - dotSize / 2.0 + 0.5, dy = y - dotSize / 2.0 + 0.5;
            const double d = std::sqrt(dx * dx + dy * dy);
            const double cover = std::clamp((dotSize * 0.46 - d) / 2.0, 0.0, 1.0);
            uint8_t *px = &disc[(static_cast<size_t>(y) * dotSize + x) * 4];
            px[0] = 40; px[1] = 255; px[2] = 90;
            px[3] = static_cast<uint8_t>(cover * 255.0);
        }
    }
    bool viaGl = false;
    uploadOverlayPixels(ov, bg, black.data(), 4, 4, viaGl);
    uploadOverlayPixels(ov, dot, disc.data(), dotSize, dotSize, viaGl);
    ov->SetOverlayColor(dot, 1.0f, 1.0f, 1.0f);
    ov->ShowOverlay(bg);
    ov->ShowOverlay(dot);

    struct Result {
        double angleX, angleY;
        double meanX, meanY, stdX, stdY;
        int samples;
    };
    std::vector<Result> results;

    note("measure: looking at %d targets, %.1f s each\n",
         static_cast<int>(sizeof kDarkPoints / sizeof kDarkPoints[0]), dwellSeconds);

    for (const CalibPoint &p : kDarkPoints) {
        if (gStop) break;
        const double moveStart = nowSeconds();
        while (!gStop && nowSeconds() - moveStart < 0.6) {
            const double t = easeInOut((nowSeconds() - moveStart) / 0.6);
            placeDot(ov, dot, p.x * t, p.y * t);
            std::this_thread::sleep_for(std::chrono::milliseconds(11));
        }
        placeDot(ov, dot, p.x, p.y);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));   // let the eye arrive

        // Wait for the tracker to actually report a valid gaze before sampling. After a headset reset the
        // device is enumerable and "streaming" while still reporting invalid samples, and measuring then
        // produces a tidy summary computed from nothing.
        const double readyUntil = nowSeconds() + 10.0;
        bool everValid = false;
        while (!gStop && nowSeconds() < readyUntil) {
            GazeSample g;
            if (readGaze(g) && g.valid) { everValid = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!everValid) {
            note("measure: the tracker is not reporting a valid gaze; aborting rather than measuring nothing\n");
            ov->DestroyOverlay(dot);
            ov->DestroyOverlay(bg);
            return 2;
        }

        std::vector<double> xs, ys;
        const double until = nowSeconds() + dwellSeconds;
        while (!gStop && nowSeconds() < until) {
            GazeSample g;
            if (readGaze(g) && g.valid) {
                xs.push_back(g.x);
                ys.push_back(g.y);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
        }
        Result r{};
        r.angleX = std::atan2(p.x, kCalibDistance) * 180.0 / 3.14159265358979;
        r.angleY = std::atan2(p.y, kCalibDistance) * 180.0 / 3.14159265358979;
        r.samples = static_cast<int>(xs.size());
        if (r.samples > 1) {
            auto mean = [](const std::vector<double> &v) {
                double s = 0;
                for (double x : v) s += x;
                return s / v.size();
            };
            r.meanX = mean(xs);
            r.meanY = mean(ys);
            auto sd = [&](const std::vector<double> &v, double m) {
                double s = 0;
                for (double x : v) s += (x - m) * (x - m);
                return std::sqrt(s / (v.size() - 1));
            };
            r.stdX = sd(xs, r.meanX);
            r.stdY = sd(ys, r.meanY);
        }
        results.push_back(r);
        note("measure: %6.1f,%6.1f deg -> gaze %.3f,%.3f  sd %.3f,%.3f  n=%d\n", r.angleX, r.angleY,
             r.meanX, r.meanY, r.stdX, r.stdY, r.samples);
    }

    // Least-squares line angle -> reported gaze, then the residual around it. A better calibration
    // shows up as a smaller residual and a smaller spread; neither needs a projection assumption.
    auto fit = [&](bool xAxis, double &slope, double &intercept, double &rms) {
        double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (const Result &r : results) {
            if (r.samples < 2) continue;
            const double a = xAxis ? r.angleX : r.angleY;
            const double g = xAxis ? r.meanX : r.meanY;
            n += 1; sx += a; sy += g; sxx += a * a; sxy += a * g;
        }
        if (n < 2) return;
        slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);
        intercept = (sy - slope * sx) / n;
        double acc = 0;
        for (const Result &r : results) {
            if (r.samples < 2) continue;
            const double a = xAxis ? r.angleX : r.angleY;
            const double g = xAxis ? r.meanX : r.meanY;
            const double d = g - (slope * a + intercept);
            acc += d * d;
        }
        rms = std::sqrt(acc / n);
    };
    double slopeX = 0, intX = 0, rmsX = 0, slopeY = 0, intY = 0, rmsY = 0;
    fit(true, slopeX, intX, rmsX);
    fit(false, slopeY, intY, rmsY);
    double spread = 0;
    for (const Result &r : results) spread += r.stdX + r.stdY;
    spread /= (results.empty() ? 1.0 : static_cast<double>(results.size()));

    note("measure: fit X gaze = %.5f*angle + %.3f  residual %.4f\n", slopeX, intX, rmsX);
    note("measure: fit Y gaze = %.5f*angle + %.3f  residual %.4f\n", slopeY, intY, rmsY);
    note("measure: mean per-target spread %.4f\n", spread);
    note("measure: SUMMARY residual=%.4f spread=%.4f samples=%d\n", (rmsX + rmsY) / 2.0, spread,
         static_cast<int>(results.size()));

    // Persist the fit itself, in the form the gaze cursor uses, under ~/.local/share/pimax so it
    // survives a reboot: the per-wearer mapping is the only part of this that is ours, and losing it
    // means recalibrating every time the headset wakes.
    if (const char *home = std::getenv("HOME")) {
        const std::string dir = std::string(home) + "/.local/share/pimax";
        ::mkdir(dir.c_str(), 0755);
        if (FILE *m = std::fopen((dir + "/gaze-map.json").c_str(), "w")) {
            std::fprintf(m,
                         "{\"scaleX\": %.6f, \"centreX\": %.6f, \"scaleY\": %.6f, "
                         "\"centreY\": %.6f, \"residual\": %.5f}\n",
                         slopeX, intX, slopeY, intY, (rmsX + rmsY) / 2.0);
            std::fclose(m);
            note("measure: saved %s/gaze-map.json\n", dir.c_str());
            // Tell the driver, so the correction takes effect without restarting SteamVR.
            if (ControlLink link; link.connectToDriver()) {
                note("measure: driver reload -> %s\n", link.request("reload-gaze-map").c_str());
            }
        }
    }

    if (FILE *f = std::fopen("/tmp/pimax-gaze-measure.json", "w")) {
        std::fprintf(f, "{\"residual\": %.5f, \"spread\": %.5f, \"points\": [", (rmsX + rmsY) / 2.0,
                     spread);
        for (size_t i = 0; i < results.size(); ++i) {
            const Result &r = results[i];
            std::fprintf(f, "%s{\"ax\": %.2f, \"ay\": %.2f, \"gx\": %.4f, \"gy\": %.4f, \"sx\": %.4f, "
                            "\"sy\": %.4f, \"n\": %d}",
                         i ? ", " : "", r.angleX, r.angleY, r.meanX, r.meanY, r.stdX, r.stdY,
                         r.samples);
        }
        std::fprintf(f, "]}\n");
        std::fclose(f);
        note("measure: wrote /tmp/pimax-gaze-measure.json\n");
    }

    ov->DestroyOverlay(dot);
    ov->DestroyOverlay(bg);
    return 0;
}


// ---- gaze cursor --------------------------------------------------------------------------------
//
// A ring that follows where the device says the wearer is looking. It exists to answer one question by
// eye instead of by argument: does the reported gaze land where the wearer is actually looking?
//
// The mapping from the device's normalized 2D gaze to an angle comes from --measure, which fitted
// 0.00614 per degree in x and -0.00522 in y around (0.493, 0.460) on this headset. Those constants are a
// calibration of the *display* mapping, not of the eye: if the ring trails or leads the eye at the edges
// the constants are wrong, and that is worth knowing.
namespace {

constexpr double kGazeDistance = 0.6;

// The mapping is a line per axis, fitted from the last --measure run rather than hardcoded: the
// constants belong to this headset and this wearer, and a stale set makes the ring sit above or below
// the gaze in a way that looks like a tracking fault.
struct GazeMap {
    double scaleX = 0.00614, centreX = 0.493;
    double scaleY = -0.00522, centreY = 0.460;
    bool fromMeasurement = false;
};

// Reads key/value pairs out of a small flat JSON object.
bool readFlatJson(const char *path, const char *key, double &out) {
    FILE *f = std::fopen(path, "r");
    if (f == nullptr) return false;
    std::string text;
    char buf[2048];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);
    const std::string needle = std::string("\"") + key + "\"";
    const auto at = text.find(needle);
    if (at == std::string::npos) return false;
    const auto colon = text.find(':', at);
    if (colon == std::string::npos) return false;
    out = pimax::parseDouble(text.c_str() + colon + 1);
    return true;
}

GazeMap loadGazeMap() {
    GazeMap map;
    // The saved fit wins: it is per wearer and per seating, while /tmp only holds the last run.
    if (const char *home = std::getenv("HOME")) {
        const std::string path = std::string(home) + "/.local/share/pimax/gaze-map.json";
        double v = 0;
        if (readFlatJson(path.c_str(), "scaleX", v)) {
            map.scaleX = v;
            if (readFlatJson(path.c_str(), "centreX", v)) map.centreX = v;
            if (readFlatJson(path.c_str(), "scaleY", v)) map.scaleY = v;
            if (readFlatJson(path.c_str(), "centreY", v)) map.centreY = v;
            map.fromMeasurement = true;
            return map;
        }
    }
    FILE *f = std::fopen("/tmp/pimax-gaze-measure.json", "r");
    if (f == nullptr) return map;
    std::string text;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);
    // Least squares per axis over the points the measurement recorded: gaze = scale * angle + centre.
    double n2 = 0;
    double sax = 0, sgx = 0, saxx = 0, saxgx = 0;      // x axis: angle -> gaze
    double say = 0, sgy = 0, sayy = 0, saygy = 0;      // y axis: angle -> gaze
    size_t at = 0;
    while ((at = text.find("\"ax\":", at)) != std::string::npos) {
        const auto ax = std::atof(text.c_str() + text.find(':', at) + 1);
        const auto ay = pimax::parseDouble(text.c_str() + text.find("\"ay\":", at) + 5);
        const auto gx = pimax::parseDouble(text.c_str() + text.find("\"gx\":", at) + 5);
        const auto gy = pimax::parseDouble(text.c_str() + text.find("\"gy\":", at) + 5);
        n2 += 1;
        sax += ax; sgx += gx; saxx += ax * ax; saxgx += ax * gx;
        say += ay; sgy += gy; sayy += ay * ay; saygy += ay * gy;
        at = text.find("\"gy\":", at) + 5;
    }
    if (n2 >= 3) {
        const double dx = n2 * saxx - sax * sax;
        const double dy = n2 * sayy - say * say;
        if (std::fabs(dx) > 1e-9) {
            map.scaleX = (n2 * saxgx - sax * sgx) / dx;
            map.centreX = (sgx - map.scaleX * sax) / n2;
        }
        if (std::fabs(dy) > 1e-9) {
            map.scaleY = (n2 * saygy - say * sgy) / dy;
            map.centreY = (sgy - map.scaleY * say) / n2;
        }
        map.fromMeasurement = true;
    }
    return map;
}

}  // namespace

int runGazeCursor(vr::IVROverlay *ov, double seconds) {
    const std::string keyBase = "pimax.gaze." + std::to_string(static_cast<long>(getpid()));
    vr::VROverlayHandle_t bg = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayHandle_t ring = vr::k_ulOverlayHandleInvalid;
    if (!makeOverlay(ov, keyBase + ".bg", "GazeBg", static_cast<float>(kBgWidth),
                     static_cast<float>(kBgRenderDistance), 100, bg) ||
        !makeOverlay(ov, keyBase + ".ring", "GazeRing", 0.020f, static_cast<float>(kGazeDistance),
                     110, ring)) {
        return 1;
    }

    std::vector<uint8_t> black(4 * 4 * 4, 0);
    for (size_t i = 3; i < black.size(); i += 4) black[i] = 255;

    // A ring: an annulus with soft edges so it reads as a circle rather than a blocky blob.
    const int size = 128;
    std::vector<uint8_t> art(static_cast<size_t>(size) * size * 4, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const double dx = x - size / 2.0 + 0.5, dy = y - size / 2.0 + 0.5;
            const double d = std::sqrt(dx * dx + dy * dy);
            const double outer = size * 0.46, thickness = size * 0.07;
            const double cover = std::clamp((outer - d) / 2.0, 0.0, 1.0) *
                                 std::clamp((d - (outer - thickness)) / 2.0, 0.0, 1.0);
            uint8_t *px = &art[(static_cast<size_t>(y) * size + x) * 4];
            px[0] = 120; px[1] = 255; px[2] = 160;
            px[3] = static_cast<uint8_t>(cover * 255.0);
        }
    }

    bool viaGl = false;
    uploadOverlayPixels(ov, bg, black.data(), 4, 4, viaGl);
    uploadOverlayPixels(ov, ring, art.data(), size, size, viaGl);
    ov->SetOverlayColor(ring, 1.0f, 1.0f, 1.0f);
    ov->ShowOverlay(bg);
    ov->ShowOverlay(ring);

    GazeMap map = loadGazeMap();
    note("gaze: mapping %s  x = %.5f*angle + %.3f  y = %.5f*angle + %.3f\n",
         map.fromMeasurement ? "(from the last --measure)" : "(built-in, no --measure found)",
         map.scaleX, map.centreX, map.scaleY, map.centreY);
    note("gaze: ring at %.1f m, running for %.0f s (Ctrl-C to stop)\n", kGazeDistance, seconds);
    const double until = nowSeconds() + seconds;
    int shown = 0;
    while (!gStop && nowSeconds() < until) {
        GazeSample g;
        if (readGaze(g) && g.valid) {
            const double angleX = (g.x - map.centreX) / map.scaleX;
            const double angleY = (g.y - map.centreY) / map.scaleY;
            constexpr double kDeg = 3.14159265358979 / 180.0;
            const double radX = angleX * kDeg, radY = angleY * kDeg;
            // Clamped to a sane cone: a bad sample should park the ring at the edge, not fling it behind.
            const double limit = 45.0 * kDeg;
            const double rx = std::clamp(radX, -limit, limit);
            const double ry = std::clamp(radY, -limit, limit);
            vr::HmdMatrix34_t m{};
            m.m[0][0] = 1; m.m[1][1] = 1; m.m[2][2] = 1;
            m.m[0][3] = static_cast<float>(std::tan(rx) * kGazeDistance);
            m.m[1][3] = static_cast<float>(std::tan(ry) * kGazeDistance);
            m.m[2][3] = static_cast<float>(-kGazeDistance);
            ov->SetOverlayTransformTrackedDeviceRelative(ring, vr::k_unTrackedDeviceIndex_Hmd, &m);
            if (shown == 0) note("gaze: first valid sample %.3f,%.3f\n", g.x, g.y);
            ++shown;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    note("gaze: %d updates\n", shown);

    ov->DestroyOverlay(ring);
    ov->DestroyOverlay(bg);
    return 0;
}

int main(int argc, char **argv) {
    // Distance matters more than it looks: overlays and the SteamVR dashboard are depth sorted, so a
    // card placed beyond the dashboard plane is drawn *behind* it and is only found by peeking around
    // the edge. 1.2 m was behind it. 0.7 m is inside it, which is where a setup prompt belongs - and
    // a 0.26 m card there subtends about 21 degrees, slightly larger on the eye than before.
    double distance = 0.70;
    double cardM = 0.26;
    double seconds = 0.0;
    double stableSeconds = 3.0;
    double windowHalf = 0.05;      // "correct" means both eyes within 0.5 +/- this
    bool runIpd = true;
    bool calibrate = false;
    bool measure = false;
    bool panelMode = false;
    std::string panelPreview;
    bool gaze = false;
    double gazeSeconds = 120.0;
    bool keepStream = false;
    double measureSeconds = 1.5;
    bool showHelp = false;
    bool showVersion = false;

    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--no-ipd")) runIpd = false;
        else if (!std::strcmp(argv[i], "--calibrate")) calibrate = true;
        else if (!std::strcmp(argv[i], "--measure")) measure = true;
        else if (!std::strcmp(argv[i], "--panel")) panelMode = true;
        else if (!std::strcmp(argv[i], "--panel-preview") && i + 1 < argc) panelPreview = argv[++i];
        else if (!std::strcmp(argv[i], "--gaze")) gaze = true;
        else if (!std::strcmp(argv[i], "--gaze-seconds") && i + 1 < argc) gazeSeconds = pimax::parseDouble(argv[++i]);
        else if (!std::strcmp(argv[i], "--keep-stream")) keepStream = true;
        else if (!std::strcmp(argv[i], "--measure-seconds") && i + 1 < argc) measureSeconds = pimax::parseDouble(argv[++i]);
        else if (!std::strcmp(argv[i], "--stable") && i + 1 < argc) stableSeconds = pimax::parseDouble(argv[++i]);
        else if (!std::strcmp(argv[i], "--window") && i + 1 < argc) windowHalf = pimax::parseDouble(argv[++i]);
        else if (!std::strcmp(argv[i], "--guide-dir") && i + 1 < argc) gGuideDir = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-art") && i + 1 < argc) gDumpArt = argv[++i];
        else if (!std::strcmp(argv[i], "--log") && i + 1 < argc) gLogPath = argv[++i];
        else if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) showHelp = true;
        else if (!std::strcmp(argv[i], "--version") || !std::strcmp(argv[i], "-V")) showVersion = true;
        else if (argv[i][0] == '-') {
            std::fprintf(stderr, "pimax-control: unknown option \"%s\" (try --help)\n", argv[i]);
            return 2;
        } else if (argv[i][0] != '-') {
            // Only accept something that is entirely a number. SteamVR passes its own arguments when
            // it launches from the manifest, and atof() happily turns "pimax.linux.control" into 0.0 -
            // which put the card at the headset's origin, inside the wearer's face, where nothing is
            // visible and every log line still looks healthy.
            char *end = nullptr;
            const double v = std::strtod(argv[i], &end);
            if (end != argv[i] && end != nullptr && *end == '\0') {
                if (positional == 0) distance = v;
                else if (positional == 1) cardM = v;
                else if (positional == 2) seconds = v;
                ++positional;
            } else {
                std::fprintf(stderr, "pimax-control: ignoring non-numeric argument \"%s\"\n",
                             argv[i]);
            }
        }
    }

    if (showVersion) {
        std::printf("pimax-control %s\n", PIMAX_VERSION);
        return 0;
    }

    if (showHelp) {
        std::printf(
            "usage: pimax-control [--no-ipd] [--calibrate] [--measure] [--panel]\n"
            "                     [--panel-preview <png>] [--gaze] [--keep-stream]\n"
            "                     [--guide-dir <dir>] [--dump-art <dir>] [--log <file>]\n"
            "                     [--stable <s>] [--window <half>] [--measure-seconds <s>]\n"
            "                     [--gaze-seconds <s>] [<distance-m> [<card-m> [<seconds>]]]\n"
            "\n"
            "SteamVR launches this as the dashboard app; the positional numbers are for a manual scene.\n"
            "The log is appended to ~/.local/share/pimax/control.log unless --log is given.\n");
        return 0;
    }

    {
        std::string logPath = gLogPath;
        if (logPath.empty()) {
            if (const char *home = std::getenv("HOME")) {
                const std::string dir = std::string(home) + "/.local/share/pimax";
                mkdir(dir.c_str(), 0755);
                logPath = dir + "/control.log";
            }
        }
        if (!logPath.empty()) {
            // Append, and rotate at 4 MiB: truncating on every launch threw away the only record of
            // the previous session, which is exactly the one a fault report needs.
            struct stat st {};
            if (::stat(logPath.c_str(), &st) == 0 && st.st_size > 4 * 1024 * 1024) {
                std::rename(logPath.c_str(), (logPath + ".1").c_str());
            }
            gLog = std::fopen(logPath.c_str(), "a");
        }
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    // Same class of tool as --dump-art: no runtime, so it can run while the headset is in use.
    if (!panelPreview.empty()) return previewSettingsPanel(panelPreview.c_str());

    if (!gDumpArt.empty()) {
        // Authoring aid: render every card through the same path the app uses and write raw RGBA.
        // Does not touch SteamVR at all, so it can run while the headset is in use.
        const std::vector<std::string> dirs = guideDirs(argc > 0 ? argv[0] : nullptr);
        // Every layer the composite is built from, rendered exactly as the app renders it. A file that
        // cannot be loaded dumps its red placeholder, which is the point: it shows what the wearer would see.
        const char *dump[] = {"head.svg",          "headset.svg",       "correct-ring.svg",
                              "move-ring.svg",     "waiting-ring.svg",  "correct-overlay.svg",
                              "nudge-up-overlay.svg", "nudge-down-overlay.svg", "move-up-overlay.svg",
                              "move-down-overlay.svg", "waiting-overlay.svg", "ipd.svg"};
        mkdir(gDumpArt.c_str(), 0755);
        for (const char *name : dump) {
            std::vector<uint8_t> px;
            std::string source;
            loadArt(name, dirs, 512, px, source);
            const int w = 512, h = 512;
            std::string stem(name);
            if (stem.size() > 4) stem.resize(stem.size() - 4);
            const std::string out = gDumpArt + "/" + stem + ".rgba";
            FILE *f = std::fopen(out.c_str(), "wb");
            if (!f) {
                std::printf("cannot write %s\n", out.c_str());
                return 1;
            }
            std::fwrite(px.data(), 1, px.size(), f);
            std::fclose(f);
            std::printf("%-22s %dx%d  %s\n", name, w, h, source.c_str());
        }
        return 0;
    }

    note("placement: card %.2f m wide, %.2f m ahead of the headset\n", cardM, distance);

    vr::EVRInitError err = vr::VRInitError_None;
    vr::VR_Init(&err, vr::VRApplication_Background);
    if (err != vr::VRInitError_None) {
        note("VR_Init failed: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return 1;
    }
    vr::IVROverlay *ov = vr::VROverlay();
    if (!ov) {
        note("no IVROverlay\n");
        releaseOverlayTextures();
    vr::VR_Shutdown();
        return 1;
    }

    if (panelMode) {
        const int rc = runSettingsPanel(ov, argc > 0 ? argv[0] : nullptr);
        releaseOverlayTextures();
    vr::VR_Shutdown();
        return rc;
    }

    if (gaze) {
        const int rc = runGazeCursor(ov, gazeSeconds);
        releaseOverlayTextures();
    vr::VR_Shutdown();
        return rc;
    }

    if (measure) {
        const int rc = runMeasurement(ov, measureSeconds);
        releaseOverlayTextures();
    vr::VR_Shutdown();
        return rc;
    }

    if (calibrate) {
        // On demand only: nothing launches this automatically, and the guide keeps out of the way
        // because the driver publishes calib=1 while the wear latch is held.
        const int rc = runCalibration(ov, vr::VRSystem(), keepStream);
        releaseOverlayTextures();
    vr::VR_Shutdown();
        return rc;
    }

    // ---- one overlay per state, painted once ----------------------------------------------------
    struct Entry {
        guideart::State state;
        const char *key;       // overlay key suffix
        const char *name;      // overlay friendly name
        const char *svg;       // file in the guide directory
    };
    // One card remains: the IPD step. Everything about placing the headset is the composite now.
    const Entry entries[] = {
        {guideart::State::Ipd, "ipd", "Ipd", "ipd"},
    };
    const int kCards = static_cast<int>(sizeof(entries) / sizeof(entries[0]));
    std::vector<Card> cards(kCards);

    // Unique keys: an instance that dies without cleanup leaves its keys registered, and the next one
    // then silently fails to create those overlays.
    const std::string keyBase = "pimax.control." + std::to_string(static_cast<long>(getpid()));

    // A hidden overlay that exists from the start, purely for liveness: when the runtime goes away its
    // handles stop answering, which is the only reliable way a client learns SteamVR has exited. It is
    // never shown and never textured.
    vr::VROverlayHandle_t aliveHandle = vr::k_ulOverlayHandleInvalid;
    ov->CreateOverlay((keyBase + ".alive").c_str(), "Alive", &aliveHandle);

    const std::vector<std::string> artDirs = guideDirs(argc > 0 ? argv[0] : nullptr);
    const int artSize = 512;

    // Wait for the compositor to be presenting before creating anything. SteamVR autolaunches this
    // app within a second of vrserver, and an overlay uploaded before the compositor's Vulkan device
    // exists is accepted by vrserver and then never drawn: the log says the card is up, the wearer
    // sees nothing, and nothing anywhere reports an error. A cold start hit exactly that; a warm
    // start, where the compositor was already running, never did.
    {
        const double waitStart = nowSeconds();
        int ticks = 0;
        uint64_t frames = 0;
        while (!gStop && nowSeconds() - waitStart < 20.0) {
            // The frame counter is not session-relative - it read 25343 a second after a fresh
            // compositor - so it proves nothing about readiness. What matters is that a vsync has
            // just happened: that only becomes true once the compositor has a device and is ticking.
            float sinceVsync = -1.0f;
            const bool ok = vr::VRSystem()->GetTimeSinceLastVsync(&sinceVsync, &frames);
            if (ok && sinceVsync >= 0.0f && sinceVsync < 0.2f) {
                if (++ticks >= 3) break;
            } else {
                ticks = 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        note("compositor ready after %.2f s (frame %llu, hmd %s)\n", nowSeconds() - waitStart,
             static_cast<unsigned long long>(frames),
             vr::VRSystem()->IsTrackedDeviceConnected(vr::k_unTrackedDeviceIndex_Hmd) ? "connected"
                                                                                     : "absent");
    }
    // SetOverlayRaw can be accepted and still leave the compositor with no copy of the pixels, and
    // an overlay in that state exists, reports itself visible, and draws nothing - which looks
    // exactly like "the app never started". Ask the compositor what it holds instead of trusting
    // the return code, and re-upload once if it holds nothing.
    auto textureMatches = [&](vr::VROverlayHandle_t h, const std::vector<uint8_t> &want, int w,
                              int hgt, const char **why) {
        std::vector<uint8_t> back(static_cast<size_t>(w) * static_cast<size_t>(hgt) * 4);
        uint32_t rw = 0, rh = 0;
        const auto err = ov->GetOverlayImageData(h, back.data(), static_cast<uint32_t>(back.size()),
                                                 &rw, &rh);
        if (err != vr::VROverlayError_None) {
            *why = ov->GetOverlayErrorNameFromEnum(err);
            return false;
        }
        if (rw != static_cast<uint32_t>(w) || rh != static_cast<uint32_t>(hgt)) {
            *why = "wrong dimensions";
            return false;
        }
        long long diff = 0;
        const size_t n = std::min(want.size(), back.size());
        for (size_t i = 0; i < n; ++i) {
            const long long d = static_cast<long long>(back[i]) - static_cast<long long>(want[i]);
            diff += d < 0 ? -d : d;
        }
        const double mean = static_cast<double>(diff) / static_cast<double>(n ? n : 1);
        if (mean >= 1.0) {
            *why = "pixels differ from what was uploaded";
            return false;
        }
        *why = nullptr;
        return true;
    };

    for (int i = 0; i < kCards; ++i) {
        // Art only. Nothing touches the runtime here: SteamVR autolaunches this app before anyone is
        // wearing the headset, and both overlay creation and texture upload are unreliable at that
        // moment - uploads are dropped outright and a failed upload retried on every card switch
        // becomes an upload storm. Each card is created and uploaded when it is first needed.
        std::vector<uint8_t> pixels;
        int artW = artSize, artH = artSize;
        std::string source;
        loadArt((std::string(entries[i].svg) + ".svg").c_str(), artDirs, artSize, pixels, source);
        note("art %-10s %s\n", entries[i].svg, source.c_str());
        cards[i].pixels = std::move(pixels);
        cards[i].artW = artW;
        cards[i].artH = artH;
    }

    // Upload once, at first show, and insist that the compositor actually received the pixels: the
    // call returning success is not evidence, because the upload is asynchronous and is dropped
    // outright while the runtime is in standby.
    auto uploadCard = [&](Card &c, int index) -> bool {
        if (c.pixels.empty()) return false;
        for (int attempt = 0; attempt < 2; ++attempt) {
            const char *why = nullptr;
            bool viaGl = false;
            if (uploadOverlayPixels(ov, c.handle, c.pixels.data(), c.artW, c.artH, viaGl)) {
                for (int poll = 0; poll < 20 && !gStop; ++poll) {
                    // A GL texture is imported by the compositor, so reading the pixels back proves nothing.
                    // What it can answer is whether it holds a texture of the right size.
                    bool arrived = false;
                    if (viaGl) {
                        uint32_t tw = 0, th = 0;
                        arrived = ov->GetOverlayTextureSize(c.handle, &tw, &th) ==
                                      vr::VROverlayError_None &&
                                  tw == static_cast<uint32_t>(c.artW) &&
                                  th == static_cast<uint32_t>(c.artH);
                        why = arrived ? nullptr : "no texture of that size";
                    } else {
                        arrived = textureMatches(c.handle, c.pixels, c.artW, c.artH, &why);
                    }
                    if (arrived) {
                        // Say what the compositor believes about this overlay, now that it has
                        // pixels: a card that is uploaded, "visible", and zero-sized or unplaced is
                        // invisible for reasons no return code reports.
                        float w = -1.0f, a = -1.0f;
                        uint32_t order = 0;
                        vr::HmdMatrix34_t m{};
                        vr::TrackedDeviceIndex_t parent = vr::k_unTrackedDeviceIndexInvalid;
                        ov->GetOverlayWidthInMeters(c.handle, &w);
                        ov->GetOverlayAlpha(c.handle, &a);
                        ov->GetOverlaySortOrder(c.handle, &order);
                        ov->GetOverlayTransformTrackedDeviceRelative(c.handle, &parent, &m);
                        note("card %-8s ready: width=%.3f m alpha=%.2f sort=%d parent=%u z=%.2f "
                             "visible=%d\n",
                             entries[index].key, w, a, static_cast<int>(order),
                             static_cast<unsigned>(parent), m.m[2][3],
                             ov->IsOverlayVisible(c.handle) ? 1 : 0);
                        if (viaGl) note("card %-8s pixels arrived via GL\n", entries[index].key);
                        c.uploaded = true;   // without this the card is re-uploaded forever and
                                             // applyFades never shows it, because it checks this flag
                        return true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            }
            note("card %-8s upload attempt %d did not arrive (%s)\n", entries[index].key,
                 attempt + 1, why ? why : "no reason given");
        }
        note("card %-8s has no texture; it will be retried on the next appearance\n",
             entries[index].key);
        return false;   // uploaded stays false, so the next appearance tries again
    };


    // Create and upload a card the first time it is actually needed. Doing either at startup is
    // unreliable - SteamVR autolaunches this app before anyone is wearing the headset - and a failed
    // upload that is retried on every card switch becomes an upload storm, which is how the compositor
    // was lost earlier tonight.
    auto ensureCard = [&](int index) -> bool {
        Card &c = cards[index];
        if (c.uploaded) return true;
        const double now = nowSeconds();
        if (now - c.lastAttempt < 5.0) return false;
        c.lastAttempt = now;
        if (c.handle == vr::k_ulOverlayHandleInvalid) {
            const std::string key = keyBase + "." + entries[index].key;
            auto err = ov->CreateOverlay(key.c_str(), entries[index].name, &c.handle);
            if (err != vr::VROverlayError_None) {
                note("overlay %-8s FAILED to create: %s\n", entries[index].key,
                     ov->GetOverlayErrorNameFromEnum(err));
                return false;
            }
            ov->SetOverlayWidthInMeters(c.handle, static_cast<float>(cardM));
            ov->SetOverlaySortOrder(c.handle, 20);
            vr::HmdMatrix34_t m{};
            m.m[0][0] = 1; m.m[1][1] = 1; m.m[2][2] = 1;
            m.m[2][3] = static_cast<float>(-distance);
            if ((err = ov->SetOverlayTransformTrackedDeviceRelative(
                     c.handle, vr::k_unTrackedDeviceIndex_Hmd, &m)) != vr::VROverlayError_None) {
                note("overlay %-8s FAILED to place: %s\n", entries[index].key,
                     ov->GetOverlayErrorNameFromEnum(err));
            }
            note("overlay %-8s created on demand\n", entries[index].key);
        }
        return uploadCard(c, index);
    };

    // Create and upload all seven the first time any of them is needed. Doing it per card meant a
    // card was still being created while another was fading, so a change could outrun the pixels and
    // the panel appeared to flash or vanish. Seven verified uploads, once, is bounded and cheap; the
    // alternative - uploading on every switch - is what took the compositor down before.
    auto ensureAllCards = [&]() {
        static double lastTry = -1e9;
        const double now = nowSeconds();
        if (now - lastTry < 2.0) return;
        lastTry = now;
        int ready = 0;
        for (int i = 0; i < kCards; ++i) {
            if (ensureCard(i)) ++ready;
        }
        static int lastReady = -1;
        if (ready != lastReady) {
            lastReady = ready;
            note("cards ready: %d of %d\n", ready, kCards);
        }
    };

    auto applyFades = [&](double dt) {
        const double rate = 9.0;   // opacity per second: about 0.11 s, quick but not a flash
        const double step = rate * dt;
        ensureAllCards();
        for (int ci = 0; ci < kCards; ++ci) {
            Card &c = cards[ci];
            // No handle check here: a card has no handle until it is first needed, and skipping
            // invalid handles is precisely how nothing was ever created.
            if (c.alpha < c.target) c.alpha = std::min(c.target, c.alpha + step);
            else if (c.alpha > c.target) c.alpha = std::max(c.target, c.alpha - step);
            if (c.alpha > 0.004 && !c.shown) {
                if (!c.uploaded) {
                    // Not ready yet. Leave it hidden and leave its target alone: zeroing the target
                    // here is what made a card disappear permanently after a single missed upload.
                    continue;
                }
                ov->ShowOverlay(c.handle);
                c.shown = true;
                // The compositor's own opinion, logged once per card per appearance: "shown" here but
                // "not visible" there means the overlay exists and the texture never arrived.
                note("card %-8s shown, compositor says visible=%d\n", entries[ci].key,
                     ov->IsOverlayVisible(c.handle) ? 1 : 0);
            }
            if (c.shown) {
                ov->SetOverlayAlpha(c.handle, static_cast<float>(c.alpha));
                if (c.alpha <= 0.004) {
                    ov->HideOverlay(c.handle);
                    c.shown = false;
                }
            }
        }
    };
    // The placement card is a composite: the head backdrop with the headset drawn over it, moved by how
    // far the headset actually sits from where it should. It replaces the four static up/down/nudge cards,
    // which said the same thing with arrows.
    PlacementComposite composite;
    {
        composite.load(artDirs, artSize);
        if (composite.hasArt()) {
            auto err = ov->CreateOverlay((keyBase + ".head").c_str(), "HeadPlacement", &composite.handle);
            if (err == vr::VROverlayError_None) {
                ov->SetOverlayWidthInMeters(composite.handle, static_cast<float>(cardM));
                ov->SetOverlaySortOrder(composite.handle, 20);
                vr::HmdMatrix34_t m{};
                m.m[0][0] = 1; m.m[1][1] = 1; m.m[2][2] = 1;
                m.m[2][3] = static_cast<float>(-distance);
                ov->SetOverlayTransformTrackedDeviceRelative(composite.handle, vr::k_unTrackedDeviceIndex_Hmd,
                                                             &m);
                note("overlay head     created (composite placement card)\n");
            } else {
                note("overlay head     FAILED to create: %s\n", ov->GetOverlayErrorNameFromEnum(err));
                composite.handle = vr::k_ulOverlayHandleInvalid;
            }
        }
    }

    // How far the headset graphic travels per unit of normalised error, as a fraction of the card. The
    // sensor spans 0..1 with 0.5 ideal, so a miss of 0.1 moves the graphic by 0.04 of the card.
    constexpr double kCompositeGain = 0.4;
    const double compositeGainPx = kCompositeGain * static_cast<double>(artSize);

    auto setComposite = [&](bool on) {
        if (!composite.ready() || on == composite.showing) return;
        composite.showing = on;
        if (on) {
            composite.lastOffset = std::numeric_limits<int>::max();
            ov->ShowOverlay(composite.handle);
        } else {
            ov->HideOverlay(composite.handle);
        }
    };

    // Every placement state, including "correct": the composite is the indicator, and switching to a static
    // card when the fit is right would break the thing the wearer is watching. A centred graphic *is* the
    // confirmation.
    auto isPlacementState = [](guideart::State state) {
        return state == guideart::State::Up || state == guideart::State::Down ||
               state == guideart::State::NudgeUp || state == guideart::State::NudgeDown ||
               state == guideart::State::Correct || state == guideart::State::Waiting;
    };

    auto showOnly = [&](guideart::State wanted) {
        const bool compositeHandles = composite.ready() && isPlacementState(wanted);
        setComposite(compositeHandles);
        for (int i = 0; i < kCards; ++i) {
            const bool wantedHere = entries[i].state == wanted && !compositeHandles;
            cards[i].target = wantedHere ? 1.0 : 0.0;
        }
    };
    auto showNothing = [&]() {
        setComposite(false);
        for (Card &c : cards) c.target = 0.0;
    };

    enum class Stage { Idle, Waiting, Placement, TuningWait, Tuning, Done };
    Stage stage = Stage::Idle;

    const double needed = stableSeconds / 0.15;
    const double end = seconds > 0 ? static_cast<double>(time(nullptr)) + seconds : 0.0;
    double lastTick_ = nowSeconds();
    int goodSamples = 0, fixationSamples_ = 0, runtimeGone_ = 0;
    unsigned tuneIdBefore = 0;      // the id as it was before we asked; a result is ours only if the id moved
    double tuneRequestedAt = 0.0;
    bool inWindow = false, cycleDone = false;
    bool wornState_ = false;
    bool awakePrev_ = false;
    bool haveEyes_ = false;   // a measurement exists for this wear; holds through blinks
    guideart::State shown = guideart::State::Waiting;
    guideart::State pending = guideart::State::Waiting;
    double pendingSince = 0.0;

    while (!gStop && (end == 0.0 || static_cast<double>(time(nullptr)) < end)) {
        const double now = nowSeconds();
        const double dt = std::max(0.001, now - lastTick_);
        lastTick_ = now;

        // Liveness first, before any other OpenVR call in this iteration. vrclient.so does not return an error
        // when the runtime is gone - some of its entry points assert and abort the process, which is what used
        // to happen here: the runtime died, the event pump was called anyway, and the app aborted with a
        // SIGABRT whose stack was inside SteamVR's own library. One overlay probe is the cheap question that
        // answers gracefully.
        //
        // Only meaningful once a card exists: before the first one is created there is no overlay to ask
        // about, and polling an invalid handle would look exactly like a dead runtime.
        // The process table first (once a second): the overlay probe below only proves the *compositor* is
        // answering, and the event pump that follows talks to vrserver. Those are two processes, and when
        // vrserver died the probe passed and the pump aborted inside vrclient.
        static double nextProcessCheck = 0.0;
        if (now >= nextProcessCheck) {
            nextProcessCheck = now + 1.0;
            if (!pimax::processRunning("vrserver")) {
                note("vrserver is gone, exiting\n");
                break;
            }
        }
        if (aliveHandle != vr::k_ulOverlayHandleInvalid) {
            uint32_t sortOrder = 0;
            if (ov->GetOverlaySortOrder(aliveHandle, &sortOrder) != vr::VROverlayError_None) {
                if (++runtimeGone_ >= 5) {
                    note("runtime went away, exiting\n");
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;   // nothing else this pass: the runtime is not answering
            }
            runtimeGone_ = 0;
        }
        pumpRoomSetupEvents();

        Metrics mt;
        if (!readMetrics(mt)) {
            applyFades(dt);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        // The driver owns the wear state machine: worn needs both the sensor and the tracker to
        // agree, and unworn needs both clear for five seconds. It is published in the metrics, so the
        // guide does not re-derive it - it reacts to the transition, which is exactly the event that
        // should start a placement cycle.
        // SteamVR's own wake call is logged for context but deliberately does not start anything: the
        // wear latch is the only trigger. Waking on motion is what used to put cards in front of a
        // headset lying on a desk.
        if (mt.awake && !awakePrev_) {
            note("steamvr woke the display (informational)\n");
        }
        awakePrev_ = mt.awake;

        const bool worn = mt.worn == 1;
        if (worn != wornState_) {
            wornState_ = worn;
            inWindow = false;
            goodSamples = 0;
            fixationSamples_ = 0;
            if (worn) {
                note("wear event: unworn -> worn, starting the guide\n");
                stage = Stage::Placement;
                cycleDone = false;
                haveEyes_ = false;
                // The guide appears on this transition and only on this transition. The waiting card
                // goes up immediately - it says "look straight ahead" while the tracker spins up - and
                // stays until the first measurement arrives.
                shown = guideart::State::Waiting;
                showOnly(shown);
            } else {
                note("headset off: worn -> unworn\n");
                stage = Stage::Idle;
                cycleDone = false;
                haveEyes_ = false;
                showNothing();
                applyFades(dt);
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                continue;
            }
        }

        if (!worn) {
            // Off the head: the panels are blanked by the runtime, and nothing should be on screen.
            showNothing();
            applyFades(dt);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        // No dashboard handling. IsDashboardVisible() reports true permanently from a background
        // process - it was measured, not assumed - so any logic keyed on it either hides the guide
        // forever or, as the last version did, zeroes the fixation counter every frame and traps the
        // IPD card on screen. A dashboard overlay of our own is the supported way to interact with
        // the dashboard, and that is a job for the Pimax Control panel.

        // --- no eyes: wait, visibly ------------------------------------------------------------
        if (!mt.valid) {
            // The eye tracker does not decide whether the guide is shown. The wear latch does, and it
            // only changes when the headset is actually taken off (sensor and eyes both clear for
            // three seconds). What happens here therefore depends solely on whether we have a
            // measurement yet:
            //
            //   no measurement yet  -> the waiting card, telling the wearer where to look
            //   measurement held    -> nothing changes at all; a blink is not an event
            //
            // Nothing hides the guide and nothing switches it back to "waiting" once measurements have
            // started, because a flickering valid flag is the wearer blinking, not a state change.
            if (!haveEyes_) {
                if (shown != guideart::State::Waiting) {
                    note("state: waiting\n");
                    shown = guideart::State::Waiting;
                }
                showOnly(shown);
            }
            applyFades(dt);
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            continue;
        }

        if (!haveEyes_) {
            haveEyes_ = true;
            note("first eye measurement of this wear\n");
        }

        // --- eyes are back ----------------------------------------------------------------------
        if (cycleDone) {
            // Finished for this wear. Nothing reappears until the headset is taken off and put back on
            // - that is the wear latch's rising edge - so falling through to the placement logic here
            // is exactly how the guide used to come back on its own.
            showNothing();
            applyFades(dt);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }
        if (stage == Stage::Idle || stage == Stage::Waiting) {
            stage = Stage::Placement;
        }

        if (stage == Stage::TuningWait) {
            if (shown != guideart::State::Ipd) note("state: ipd (waiting for fixation)\n");
            shown = guideart::State::Ipd;
            showOnly(shown);
            const bool onCentre = std::fabs(mt.gazeX - 0.5) < 0.18 && std::fabs(mt.gazeY - 0.5) < 0.18;
            if (onCentre) ++fixationSamples_;
            else fixationSamples_ = 0;
            if (fixationSamples_ >= 7) {          // about a second of steady fixation
                fixationSamples_ = 0;
                // One request over the control socket. The tune takes tens of seconds, so its outcome arrives
                // in the state region rather than as this call's reply.
                ControlLink tune;
                tuneIdBefore = mt.ipdTuneId;
                tuneRequestedAt = now;
                if (tune.connectToDriver()) {
                    const std::string reply = tune.request("ipd-tune");
                    note("fixation acquired, starting auto ipd (%s)\n", reply.c_str());
                } else {
                    note("fixation acquired, but the driver is not reachable\n");
                }
                stage = Stage::Tuning;
            }
            applyFades(dt);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        if (stage == Stage::Tuning) {
            shown = guideart::State::Ipd;
            showOnly(shown);
            // Only a state carrying a new id is about the tune we asked for. The card stays up until then, so
            // the wearer keeps their fixation target while the lenses are actually moving.
            if (mt.ipdTuneId == tuneIdBefore) {
                if (now - tuneRequestedAt > 20.0) {
                    // The request was answered but nothing has moved: say so rather than waiting forever with
                    // a card that looks like a hung tune.
                    note("auto ipd: the driver has not started the tune\n");
                    stage = Stage::Done;
                    cycleDone = true;
                    showNothing();
                }
            } else if (mt.ipdTune == 2) {   // TuneFinished, and it is ours
                note("auto ipd: %s\n", mt.ipdTuneMessage.c_str());
                stage = Stage::Done;
                cycleDone = true;
                showNothing();
            } else if (now - tuneRequestedAt > 180.0) {
                note("auto ipd: still tuning after 180 s, giving up on the %s\n",
                     mt.ipdTuneMessage.empty() ? "tune" : mt.ipdTuneMessage.c_str());
                stage = Stage::Done;
                cycleDone = true;
                showNothing();
            }
            applyFades(dt);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        if (stage == Stage::Done) {
            showNothing();
            applyFades(dt);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        // --- placement ---------------------------------------------------------------------------
        // Light smoothing so one noisy frame cannot flip the card on its own. The values arrive at
        // roughly 5 Hz, so this is about a fifth of a second of memory - enough to remove the jitter,
        // far too little to feel laggy.
        static double smoothLy = 0.5, smoothRy = 0.5;
        static bool smoothInit = false;
        if (!smoothInit) {
            smoothLy = mt.ly;
            smoothRy = mt.ry;
            smoothInit = true;
        } else {
            smoothLy += (mt.ly - smoothLy) * 0.4;
            smoothRy += (mt.ry - smoothRy) * 0.4;
        }
        const double ly = smoothLy, ry = smoothRy;

        // Enter at the acceptance window, leave well outside it. A hysteresis of 5 thousandths is
        // narrower than the sensor's own noise, so a wearer sitting perfectly still produced a card
        // change every second; 30 thousandths is wider than the jitter and still tight enough that a
        // real error is corrected.
        const double enterHalf = windowHalf;
        const double leaveHalf = windowHalf + 0.03;
        const bool insideNow = ly >= 0.5 - enterHalf && ly <= 0.5 + enterHalf &&
                               ry >= 0.5 - enterHalf && ry <= 0.5 + enterHalf;
        const bool outsideNow = ly < 0.5 - leaveHalf || ly > 0.5 + leaveHalf ||
                                ry < 0.5 - leaveHalf || ry > 0.5 + leaveHalf;
        if (insideNow) inWindow = true;
        else if (outsideNow) inWindow = false;

        // Positive offset draws the headset lower on the head. The sensor reports the eyes' position in its
        // own image: below 0.5 means the headset sits too low and the wearer is told to move it up, so the
        // graphic moves down by the same amount. Sign flipped here in one place only.
        if (composite.showing) {
            const double meanY = 0.5 * (ly + ry);
            // Ring by stage: no eyes at all is its own message, and the wearer needs it before any of the
            // fit maths matters. Otherwise the ring simply follows whether the fit is in range.
            const int ring = !mt.valid ? PlacementComposite::RingWaiting
                                       : inWindow ? PlacementComposite::RingCorrect
                                                  : PlacementComposite::RingMove;
            // The overlay names the movement the wearer should make, so it follows the headset graphic. The
            // waiting overlay is the exception: with no eyes there is no position to follow, and anchoring
            // it at zero keeps it from jumping around on noise.
            int overlay = PlacementComposite::OverlayNone;
            if (!mt.valid) {
                overlay = PlacementComposite::OverlayWaiting;
            } else if (shown == guideart::State::Correct) {
                overlay = PlacementComposite::OverlayCorrect;
            } else if (shown == guideart::State::NudgeUp) {
                overlay = PlacementComposite::OverlayNudgeUp;
            } else if (shown == guideart::State::NudgeDown) {
                overlay = PlacementComposite::OverlayNudgeDown;
            } else if (shown == guideart::State::Up) {
                overlay = PlacementComposite::OverlayMoveUp;
            } else if (shown == guideart::State::Down) {
                overlay = PlacementComposite::OverlayMoveDown;
            }
            const int offsetPx = static_cast<int>(std::lround((0.5 - meanY) * compositeGainPx));
            const int overlayOffset = mt.valid ? offsetPx : 0;
            composite.compose(ov, offsetPx, ring, overlay, overlayOffset);
        }

        const bool below = ly < 0.5 && ry < 0.5;
        const double miss = std::max(std::fabs(ly - 0.5), std::fabs(ry - 0.5));
        guideart::State want;
        if (inWindow) want = guideart::State::Correct;
        else if (miss > 0.12) want = below ? guideart::State::Up : guideart::State::Down;
        else want = below ? guideart::State::NudgeUp : guideart::State::NudgeDown;

        // A headset being adjusted throws out big excursions; switching card on every one turns a
        // helpful guide into a strobe. Hold a new card steady for a moment before showing it.
        if (want == shown) {
            pending = shown;
        } else if (want != pending) {
            pending = want;
            pendingSince = now;
        } else if (now - pendingSince < 0.5) {
            want = shown;
        }

        if (want != shown) {
            note("state: %s (left %.2f right %.2f)\n",
                 want == guideart::State::Correct ? "correct" :
                 want == guideart::State::Up ? "move up" :
                 want == guideart::State::Down ? "move down" :
                 want == guideart::State::NudgeUp ? "nudge up" : "nudge down", mt.ly, mt.ry);
            shown = want;
        }
        showOnly(shown);

        if (inWindow) ++goodSamples;
        else goodSamples = 0;

        if (goodSamples >= static_cast<int>(needed)) {
            note("placement stable\n");
            goodSamples = 0;
            inWindow = false;
            if (runIpd) {
                fixationSamples_ = 0;
                // With auto tuning switched off - the settings panel toggles it - the guide confirms the
                // fit and stops there rather than offering an IPD step that cannot run.
                stage = mt.autoIpd ? Stage::TuningWait : Stage::Done;
            } else {
                stage = Stage::Done;
                cycleDone = true;
                showNothing();
            }
        }

        applyFades(dt);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }

    setWearOverride(false);
    for (Card &c : cards)
        if (c.handle != vr::k_ulOverlayHandleInvalid) ov->DestroyOverlay(c.handle);
    releaseOverlayTextures();
    vr::VR_Shutdown();
    if (gLog) std::fclose(gLog);
    return 0;
}
