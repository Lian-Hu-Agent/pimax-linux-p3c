// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "ControlSocket.h"

#include "common/Ipc.h"
#include "common/ThreadName.h"

#include "../common/Log.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace pimax {


ControlSocket::~ControlSocket() { stop(); }

std::string ControlSocket::start(Handler handler, Notify onDisconnect, FdSource stateFd,
                                 Watch onWearOverride, Watch onCalibLock) {
    if (listenFd_ >= 0 || thread_.joinable()) stop();

    handler_ = std::move(handler);
    onDisconnect_ = std::move(onDisconnect);
    stateFd_ = std::move(stateFd);
    onWearOverride_ = std::move(onWearOverride);
    onCalibLock_ = std::move(onCalibLock);
    path_.clear();
    const std::string path = controlSocketPath();

    // A private directory in /tmp: both the runtime container and the apps can see /tmp, but nobody else is
    // meant to reach the socket. The check on what is already there matters - a directory owned by another
    // user is not one to put a socket in.
    const std::string dir = controlSocketDir();
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        PMX_WARN("control: cannot create %s: %s", dir.c_str(), std::strerror(errno));
        return {};
    }
    struct stat dirStat {};
    if (::stat(dir.c_str(), &dirStat) != 0 || !S_ISDIR(dirStat.st_mode) ||
        dirStat.st_uid != ::getuid()) {
        PMX_WARN("control: %s is not a directory owned by this user", dir.c_str());
        return {};
    }
    (void)::chmod(dir.c_str(), S_IRWXU);

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof addr.sun_path) {
        PMX_WARN("control: socket path too long: %s", path.c_str());
        return {};
    }
    std::strncpy(addr.sun_path, path.c_str(), sizeof addr.sun_path - 1);

    listenFd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listenFd_ < 0) {
        PMX_WARN("control: socket failed: %s", std::strerror(errno));
        return {};
    }
    // A socket left by a previous run is removed. Anything else at that path - a symlink, a fifo, a file
    // owned by somebody else - is left alone: this process unlinks only what it could have created.
    struct stat existing {};
    if (::lstat(path.c_str(), &existing) == 0) {
        if (!S_ISSOCK(existing.st_mode) || existing.st_uid != ::getuid()) {
            PMX_WARN("control: refusing to replace %s (not a socket owned by this user)", path.c_str());
            ::close(listenFd_);
            listenFd_ = -1;
            return {};
        }
        ::unlink(path.c_str());
    }
    // No window in which the socket exists with the umask default before the chmod below.
    const mode_t previousUmask = ::umask(0077);
    const int bindResult = ::bind(listenFd_, reinterpret_cast<sockaddr *>(&addr), sizeof addr);
    const int bindErrno = errno;
    ::umask(previousUmask);
    if (bindResult < 0) {
        PMX_WARN("control: bind %s failed: %s", path.c_str(), std::strerror(bindErrno));
        ::close(listenFd_);
        listenFd_ = -1;
        return {};
    }
    // The apps run as the same user; nobody else has any business asking the tracker for anything.
    if (::chmod(path.c_str(), S_IRUSR | S_IWUSR) != 0) {
        PMX_WARN("control: cannot restrict %s: %s", path.c_str(), std::strerror(errno));
        ::close(listenFd_);
        listenFd_ = -1;
        ::unlink(path.c_str());
        return {};
    }
    if (::listen(listenFd_, 4) < 0) {
        PMX_WARN("control: listen failed: %s", std::strerror(errno));
        ::close(listenFd_);
        listenFd_ = -1;
        ::unlink(path.c_str());
        return {};
    }
    path_ = path;
    stop_.store(false);
    thread_ = std::thread([this] { run(); });
    PMX_INFO("control: listening on %s", path_.c_str());
    return path_;
}

void ControlSocket::stop() {
    stop_.store(true);
    if (listenFd_ >= 0) {
        ::shutdown(listenFd_, SHUT_RDWR);
        ::close(listenFd_);
        listenFd_ = -1;
    }
    // No new client can be accepted after this join, so the client set is stable from here on.
    if (thread_.joinable()) {
        thread_.join();
    }
    std::set<int> fds;
    std::vector<std::thread> clients;
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        fds.swap(clientFds_);
        clients.swap(clients_);
    }
    // Wake a client blocked in read(), then wait for it: handler_ calls into objects that the caller is
    // about to destroy.
    for (const int fd : fds) ::shutdown(fd, SHUT_RDWR);
    for (auto &client : clients) {
        if (client.joinable()) client.join();
    }
    if (!path_.empty()) {
        ::unlink(path_.c_str());
        path_.clear();
    }
}

void ControlSocket::run() {
    pimax::nameThread("pimax-ipc");
    while (!stop_.load()) {
        const int fd = ::accept(listenFd_, nullptr, nullptr);
        if (fd < 0) {
            if (stop_.load()) break;
            if (errno == EINTR) continue;
            PMX_DEBUG("control: accept failed: %s", std::strerror(errno));
            continue;
        }
        // The socket is 0600, but that only protects the path; verify who is actually on the other end. A
        // different uid is a different user's process, and no command here is meant for them.
        struct ucred cred {};
        socklen_t credLen = sizeof cred;
        if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &credLen) != 0 || cred.uid != ::getuid()) {
            PMX_WARN("control: refused a client from uid %u", static_cast<unsigned>(cred.uid));
            ::close(fd);
            continue;
        }
        // One thread per client: a lease lives as long as its connection, and the panel must still be able to
        // send commands (and take its own leases) while the guide holds one.
        if (active_.fetch_add(1) >= kMaxClients) {
            active_.fetch_sub(1);
            const char *busy = "error too many clients\n";
            (void)::write(fd, busy, std::strlen(busy));
            ::close(fd);
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(clientsMutex_);
            clientFds_.insert(fd);
            clients_.emplace_back([this, fd] {
                pimax::nameThread("pimax-client");
                PMX_INFO("control: client connected");
                handleSession(fd);
                {
                    std::lock_guard<std::mutex> done(clientsMutex_);
                    clientFds_.erase(fd);
                }
                ::close(fd);
                active_.fetch_sub(1);
                PMX_INFO("control: client gone");
            });
        }
        // The connection is the lifetime: whatever the client was doing stops here. That is the whole
        // reason this is a socket and not a request file.
        if (onDisconnect_) {
            onDisconnect_();
        }
    }
}

void ControlSocket::handleSession(int fd) {
    bool wearHeld = false, lockHeld = false;
    struct Release {
        ControlSocket *self;
        bool *held;
        Watch *watch;
        ~Release() {
            if (*held && *watch) (*watch)(false);
        }
    } wearRelease{this, &wearHeld, &onWearOverride_}, lockRelease{this, &lockHeld, &onCalibLock_};
    std::string pending;
    char buf[512];
    while (!stop_.load()) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;   // client closed: nothing to clean up beyond onDisconnect_
        pending.append(buf, static_cast<size_t>(n));
        // A client that never sends a newline must not grow vrserver's heap without limit.
        if (pending.size() > 64 * 1024) {
            const char *tooLong = "error request too long\n";
            (void)::write(fd, tooLong, std::strlen(tooLong));
            break;
        }
        size_t newline = 0;
        while ((newline = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, newline);
            pending.erase(0, newline + 1);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty()) continue;
            // Leases: held for the life of this connection, released by the destructors above.
            if (line == "wear-override" || line == "calib-lock") {
                const bool wear = line == "wear-override";
                Watch &watch = wear ? onWearOverride_ : onCalibLock_;
                bool &held = wear ? wearHeld : lockHeld;
                if (watch) watch(true);
                held = true;
                const char *reply = wear ? "ok, wear override held until this connection closes\n"
                                         : "ok, calibration lock held until this connection closes\n";
                if (::write(fd, reply, std::strlen(reply)) <= 0) return;
                continue;
            }
            if (line == "subscribe") {
                // One descriptor, handed over once. Everything after this is memory: the socket is not in the
                // state path at all, so neither side polls it and nothing is serialised.
                // `fd` is the client socket; the region is a different descriptor. Naming both the same thing
                // here sent the socket's own descriptor as the "state", which the client then tried to map.
                const int region = stateFd_ ? stateFd_() : -1;
                if (region < 0 || !shm::sendFd(fd, region, "state " + std::to_string(shm::kVersion) + " " +
                                                                std::to_string(sizeof(shm::Header)))) {
                    const char *failed = "error no state region\n";
                    (void)::write(fd, failed, std::strlen(failed));
                }
                return;
            }
            std::string reply = handler_ ? handler_(line) : std::string("error no handler");
            reply.push_back('\n');
            size_t sent = 0;
            while (sent < reply.size()) {
                const ssize_t w = ::write(fd, reply.data() + sent, reply.size() - sent);
                if (w <= 0) break;
                sent += static_cast<size_t>(w);
            }
            if (sent != reply.size()) break;
        }
    }
}

} // namespace pimax
