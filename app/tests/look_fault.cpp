// A look that fails once, for a program under test (engine_import_looks_test.py), put before the system's own by LD_PRELOAD.
//
//   LOOKS_UNDER  the directory whose looks count: what a name is (stat, lstat, fstatat), opening one, and each entry of a listing
//   LOOKS_FAIL   which of them fails with EIO, from 1; 0: none
//   LOOKS_LOG    a file: which one failed, and how many there were
//
// Linux only. It keeps no state but the count.
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::atomic<long> looks{0};

template <class F>
F real(const char* name) {
    return reinterpret_cast<F>(::dlsym(RTLD_NEXT, name));
}

void note(const char* what, const char* path, long n) {
    const char* const log = std::getenv("LOOKS_LOG");
    if (log == nullptr) return;
    static const auto open_it = real<int (*)(const char*, int, ...)>("open");
    const int fd = open_it(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return;
    char line[PATH_MAX + 64];
    const int size = std::snprintf(line, sizeof line, "%s %ld %s\n", what, n, path);
    if (size > 0 && ::write(fd, line, static_cast<std::size_t>(size)) < 0) std::abort();
    ::close(fd);
}

// Whether this look, of `path` from the directory `at`, is the one that fails.
bool fails(const char* what, int at, const char* path) {
    static const char* const under = std::getenv("LOOKS_UNDER");
    static const long which = std::getenv("LOOKS_FAIL") != nullptr ? std::atol(std::getenv("LOOKS_FAIL")) : 0;
    if (under == nullptr) return false;
    char full[2 * PATH_MAX] = {};
    if (path[0] != '/') {
        char link[64];
        if (at == AT_FDCWD) std::snprintf(link, sizeof link, "/proc/self/cwd");
        else std::snprintf(link, sizeof link, "/proc/self/fd/%d", at);
        const ssize_t n = ::readlink(link, full, PATH_MAX - 1);
        if (n <= 0) return false;
        full[n] = '/';
        full[n + 1] = '\0';
    }
    std::strncat(full, path, PATH_MAX - 1);
    if (std::strncmp(full, under, std::strlen(under)) != 0) return false;
    const long n = ++looks;
    if (n != which) return false;
    note(what, full, n);
    errno = EIO;
    return true;
}

struct AtEnd {
    ~AtEnd() { note("looks", "", looks.load()); }
} at_end;

}  // namespace

extern "C" {

int stat(const char* path, struct stat* st) noexcept {
    static const auto go = real<int (*)(const char*, struct stat*)>("stat");
    return fails("stat", AT_FDCWD, path) ? -1 : go(path, st);
}
int lstat(const char* path, struct stat* st) noexcept {
    static const auto go = real<int (*)(const char*, struct stat*)>("lstat");
    return fails("lstat", AT_FDCWD, path) ? -1 : go(path, st);
}
int fstatat(int at, const char* path, struct stat* st, int flags) noexcept {
    static const auto go = real<int (*)(int, const char*, struct stat*, int)>("fstatat");
    return fails("fstatat", at, path) ? -1 : go(at, path, st, flags);
}
int open(const char* path, int flags, ...) {
    static const auto go = real<int (*)(const char*, int, ...)>("open");
    va_list more;
    va_start(more, flags);
    const int mode = (flags & O_CREAT) != 0 ? va_arg(more, int) : 0;
    va_end(more);
    return fails("open", AT_FDCWD, path) ? -1 : go(path, flags, mode);
}
int openat(int at, const char* path, int flags, ...) {
    static const auto go = real<int (*)(int, const char*, int, ...)>("openat");
    va_list more;
    va_start(more, flags);
    const int mode = (flags & O_CREAT) != 0 ? va_arg(more, int) : 0;
    va_end(more);
    return fails("openat", at, path) ? -1 : go(at, path, flags, mode);
}
// The same under the names a program built for large files calls them by.
int stat64(const char* path, struct stat64* st) noexcept {
    static const auto go = real<int (*)(const char*, struct stat64*)>("stat64");
    return fails("stat", AT_FDCWD, path) ? -1 : go(path, st);
}
int lstat64(const char* path, struct stat64* st) noexcept {
    static const auto go = real<int (*)(const char*, struct stat64*)>("lstat64");
    return fails("lstat", AT_FDCWD, path) ? -1 : go(path, st);
}
int fstatat64(int at, const char* path, struct stat64* st, int flags) noexcept {
    static const auto go = real<int (*)(int, const char*, struct stat64*, int)>("fstatat64");
    return fails("fstatat", at, path) ? -1 : go(at, path, st, flags);
}
int open64(const char* path, int flags, ...) {
    static const auto go = real<int (*)(const char*, int, ...)>("open64");
    va_list more;
    va_start(more, flags);
    const int mode = (flags & O_CREAT) != 0 ? va_arg(more, int) : 0;
    va_end(more);
    return fails("open", AT_FDCWD, path) ? -1 : go(path, flags, mode);
}
int openat64(int at, const char* path, int flags, ...) {
    static const auto go = real<int (*)(int, const char*, int, ...)>("openat64");
    va_list more;
    va_start(more, flags);
    const int mode = (flags & O_CREAT) != 0 ? va_arg(more, int) : 0;
    va_end(more);
    return fails("openat", at, path) ? -1 : go(at, path, flags, mode);
}
struct dirent64* readdir64(DIR* dir) {
    static const auto go = real<struct dirent64* (*)(DIR*)>("readdir64");
    return fails("readdir", ::dirfd(dir), "") ? nullptr : go(dir);
}
struct dirent* readdir(DIR* dir) {
    static const auto go = real<struct dirent* (*)(DIR*)>("readdir");
    return fails("readdir", ::dirfd(dir), "") ? nullptr : go(dir);
}
}
