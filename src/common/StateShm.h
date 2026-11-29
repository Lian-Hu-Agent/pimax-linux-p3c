// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The driver's state, shared with the overlay apps through one anonymous memory region.
//
// Why not a file, and why not a socket:
//
//   * A file has to be written, then read, then parsed. That is three copies of every field and a text
//     format whose precision and locale are decided twice. The state here is a *snapshot*, not a stream, so a
//     shared region is exactly the right shape: one writer publishes, readers read the newest value.
//
//   * memfd_create() gives a region that exists only in RAM, has no name anywhere on disk, and is
//     unlinkable by anything that does not hold the descriptor. It is not visible in /dev/shm, which a
//     world-readable shm_open() file would be, so the state is not readable by another user by accident.
//
//   * The descriptor is handed to each app once, over the control socket (SCM_RIGHTS). After that handover
//     the socket is not involved in the state path at all.
//
// Layout: a header with a seqlock sequence number, then two state slots. The single writer bumps the
// sequence to odd, fills a slot, bumps it to even; readers copy a slot and prove the sequence did not change
// underneath them, retrying if it did. That is one producer and any number of independent readers with no
// locks, no allocation and no serialisation - the reader always gets the *newest* state, which is what an
// overlay wants (a queue would deliver stale positions after a stall).
//
// The index/payload ordering uses release/acquire, and the sequence is its own cache line so publishing does
// not fight the readers for the same line.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <cstdio>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace pimax::shm {

constexpr uint32_t kMagic = 0x534d5850;   // 'PXMS'
constexpr uint32_t kVersion = 4;   // 4: audioAuto, the panel's audio auto-switch setting
constexpr int kSlots = 2;
constexpr size_t kText = 48;

// Fixed layout, native byte order, versioned by kVersion: both sides are built from this header, so there is
// nothing to negotiate and nothing to parse.
//
// **Growing this struct** (see "Adding to the state" in docs/ARCHITECTURE.md):
//   1. append new fields at the end - never insert, or every offset after it shifts silently;
//   2. bump kVersion;
//   3. rebuild the driver *and* the apps: they ship from the same tree, and a stale app is the only way a
//      mismatch can happen.
// The driver creates a fresh region per session, and the region is sealed against resizing, so growth is a new
// region rather than a bigger old one - nothing to migrate.
struct State {
    uint64_t generation = 0;   // moves on every publish; readers use it to notice "nothing new"
    double t = 0.0;            // driver clock, seconds

    uint32_t valid = 0, worn = 0, awake = 0, calib = 0, autoipd = 0;
    uint32_t leftValid = 0, rightValid = 0, trackLeft = 0, trackRight = 0;

    double guideX = 0.5, guideY = 0.5;
    double gLx = 0.5, gLy = 0.5, gRx = 0.5, gRy = 0.5;
    double midX = 0.0, midY = 0.0, midZ = 0.0, eyeSep = 0.0, roll = 0.0;
    double gaze2dX = 0.5, gaze2dY = 0.5, pupilL = 0.0, pupilR = 0.0;
    double ipdMm = 0.0, hz = 0.0;
    int32_t battHmd = -1;
    uint32_t battL = 0, battR = 0;

    uint32_t proto = 0;
    char product[kText] = {};
    char headsetSerial[kText] = {};
    char ctrlTypeL[kText] = {};
    char ctrlTypeR[kText] = {};
    char ctrlSerialL[kText] = {};
    char ctrlSerialR[kText] = {};
    char trackerType[kText] = {};
    char trackerVendor[kText] = {};
    char trackerSerial[kText] = {};

    // The guided auto-IPD tune. The guide asks for it over the control socket and watches the result here, so
    // the handshake is the same two channels as everything else instead of a pair of trigger files.
    enum TuneState : uint32_t { TuneIdle = 0, TuneRunning = 1, TuneFinished = 2 };
    uint32_t ipdTune = TuneIdle;
    char ipdTuneMessage[128] = {};
    // Which tune that state describes. TuneRunning/TuneFinished are levels, so without this a watcher that asks
    // for a tune and then reads the region can see the *previous* tune's TuneFinished and conclude it is done -
    // which is exactly what happened: the guide hid its card five seconds before the lenses had finished moving.
    // The id changes when a tune is requested or cancelled; a result is only someone's if the id moved.
    uint32_t ipdTuneId = 0;

    // The panel's audio auto-switch setting: whether SteamVR should make the headset its default
    // output/input when it appears. Published so the toggle can draw the value it is actually set
    // to rather than the one this app thinks it sent.
    uint32_t audioAuto = 1;
};

struct Header {
    uint32_t magic = kMagic;
    uint32_t version = kVersion;
    uint32_t bytes = sizeof(Header);
    uint32_t reserved = 0;

    // Its own cache line: the writer touches this on every publish, and readers spin on it.
    alignas(64) std::atomic<uint32_t> seq{0};
    // Bumped after a publish so a reader that chose to block can be woken instead of polling. Kept separate
    // from seq so waking never interferes with the sequence protocol.
    alignas(64) std::atomic<uint32_t> wake{0};

    State slots[kSlots];
};

static_assert(std::is_trivially_copyable_v<State>, "the shared state must be copyable as bytes");

template <size_t N>
inline void copyText(char (&dst)[N], const std::string &src) {
    const size_t n = src.size() < N - 1 ? src.size() : N - 1;
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// --- producer (driver only) --------------------------------------------------------------------------

// Creates the region, read/write, sealed against resizing. Returns -1 on failure.
inline int create(Header *&out) {
    const int fd = static_cast<int>(
        ::syscall(SYS_memfd_create, "pimax-state", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (fd < 0) return -1;
    if (::ftruncate(fd, static_cast<off_t>(sizeof(Header))) != 0) {
        ::close(fd);
        return -1;
    }
    void *mem = ::mmap(nullptr, sizeof(Header), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        ::close(fd);
        return -1;
    }
    // Placement-new initialises the atomics; a raw memset would not.
    out = new (mem) Header();
    // Sealed *after* the size is final and the mapping exists: a reader can then never see a region that
    // another process resized under it, which is the SIGBUS a shared file otherwise allows.
    ::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
    return fd;
}

inline void publish(Header *h, const State &state) {
    const uint32_t seq = h->seq.load(std::memory_order_relaxed);
    State copy = state;
    // Stamped here rather than by the caller: a publisher that forgets leaves readers unable to tell "new
    // state" from "no state", which shows up as a page that never updates and looks like a dead driver.
    copy.generation = (static_cast<uint64_t>(seq) >> 1) + 1;
    // The slot a reader will pick once seq has advanced by two - not the one the *current* seq names. Getting
    // this backwards left every read one publish behind (and the very first read looking at an empty slot):
    // invisible in a live stream of updates, and wrong.
    const int slot = static_cast<int>(((seq >> 1) + 1) % kSlots);
    h->seq.store(seq + 1, std::memory_order_release);          // odd: writing
    h->slots[slot] = copy;
    h->seq.store(seq + 2, std::memory_order_release);          // even: stable
    h->wake.fetch_add(1, std::memory_order_release);
    h->wake.notify_all();
}

// --- consumer ------------------------------------------------------------------------------------------

// Copies the newest complete state. False if the header is not ours or no state has been published yet.
inline bool read(const Header *h, State &out) {
    if (h == nullptr || h->magic != kMagic || h->version != kVersion ||
        h->bytes != sizeof(Header)) {
        return false;
    }
    for (int attempt = 0; attempt < 64; ++attempt) {
        const uint32_t before = h->seq.load(std::memory_order_acquire);
        if ((before & 1u) != 0u) continue;                      // writer mid-update
        out = h->slots[(before >> 1) % kSlots];
        std::atomic_thread_fence(std::memory_order_acquire);
        if (h->seq.load(std::memory_order_relaxed) == before) return before != 0;
    }
    return false;
}

// Blocks until the state changes or the timeout elapses. Costs a syscall only when the futex actually waits.
inline void waitForChange(const Header *h, uint32_t lastWake, int timeoutMs) {
    const uint32_t current = h->wake.load(std::memory_order_relaxed);
    if (current != lastWake) return;
    h->wake.wait(current, std::memory_order_relaxed);
    (void)timeoutMs;   // std::atomic::wait has no timeout; callers that need one read in a loop
}

// --- descriptor handover (over the control socket) ------------------------------------------------------

// Sends the region descriptor as SCM_RIGHTS alongside a one-line acknowledgement.
inline bool sendFd(int sock, int fd, const std::string &line) {
    char control[CMSG_SPACE(sizeof(int))] = {};
    // At least one byte of payload is required for the control message to travel.
    const std::string payload = line + "\n";
    iovec iov{};
    iov.iov_base = const_cast<char *>(payload.data());
    iov.iov_len = payload.size();
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cmsg), &fd, sizeof fd);
    msg.msg_controllen = CMSG_SPACE(sizeof(int));
    return ::sendmsg(sock, &msg, MSG_NOSIGNAL) > 0;
}

// Receives the descriptor and the acknowledgement line. -1 if none arrived.
inline int receiveFd(int sock, std::string *line = nullptr) {
    char control[CMSG_SPACE(sizeof(int))] = {};
    char data[256] = {};
    iovec iov{};
    iov.iov_base = data;
    iov.iov_len = sizeof data - 1;
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    const ssize_t n = ::recvmsg(sock, &msg, 0);
    if (n <= 0) return -1;
    data[n] = '\0';
    if (line != nullptr) {
        *line = data;
        while (!line->empty() && (line->back() == '\n' || line->back() == '\r')) line->pop_back();
    }
    for (cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
        int fd = -1;
        std::memcpy(&fd, CMSG_DATA(cmsg), sizeof fd);
        return fd;
    }
    return -1;
}

// --- client ----------------------------------------------------------------------------------------------

// Attaches once: connect, ask for the region, take the descriptor, map it read-only. After attach() the socket
// is closed again - the mapping is all a consumer needs, and a closed socket cannot be the reason an overlay
// stops updating.
class Client {
public:
    // Why the last attach failed, for a log line that names the actual problem instead of "no state".
    const std::string &lastError() const { return error_; }
    Client() = default;
    ~Client() { detach(); }
    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    bool attach(const std::string &socketPath) {
        detach();
        error_.clear();
        const int sock = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (sock < 0) return false;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", socketPath.c_str());
        bool ok = ::connect(sock, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0;
        if (ok) {
            const char request[] = "subscribe\n";
            ok = ::send(sock, request, sizeof request - 1, MSG_NOSIGNAL) ==
                 static_cast<ssize_t>(sizeof request - 1);
        }
        int fd = ok ? receiveFd(sock) : -1;
        ::close(sock);
        if (fd < 0) return false;
        void *mem = ::mmap(nullptr, sizeof(Header), PROT_READ, MAP_SHARED, fd, 0);
        ::close(fd);
        if (mem == MAP_FAILED) return false;
        const auto *header = static_cast<const Header *>(mem);
        if (header->magic != kMagic) {
            error_ = "not a Pimax state region";
            ::munmap(mem, sizeof(Header));
            return false;
        }
        if (header->version != kVersion || header->bytes != sizeof(Header)) {
            // The realistic cause is a stale binary on one side: the driver and the apps are built from the
            // same header, so a difference means one of them was not rebuilt after a layout change.
            error_ = "layout mismatch: the driver publishes version " + std::to_string(header->version) +
                     " (" + std::to_string(header->bytes) + " bytes), this build speaks " +
                     std::to_string(kVersion) + " (" + std::to_string(sizeof(Header)) +
                     " bytes) - rebuild the driver and the apps together";
            ::munmap(mem, sizeof(Header));
            return false;
        }
        header_ = header;
        return true;
    }

    void detach() {
        if (header_ != nullptr) ::munmap(const_cast<Header *>(header_), sizeof(Header));
        header_ = nullptr;
    }

    bool attached() const { return header_ != nullptr; }
    bool read(State &out) const { return shm::read(header_, out); }
    const Header *header() const { return header_; }

private:
    std::string error_;
    const Header *header_ = nullptr;
};

} // namespace pimax::shm
