#include "login_home.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/random.h>
#endif

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

namespace nexus::app::signin {

namespace {

constexpr const char* kRecord = "record";
constexpr const char* kRecordNew = "record.new";
constexpr const char* kLock = "lock";
constexpr std::string_view kStagePrefix = "stage-";
constexpr std::string_view kHeader = "nexus sign-in 1";
constexpr int kReads = 3;     // of a login that is being written, before the caller's next call looks again
constexpr int kDirectory = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

struct Fd {
    int fd = -1;
    explicit Fd(int f = -1) : fd(f) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    void reset(int f = -1) {
        if (fd >= 0) ::close(fd);
        fd = f;
    }
};

// An error that says the file is not there, or is no plain file in plain directories, or that its owner shut it to
// himself: there is no login, for none that nexus or the vendor could use.
bool means_none(int err) {
    if (err == EACCES || err == EPERM) return true;
    return err == ENOENT || err == ELOOP || err == ENOTDIR || err == ENXIO || err == ENODEV || err == EISDIR;
}

// An error the disk may be over in a moment (enroll.py _retryable).
bool passes(int err) {
    for (const int e : {EAGAIN, EBUSY, EDQUOT, EINTR, EIO, EMFILE, ENFILE, ENOSPC, ESTALE, ETIMEDOUT, EROFS}) {
        if (err == e) return true;
    }
    return false;
}

bool sync_fd(int fd) {
#if defined(__APPLE__)
    if (::fcntl(fd, F_FULLFSYNC) == 0) return true;
#endif
    return ::fsync(fd) == 0;
}

bool stage_name_ok(std::string_view name) {
    if (name.substr(0, kStagePrefix.size()) != kStagePrefix) return false;
    const std::string_view rest = name.substr(kStagePrefix.size());
    return rest.size() >= 6 && rest.size() <= 64 && std::all_of(rest.begin(), rest.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

// A stamp or an identity: digits and colons.
bool stamp_ok(std::string_view s) {
    return !s.empty() && s.size() <= 192 &&
           std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || c == ':'; });
}

std::string identity_of(const struct stat& st) { return std::to_string(st.st_dev) + ":" + std::to_string(st.st_ino); }

std::string stamp_of(const struct stat& st) {
#if defined(__APPLE__)
    const timespec& t = st.st_mtimespec;
#else
    const timespec& t = st.st_mtim;
#endif
    // Without the device's sign or the time's: digits and colons alone.
    return std::to_string(static_cast<unsigned long long>(st.st_dev)) + ":" + std::to_string(st.st_ino) + ":" +
           std::to_string(st.st_size) + ":" + std::to_string(static_cast<unsigned long long>(t.tv_sec)) + ":" +
           std::to_string(t.tv_nsec);
}

// What the disk says of an open file, as `what` for the tests (Env::look). False: it could not say just now (errno).
bool told(const LoginHome::Env& env, const char* what, int fd, struct stat& st) {
    if (const int err = env.look ? env.look(what) : 0; err != 0) {
        errno = err;
        return false;
    }
    return ::fstat(fd, &st) == 0;
}

bool own_directory(const struct stat& st, unsigned forbidden) {
    return S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & forbidden) == 0;
}

bool own_directory(int fd, unsigned forbidden) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 && own_directory(st, forbidden);
}

// Moves what is at `name` out of the way, under a name nothing else has: never removed, as it is the AI's.
bool move_aside(int dir, const std::string& name) {
    const std::string aside = name + ".aside-" + random_hex(6);
    return ::renameat(dir, name.c_str(), dir, aside.c_str()) == 0;
}

// `name` in `dir` is made fit to be a directory on the way to a login: anything else there is moved aside, and one that
// others could write is closed to them again.
bool clear_way(int dir, const std::string& name) {
    struct stat st{};
    if (::fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) return move_aside(dir, name);
    if ((st.st_mode & 0777) == 0700) return true;
    // By its own descriptor, so that nothing put there meanwhile is changed; one its owner may not even open is moved.
    const int fd = ::openat(dir, name.c_str(), kDirectory);
    if (fd < 0) return errno == EACCES && move_aside(dir, name);
    const bool ok = ::fchmod(fd, 0700) == 0;
    ::close(fd);
    return ok;
}

// The directory `dirs` under `home`, each step one of this user's that no other may write; made, and its way cleared,
// when `make`.
int open_dirs(const LoginHome::Env& env, int home, const std::vector<std::string>& dirs, bool make, std::vector<int>* steps = nullptr) {
    int at = ::fcntl(home, F_DUPFD_CLOEXEC, 3);
    for (const std::string& d : dirs) {
        if (at < 0) return -1;
        if (make && (!clear_way(at, d) || (::mkdirat(at, d.c_str(), 0700) != 0 && errno != EEXIST))) {
            const int err = errno;
            ::close(at);
            errno = err;
            return -1;
        }
        const int next = ::openat(at, d.c_str(), kDirectory);
        const int err = errno;
        if (steps != nullptr) steps->push_back(at);
        else ::close(at);
        if (next < 0) {
            errno = err;
            return -1;
        }
        struct stat st{};
        const int untold = told(env, "directory", next, st) ? 0 : errno;
        if (untold != 0 || !own_directory(st, 022)) {
            ::close(next);
            errno = untold != 0 ? untold : ENOTDIR;     // no place for a login
            return -1;
        }
        at = next;
    }
    return at;
}

// All of a small private file; nothing when it is not one. `unread`: it could not be told just now, or not all of it.
std::optional<std::string> private_text(int dir, const char* name, std::size_t most, bool& unread) {
    const Fd f(::openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    unread = f.fd < 0 && (errno == EACCES || errno == EPERM || !means_none(errno));
    if (f.fd < 0) return std::nullopt;
    struct stat st{};
    unread = ::fstat(f.fd, &st) != 0;
    if (unread || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() || st.st_nlink != 1 || (st.st_mode & 077) != 0 ||
        st.st_size < 0 || static_cast<std::size_t>(st.st_size) > most) {
        return std::nullopt;
    }
    std::string text(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t have = 0;
    while (have < text.size()) {
        const ssize_t n = ::read(f.fd, text.data() + have, text.size() - have);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        have += static_cast<std::size_t>(n);
    }
    unread = have != text.size();
    if (unread) return std::nullopt;
    return text;
}

}  // namespace

std::string random_hex(std::size_t n) {
    std::vector<unsigned char> bytes(n);
    for (std::size_t at = 0; at < n; at += 256) {
        // Without the system's randomness there is no private page and no stage: nothing here has a weaker way.
        if (::getentropy(bytes.data() + at, std::min<std::size_t>(256, n - at)) != 0) std::abort();
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(2 * n);
    for (const unsigned char b : bytes) {
        out += kHex[b >> 4];
        out += kHex[b & 15];
    }
    return out;
}

std::string LoginHome::Record::text(const std::string& provider) const {
    const auto or_none = [](const std::string& s) { return s.empty() ? std::string("-") : s; };
    return std::string(kHeader) + "\n" + provider + "\n" + or_none(prior) + "\n" + or_none(stamp) + "\n" + stage + "\n" +
           stage_id + "\n" + (confirming ? "confirming" : "approved") + "\n" + account + "\n";
}

std::string LoginHome::beside(const std::string& home) {
    const std::size_t slash = home.rfind('/');
    if (slash == std::string::npos || slash + 1 == home.size()) return {};
    return home.substr(0, slash + 1) + ".signin-" + home.substr(slash + 1);
}

LoginHome::LoginHome(int fd, int home, int lock, std::string path, std::string provider, Env env)
    : fd_(fd), home_(home), lock_(lock), path_(std::move(path)), provider_(std::move(provider)),
      file_(vendor_login_file(provider_).value_or(LoginFile{})), env_(std::move(env)) {}

std::string LoginHome::forget_login(const std::string& home, const std::string& provider) {
    const std::string path = beside(home);
    if (home.empty() || home.front() != '/' || path.empty()) return "the account has no home of its own";
    struct stat st{};
    // Neither the home nor a sign-in beside it: no login was ever kept here.
    if (::lstat(home.c_str(), &st) != 0 && (errno == ENOENT || errno == ENOTDIR)) {
        if (::lstat(path.c_str(), &st) != 0 && (errno == ENOENT || errno == ENOTDIR)) return {};
    }
    // As open(): both private directories of this user alone, and the lock held. A sign-in of this account holds
    // the lock: its end, not this removal, decides what the login is.
    for (const char* place : {home.c_str(), path.c_str()}) {
        if (::mkdir(place, 0700) != 0 && errno != EEXIST) {
            return std::string("the account's home was not read: ") + std::strerror(errno);
        }
    }
    Fd home_fd(::open(home.c_str(), kDirectory));
    if (home_fd.fd < 0 || !own_directory(home_fd.fd, 022)) return "the account's home is no private directory";
    Fd dir(::open(path.c_str(), kDirectory));
    if (dir.fd < 0 || !own_directory(dir.fd, 077)) return "the account's home is no private directory";
    if (::fstatat(dir.fd, kLock, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() &&
        (st.st_mode & 0777) != 0600 && ::fchmodat(dir.fd, kLock, 0600, 0) != 0) {
        return "the account's sign-in lock is shut";
    }
    Fd lock(::openat(dir.fd, kLock, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
    if (lock.fd < 0 || ::fstat(lock.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
        st.st_nlink != 1 || (st.st_mode & 077) != 0) {
        return "the account's sign-in lock is no private file";
    }
    if (::flock(lock.fd, LOCK_EX | LOCK_NB) != 0) return "busy";
    // The login first (v1 forgetClaude: the store before its journal): a run cut between leaves a record of no
    // login, which the next sign-in's settle drops, never a login the record no longer names.
    const std::optional<LoginFile> file = vendor_login_file(provider);
    if (file) {
        const Env env;
        const Fd leaf(open_dirs(env, home_fd.fd, file->dirs, false));
        if (leaf.fd >= 0) {
            if (::unlinkat(leaf.fd, file->name.c_str(), 0) != 0 && errno != ENOENT) {
                return std::string("the account's login was not removed: ") + std::strerror(errno);
            }
            if (!sync_fd(leaf.fd)) return "the account's login was not removed: its directory was not synced";
        } else if (!means_none(errno)) {
            return std::string("the account's login was not read: ") + std::strerror(errno);
        }
    }
    // Then the journal's record and every stage left behind.
    if (::unlinkat(dir.fd, kRecord, 0) != 0 && errno != ENOENT) {
        return std::string("the sign-in's record was not dropped: ") + std::strerror(errno);
    }
    const int at = ::openat(dir.fd, ".", kDirectory);
    if (at >= 0) {
        if (DIR* d = ::fdopendir(at)) {
            std::vector<std::string> names;
            while (const dirent* e = ::readdir(d)) {
                if (stage_name_ok(e->d_name)) names.emplace_back(e->d_name);
            }
            ::closedir(d);
            std::sort(names.begin(), names.end());
            for (const std::string& n : names) {
                struct stat sst{};
                if (::fstatat(dir.fd, n.c_str(), &sst, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(sst.st_mode) ||
                    sst.st_uid != ::geteuid()) {
                    continue;
                }
                std::error_code ec;
                std::filesystem::remove_all(std::filesystem::path(path) / n, ec);
            }
        } else {
            ::close(at);
        }
    }
    if (!sync_fd(dir.fd)) return "the account's home was not synced";
    return {};
}

void LoginHome::close() {
    if (stage_name_.empty()) return;
    bool unread = false;
    const auto record = read_record(&unread);
    // One the record names, or may name, is the next run's to settle.
    if (!unread && (!record || record->stage != stage_name_)) remove_stage(stage_name_);
    stage_name_.clear();
}

LoginHome::~LoginHome() {
    close();
    if (lock_ >= 0) ::close(lock_);
    if (home_ >= 0) ::close(home_);
    if (fd_ >= 0) ::close(fd_);
}

std::unique_ptr<LoginHome> LoginHome::open(const std::string& home, const std::string& provider, Env env, std::string* why) {
    const auto refuse = [&](const std::string& what) {
        if (why != nullptr) *why = what;
        return nullptr;
    };
    const std::string path = beside(home);
    if (home.empty() || home.front() != '/' || path.empty()) return refuse("the account has no home of its own");
    Fd in;
    Fd dir;
    for (const auto& [at, fd] : {std::pair<const std::string&, Fd&>(home, in), std::pair<const std::string&, Fd&>(path, dir)}) {
        if (&fd == &in && !vendor_login_file(provider)) continue;
        if (::mkdir(at.c_str(), 0700) != 0 && errno != EEXIST) {
            return refuse(std::string("the account's home cannot be made: ") + std::strerror(errno));
        }
        // Another AI cannot read or write here, but on Linux its wall does not keep it from changing a mode: put right.
        struct stat st{};
        const mode_t wrong = &fd == &in ? 022 : 077;
        if (::lstat(at.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() &&
            ((st.st_mode & 0700) != 0700 || (st.st_mode & wrong) != 0) && ::chmod(at.c_str(), 0700) != 0) {
            return refuse("the account's home is shut");
        }
        fd.reset(::open(at.c_str(), kDirectory));
        if (fd.fd < 0 || !own_directory(fd.fd, &fd == &in ? 022 : 077)) return refuse("the account's home is no private directory");
    }
    struct stat st{};
    if (::fstatat(dir.fd, kLock, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() &&
        (st.st_mode & 0777) != 0600 && ::fchmodat(dir.fd, kLock, 0600, 0) != 0) {
        return refuse("the account's sign-in lock is shut");
    }
    Fd lock(::openat(dir.fd, kLock, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
    if (lock.fd < 0 || ::fstat(lock.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() || st.st_nlink != 1 ||
        (st.st_mode & 077) != 0) {
        return refuse("the account's sign-in lock is no private file");
    }
    if (::flock(lock.fd, LOCK_EX | LOCK_NB) != 0) return refuse("another sign-in of this account is still ending");
    if (::fstatat(dir.fd, kRecord, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() &&
        (st.st_mode & 0777) != 0600 && ::fchmodat(dir.fd, kRecord, 0600, 0) != 0) {
        return refuse("the account's sign-in record is shut");
    }
    std::unique_ptr<LoginHome> out(new LoginHome(dir.fd, in.fd, lock.fd, path, provider, std::move(env)));
    dir.fd = in.fd = lock.fd = -1;
    return out;
}

int LoginHome::fail(const char* what, int err) {
    trouble_ = std::string(what) + ": " + std::strerror(err);
    return passes(err) ? kAgain : login_status::kNotKept;
}

bool LoginHome::stamp_under(int home_fd, std::string& out, int* accepted) {
    out.clear();
    if (file_.name.empty() || home_fd < 0) return true;
    const Fd dir(open_dirs(env_, home_fd, file_.dirs, false));
    if (dir.fd < 0) return means_none(errno);
    const Fd f(::openat(dir.fd, file_.name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (f.fd < 0) return means_none(errno);
    // One that changed under the read, or gave fewer bytes than it has, is read again from its start.
    for (int tries = 0; tries < kReads; ++tries) {
        struct stat st{};
        if (!told(env_, "login", f.fd, st)) return false;
        if (!S_ISREG(st.st_mode) || st.st_uid != ::geteuid() || st.st_nlink != 1 || (st.st_mode & file_.forbidden_mode) != 0 ||
            st.st_size <= 0 || static_cast<std::size_t>(st.st_size) > kLoginFileBytes) {
            return true;
        }
        std::string raw(static_cast<std::size_t>(st.st_size) + 1, '\0');
        std::size_t have = 0;
        int err = 0;
        while (have < raw.size()) {
            const ssize_t n = ::pread(f.fd, raw.data() + have, raw.size() - have, static_cast<off_t>(have));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) err = errno;
            if (n <= 0) break;
            have += static_cast<std::size_t>(n);
        }
        struct stat after{};
        if (err == 0 && !told(env_, "login read", f.fd, after)) err = errno;
        const bool still = err == 0 && stamp_of(after) == stamp_of(st) && have == static_cast<std::size_t>(st.st_size);
        const std::string_view text(raw.data(), have);
        if (still && vendor_login_whole(provider_, text, env_.now_ms ? env_.now_ms() : 0)) {
            out = stamp_of(st);
            if (accepted != nullptr && env_.accept) *accepted = env_.accept(text);
        }
        wipeBytes(raw);
        errno = err;
        if (err != 0) return false;
        if (still) return true;
    }
    // Still being written: no word on whether there is a login, and none that there is not.
    errno = EAGAIN;
    return false;
}

bool LoginHome::stage_stamp(const std::string& name, std::string& out, int* accepted) {
    out.clear();
    const Fd stage(::openat(fd_, name.c_str(), kDirectory));
    if (stage.fd < 0) return means_none(errno);
    return stamp_under(stage.fd, out, accepted);
}

std::string LoginHome::login_stamp() {
    std::string out;
    (void)stamp_under(home_, out);
    return out;
}

std::optional<LoginHome::Record> LoginHome::read_record(bool* unread) const {
    bool later = look("record") != 0;
    const std::optional<std::string> text = later ? std::nullopt : private_text(fd_, kRecord, 2048, later);
    if (unread != nullptr) *unread = later;
    if (!text) return std::nullopt;
    std::vector<std::string> lines;
    std::size_t at = 0;
    for (std::size_t end = text->find('\n'); end != std::string::npos; end = text->find('\n', at)) {
        lines.push_back(text->substr(at, end - at));
        at = end + 1;
    }
    if (lines.size() != 8) return std::nullopt;
    Record r;
    r.prior = lines[2] == "-" ? std::string() : lines[2];
    r.stamp = lines[3] == "-" ? std::string() : lines[3];
    r.stage = lines[4];
    r.stage_id = lines[5];
    r.confirming = lines[6] == "confirming";
    r.account = lines[7];
    const bool ok = (r.prior.empty() || stamp_ok(r.prior)) && stamp_ok(r.stamp) && stage_name_ok(r.stage) &&
                    stamp_ok(r.stage_id) && r.text(provider_) == *text;
    return ok ? std::optional<Record>(std::move(r)) : std::nullopt;
}

bool LoginHome::journalled(bool* unread) const {
    struct stat st{};
    const int told = look("journal");
    if (told != 0) errno = told;
    const bool there = told == 0 && ::fstatat(fd_, kRecord, &st, AT_SYMLINK_NOFOLLOW) == 0;
    const bool later = !there && errno != ENOENT;
    if (unread != nullptr) *unread = later;
    return there || later;
}

bool LoginHome::publish(const Record& record) {
    step("publish");
    (void)::unlinkat(fd_, kRecordNew, 0);
    const Fd f(::openat(fd_, kRecordNew, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    const std::string text = record.text(provider_);
    if (f.fd < 0) return false;
    if (::write(f.fd, text.data(), text.size()) != static_cast<ssize_t>(text.size()) || !sync_fd(f.fd) ||
        ::renameat(fd_, kRecordNew, fd_, kRecord) != 0 || !sync_fd(fd_)) {
        const int err = errno;
        (void)::unlinkat(fd_, kRecordNew, 0);
        errno = err;
        return false;
    }
    return true;
}

bool LoginHome::forget() {
    step("forget");
    if (::unlinkat(fd_, kRecord, 0) != 0 && errno != ENOENT) return false;
    return sync_fd(fd_);
}

bool LoginHome::staged(const Record& record, bool* unread) const {
    struct stat st{};
    const int told = look("stage");
    if (told != 0) errno = told;
    const bool there = told == 0 && ::fstatat(fd_, record.stage.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0;
    if (unread != nullptr) *unread = !there && !means_none(errno);
    return there && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 0777) == 0700 && identity_of(st) == record.stage_id;
}

void LoginHome::remove_stage(const std::string& name) {
    struct stat st{};
    if (!stage_name_ok(name) || ::fstatat(fd_, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode) ||
        st.st_uid != ::geteuid()) {
        return;
    }
    step("rmstage");
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path_) / name, ec);
    if (ec) trouble_ = "a sign-in's directory was not removed: " + ec.message();
}

int LoginHome::give_up(const Record& record, int status) {
    if (!forget()) return fail("the sign-in's record was not dropped", errno);
    if (staged(record)) remove_stage(record.stage);
    return status;
}

bool LoginHome::promote(const Record& record) {
    const Fd stage(::openat(fd_, record.stage.c_str(), kDirectory));
    if (stage.fd < 0) return false;
    const Fd from(open_dirs(env_, stage.fd, file_.dirs, false));
    if (from.fd < 0) return false;
    std::vector<int> steps;
    const Fd to(open_dirs(env_, home_, file_.dirs, true, &steps));
    int err = to.fd < 0 ? errno : 0;
    if (err == 0) {
        const Fd login(::openat(from.fd, file_.name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        step("promote");
        const bool ready = login.fd >= 0 && ::fchmod(login.fd, 0600) == 0 && sync_fd(login.fd);
        const int unready = errno;
        struct stat there{};
        if (::fstatat(to.fd, file_.name.c_str(), &there, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(there.st_mode)) {
            (void)move_aside(to.fd, file_.name);    // a file's name, taken by a directory
        }
        if (!ready) errno = unready;
        if (!ready ||
            ::renameat(from.fd, file_.name.c_str(), to.fd, file_.name.c_str()) != 0 || !sync_fd(to.fd)) {
            err = errno;
        }
        for (const int s : steps) {
            if (err == 0 && !sync_fd(s)) err = errno;
        }
    }
    for (const int s : steps) ::close(s);
    errno = err;
    return err == 0;
}

// `own_run`: the login is the one the person signed in with just now, and wins over whatever is there.
int LoginHome::recover(bool own_run) {
    bool unread = false;
    std::optional<Record> record = read_record(&unread);
    if (unread) return fail("the sign-in's record was not read", EAGAIN);
    if (!record) {
        if (!journalled()) {
            // The record may have gone before the disk said so (forget): the login it was for is there all the same.
            return !published_.empty() && login_stamp() == published_ ? login_status::kOk : login_status::kFailed;
        }
        // No record this code writes: nothing can be finished by it.
        if (!forget()) return fail("a sign-in's record was not dropped", errno);
        return login_status::kFailed;
    }
    if (record->account != env_.account) return give_up(*record, login_status::kFailed);
    std::string current;
    std::string now;
    if (!stamp_under(home_, current)) return fail("the account's login was not read", errno);
    if (record->confirming) {
        const bool there = staged(*record, &unread);
        if (unread) return fail("the sign-in's directory was not read", errno);
        if (!there || (!own_run && current != record->prior)) return give_up(*record, login_status::kNotKept);
        if (!stage_stamp(record->stage, now)) return fail("the new login was not read", errno);
        if (now.empty()) return give_up(*record, login_status::kNotKept);
        const Confirmed said = confirmed_ ? Confirmed::Yes : env_.confirm ? env_.confirm(path_ + "/" + record->stage) : Confirmed::Unreachable;
        if (said == Confirmed::Unreachable) return login_status::kUnconfirmed;
        if (said == Confirmed::No) return give_up(*record, login_status::kFailed);
        confirmed_ = true;
        // Asking may have renewed it; and took a while, in which the one that is there may have been.
        if (!stamp_under(home_, current)) return fail("the account's login was not read", errno);
        if (!own_run && current != record->prior) return give_up(*record, login_status::kNotKept);
        if (!stage_stamp(record->stage, now)) return fail("the new login was not read", errno);
        if (now.empty()) return give_up(*record, login_status::kNotKept);
        record->stamp = now;
        record->confirming = false;
        if (!publish(*record)) return fail("the sign-in's record was not written", errno);
        if (!published_.empty()) published_ = now;
    }
    if (current != record->stamp) {
        int accepted = login_status::kOk;
        const bool there = staged(*record, &unread);
        if (unread) return fail("the sign-in's directory was not read", errno);
        if (!there || (!own_run && current != record->prior)) return give_up(*record, login_status::kNotKept);
        if (!stage_stamp(record->stage, now, &accepted)) return fail("the new login was not read", errno);
        if (now != record->stamp) return give_up(*record, login_status::kNotKept);
        if (accepted != login_status::kOk) return give_up(*record, accepted);
        if (!promote(*record)) {
            const int err = errno;
            if (passes(err)) return fail("the new login was not moved into place", err);
            (void)fail("the new login was not moved into place", err);
            return give_up(*record, login_status::kNotKept);
        }
        if (!stamp_under(home_, now)) return fail("the login in place was not read", errno);
        if (now != record->stamp) return give_up(*record, login_status::kNotKept);
    }
    if (!forget()) return fail("the sign-in's record was not dropped", errno);
    if (staged(*record)) remove_stage(record->stage);
    return login_status::kOk;
}

bool LoginHome::sweep() {
    bool unread = false;
    const auto record = read_record(&unread);
    if (unread) {
        errno = EAGAIN;
        return false;
    }
    std::vector<std::string> names;
    const int at = ::openat(fd_, ".", kDirectory);
    if (at < 0) return false;
    DIR* dir = ::fdopendir(at);
    if (dir == nullptr) {
        ::close(at);
        errno = ENOMEM;
        return false;
    }
    while (const dirent* e = ::readdir(dir)) {
        if (stage_name_ok(e->d_name) && (!record || record->stage != e->d_name)) names.emplace_back(e->d_name);
    }
    ::closedir(dir);
    std::sort(names.begin(), names.end());
    for (const std::string& n : names) remove_stage(n);
    return true;
}

int LoginHome::settle() {
    int out = recover(false);
    if (out == login_status::kUnconfirmed) {
        if (const auto record = read_record()) out = give_up(*record, login_status::kFailed);
    }
    bool unread = false;
    if (out == kAgain || journalled(&unread)) return out == login_status::kOk && !unread ? login_status::kNotKept : out;
    if (!sweep()) return fail("the account's home was not read", errno);
    return out == login_status::kOk ? out : login_status::kFailed;
}

std::string LoginHome::make_stage(std::string* why) {
    const auto refuse = [&](const char* what) {
        if (why != nullptr) *why = std::string(what) + ": " + std::strerror(errno);
        return std::string();
    };
    if (!stamp_under(home_, prior_)) return refuse("the account's login was not read");
    step("stage");
    // Short: a socket the vendor makes in its temporary directory, inside it, has 103 bytes for its whole path on macOS.
    const std::string name = std::string(kStagePrefix) + random_hex(4);
    if (::mkdirat(fd_, name.c_str(), 0700) != 0) return refuse("a directory for the sign-in was not made");
    stage_name_ = name;
    stage_path_ = path_ + "/" + name;
    return stage_path_;
}

int LoginHome::commit() {
    if (stage_name_.empty()) return login_status::kFailed;
    if (published_.empty()) {
        std::string stamp;
        int accepted = login_status::kOk;
        if (!stage_stamp(stage_name_, stamp, &accepted)) return fail("the new login was not read", errno);
        if (stamp.empty()) return login_status::kNotKept;
        // Before there is a record: the run that finishes a killed one's (a server's start) knows of no such rule.
        if (accepted != login_status::kOk) return accepted;
        // What is there now, for the run after this one, should this one be killed before the move.
        if (!stamp_under(home_, prior_)) return fail("the account's login was not read", errno);
        struct stat st{};
        if (::fstatat(fd_, stage_name_.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return fail("the sign-in's directory", errno);
        // A record there now is another's: settle() left none, and the lock is held.
        bool unread = false;
        if (journalled(&unread)) {
            return unread ? fail("the sign-in's record was not read", errno) : login_status::kNotKept;
        }
        const Record record{prior_, stamp, stage_name_, identity_of(st), env_.account, static_cast<bool>(env_.confirm)};
        if (!publish(record)) return fail("the sign-in's record was not written", errno);
        published_ = stamp;
        confirmed_ = false;     // the vendor's word was on what an earlier run left, not on this login
    }
    return recover(true);
}

}  // namespace nexus::app::signin
