// nexus application, layer A7: file I/O confined beneath a held workspace root (see confined_io.h).
#include "app/broker/confined_io.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__) && defined(__has_include)
#if __has_include(<linux/openat2.h>) && __has_include(<sys/syscall.h>)
#include <linux/openat2.h>
#include <sys/syscall.h>
#if defined(SYS_openat2)
#define NEXUS_HAVE_OPENAT2 1
#endif
#endif
#endif
#endif

namespace nexus::app::broker {

namespace {

std::atomic<bool> g_confined_io_force_walk{false};

// Splits rel into its components; refuses an absolute, empty, '.', '..' or empty-component path.
bool split_rel(const std::string& rel, std::vector<std::string>& parts) {
    parts.clear();
    if (rel.empty() || rel.front() == '/' || rel.front() == '\\') return false;
    std::size_t pos = 0;
    while (pos <= rel.size()) {
        const std::size_t sep = rel.find('/', pos);
        const std::string part = rel.substr(pos, sep == std::string::npos ? std::string::npos : sep - pos);
        if (part.empty() || part == "." || part == ".." || part.find('\\') != std::string::npos ||
            part.find('\0') != std::string::npos) {
            return false;
        }
#if defined(_WIN32)
        if (part.find(':') != std::string::npos) return false;  // no alternate data streams or drive letters
#endif
        parts.push_back(part);
        if (sep == std::string::npos) break;
        pos = sep + 1;
    }
    return !parts.empty();
}

#if !defined(_WIN32)

struct Fd {
    int fd = -1;
    Fd() = default;
    explicit Fd(int f) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
};

bool copy_fd_all(int src_fd, int dst_fd) {
    char buf[16384];
    for (;;) {
        const ssize_t n = ::read(src_fd, buf, sizeof(buf));
        if (n == 0) return true;
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        ssize_t off = 0;
        while (off < n) {
            const ssize_t w = ::write(dst_fd, buf + off, static_cast<std::size_t>(n - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            off += w;
        }
    }
}

// The walk: every directory below the root by openat(O_DIRECTORY | O_NOFOLLOW), the file by openat(O_NOFOLLOW).
int walk_open_beneath(int root_fd, const std::vector<std::string>& parts, int flags, mode_t mode) {
    int cur = root_fd;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        const int next = ::openat(cur, parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int saved = errno;
        if (cur != root_fd) ::close(cur);
        if (next < 0) {
            errno = saved;
            return -1;
        }
        cur = next;
    }
    const int fd = ::openat(cur, parts.back().c_str(), flags | O_NOFOLLOW | O_CLOEXEC, mode);
    const int saved = errno;
    if (cur != root_fd) ::close(cur);
    errno = saved;
    return fd;
}

int open_beneath(int root_fd, const std::string& rel, const std::vector<std::string>& parts, int flags, mode_t mode) {
#if defined(NEXUS_HAVE_OPENAT2)
    if (!g_confined_io_force_walk.load()) {
        struct open_how how {};
        how.flags = static_cast<std::uint64_t>(flags | O_NOFOLLOW | O_CLOEXEC);
        how.mode = (flags & O_CREAT) != 0 ? static_cast<std::uint64_t>(mode) : 0u;
        how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
        const long r = ::syscall(SYS_openat2, root_fd, rel.c_str(), &how, sizeof(how));
        if (r >= 0) return static_cast<int>(r);
        // Only "openat2 is not available here" falls through to the walk; a refusal on the path stays a refusal.
        if (errno != ENOSYS && errno != EPERM && errno != E2BIG) return -1;
    }
#else
    (void)rel;
#endif
    return walk_open_beneath(root_fd, parts, flags, mode);
}

int open_root(const std::string& root) {
    return ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

#else  // _WIN32

std::wstring u8_to_w(const std::string& u8) {
    if (u8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), static_cast<int>(u8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), static_cast<int>(u8.size()), w.data(), n);
    return w;
}

struct HeldHandles {
    std::vector<HANDLE> hs;
    HeldHandles() = default;
    HeldHandles(const HeldHandles&) = delete;
    HeldHandles& operator=(const HeldHandles&) = delete;
    ~HeldHandles() {
        for (HANDLE h : hs) CloseHandle(h);
    }
};

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

bool win_copy_handle_all(HANDLE src, HANDLE dst) {
    char buf[16384];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(src, buf, static_cast<DWORD>(sizeof(buf)), &n, nullptr)) return false;
        if (n == 0) return true;
        DWORD off = 0;
        while (off < n) {
            DWORD w = 0;
            if (!WriteFile(dst, buf + off, n - off, &w, nullptr) || w == 0) return false;
            off += w;
        }
    }
}

// A directory opened as itself (never through a reparse point) and held without FILE_SHARE_DELETE, so nobody can
// rename, delete or replace it while the handle is open.
bool pin_plain_dir(const std::wstring& path, HeldHandles& held) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    held.hs.push_back(h);
    BY_HANDLE_FILE_INFORMATION fi{};
    if (!GetFileInformationByHandle(h, &fi)) return false;
    return (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

// Pins root and every directory below it on the way to the file, then opens the file as itself.
HANDLE win_open_beneath(const std::string& root, const std::vector<std::string>& parts, DWORD access,
                        DWORD disposition, HeldHandles& held) {
    std::string cur = root;
    for (char& c : cur) if (c == '/') c = '\\';
    while (cur.size() > 3 && cur.back() == '\\') cur.pop_back();
    if (!pin_plain_dir(u8_to_w(cur), held)) return INVALID_HANDLE_VALUE;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        cur += "\\" + parts[i];
        if (!pin_plain_dir(u8_to_w(cur), held)) return INVALID_HANDLE_VALUE;
    }
    cur += "\\" + parts.back();
    return CreateFileW(u8_to_w(cur).c_str(), access, FILE_SHARE_READ, nullptr, disposition,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}

bool win_plain_single_file(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION fi{};
    if (!GetFileInformationByHandle(h, &fi)) return false;
    if ((fi.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) return false;
    if (GetFileType(h) != FILE_TYPE_DISK) return false;
    return fi.nNumberOfLinks == 1;
}

#endif

}  // namespace

void confined_io_force_walk_for_tests(bool on) { g_confined_io_force_walk.store(on); }

#if !defined(_WIN32)

bool confined_stage_copy_to(const std::string& root, const std::string& rel, const std::string& staged_path,
                            std::string& why) {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "SSH REFUSED: copy_to source is not a plain path below its workspace root";
        return false;
    }
    Fd root_fd(open_root(root));
    if (root_fd.fd < 0) {
        why = "SSH REFUSED: copy_to workspace root cannot be opened";
        return false;
    }
    Fd sfd(open_beneath(root_fd.fd, rel, parts, O_RDONLY | O_NONBLOCK, 0));
    if (sfd.fd < 0) {
        why = "SSH REFUSED: copy_to source cannot be reached below its workspace root without following a symlink";
        return false;
    }
    struct stat st {};
    if (::fstat(sfd.fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        why = "SSH REFUSED: copy_to source must be a regular file";
        return false;
    }
    if (st.st_nlink != 1) {
        why = "SSH REFUSED: copy_to source has more than one hard link";
        return false;
    }
    const int fl = ::fcntl(sfd.fd, F_GETFL);
    if (fl >= 0) (void)::fcntl(sfd.fd, F_SETFL, fl & ~O_NONBLOCK);
    Fd dfd(::open(staged_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (dfd.fd < 0) {
        why = "SSH REFUSED: failed to open private scp staging file";
        return false;
    }
    if (!copy_fd_all(sfd.fd, dfd.fd)) {
        why = "SSH REFUSED: failed copying source into private scp staging file";
        return false;
    }
    return true;
}

bool confined_commit_copy_from(const std::string& staged_path, const std::string& root, const std::string& rel,
                               std::string& why) {
    Fd sfd(::open(staged_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat sst {};
    if (sfd.fd < 0 || ::fstat(sfd.fd, &sst) != 0 || !S_ISREG(sst.st_mode)) {
        why = "SSH REFUSED: copy_from staged payload missing or unreadable";
        return false;
    }
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "SSH REFUSED: copy_from destination is not a plain path below its workspace root";
        return false;
    }
    Fd root_fd(open_root(root));
    if (root_fd.fd < 0) {
        why = "SSH REFUSED: copy_from workspace root cannot be opened";
        return false;
    }
    // No O_TRUNC here: the file is checked first, then truncated, so a refused file is left as it was.
    Fd dfd(open_beneath(root_fd.fd, rel, parts, O_WRONLY | O_CREAT | O_NONBLOCK, 0600));
    if (dfd.fd < 0) {
        why = "SSH REFUSED: copy_from destination cannot be reached below its workspace root without following a "
              "symlink";
        return false;
    }
    struct stat dst {};
    if (::fstat(dfd.fd, &dst) != 0 || !S_ISREG(dst.st_mode)) {
        why = "SSH REFUSED: copy_from destination must be a regular file";
        return false;
    }
    if (dst.st_nlink != 1) {
        why = "SSH REFUSED: copy_from destination has more than one hard link";
        return false;
    }
    const int fl = ::fcntl(dfd.fd, F_GETFL);
    if (fl >= 0) (void)::fcntl(dfd.fd, F_SETFL, fl & ~O_NONBLOCK);
    if (::ftruncate(dfd.fd, 0) != 0 || !copy_fd_all(sfd.fd, dfd.fd)) {
        why = "SSH REFUSED: failed writing staged copy_from payload into destination";
        return false;
    }
    return true;
}

#else  // _WIN32

bool confined_stage_copy_to(const std::string& root, const std::string& rel, const std::string& staged_path,
                            std::string& why) {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "SSH REFUSED: copy_to source is not a plain path below its workspace root";
        return false;
    }
    HeldHandles held;
    Handle sh(win_open_beneath(root, parts, GENERIC_READ, OPEN_EXISTING, held));
    if (sh.h == INVALID_HANDLE_VALUE) {
        why = "SSH REFUSED: copy_to source cannot be reached below its workspace root without a reparse point";
        return false;
    }
    if (!win_plain_single_file(sh.h)) {
        why = "SSH REFUSED: copy_to source must be a regular file with one link and no reparse point";
        return false;
    }
    Handle dh(CreateFileW(u8_to_w(staged_path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (dh.h == INVALID_HANDLE_VALUE) {
        why = "SSH REFUSED: failed to open private scp staging file";
        return false;
    }
    if (!win_copy_handle_all(sh.h, dh.h)) {
        why = "SSH REFUSED: failed copying source into private scp staging file";
        return false;
    }
    return true;
}

bool confined_commit_copy_from(const std::string& staged_path, const std::string& root, const std::string& rel,
                               std::string& why) {
    Handle sh(CreateFileW(u8_to_w(staged_path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (sh.h == INVALID_HANDLE_VALUE) {
        why = "SSH REFUSED: copy_from staged payload missing or unreadable";
        return false;
    }
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "SSH REFUSED: copy_from destination is not a plain path below its workspace root";
        return false;
    }
    HeldHandles held;
    Handle dh(win_open_beneath(root, parts, GENERIC_WRITE, OPEN_ALWAYS, held));
    if (dh.h == INVALID_HANDLE_VALUE) {
        why = "SSH REFUSED: copy_from destination cannot be reached below its workspace root without a reparse "
              "point";
        return false;
    }
    if (!win_plain_single_file(dh.h)) {
        why = "SSH REFUSED: copy_from destination must be a regular file with one link and no reparse point";
        return false;
    }
    if (!SetEndOfFile(dh.h) || !win_copy_handle_all(sh.h, dh.h)) {
        why = "SSH REFUSED: failed writing staged copy_from payload into destination";
        return false;
    }
    return true;
}

#endif

}  // namespace nexus::app::broker
