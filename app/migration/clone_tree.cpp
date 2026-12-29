#include "clone_tree.h"

#if !defined(_WIN32)
#include <array>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/clonefile.h>
#endif
#endif

namespace nexus::app::migration {

#if defined(_WIN32)
Status clone_entry(int, const std::string&, int, const std::string&, const std::string&) {
    return Status::Refused("import: not built for Windows");
}
Status sync_disk(int) { return Status::Refused("import: not built for Windows"); }
#else

namespace {

struct Closed {
    int fd = -1;
    ~Closed() {
        if (fd >= 0) ::close(fd);
    }
};

Status failed(const char* did, const std::string& what) {
    return Status::IoError(std::string("import: ") + did + " " + what + ": " + std::strerror(errno));
}

Status copy_file(int from_dir, const std::string& name, int to_dir, const std::string& to_name, const struct stat& st,
                 const std::string& what) {
    const Closed in{::openat(from_dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    if (in.fd < 0) return failed("open", what);
    const Closed out{::openat(to_dir, to_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
    if (out.fd < 0) return failed("make", what);
    std::array<char, 1 << 16> piece;
    for (;;) {
        const ssize_t n = ::read(in.fd, piece.data(), piece.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return failed("read", what);
        if (n == 0) break;
        for (ssize_t at = 0; at < n;) {
            const ssize_t w = ::write(out.fd, piece.data() + at, static_cast<std::size_t>(n - at));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) return failed("write", what);
            at += w;
        }
    }
#if defined(__APPLE__)
    const struct timespec times[2] = {st.st_atimespec, st.st_mtimespec};
#else
    const struct timespec times[2] = {st.st_atim, st.st_mtim};
#endif
    if (::fchmod(out.fd, st.st_mode & 0777) != 0 || ::futimens(out.fd, times) != 0) return failed("set the times of", what);
    return Status::Ok();
}

Status copy_dir(int from_dir, const std::string& name, int to_dir, const std::string& to_name, const struct stat& st,
                const std::string& what);

Status copy_one(int from_dir, const std::string& name, int to_dir, const std::string& to_name, const std::string& what, bool top) {
    struct stat st{};
    if (::fstatat(from_dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return failed("lstat", what);
    if (S_ISREG(st.st_mode)) return copy_file(from_dir, name, to_dir, to_name, st, what);
    if (S_ISDIR(st.st_mode)) return copy_dir(from_dir, name, to_dir, to_name, st, what);
    if (top) return Status::Refused("import: " + what + " is no file and no directory of its own");
    if (S_ISLNK(st.st_mode)) {
        std::array<char, 4096> target;
        const ssize_t n = ::readlinkat(from_dir, name.c_str(), target.data(), target.size() - 1);
        if (n < 0) return failed("readlink", what);
        target[static_cast<std::size_t>(n)] = '\0';
        if (::symlinkat(target.data(), to_dir, to_name.c_str()) != 0) return failed("link", what);
    }
    return Status::Ok();
}

Status copy_dir(int from_dir, const std::string& name, int to_dir, const std::string& to_name, const struct stat& st,
                const std::string& what) {
    const Closed in{::openat(from_dir, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (in.fd < 0) return failed("open", what);
    if (::mkdirat(to_dir, to_name.c_str(), 0700) != 0) return failed("mkdir", what);
    const Closed out{::openat(to_dir, to_name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (out.fd < 0) return failed("open the new", what);
    const int listed = ::fcntl(in.fd, F_DUPFD_CLOEXEC, 0);
    DIR* const dir = listed < 0 ? nullptr : ::fdopendir(listed);
    if (dir == nullptr) {
        const Status st_open = failed("list", what);
        if (listed >= 0) ::close(listed);
        return st_open;
    }
    Status done = Status::Ok();
    for (;;) {
        errno = 0;
        const struct dirent* const e = ::readdir(dir);
        if (e == nullptr) {
            if (errno != 0) done = failed("list", what);
            break;
        }
        const std::string sub = e->d_name;
        if (sub == "." || sub == "..") continue;
        done = copy_one(in.fd, sub, out.fd, sub, what + "/" + sub, false);
        if (!done.ok()) break;
    }
    ::closedir(dir);
    if (!done.ok()) return done;
#if defined(__APPLE__)
    const struct timespec times[2] = {st.st_atimespec, st.st_mtimespec};
#else
    const struct timespec times[2] = {st.st_atim, st.st_mtim};
#endif
    if (::fchmod(out.fd, st.st_mode & 0777) != 0 || ::futimens(out.fd, times) != 0) return failed("set the times of", what);
    return Status::Ok();
}

}  // namespace

Status clone_entry(int from_dir, const std::string& name, int to_dir, const std::string& to_name, const std::string& what) {
#if defined(__APPLE__)
    struct stat st{};
    if (::fstatat(from_dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return failed("lstat", what);
    if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) {
        return Status::Refused("import: " + what + " is no file and no directory of its own");
    }
    if (::clonefileat(from_dir, name.c_str(), to_dir, to_name.c_str(), CLONE_NOFOLLOW) == 0) return Status::Ok();
    // Another disk, or one that cannot clone. Anything else (a full disk, a name that is there) is a fault of the copy too.
    if (errno != EXDEV && errno != ENOTSUP) return failed("clone", what);
#endif
    return copy_one(from_dir, name, to_dir, to_name, what, true);
}

Status sync_disk(int fd) {
#if defined(__APPLE__)
    if (::fcntl(fd, F_FULLFSYNC) == 0) return Status::Ok();
    if (::fsync(fd) == 0) return Status::Ok();
#elif defined(__linux__)
    if (::syncfs(fd) == 0) return Status::Ok();
#else
    ::sync();
    return Status::Ok();
#endif
    return failed("sync", "the disk");
}

#endif

}  // namespace nexus::app::migration
