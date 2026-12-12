// The time at the start of every line of server.log: see log_stamp.h.

#include "server/log_stamp.h"
#include "server/bounded_log.h"

#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern char** environ;

namespace nexus::server::logstamp {

namespace {

// The last millisecond of year 9999: past it a stamp would be wider.
constexpr std::int64_t kLastMs = 253402300799999;

bool digit(char c) {
    return c >= '0' && c <= '9';
}

// Writes all of `bytes` to `fd`, retrying an interrupted or short write. False when the descriptor refuses.
bool writeAll(int fd, const std::string& path, const char* bytes, std::size_t size) {
    if (!path.empty()) return appendLog(path, std::string_view(bytes, size));
    while (size > 0) {
        const ssize_t n = ::write(fd, bytes, size);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        bytes += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

// One of this process's own stdio streams, stamped, written to the file a whole line at a time (the stream is
// unbuffered; WholeLines holds a line's start until its end).
struct Stream {
    int fd = -1;
    LineStamper stamper;
    WholeLines whole;
    WallClock clock;
    std::string path;
};

std::size_t writeStream(Stream* s, const char* bytes, std::size_t size) {
    const std::string out = s->whole.take(s->stamper.feed(std::string_view(bytes, size), s->clock()));
    (void)writeAll(s->fd, s->path, out.data(), out.size());
    return size;
}

// The stamped streams, so that a line left without its end when the process exits is still written.
Stream* gStreams[2] = {nullptr, nullptr};

void writeHeld() {
    for (Stream* s : gStreams) {
        if (s == nullptr) continue;
        const std::string out = s->whole.rest();
        (void)writeAll(s->fd, s->path, out.data(), out.size());
    }
}

#if defined(__APPLE__)
int appleWrite(void* cookie, const char* bytes, int size) {
    return static_cast<int>(writeStream(static_cast<Stream*>(cookie), bytes, static_cast<std::size_t>(size)));
}
#else
ssize_t gnuWrite(void* cookie, const char* bytes, std::size_t size) {
    return static_cast<ssize_t>(writeStream(static_cast<Stream*>(cookie), bytes, size));
}
#endif

// A stdio stream that stamps what it is given and writes it to `fd`; null when stdio cannot make one. Kept for the
// process's life, as stderr is.
std::FILE* stampedStream(int fd, const WallClock& clock, const std::string& path) {
    auto* s = new Stream{fd, LineStamper{}, WholeLines{}, clock, path};
#if defined(__APPLE__)
    std::FILE* f = ::funopen(s, nullptr, appleWrite, nullptr, nullptr);
#else
    cookie_io_functions_t io{};
    io.write = gnuWrite;
    std::FILE* f = ::fopencookie(s, "w", io);
#endif
    if (f == nullptr) {
        delete s;
        return nullptr;
    }
    std::setvbuf(f, nullptr, _IONBF, 0);
    static const bool registered = std::atexit(writeHeld) == 0;
    (void)registered;
    for (Stream*& slot : gStreams) {
        if (slot == nullptr) {
            slot = s;
            break;
        }
    }
    return f;
}

bool sameFile(const struct stat& a, int fd) {
    struct stat b {};
    return ::fstat(fd, &b) == 0 && S_ISREG(b.st_mode) && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

// Starts the relay on the pipe's reading end `in`, writing to the log `out`, in a session of its own (a stop of the
// server's group or its service does not end it: it ends when the last writer does). Its pid, or -1 with `why`.
pid_t startRelay(const std::vector<std::string>& command, int in, int out, const std::string& path, std::string* why) {
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, in, 0);
    posix_spawn_file_actions_adddup2(&files, out, 1);
    posix_spawn_file_actions_adddup2(&files, out, 2);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
#if defined(__APPLE__)
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_CLOEXEC_DEFAULT);
#else
    posix_spawn_file_actions_addclosefrom_np(&files, 3);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK);
#endif
    std::vector<std::string> args = command;
    args.push_back("log-relay");
    if (!path.empty()) args.push_back(path);
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int rc = command.empty() ? EINVAL : ::posix_spawn(&pid, args[0].c_str(), &files, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        *why = std::string("cannot start `") + (args.empty() ? std::string() : args[0]) + " log-relay`: " +
            std::strerror(rc);
        return -1;
    }
    return pid;
}

} // namespace

std::int64_t systemWallMs() {
    return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string stamp(std::int64_t unixMs) {
    const std::int64_t ms = unixMs < 0 ? 0 : (unixMs > kLastMs ? kLastMs : unixMs);
    const std::int64_t days = ms / 86400000;
    const std::int64_t inDay = ms % 86400000;
    // Days to a civil date (H. Hinnant, "chrono-Compatible Low-Level Date Algorithms", days_from_civil's inverse).
    const std::int64_t z = days + 719468;
    const std::int64_t era = z / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const std::int64_t day = doy - (153 * mp + 2) / 5 + 1;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
    const std::int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    char out[kStampSize + 1];
    std::snprintf(out, sizeof out, "%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%03lldZ ", static_cast<long long>(year),
        static_cast<long long>(month), static_cast<long long>(day), static_cast<long long>(inDay / 3600000),
        static_cast<long long>(inDay / 60000 % 60), static_cast<long long>(inDay / 1000 % 60),
        static_cast<long long>(inDay % 1000));
    return std::string(out, kStampSize);
}

bool isStamped(std::string_view line) {
    static constexpr std::string_view kShape = "dddd-dd-ddTdd:dd:dd.dddZ ";
    if (line.size() < kShape.size()) return false;
    for (std::size_t i = 0; i < kShape.size(); ++i) {
        if (kShape[i] == 'd' ? !digit(line[i]) : line[i] != kShape[i]) return false;
    }
    return true;
}

std::string LineStamper::feed(std::string_view bytes, std::int64_t unixMs) {
    std::string out;
    out.reserve(bytes.size() + kStampSize);
    std::string at;
    while (!bytes.empty()) {
        if (atStart_) {
            if (at.empty()) at = stamp(unixMs);
            out += at;
            atStart_ = false;
        }
        const std::size_t end = bytes.find('\n');
        const std::size_t take = end == std::string_view::npos ? bytes.size() : end + 1;
        out.append(bytes.data(), take);
        atStart_ = end != std::string_view::npos;
        bytes.remove_prefix(take);
    }
    return out;
}

std::string WholeLines::take(std::string_view bytes) {
    held_.append(bytes.data(), bytes.size());
    const std::size_t end = held_.rfind('\n');
    if (end == std::string::npos) {
        if (held_.size() < kMaxHeld) return {};
        return rest();
    }
    std::string out = held_.substr(0, end + 1);
    held_.erase(0, end + 1);
    return out;
}

std::string WholeLines::rest() {
    std::string out;
    out.swap(held_);
    return out;
}

Installed stampThisProcess(const std::vector<std::string>& relayCommand, WallClock clock, const std::string& logPath, bool swapped) {
    Installed done;
    struct stat err {};
    if (::fstat(2, &err) != 0) return done;
    // exec keeps the relay pipe but replaces the FILE streams. Restore just those
    // streams, never another relay. The inherited descriptors still serve the children.
    const bool inherited = swapped && S_ISFIFO(err.st_mode) && !logPath.empty();
    if (!inherited && !S_ISREG(err.st_mode)) return done;
    struct stat out{};
    const bool outToo = inherited ? (::fstat(1, &out) == 0 && S_ISFIFO(out.st_mode) &&
        err.st_dev == out.st_dev && err.st_ino == out.st_ino) : sameFile(err, 1);
    // Never rotate a caller's redirected stderr. Only the configured server.log qualifies.
    std::string path;
    struct stat named{};
    if (inherited ? (::lstat(logPath.c_str(), &named) == 0 && sameLog(named, logPath)) : sameLog(err, logPath)) {
        // The relay changes directory to /. Resolve a relative --dir while still beside it.
        if (char* absolute = ::realpath(logPath.c_str(), nullptr)) {
            path = absolute;
            std::free(absolute);
        }
    }
    if (inherited && path.empty()) return done;
    // The file, for this process's own lines: never inherited (what it starts writes through the relay).
    const int file = inherited ? ::open(path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)
                               : ::fcntl(2, F_DUPFD_CLOEXEC, 3);
    if (file < 0) {
        done.note = std::string("server.log is not stamped: its descriptor could not be copied: ") + std::strerror(errno);
        return done;
    }
    std::FILE* errStream = stampedStream(file, clock, path);
    std::FILE* outStream = outToo ? stampedStream(file, clock, path) : nullptr;
    if (errStream == nullptr || (outToo && outStream == nullptr)) {
        if (errStream != nullptr) std::fclose(errStream);
        ::close(file);
        done.note = "server.log is not stamped: stdio could not make a stream for it";
        return done;
    }
    std::fflush(stderr);
    std::fflush(stdout);
    stderr = errStream;
    if (outStream != nullptr) stdout = outStream;
    done.stamped = true;
    if (inherited) {
        done.relayed = true;
        return done;
    }
    int ends[2] = {-1, -1};
    if (::pipe(ends) != 0) {
        done.note = std::string("the lines of what the server starts are not stamped: no pipe for the log's relay: ") +
            std::strerror(errno);
        return done;
    }
    for (int fd : ends) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    std::string why;
    if (startRelay(relayCommand, ends[0], file, path, &why) < 0) {
        ::close(ends[0]);
        ::close(ends[1]);
        done.note = "the lines of what the server starts are not stamped: " + why;
        return done;
    }
    ::close(ends[0]);
    // Descriptor 2 (and 1) the relay's pipe, inherited by everything this process starts; dup2 clears close-on-exec.
    const bool moved = ::dup2(ends[1], 2) == 2 && (!outToo || ::dup2(ends[1], 1) == 1);
    const int moveError = errno;
    ::close(ends[1]);
    if (!moved) {
        done.note = std::string("the lines of what the server starts may not be stamped: ") + std::strerror(moveError);
        return done;
    }
    done.relayed = true;
    return done;
}

std::string RelayBudget::summary(std::int64_t now) {
    if (!droppedBytes_) return {};
    auto text = stamp(now) + "nexus-server: driver and helper log limit reached, dropped " +
        std::to_string(droppedLines_) + (droppedLines_ == 1 ? " line, " : " lines, ") +
        std::to_string(droppedBytes_) + (droppedBytes_ == 1 ? " input byte\n" : " input bytes\n");
    droppedLines_ = droppedBytes_ = 0;
    return text;
}

int RelayBudget::waitMs(std::int64_t now) const {
    if (!droppedBytes_) return -1;
    if (now < start_ || now - start_ >= kWindowMs) return 0;
    return kWindowMs - static_cast<int>(now - start_);
}

std::string RelayBudget::take(std::string_view bytes, std::int64_t now, bool eof) {
    std::string out;
    if (start_ < 0 || now < start_ || now - start_ >= kWindowMs) {
        out = summary(now);
        start_ = now;
        left_ = kBytes;
    }
    std::string at;
    while (!bytes.empty()) {
        const auto end = bytes.find('\n');
        const auto part = bytes.substr(0, end == bytes.npos ? bytes.size() : end + 1);
        bytes.remove_prefix(part.size());
        if (!dropping_ && line_.empty()) {
            if (at.empty()) at = stamp(now);
            line_ = at;
        }
        if (dropping_ || line_.size() + part.size() > left_) {
            if (!dropping_) {
                ++droppedLines_;
                droppedBytes_ += line_.size() - kStampSize;
                line_.clear();
                left_ = 0;
            }
            droppedBytes_ += part.size();
            dropping_ = end == part.npos;
        } else {
            line_.append(part);
            if (end != part.npos) {
                left_ -= line_.size();
                out += line_;
                line_.clear();
            }
        }
    }
    if (eof) {
        if (!line_.empty()) out += line_ + "\n";
        line_.clear();
        out += summary(now);
    }
    return out;
}

int relay(int in, int out, const WallClock& clock, const std::string& path) {
    RelayBudget budget;
    char buf[65536];
    for (;;) {
        // A silent driver may keep its pipe open indefinitely after a burst. Wake once
        // for its summary, then go back to an ordinary blocking read.
        const int timeout = budget.waitMs(clock());
        if (timeout >= 0) {
            pollfd input{in, POLLIN, 0};
            const int rc = ::poll(&input, 1, timeout);
            if (rc < 0 && errno == EINTR) continue;
            if (rc <= 0) {
                const auto summary = budget.take({}, clock(), rc < 0);
                (void)writeAll(out, path, summary.data(), summary.size());
                if (rc < 0) return 1;
                continue;
            }
        }
        const ssize_t n = ::read(in, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        const std::string_view bytes(buf, n > 0 ? static_cast<std::size_t>(n) : 0);
        const auto ready = budget.take(bytes, clock(), n <= 0);
        (void)writeAll(out, path, ready.data(), ready.size());
        if (n <= 0) return n == 0 ? 0 : 1;
    }
}

int relayMain(const std::string& path) {
    // A service manager's stop of the server's group or session reaches the relay too: it ends when its writers do.
    for (int s : {SIGTERM, SIGINT, SIGHUP, SIGPIPE, SIGQUIT}) ::signal(s, SIG_IGN);
    (void)::chdir("/");
    return relay(0, 1, systemWallMs, path);
}

} // namespace nexus::server::logstamp
