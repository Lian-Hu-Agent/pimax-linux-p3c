// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// Pimax Control - the settings panel that appears in the SteamVR dashboard.
//
// SteamVR provides the surface and the input: a dashboard overlay from CreateDashboardOverlay, pointer events
// from PollNextOverlayEvent, and the system keyboard if a field ever needs typing. Qt provides the content: a
// page painted offscreen into a buffer, with no display server involved.
//
// Two rules shape the code, both learned the hard way on this compositor:
//
//  - Uploads are events, not a frame loop. SetOverlayRaw at a sustained rate exhausts vrserver's shared-memory
//    blocks and takes the compositor - and the whole session - down with it. A page is therefore uploaded when
//    something it says has changed, when a button is pressed, and at no other time.
//  - Nothing on the page changes continuously. A live gaze readout looks like a status display and behaves like
//    a 10 Hz texture upload, which is the same failure by another route.

#include "settings_panel.h"

#include "gl_overlay.h"
#include "../src/common/Ipc.h"
#include "../src/common/StateShm.h"

#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QString>

#include <openvr.h>

#include <cctype>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <cstdarg>
#include <sys/stat.h>

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

// Twice the width and three times the height of the first attempt, which was cramped to the point of being
// hard to aim at with a laser.
constexpr int kPageWidth = 1280;
constexpr int kPageHeight = 1080;

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void note(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "panel: ");
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    va_end(ap);
}

// --- driver state -----------------------------------------------------------------------------------
struct State {
    bool ok = false;
    bool valid = false;
    bool worn = false;
    bool calibHold = false;
    bool autoIpd = false;
    // Whether the driver may make the headset the default audio device. Read from the state region
    // like everything else, so the toggle shows what is set, not what was last sent.
    bool audioAuto = true;
    // Published by the driver only to be shown; nothing here drives a decision.
    double ipdMm = 0.0;
    double refreshHz = 0.0;
    int batteryHmd = -1;
    unsigned batteryLeft = 0, batteryRight = 0;
    bool trackingLeft = false, trackingRight = false;
    // Identity, published by the driver as flat tokens (no spaces). Empty means "not reported", which the
    // panel draws as "-" rather than inventing something.
    std::string product, headsetSerial, proto;
    std::string ctrlTypeLeft, ctrlTypeRight, ctrlSerialLeft, ctrlSerialRight;
    bool ctrlPresentKnown = false;
    // The headset's own `present` answer, asked for over the control socket when the dashboard needs it. Not in
    // the state region: this is a question, not a stream, and each answer costs two round trips.
    bool ctrlPresentLeft = false, ctrlPresentRight = false;
    std::string trackerType, trackerVendor, trackerSerial;
    // A status file that has stopped being written, and a driver too old to publish the fields below, both
    // used to render as plausible numbers: a frozen snapshot looks live, and an absent battery key reads as
    // "0%, not tracking", which is what a flat controller looks like. Silence is not a measurement.
    bool stale = false;
    bool oldDriver = false;
};

// Wall clock, for comparing against a file's mtime. Deliberately not nowSeconds(): that one is monotonic and
// its epoch is arbitrary, so subtracting an mtime from it is meaningless - which made the staleness check
// unreachable until a fixture caught it.
double wallSeconds() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

// Locale-independent. Qt adopts the environment's locale, so on a machine with LC_NUMERIC=nl_NL a plain atof
// stops at the decimal point and "69.1234" reads as 69 - silently, and for every field in the file. from_chars
// has no locale at all, which is the only way this stays correct for a user whose desktop is not English.
double field(const char *line, const char *key, double fallback) {
    const char *at = std::strstr(line, key);
    if (at == nullptr) return fallback;
    at += std::strlen(key);
    double value = 0.0;
    const auto result = std::from_chars(at, at + std::strlen(at), value);
    return result.ec == std::errc() ? value : fallback;
}

// The *fixture* path, used only by --panel-preview. The live page never reads a file: it maps the driver's
// state region. Kept as an env override so the layout can be rendered from a text file with no driver at all.
const char *statusPath() {
    const char *env = std::getenv("PIMAX_STATUS");
    return env != nullptr && env[0] != '\0' ? env : "/tmp/pimax-panel-fixture.txt";
}

// A string token, decoded: the status line cannot carry spaces, so underscores stand in for them.
std::string token(const char *line, const char *key) {
    const char *at = std::strstr(line, key);
    if (at == nullptr) return {};
    at += std::strlen(key);
    std::string value;
    // Any whitespace ends a token, not just a space: a line written with a trailing newline otherwise yields
    // "SHORT\n", and a value carrying a newline is drawn as two lines inside a one-line rect.
    while (*at != '\0' && !std::isspace(static_cast<unsigned char>(*at))) value.push_back(*at++);
    for (char &c : value) {
        if (c == '_') c = ' ';
    }
    return value;
}

// Builds the panel's view from the shared region. Fields are taken as they are: no parsing, no locale, no
// precision lost between the driver's floating point and this one.
State fromShared(const pimax::shm::State &raw) {
    State st;
    st.valid = raw.valid != 0;
    st.worn = raw.worn != 0;
    st.calibHold = raw.calib != 0;
    st.autoIpd = raw.autoipd != 0;
    st.audioAuto = raw.audioAuto != 0;
    st.ipdMm = raw.ipdMm;
    st.refreshHz = raw.hz;
    st.batteryHmd = raw.battHmd;
    st.batteryLeft = raw.battL;
    st.batteryRight = raw.battR;
    st.trackingLeft = raw.trackLeft != 0;
    st.trackingRight = raw.trackRight != 0;
    st.product = raw.product;
    st.headsetSerial = raw.headsetSerial;
    st.proto = std::to_string(raw.proto);
    st.ctrlTypeLeft = raw.ctrlTypeL;
    st.ctrlTypeRight = raw.ctrlTypeR;
    st.ctrlSerialLeft = raw.ctrlSerialL;
    st.ctrlSerialRight = raw.ctrlSerialR;
    st.trackerType = raw.trackerType;
    st.trackerVendor = raw.trackerVendor;
    st.trackerSerial = raw.trackerSerial;
    st.ok = true;
    return st;
}

// A text fixture, used only by --panel-preview: it lets the page be rendered from a file with no driver at
// all, which is how the layout and the warnings are checked. The live path never touches this.
bool readStatusFile(State &st) {
    const char *path = statusPath();
    FILE *f = std::fopen(path, "r");
    if (f == nullptr) return false;
    // The whole file, newlines folded to spaces: the driver publishes identity on its own line so the main
    // line stays readable, and a reader that only took the first line silently lost every field on the second.
    char line[8192] = {0};
    size_t used = std::fread(line, 1, sizeof line - 1, f);
    std::fclose(f);
    if (used == 0) return false;
    line[used] = '\0';
    for (size_t i = 0; i < used; ++i) {
        if (line[i] == '\n' || line[i] == '\r' || line[i] == '\t') line[i] = ' ';
    }

    auto flag = [&](const char *key) {
        const char *at = std::strstr(line, key);
        return at != nullptr && at[std::strlen(key)] == '1';
    };
    st.valid = flag("valid=");
    st.worn = flag("worn=");
    st.calibHold = flag("calib=");
    if (const char *at = std::strstr(line, "autoipd=")) st.autoIpd = at[8] == '1';
    // Absent means the fixture predates the field; the default is on, which is what the driver
    // ships, so a preview does not show a control in a state nobody chose.
    if (const char *at = std::strstr(line, "audioauto=")) st.audioAuto = at[10] == '1';
    st.ipdMm = field(line, "ipdMm=", 0.0);
    st.refreshHz = field(line, "hz=", 0.0);
    st.batteryHmd = static_cast<int>(field(line, "battHmd=", -1.0));
    st.product = token(line, "product=");
    st.headsetSerial = token(line, "serial=");
    st.proto = token(line, "proto=");
    st.ctrlTypeLeft = token(line, "ctrlTypeL=");
    st.ctrlTypeRight = token(line, "ctrlTypeR=");
    st.ctrlSerialLeft = token(line, "ctrlSerialL=");
    st.ctrlPresentLeft = token(line, "presentL=") == "1";
    st.ctrlPresentRight = token(line, "presentR=") == "1";
    st.ctrlPresentKnown = token(line, "presentL=") == "1" || token(line, "presentR=") == "1";    st.ctrlSerialRight = token(line, "ctrlSerialR=");
    st.trackerType = token(line, "trackerType=");
    st.trackerVendor = token(line, "trackerVendor=");
    st.trackerSerial = token(line, "trackerSerial=");

    st.trackingLeft = field(line, "trackL=", 0.0) != 0.0;
    st.trackingRight = field(line, "trackR=", 0.0) != 0.0;

    // Controller and headset battery are the fields a stale driver predates; the file being written at all is
    // the older, coarser signal. Absent keys stay "-" rather than a confident zero.
    const bool haveControllers = std::strstr(line, "battL=") != nullptr && std::strstr(line, "battR=") != nullptr &&
                                 std::strstr(line, "trackL=") != nullptr && std::strstr(line, "trackR=") != nullptr;
    st.oldDriver = !haveControllers;
    if (haveControllers) {
        st.batteryLeft = static_cast<unsigned>(field(line, "battL=", 0.0));
        st.batteryRight = static_cast<unsigned>(field(line, "battR=", 0.0));
    }

    struct stat info {};
    st.stale = stat(path, &info) == 0 && wallSeconds() - static_cast<double>(info.st_mtime) > 3.0;

    st.ok = true;
    return true;
}

// Only the fields the page draws. Gaze deliberately does not take part: it changes every frame and would turn
// a state comparison back into a frame loop.
bool sameState(const State &a, const State &b) {
    return a.ok == b.ok && a.valid == b.valid && a.worn == b.worn && a.calibHold == b.calibHold &&
           a.autoIpd == b.autoIpd && a.audioAuto == b.audioAuto &&
           std::fabs(a.ipdMm - b.ipdMm) < 0.5 &&
           std::fabs(a.refreshHz - b.refreshHz) < 0.5 && a.batteryHmd == b.batteryHmd &&
           a.batteryLeft == b.batteryLeft && a.batteryRight == b.batteryRight &&
           a.trackingLeft == b.trackingLeft && a.trackingRight == b.trackingRight && a.stale == b.stale &&
           a.oldDriver == b.oldDriver && a.product == b.product && a.headsetSerial == b.headsetSerial &&
           a.proto == b.proto && a.ctrlTypeLeft == b.ctrlTypeLeft &&
           a.ctrlTypeRight == b.ctrlTypeRight && a.ctrlSerialLeft == b.ctrlSerialLeft &&
           a.ctrlSerialRight == b.ctrlSerialRight && a.trackerType == b.trackerType &&
           a.trackerVendor == b.trackerVendor && a.trackerSerial == b.trackerSerial;
}

// --- actions ------------------------------------------------------------------------------------------
bool sendCommand(const char *line) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", pimax::controlSocketPath().c_str());
    bool ok = false;
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0) {
        const std::string msg = std::string(line) + "\n";
        ok = ::send(fd, msg.c_str(), msg.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(msg.size());
    }
    ::close(fd);
    note("sent '%s' -> %s", line, ok ? "ok" : "failed");
    return ok;
}

// A request, not a command: some verbs answer, and the controller identity is one of them. Used only when the
// dashboard needs it (on open, after a pair or unpair, and when a controller appears or goes) rather than on a
// timer, because each answer costs two round trips to the headset.
std::string requestDriver(const char *line) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return {};
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", pimax::controlSocketPath().c_str());
    std::string reply;
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0) {
        const std::string msg = std::string(line) + "\n";
        if (::send(fd, msg.c_str(), msg.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(msg.size())) {
            char buf[256] = {};
            const ssize_t n = ::recv(fd, buf, sizeof buf - 1, 0);
            if (n > 0) reply.assign(buf, static_cast<size_t>(n));
        }
    }
    ::close(fd);
    return reply;
}

bool runTool(const char *self, const std::vector<std::string> &args) {
    std::string cmd = "\"";
    cmd += self;
    cmd += "\"";
    for (const auto &a : args) {
        cmd += " ";
        cmd += a;
    }
    cmd += " >/dev/null 2>&1 &";
    const int rc = std::system(cmd.c_str());
    note("launched: %s (rc %d)", cmd.c_str(), rc);
    return rc == 0;
}

enum class Action {
    None = 0,
    AutoIpd = 1,
    Calibrate = 2,
    Measure = 3,
    // No recentre: SteamVR owns the seated pose and offers its own recentre in the dashboard, always. A second
    // copy here would be a button that does the same thing in a place nobody looks.
    ShutdownHeadset = 4,
    HapticLeft = 6,
    HapticRight = 7,
    UnpairLeft = 8,
    UnpairRight = 9,
    PairNew = 10,      // no longer drawn: BothPair (0) sends, and does nothing
    PairLeftNow = 13,
    PairRightNow = 14,
    AudioAuto = 15,
    StubUnpair = 11,   // no longer drawn; kept so the numbering of the table does not shift
    StubPair = 12,
};

struct Button {
    QRectF rect;
    QString label;
    QString hint;
    Action action = Action::None;
};

}  // namespace

bool gPanelShouldExit = false;

namespace panel {

struct Panel::Impl {
    vr::IVROverlay *ov = nullptr;
    vr::VROverlayHandle_t main = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayHandle_t thumb = vr::k_ulOverlayHandleInvalid;
    std::string self;

    State state;
    std::vector<Button> buttons;

    // One page: the GL texture swap is atomic, so there is nothing for a second buffer to protect.
    QImage page;
    gloverlay::Texture tex;

    double lastStateCheck = 0;
    double lastEventLog = 0;
    double lastRuntimeCheck = 0;
    int runtimeFailures = 0;

    Action flashAction = Action::None;
    double flashUntil = 0;

    // A transient line for things a press cannot show by itself: a stub that is not implemented, or the
    // warning half of a two-press confirmation.
    QString notice;
    // Pairing has no acknowledgement, so the only result to report is a controller appearing. Remember who was
    // connected when the request went out: the other hand usually is, and "a controller is connected" would then
    // be true before the request was made.
    // Controller identity, asked for over the control socket and cached until something changes that could
    // have changed it (a pair, an unpair, or a hand appearing or going).
    std::string idSerialL, idSerialR;
    bool idPresentL = false, idPresentR = false, idKnown = false;
    // Why the next question is being asked. It travels to the driver and lands in its log, because "the panel asked
    // again" is the interesting half of that line once the question is supposed to be rare.
    std::string idReason = "start";
    bool idHeuristicL = false, idHeuristicR = false;
    double idAskedAt = 0.0;
    // Grows while the headset does not answer. An idle headset (screens off, no SLAM) does not answer the identity
    // query at all, and without this the panel asks about every 1.5 s - a shell command on the device's CPU, for
    // nothing, forever.
    double idBackoff = 1.0;
    // The headset only answers the identity question while it is being worn: idle on a desk it does not answer at
    // all (the Android side that runs the shell is not up), so asking then costs a 1.5 s timeout and teaches
    // nothing. The wear latch is the same signal the guide uses, and it is the one that means "somebody is here".
    bool idWornLast = false;
    // After a pair or unpair the headset needs a moment before `present` reflects it. Asking once and caching the
    // answer left the button showing the old action until restart, so the ask repeats (bounded) until the change
    // it is waiting for is actually seen, then stops.
    // Shown/hidden arrives as an event, which is the only reliable answer to "is this page on screen": both
    // IsDashboardVisible() and IsOverlayVisible() were observed reporting visible with the dashboard closed.
    bool overlayShown = false;
    int idVerifySide = -1;            // 0 left, 1 right, -1 nothing to verify
    bool idVerifyWant = false;
    double idVerifyUntil = 0.0;
    int pairWatch = 0;            // 0 none, 1 any hand that was absent
    double pairWatchSince = 0.0;
    bool pairHadLeft = false;
    bool pairHadRight = false;
    double noticeUntil = 0;
    // Shutting the headset down is not reversible from here - it has to be switched on by hand - so the first
    // press arms it and the second within a few seconds commits. Nothing else in this panel is destructive.
    bool shutdownArmed = false;
    double shutdownArmedUntil = 0;
    // The token returned by the driver's arm request, carried by the confirming press.
    std::string shutdownToken;

    int lastWarning = 0;

    // The state region, attached once at startup. Everything the page shows comes from here; the socket is only
    // used to hand the descriptor over and to send commands.
    pimax::shm::Client link;
    uint64_t lastGeneration = 0;
    double lastGenerationAt = 0;
    double lastAttachTry = 0;
    std::string lastLinkError;

    // Reads the newest state if the driver has published a new one. Returns false only when there is no
    // region at all (the driver is not there, or it speaks a different layout).
    bool refresh(double now, State &out) {
        if (!link.attached()) {
            if (now - lastAttachTry < 2.0) return false;
            lastAttachTry = now;
            if (!link.attach(pimax::controlSocketPath())) {
                if (!link.lastError().empty() && link.lastError() != lastLinkError) {
                    lastLinkError = link.lastError();
                    note("state: %s", lastLinkError.c_str());
                }
                return false;
            }
            note("state: attached to the driver's shared region");
            lastGeneration = 0;
        }
        pimax::shm::State raw;
        if (!link.read(raw)) {
            // A read that cannot be completed means the region is gone, not that nothing changed.
            link.detach();
            return false;
        }
        if (raw.generation == lastGeneration && out.ok) {
            // Nothing published since last time. That is not "stale": the driver may legitimately publish the
            // same values. Silence is measured by the timestamp, not by the contents.
            out.stale = now - lastGenerationAt > 3.0;
            if (out.stale) {
                // The mapping outlives the driver: a dead vrserver leaves a region that still reads perfectly,
                // just forever old. Detaching here is what lets the panel pick up a *new* driver's region
                // instead of showing the same frozen numbers after a restart.
                link.detach();
                lastAttachTry = now;
            }
            return true;
        }
        lastGeneration = raw.generation;
        lastGenerationAt = now;
        out = fromShared(raw);
        out.stale = false;
        return true;
    }
    void askIdentity(double now);
    void paint(double now);
    void upload(const char *why);
    void onClick(double x, double y, double now);
};

Panel::Panel() : impl_(new Impl) {}
Panel::~Panel() { delete impl_; }

bool Panel::create(vr::IVROverlay *overlay, const char *selfPath) {
    Impl &p = *impl_;
    p.ov = overlay;
    p.self = selfPath != nullptr ? selfPath : "pimax-control";

    // Unique per process: an instance that dies without cleanup leaves its key registered, and the next one
    // then fails with KeyInUse, which reads as "the panel stopped working".
    const std::string key = "pimax.control.panel." + std::to_string(static_cast<long>(getpid()));
    const vr::EVROverlayError err =
        p.ov->CreateDashboardOverlay(key.c_str(), "Pimax Control", &p.main, &p.thumb);
    if (err != vr::VROverlayError_None) {
        note("CreateDashboardOverlay failed: %s", p.ov->GetOverlayErrorNameFromEnum(err));
        return false;
    }

    p.ov->SetOverlayInputMethod(p.main, vr::VROverlayInputMethod_Mouse);
    // Without this the laser stays a dashboard pointer, and a third-party dashboard page is visible and
    // completely dead to input.
    p.ov->SetOverlayFlag(p.main, vr::VROverlayFlags_MakeOverlaysInteractiveIfVisible, true);
    // The page is fully opaque, so tell the compositor to ignore the alpha channel: blending a texture
    // that is being replaced is one of the ways a swap can be visible as a flash.
    p.ov->SetOverlayFlag(p.main, vr::VROverlayFlags_IgnoreTextureAlpha, true);
    p.ov->SetOverlayAlpha(p.main, 1.0f);
    p.ov->SetOverlayColor(p.main, 1.0f, 1.0f, 1.0f);
    p.ov->SetOverlayWidthInMeters(p.main, 1.4f);
    const vr::HmdVector2_t scale{static_cast<float>(kPageWidth), static_cast<float>(kPageHeight)};
    p.ov->SetOverlayMouseScale(p.main, &scale);

    // The dashboard entry's thumbnail. A missing file is not fatal - SteamVR draws an empty tile - so this is
    // best effort rather than a reason to refuse to start.
    if (const char *slash = std::strrchr(p.self.c_str(), '/')) {
        const std::string exeDir(p.self.c_str(), static_cast<size_t>(slash - p.self.c_str()));
        std::vector<std::string> candidates = {exeDir + "/../resources/icons/panel_thumbnail.png"};
        if (const char *home = std::getenv("HOME")) {
            candidates.push_back(std::string(home) +
                                 "/.local/share/Steam/steamapps/common/SteamVR/drivers/pimax/"
                                 "resources/icons/panel_thumbnail.png");
            candidates.push_back(std::string(home) + "/.local/share/pimax/resources/icons/panel_thumbnail.png");
        }
        candidates.push_back("resources/icons/panel_thumbnail.png");
        for (const std::string &cand : candidates) {
            if (FILE *f = std::fopen(cand.c_str(), "rb")) {
                std::fclose(f);
                const auto terr = p.ov->SetOverlayFromFile(p.thumb, cand.c_str());
                note("thumbnail %s (%s)", cand.c_str(), p.ov->GetOverlayErrorNameFromEnum(terr));
                break;
            }
        }
    }

    p.page = QImage(kPageWidth, kPageHeight, QImage::Format_RGBA8888);
    if (p.tex.init(kPageWidth, kPageHeight)) {
        note("textures go through GL: %s", p.tex.describe());
    } else {
        note("no GL context (%s) - falling back to SetOverlayRaw", p.tex.describe());
    }
    {
        State first;
        if (p.refresh(nowSeconds(), first)) p.state = first;
        else p.state.ok = false;   // no driver yet: the page still opens and says so
    }
    p.paint(nowSeconds());
    p.upload("initial");
    p.ov->ShowOverlay(p.main);
    note("dashboard overlay ready (%dx%d)", kPageWidth, kPageHeight);
    return true;
}

void Panel::Impl::paint(double now) {
    QImage &page = this->page;
    page.fill(QColor(14, 18, 22));

    QPainter g(&page);
    g.setRenderHint(QPainter::Antialiasing, true);
    g.setRenderHint(QPainter::TextAntialiasing, true);

    const QColor text(236, 241, 246), dim(148, 160, 170), good(126, 226, 158), bad(228, 130, 118),
        warn(232, 196, 118), rule(52, 60, 68);
    // The danger colour is SteamVR's own alert red rather than a palette invention, so a destructive control
    // reads as part of the UI and not as a web form.
    const QColor danger(168, 46, 46), dangerPressed(206, 66, 66);

    const double leftX = 64, colW = 552, rightX = 664, contentW = kPageWidth - 128;

    g.setFont(QFont("DejaVu Sans", 32, QFont::DemiBold));
    g.setPen(text);
    g.drawText(QRectF(leftX, 28, contentW, 52), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("Pimax Control"));

    buttons.clear();
    auto percent = [](int v) { return v < 0 ? QStringLiteral("-") : QStringLiteral("%1%").arg(v); };
    // Up to two decimals, and only when the second one carries something: the headset's knob reports in 0.1 mm
    // steps, so most readings have nothing finer to show, while the tracker's measured IPD does. One decimal
    // everywhere would round 69.05 to 69.0 and hide exactly the difference someone reads this row to see.
    auto ipdText = [](double mm) {
        if (mm <= 0.0) return QStringLiteral("-");
        QString s = QString::number(mm, 'f', 2);
        if (s.endsWith('0')) s.chop(1);
        return s + QStringLiteral(" mm");
    };
    auto textOrDash = [](const std::string &v) {
        return v.empty() ? QStringLiteral("-") : QString::fromStdString(v);
    };

    // Section header with a rule under it, which is what makes three blocks read as three blocks.
    auto section = [&](double y, const QString &title) {
        g.setFont(QFont("DejaVu Sans", 21, QFont::DemiBold));
        g.setPen(QColor(184, 214, 240));
        g.drawText(QRectF(leftX, y, contentW, 30), Qt::AlignLeft | Qt::AlignVCenter, title);
        g.setPen(rule);
        g.drawLine(QPointF(leftX, y + 32), QPointF(leftX + contentW, y + 32));
    };
    // A serial is wider than its column at 18 pt, and an ellipsised serial identifies nothing. Shrink the
    // value until it fits instead; the label keeps its size, so the pair still reads as a row.
    auto row = [&](double x, double w, double y, const QString &name, const QString &value,
                   const QColor &colour) {
        g.setFont(QFont("DejaVu Sans", 18));
        g.setPen(dim);
        g.drawText(QRectF(x, y, w * 0.42, 30), Qt::AlignLeft | Qt::AlignVCenter, name);
        g.setPen(colour);
        const QRectF valueRect(x + w * 0.36, y, w * 0.64, 30);
        int size = 18;
        while (size > 11 && QFontMetrics(QFont("DejaVu Sans", size)).horizontalAdvance(value) >
                               valueRect.width()) {
            --size;
        }
        if (std::getenv("PIMAX_PANEL_DEBUG") != nullptr) {
            note("row '%s' size %d advance %d width %.0f", value.toUtf8().constData(), size,
                 QFontMetrics(QFont("DejaVu Sans", size)).horizontalAdvance(value),
                 valueRect.width());
        }
        g.setFont(QFont("DejaVu Sans", size));
        g.drawText(valueRect, Qt::AlignRight | Qt::AlignVCenter, value);
    };
    enum class Style { Normal, Danger, Disabled };
    auto button = [&](const QRectF &rect, const QString &label, const QString &hint, Action action,
                      Style style) {
        buttons.push_back({rect, label, hint, action});
        const bool pressed = flashAction == action && now < flashUntil;
        QColor fill(38, 46, 54);
        if (style == Style::Danger) fill = pressed ? dangerPressed : danger;
        else if (style == Style::Disabled) fill = QColor(30, 36, 42);
        else if (pressed) fill = QColor(84, 160, 112);
        g.setPen(Qt::NoPen);
        g.setBrush(fill);
        g.drawRoundedRect(rect, 12, 12);

        g.setFont(QFont("DejaVu Sans", 19, QFont::DemiBold));
        g.setPen(style == Style::Disabled ? dim : text);
        g.drawText(rect.adjusted(22, 4, -22, -22), Qt::AlignLeft | Qt::AlignVCenter, label);
        if (!hint.isEmpty()) {
            g.setFont(QFont("DejaVu Sans", 14));
            g.setPen(style == Style::Disabled ? QColor(112, 124, 134) : dim);
            g.drawText(rect.adjusted(22, 28, -22, -4), Qt::AlignLeft | Qt::AlignVCenter, hint);
        }
    };

    // --- headset --------------------------------------------------------------------------------------
    section(92, QStringLiteral("Headset"));
    if (!state.ok) {
        row(leftX, contentW, 134, QStringLiteral("Driver"), QStringLiteral("not publishing state"), bad);
    } else {
        row(leftX, colW, 134, QStringLiteral("Device type"), textOrDash(state.product), text);
        row(rightX, colW, 134, QStringLiteral("Serial number"), textOrDash(state.headsetSerial), text);
        row(leftX, colW, 168, QStringLiteral("Protocol version"), textOrDash(state.proto), text);
        row(rightX, colW, 168, QStringLiteral("Refresh rate"),
            state.refreshHz > 0.0 ? QStringLiteral("%1 Hz").arg(state.refreshHz, 0, 'f', 0)
                                  : QStringLiteral("-"),
            text);
        row(leftX, colW, 202, QStringLiteral("Battery level"), percent(state.batteryHmd),
            state.batteryHmd < 0 ? dim : state.batteryHmd < 20 ? warn : good);
        row(rightX, colW, 202, QStringLiteral("Worn"),
            state.worn ? QStringLiteral("yes") : QStringLiteral("no"), state.worn ? good : dim);
    }
    // Two controls in the headset block: the audio switch (a setting) and shutdown (a one-way action).
    // The audio device is brought up either way - what the switch decides is whether SteamVR may make
    // it the default output and input.
    const double halfW = (contentW - 24) / 2;
    button(QRectF(leftX, 240, halfW, 58),
           state.audioAuto ? QStringLiteral("Auto audio: on") : QStringLiteral("Auto audio: off"),
           QStringLiteral("use it as the default output and input"),
           Action::AudioAuto, Style::Normal);
    button(QRectF(leftX + halfW + 24, 240, halfW, 58),
           shutdownArmed ? QStringLiteral("Press again to shut the headset down")
                         : QStringLiteral("Shut down headset"),
           QStringLiteral("You will have to switch it on by hand - press the button on the headset"),
           Action::ShutdownHeadset, Style::Danger);

    // --- controllers ----------------------------------------------------------------------------------
    section(314, QStringLiteral("Controllers"));
    auto controllerColumn = [&](double x, bool tracking, unsigned battery, const std::string &type,
                                const std::string &serial, bool present, Action haptic, Action unpair,
                                Action pairAction, const QString &pairHint) {
        const double y = 356;
        row(x, colW, y, QStringLiteral("Type"), textOrDash(type), text);
        // The headset keeps reporting the last serial it knew even with the controller gone, so a serial alone
        // would claim a controller that is not there. Shown only while present.
        row(x, colW, y + 34, QStringLiteral("Serial"), present ? textOrDash(serial) : QStringLiteral("-"), text);
        row(x, colW, y + 68, QStringLiteral("Battery"), percent(static_cast<int>(battery)),
            state.oldDriver ? dim : battery < 20 ? warn : good);
        row(x, colW, y + 102, QStringLiteral("Tracking"),
            tracking ? QStringLiteral("tracking") : QStringLiteral("not tracking"), tracking ? good : bad);
        button(QRectF(x, y + 142, colW, 54), QStringLiteral("Haptic test"),
               QStringLiteral("one short pulse"), haptic, Style::Normal);
        // One slot, one action. Offering "Unpair" for a controller that is not there, or "Pair" for one that is
        // already linked, is a control that cannot do anything; the slot shows the action that applies.
        if (present) {
            button(QRectF(x, y + 204, colW, 54), QStringLiteral("Unpair"),
                   QStringLiteral("drop the link, LED turns blue"), unpair, Style::Normal);
        } else {
            // The controllers have no pairing button of their own: the combination is what puts them into
            // discovery, and it differs per hand. Naming it here is the difference between a control that works
            // and one that looks broken because the wearer pressed the wrong thing.
            button(QRectF(x, y + 204, colW, 54), QStringLiteral("Pair controller"), pairHint, pairAction,
                   Style::Normal);
        }
    };
    // Presence comes from the headset when the dashboard has asked (idKnown); tracking/battery is the fallback
    // for the moment before the first answer arrives.
    const bool presentLeft = idKnown ? idPresentL : (state.trackingLeft || state.batteryLeft > 0);
    const bool presentRight = idKnown ? idPresentR : (state.trackingRight || state.batteryRight > 0);
    controllerColumn(leftX, state.trackingLeft, state.batteryLeft, state.ctrlTypeLeft,
                     idKnown ? idSerialL : state.ctrlSerialLeft, presentLeft, Action::HapticLeft,
                     Action::UnpairLeft, Action::PairLeftNow,
                     QStringLiteral("hold Menu + Y, until the LED flashes blue"));
    controllerColumn(rightX, state.trackingRight, state.batteryRight, state.ctrlTypeRight,
                     idKnown ? idSerialR : state.ctrlSerialRight, presentRight, Action::HapticRight,
                     Action::UnpairRight, Action::PairRightNow,
                     QStringLiteral("hold Menu + B, until the LED flashes blue"));
    // Pairing cannot be done from the panel alone: the controller must be awake and advertising first, or the
    // request does nothing at all and looks exactly like a broken button. The hint says which step comes first,
    // because `0xEA` has no reply with which to explain afterwards that it was skipped. `BothPair` (value 0) is
    // not used: four sends against an advertising controller produced nothing, while the per-side values worked.

    // --- eye tracking ----------------------------------------------------------------------------------
    section(692, QStringLiteral("Eye Tracking"));
    const double eyeY = 734;
    QString trackerName = textOrDash(state.trackerType);
    if (!state.trackerVendor.empty() && !state.trackerType.empty()) {
        // "Tobii AB" + "EyeChip" is a mouthful; the first word of the vendor plus the product is how the
        // device is referred to everywhere else.
        const QString vendor = QString::fromStdString(state.trackerVendor).section(' ', 0, 0);
        trackerName = vendor + QStringLiteral(" ") + QString::fromStdString(state.trackerType);
    }
    row(leftX, colW, eyeY, QStringLiteral("Tracker type"), trackerName, text);
    row(rightX, colW, eyeY, QStringLiteral("Serial number"), textOrDash(state.trackerSerial), text);
    row(leftX, colW, eyeY + 34, QStringLiteral("Tracking"),
        state.valid ? QStringLiteral("eyes tracked") : QStringLiteral("no eyes"),
        state.valid ? good : bad);
    row(rightX, colW, eyeY + 34, QStringLiteral("Calibration hold"),
        state.calibHold ? QStringLiteral("held") : QStringLiteral("no"), state.calibHold ? warn : dim);
    row(leftX, colW, eyeY + 68, QStringLiteral("Current IPD"), ipdText(state.ipdMm), text);

    const double buttonY = eyeY + 112, buttonW = (contentW - 48) / 3;
    button(QRectF(leftX, buttonY, buttonW, 58),
           state.autoIpd ? QStringLiteral("Auto-IPD: on") : QStringLiteral("Auto-IPD: off"),
           QStringLiteral("adjust the lens spacing"), Action::AutoIpd, Style::Normal);
    button(QRectF(leftX + buttonW + 24, buttonY, buttonW, 58), QStringLiteral("Calibrate gaze"),
           QStringLiteral("nine points, about 40 s"), Action::Calibrate, Style::Normal);
    button(QRectF(leftX + 2 * (buttonW + 24), buttonY, buttonW, 58), QStringLiteral("Measure mapping"),
           QStringLiteral("five points, about 10 s"), Action::Measure, Style::Normal);

    // Two controls sharing an action is not a cosmetic bug: the flash is keyed on the action, so both light up
    // as pressed and the click goes to whichever handler that action names. That is exactly how the left Unpair
    // button ended up flashing both columns and sending nothing.
    {
        static bool guardReported = false;
        for (size_t i = 0; i < buttons.size() && !guardReported; ++i) {
            for (size_t j = i + 1; j < buttons.size(); ++j) {
                if (buttons[i].action != Action::None && buttons[i].action == buttons[j].action) {
                    guardReported = true;
                    note("panel: buttons '%s' and '%s' share action %d",
                         buttons[i].label.toUtf8().constData(), buttons[j].label.toUtf8().constData(),
                         static_cast<int>(buttons[i].action));
                    break;
                }
            }
        }
    }

    // --- one line for a fault, a notice, or nothing ----------------------------------------------------
    int warning = 0;
    QString line;
    QColor lineColour = bad;
    if (!state.ok) {
        warning = 1;
        line = QStringLiteral("No state from the driver - is the SteamVR driver installed?");
    } else if (state.stale) {
        warning = 2;
        line = QStringLiteral("Driver state is stale - SteamVR may have lost the headset.");
    } else if (state.oldDriver) {
        warning = 3;
        line = QStringLiteral("Driver is older than this panel - it cannot report controller state.");
    }
    if (warning != 0) {
        if (warning != lastWarning) {
            note("panel warning %d: %s", warning, line.toUtf8().constData());
            lastWarning = warning;
        }
    } else if (lastWarning != 0) {
        note("panel warning cleared");
        lastWarning = 0;
    }
    if (now < noticeUntil && !notice.isEmpty()) {
        line = notice;
        lineColour = warn;
    }
    if (!line.isEmpty()) {
        g.setFont(QFont("DejaVu Sans", 18, QFont::DemiBold));
        g.setPen(lineColour);
        g.drawText(QRectF(leftX, kPageHeight - 92, contentW, 32), Qt::AlignLeft | Qt::AlignVCenter, line);
    }

    g.setFont(QFont("DejaVu Sans", 15));
    g.setPen(QColor(112, 124, 134));
    g.drawText(QRectF(leftX, kPageHeight - 46, contentW, 30), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("Recentre is SteamVR's, in its own dashboard. Brightness and VST are not "
                              "available - VST would disable 6DoF."));
    g.end();
}

void Panel::Impl::askIdentity(double now) {
    // One round trip to the headset, asked for by contact with the page rather than on a timer: the serials are
    // only interesting to somebody looking at them, and the answer costs a shell command on the device that also
    // poses the controllers.
    idAskedAt = now;
    const std::string reply = requestDriver(("controllers " + idReason).c_str());
    idReason = "retry";   // anything after this is the panel asking again off its own bat
    char l[64] = {}, r[64] = {};
    int pl = 0, pr = 0;
    if (std::sscanf(reply.c_str(), "ok left=%63s present=%d right=%63s present=%d", l, &pl, r, &pr) == 4) {
        idSerialL = l;
        idSerialR = r;
        idPresentL = pl != 0;
        idPresentR = pr != 0;
        idKnown = true;
        idBackoff = 1.0;
        note("controllers: left=%s present=%d, right=%s present=%d", l, pl, r, pr);
        paint(now);
        upload("controller identity");
    } else {
        // No answer, or an answer to an older question: wait longer each time rather than hammering the device.
        idBackoff = std::min(30.0, idBackoff * 2.0);
        note("controllers: no usable answer, next ask in %.0f s", idBackoff);
    }
}

void Panel::Impl::upload(const char *why) {
    if (tex.ready()) {
        // A GL texture's origin is bottom-left while the painted page is top-left, so the rows go up in the
        // reverse order to what SetOverlayRaw wanted. Flipping here keeps the page code free of the detail.
        const QImage flipped = page.flipped(Qt::Vertical);
        if (!tex.upload(flipped.constBits(), flipped.width(), flipped.height())) {
            note("GL upload failed (%s) - falling back to SetOverlayRaw", why);
        } else {
            vr::Texture_t t = tex.handle();
            const auto err = ov->SetOverlayTexture(main, &t);
            if (err != vr::VROverlayError_None) {
                note("SetOverlayTexture failed: %s (%s)", ov->GetOverlayErrorNameFromEnum(err), why);
            } else {
                note("upload via GL (%s)", why);
                return;
            }
        }
    }
    const auto err = ov->SetOverlayRaw(main, const_cast<uchar *>(page.constBits()),
                                       static_cast<uint32_t>(page.width()),
                                       static_cast<uint32_t>(page.height()),
                                       static_cast<uint32_t>(page.depth() / 8));
    note(err == vr::VROverlayError_None ? "upload via raw (%s)" : "upload failed (%s)", why);
}

void Panel::Impl::onClick(double x, double y, double now) {
    for (const auto &b : buttons) {
        if (!b.rect.contains(QPointF(x, y))) continue;
        note("clicked '%s' at %.0f,%.0f", b.label.toUtf8().constData(), x, y);

        // Feedback before the action, because several of these produce no visible change of their own.
        flashAction = b.action;
        flashUntil = now + 0.18;
        paint(now);
        upload("press");

        switch (b.action) {
            case Action::AutoIpd: sendCommand("auto-ipd toggle"); break;
            case Action::AudioAuto: sendCommand("audio-auto toggle"); break;
            case Action::Calibrate: runTool(self.c_str(), {"--calibrate"}); break;
            case Action::Measure: runTool(self.c_str(), {"--measure"}); break;
            case Action::HapticLeft: sendCommand("haptic 0 0.6 120"); break;
            case Action::HapticRight: sendCommand("haptic 1 0.6 120"); break;
            case Action::ShutdownHeadset: {
                // Two presses, because this is the one control here that cannot be undone from here: the
                // headset has to be switched on by hand afterwards.
                if (shutdownArmed && now < shutdownArmedUntil && !shutdownToken.empty()) {
                    shutdownArmed = false;
                    note("shutdown confirmed by a second press");
                    sendCommand(("shutdown-headset " + shutdownToken).c_str());
                    shutdownToken.clear();
                    notice = QStringLiteral("Shutting the headset down - switch it on by hand to restart.");
                } else {
                    // The driver holds the one-way action behind an arm/commit token. A failed arm must
                    // not look armed, or the second press would silently send a bare shutdown.
                    const std::string reply = requestDriver("shutdown-headset-arm");
                    if (reply.rfind("ok ", 0) == 0) {
                        std::string token;
                        for (const char c : reply.substr(3)) {
                            if (std::isxdigit(static_cast<unsigned char>(c))) token.push_back(c);
                        }
                        if (!token.empty()) {
                            shutdownToken = token;
                            shutdownArmed = true;
                            shutdownArmedUntil = now + 8.0;
                            note("shutdown armed, waiting for a second press");
                            notice = QStringLiteral("Press again to shut down. The headset must be switched on by hand.");
                        }
                    }
                    if (!shutdownArmed) {
                        note("shutdown arming failed");
                        notice = QStringLiteral("The driver did not arm the shutdown request.");
                    }
                }
                noticeUntil = now + 8.0;
                paint(now);
                upload("shutdown");
                return;
            }
            case Action::UnpairLeft:
            case Action::UnpairRight: {
                const bool left = b.action == Action::UnpairLeft;
                sendCommand(left ? "unpair left" : "unpair right");
                idKnown = false;   // ask again once the state settles
                idVerifySide = left ? 0 : 1;
                idVerifyWant = false;
                idVerifyUntil = now + 20.0;
                idReason = "verify-unpaired";
                askIdentity(now);
                note("unpair %s requested", left ? "left" : "right");
                notice = QStringLiteral("%1 controller released - its LED turns blue, then it sleeps.")
                             .arg(left ? QStringLiteral("Left") : QStringLiteral("Right"));
                noticeUntil = now + 10.0;
                paint(now);
                upload("unpair");
                return;
            }
            case Action::PairLeftNow:
            case Action::PairRightNow: {
                const bool left = b.action == Action::PairLeftNow;
                if (left ? state.trackingLeft : state.trackingRight) {
                    // Pairing adds a controller to an empty slot. Pressing it for a slot that is already filled
                    // would wait a minute for something that cannot happen.
                    note("pair: the %s controller is already connected", left ? "left" : "right");
                    notice = QStringLiteral("That controller is already connected - unpair it first.");
                    noticeUntil = now + 10.0;
                    paint(now);
                    upload("pair refused");
                    return;
                }
                pairHadLeft = state.trackingLeft;
                pairHadRight = state.trackingRight;
                sendCommand(left ? "pair left" : "pair right");
                idKnown = false;
                idVerifySide = left ? 0 : 1;
                idVerifyWant = true;
                idVerifyUntil = now + 30.0;
                idReason = "verify-paired";
                askIdentity(now);
                pairWatch = left ? 1 : 2;
                pairWatchSince = now;
                note("pair %s requested (watching for it to appear)", left ? "left" : "right");
                notice = QStringLiteral("Waiting for the %1 controller. Press its button until the LED is blue.")
                             .arg(left ? QStringLiteral("left") : QStringLiteral("right"));
                noticeUntil = now + 60.0;
                paint(now);
                upload("pair");
                return;
            }
            case Action::PairNew:
                // No longer drawn: this was "pair both", i.e. BothPair, which four attempts showed doing nothing.
                note("pair new: not drawn any more, use the per-side buttons");
                return;
            case Action::StubUnpair:
            case Action::StubPair:
                // Kept for the action table's numbering; nothing draws them any more.
                note("'%s' is not handled", b.label.toUtf8().constData());
                paint(now);
                upload("stub");
                return;
            case Action::None:
                break;
        }
        return;
    }
    note("click at %.0f,%.0f missed every button", x, y);
}

void Panel::poll(double now) {
    Impl &p = *impl_;

    vr::VREvent_t evt{};
    while (p.ov->PollNextOverlayEvent(p.main, &evt, sizeof evt)) {
        switch (evt.eventType) {
            case vr::VREvent_MouseMove: {
                // The scale given to SetOverlayMouseScale should make these page pixels, but if SteamVR hands
                // back normalised coordinates a pixel-space hit test never matches and the panel looks dead.
                double x = evt.data.mouse.x, y = evt.data.mouse.y;
                if (x <= 1.5 && y <= 1.5) {
                    x *= kPageWidth;
                    y *= kPageHeight;
                }
                if (now - p.lastEventLog > 2.0) {
                    p.lastEventLog = now;
                    note("mouse move %.0f,%.0f", x, kPageHeight - y);
                }
                // Deliberately not a trigger. SteamVR emits mouse-move events continuously, so invalidating here
                // asked the headset once a second forever with nobody touching anything. A click is contact.
                break;
            }
            case vr::VREvent_MouseButtonDown: {
                // A click is contact: show current controller truth on the page the wearer just used. Still
                // bounded by the one-a-second interval.
                if (now - p.idAskedAt >= 1.0) {
                    p.idKnown = false;
                    p.idReason = "click";
                    p.idBackoff = 1.0;   // the wearer is looking at it: ask now, not after a backoff
                }
                double x = evt.data.mouse.x, y = evt.data.mouse.y;
                if (x <= 1.5 && y <= 1.5) {
                    x *= kPageWidth;
                    y *= kPageHeight;
                }
                // Overlay space has a bottom-left origin; the painted page is top-left.
                y = kPageHeight - y;
                if (evt.data.mouse.button == vr::VRMouseButton_Left || evt.data.mouse.button == 0) {
                    p.onClick(x, y, now);
                }
                break;
            }
            case vr::VREvent_OverlayShown:
                // Kept for the day this app does receive it; the ask does not depend on it.
                if (evt.data.overlay.overlayHandle == static_cast<uint64_t>(p.main)) {
                    p.overlayShown = true;
                    p.idKnown = false;
                    p.idAskedAt = 0.0;
                    note("dashboard page shown");
                }
                break;
            case vr::VREvent_OverlayHidden:
                if (evt.data.overlay.overlayHandle == static_cast<uint64_t>(p.main)) {
                    p.overlayShown = false;
                    p.idKnown = false;
                    note("dashboard page hidden");
                }
                break;
            case vr::VREvent_DashboardDeactivated:
                // The dashboard as a whole went away without a hidden event for this page.
                p.overlayShown = false;
                p.idKnown = false;
                break;
            default:
                break;
        }
    }

    // The press flash is the only repaint that is not caused by a state change, and it is bounded.
    if (p.flashUntil > 0.0 && now >= p.flashUntil) {
        p.flashAction = Action::None;
        p.flashUntil = 0.0;
        p.paint(now);
        p.upload("press released");
    }

    // Four times a second: cheap, and an unchanged page costs nothing because nothing is uploaded.
    if (now - p.lastStateCheck >= 0.25) {
        p.lastStateCheck = now;
        State next;
        if (p.refresh(now, next) && !sameState(next, p.state)) {
            p.state = next;
            p.paint(now);
            p.upload("state changed");
        }
        // At most one ask a second, and only when the answer is known to be stale. No visibility condition: the
        // overlay shown/hidden events are not delivered to this app in practice (the first build that required
        // one never asked at all, which left the serials blank and the Pair/Unpair button stuck on a stale
        // answer), so the triggers are the things that actually happen - this page being opened, contact with it,
        // and a pair or unpair.
        const bool wornNow = p.state.worn != 0;
        if (wornNow && !p.idWornLast) {
            // A fresh wearer: pairing may have happened while it was off the head, so what we knew is stale.
            p.idKnown = false;
            p.idReason = "worn";
            p.idBackoff = 1.0;
        }
        p.idWornLast = wornNow;
        if (wornNow && !p.idKnown && now - p.idAskedAt >= p.idBackoff) {
            p.askIdentity(now);
        }
        if (p.idKnown && p.idVerifySide >= 0 && now - p.idAskedAt >= 2.0) {
            const bool current = p.idVerifySide == 0 ? p.idPresentL : p.idPresentR;
            if (current == p.idVerifyWant || now > p.idVerifyUntil) {
                p.idVerifySide = -1;
            } else {
                p.idAskedAt = now;
                p.idReason = "verify-retry";
                p.askIdentity(now);
            }
        }

        // Did the controller we were waiting for turn up? This is the only success signal the protocol offers.
        if (p.pairWatch != 0) {
            const bool leftArrived = p.pairWatch == 1 && !p.pairHadLeft && p.state.trackingLeft;
            const bool rightArrived = p.pairWatch == 2 && !p.pairHadRight && p.state.trackingRight;
            if (leftArrived || rightArrived) {
                p.pairWatch = 0;
                p.notice = QStringLiteral("%1 controller paired.")
                               .arg(leftArrived ? QStringLiteral("Left") : QStringLiteral("Right"));
                p.noticeUntil = now + 15.0;
                note("pairing: %s controller appeared", leftArrived ? "left" : "right");
                p.paint(now);
                p.upload("paired");
            } else if (now - p.pairWatchSince > 60.0) {
                p.pairWatch = 0;
                p.notice = QStringLiteral("No controller appeared. Is it awake with a blue LED?");
                p.noticeUntil = now + 20.0;
                note("pairing: no controller appeared within 60 s");
                p.paint(now);
                p.upload("pair timeout");
            }
        }

        // Transient lines expire on their own; nothing else would ever clear them, because no click and no
        // state change arrives to trigger a repaint.
        const bool armedExpired = p.shutdownArmed && now > p.shutdownArmedUntil;
        const bool noticeExpired = p.noticeUntil > 0.0 && now > p.noticeUntil;
        if (armedExpired || noticeExpired) {
            p.shutdownArmed = false;
            p.shutdownArmedUntil = 0.0;
            p.notice.clear();
            p.noticeUntil = 0.0;
            p.paint(now);
            p.upload(armedExpired ? "shutdown confirmation expired" : "notice cleared");
        }
    }

    // A panel must not outlive the session. The compositor's vsync is the signal: when it stops ticking the
    // runtime is gone, and anything else here would spin against dead handles.
    if (now - p.lastRuntimeCheck >= 1.0) {
        p.lastRuntimeCheck = now;
        // Ask the kernel before asking OpenVR: see pimax::processRunning. A panel whose runtime has died must
        // disappear, not abort inside vrclient.
        if (!pimax::processRunning("vrserver")) {
            note("vrserver is gone - exiting");
            gPanelShouldExit = true;
            return;
        }
        float sinceVsync = -1.0f;
        uint64_t frames = 0;
        if (vr::VRSystem()->GetTimeSinceLastVsync(&sinceVsync, &frames) && sinceVsync >= 0.0f) {
            p.runtimeFailures = 0;
        } else if (++p.runtimeFailures >= 5) {
            note("no vsync for 5 s - the runtime is gone, exiting");
            gPanelShouldExit = true;
        }
    }
}

bool Panel::preview(const char *outPath) {
    Impl &p = *impl_;
    p.page = QImage(kPageWidth, kPageHeight, QImage::Format_RGBA8888);
    State st;
    readStatusFile(st);
    p.state = st;
    p.paint(nowSeconds());

    FILE *f = std::fopen(outPath, "wb");
    if (f == nullptr) {
        note("cannot write %s", outPath);
        return false;
    }
    // Top-left origin, the order the page was painted in; whoever looks at it decides how to flip it.
    for (int y = 0; y < p.page.height(); ++y) {
        std::fwrite(p.page.constScanLine(y), 1, static_cast<size_t>(p.page.width()) * 4, f);
    }
    std::fclose(f);
    note("preview written: %s (%dx%d)", outPath, p.page.width(), p.page.height());
    return true;
}

void Panel::destroy() {
    Impl &p = *impl_;
    if (p.ov == nullptr) return;
    if (p.main != vr::k_ulOverlayHandleInvalid) p.ov->DestroyOverlay(p.main);
    if (p.thumb != vr::k_ulOverlayHandleInvalid) p.ov->DestroyOverlay(p.thumb);
    p.main = p.thumb = vr::k_ulOverlayHandleInvalid;
}

}  // namespace panel

int previewSettingsPanel(const char *outPath) {
    if (std::getenv("QT_QPA_PLATFORM") == nullptr) setenv("QT_QPA_PLATFORM", "offscreen", 1);
    static int qtArgc = 1;
    static char qtArg0[] = "pimax-control";
    static char *qtArgv[] = {qtArg0, nullptr};
    QGuiApplication app(qtArgc, qtArgv);
    panel::Panel p;
    return p.preview(outPath) ? 0 : 1;
}

int runSettingsPanel(vr::IVROverlay *overlay, const char *selfPath) {
    if (std::getenv("QT_QPA_PLATFORM") == nullptr) setenv("QT_QPA_PLATFORM", "offscreen", 1);
    static int qtArgc = 1;
    static char qtArg0[] = "pimax-control";
    static char *qtArgv[] = {qtArg0, nullptr};
    QGuiApplication app(qtArgc, qtArgv);

    panel::Panel panel;
    if (!panel.create(overlay, selfPath)) return 1;

    note("running - dashboard entry 'Pimax Control'");
    while (!gPanelShouldExit) {
        panel.poll(nowSeconds());
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    panel.destroy();
    return 0;
}
