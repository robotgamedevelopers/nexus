// nexus application, layer A7: file I/O confined beneath a held workspace root (see confined_io.h).
#include "app/broker/confined_io.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "core/crypto/pq_sign.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cwctype>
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

bool cancelled(const std::atomic<bool>* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_acquire);
}

// Copies at most `most` bytes: false when `cancel` is set before they are all written.
bool copy_fd_all(int src_fd, int dst_fd, std::uint64_t most, const std::atomic<bool>* cancel) {
    char buf[65536];
    for (std::uint64_t left = most;;) {
        if (cancelled(cancel)) return false;
        if (left == 0) return true;
        const ssize_t n = ::read(src_fd, buf, static_cast<std::size_t>(std::min<std::uint64_t>(sizeof(buf), left)));
        if (n == 0) return true;
        if (n > 0) left -= static_cast<std::uint64_t>(n);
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

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& o) noexcept : h(o.h) { o.h = INVALID_HANDLE_VALUE; }
    Handle& operator=(Handle&& o) noexcept {
        if (this != &o) {
            if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
            h = o.h;
            o.h = INVALID_HANDLE_VALUE;
        }
        return *this;
    }
    ~Handle() {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
    }
    bool ok() const { return h != INVALID_HANDLE_VALUE && h != nullptr; }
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

// NtCreateFile, from ntdll (always loaded), so a name is opened relative to its parent's handle: the lookup happens
// in that directory object, whatever its path has become, and no path string is walked again.
struct NtUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};
struct NtObjectAttributes {
    ULONG Length;
    HANDLE RootDirectory;
    NtUnicodeString* ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
};
struct NtIoStatusBlock {
    union {
        LONG Status;
        PVOID Pointer;
    };
    ULONG_PTR Information;
};
using NtCreateFileFn = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, NtObjectAttributes*, NtIoStatusBlock*, PLARGE_INTEGER,
                                    ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);

constexpr ULONG kObjCaseInsensitive = 0x00000040UL;
constexpr ULONG kObjDontReparse = 0x00001000UL;  // Windows 10 1709+: fail on any reparse point met on the way
constexpr ULONG kFileOpen = 1UL;
constexpr ULONG kFileOpenIf = 3UL;
constexpr ULONG kFileCreate = 2UL;
constexpr ULONG kFileDirectoryFile = 0x00000001UL;
constexpr ULONG kFileSynchronousIoNonalert = 0x00000020UL;
constexpr ULONG kFileNonDirectoryFile = 0x00000040UL;
constexpr ULONG kFileOpenForBackupIntent = 0x00004000UL;
constexpr ULONG kFileOpenReparsePoint = 0x00200000UL;  // open a reparse point itself, never follow it
constexpr LONG kStatusInvalidParameter = static_cast<LONG>(0xC000000DUL);

NtCreateFileFn nt_create_file() {
    static const NtCreateFileFn fn = []() -> NtCreateFileFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll == nullptr) return nullptr;
        return reinterpret_cast<NtCreateFileFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtCreateFile")));
    }();
    return fn;
}

// Opens one name relative to parent, never following a reparse point. A name that is a reparse point is opened as
// itself and then refused by the attribute checks of the callers.
Handle nt_open_at(HANDLE parent, const std::wstring& name, ACCESS_MASK access, ULONG share, ULONG disposition,
                  ULONG options) {
    const NtCreateFileFn fn = nt_create_file();
    if (fn == nullptr || name.empty() || name.size() > 32767u) return Handle{};
    std::wstring buf = name;
    NtUnicodeString us{static_cast<USHORT>(buf.size() * sizeof(wchar_t)), static_cast<USHORT>(buf.size() * sizeof(wchar_t)),
                       buf.data()};
    for (const ULONG extra : {kObjDontReparse, 0UL}) {
        NtObjectAttributes oa{sizeof(NtObjectAttributes), parent, &us, kObjCaseInsensitive | extra, nullptr, nullptr};
        NtIoStatusBlock io{};
        HANDLE out = nullptr;
        const LONG st = fn(&out, access | SYNCHRONIZE, &oa, &io, nullptr, FILE_ATTRIBUTE_NORMAL, share, disposition,
                           options | kFileOpenReparsePoint | kFileSynchronousIoNonalert, nullptr, 0);
        if (st >= 0) return Handle{out};
        // Only an OS too old for OBJ_DONT_REPARSE retries without it; FILE_OPEN_REPARSE_POINT still holds the name.
        if (!(extra != 0 && st == kStatusInvalidParameter)) return Handle{};
    }
    return Handle{};
}

bool win_is_plain_dir(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION fi{};
    if (!GetFileInformationByHandle(h, &fi)) return false;
    return (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool win_plain_single_file(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION fi{};
    if (!GetFileInformationByHandle(h, &fi)) return false;
    if ((fi.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) return false;
    if (GetFileType(h) != FILE_TYPE_DISK) return false;
    return fi.nNumberOfLinks == 1;
}

std::wstring win_final_path_lower(HANDLE h) {
    std::wstring buf(32768, L'\0');
    const DWORD len = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED);
    if (len == 0 || len >= buf.size()) return {};
    buf.resize(len);
    for (wchar_t& c : buf) {
        if (c == L'/') c = L'\\';
        c = static_cast<wchar_t>(towlower(c));
    }
    while (buf.size() > 1 && buf.back() == L'\\') buf.pop_back();
    return buf;
}

// The root is opened by path (its ancestors are the server's), as itself, and must be a plain directory. Each name
// below it is opened relative to the handle before it (nt_open_at), every one as itself and refused if a reparse
// point, and every directory is held without FILE_SHARE_DELETE until the copy is done. Last, the file's final path
// must still lie under the root's final path: a check that holds even if a step above was somehow redirected.
Handle win_open_beneath(const std::string& root, const std::vector<std::string>& parts, ACCESS_MASK access,
                        ULONG disposition, std::vector<Handle>& held) {
    std::string r = root;
    for (char& c : r) if (c == '/') c = '\\';
    while (r.size() > 3 && r.back() == '\\') r.pop_back();
    Handle root_h(CreateFileW(u8_to_w(r).c_str(), FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!root_h.ok() || !win_is_plain_dir(root_h.h)) return Handle{};
    const std::wstring root_final = win_final_path_lower(root_h.h);
    if (root_final.empty()) return Handle{};
    HANDLE cur = root_h.h;
    held.push_back(std::move(root_h));
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        Handle d = nt_open_at(cur, u8_to_w(parts[i]), FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, kFileOpen,
                              kFileDirectoryFile | kFileOpenForBackupIntent);
        if (!d.ok() || !win_is_plain_dir(d.h)) return Handle{};
        cur = d.h;
        held.push_back(std::move(d));
    }
    Handle f = nt_open_at(cur, u8_to_w(parts.back()), access | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, disposition,
                          kFileNonDirectoryFile);
    if (!f.ok()) return Handle{};
    const std::wstring file_final = win_final_path_lower(f.h);
    if (file_final.size() <= root_final.size() + 1 || file_final.compare(0, root_final.size(), root_final) != 0 ||
        file_final[root_final.size()] != L'\\') {
        return Handle{};
    }
    return f;
}

#endif

}  // namespace

void confined_io_force_walk_for_tests(bool on) { g_confined_io_force_walk.store(on); }

#if !defined(_WIN32)

bool confined_stage_copy_to(const std::string& root, const std::string& rel, const std::string& staged_path,
                            std::string& why, const std::atomic<bool>* cancel, bool keep_mode, std::uint64_t most,
                            bool* too_large) {
    if (too_large != nullptr) *too_large = false;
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
    if (static_cast<std::uint64_t>(st.st_size) > most) {
        if (too_large != nullptr) *too_large = true;
        why = "SSH REFUSED: copy_to source is too large";
        return false;
    }
    const int fl = ::fcntl(sfd.fd, F_GETFL);
    if (fl >= 0) (void)::fcntl(sfd.fd, F_SETFL, fl & ~O_NONBLOCK);
    Fd dfd(::open(staged_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (dfd.fd < 0) {
        why = "SSH REFUSED: failed to open private scp staging file";
        return false;
    }
    if (!copy_fd_all(sfd.fd, dfd.fd, static_cast<std::uint64_t>(st.st_size), cancel)) {
        why = "SSH REFUSED: failed copying source into private scp staging file";
        return false;
    }
    if (keep_mode && ::fchmod(dfd.fd, st.st_mode & 0777) != 0) {
        why = "SSH REFUSED: failed to give the staged file its mode";
        return false;
    }
    return true;
}

bool confined_commit_copy_from(const std::string& staged_path, const std::string& root, const std::string& rel,
                               std::string& why, const std::atomic<bool>* cancel) {
    if (cancelled(cancel)) {
        why = "SSH REFUSED: the call was cancelled before the copy";
        return false;
    }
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
    if (::ftruncate(dfd.fd, 0) != 0 ||
        !copy_fd_all(sfd.fd, dfd.fd, static_cast<std::uint64_t>(sst.st_size), cancel)) {
        why = "SSH REFUSED: failed writing staged copy_from payload into destination";
        return false;
    }
    return true;
}

namespace {

// The directory the file at `parts` below `root_fd` is in, opened anew.
int open_parent(int root_fd, const std::vector<std::string>& parts) {
    std::string parent;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) parent += (parent.empty() ? "" : "/") + parts[i];
    if (parent.empty()) return ::fcntl(root_fd, F_DUPFD_CLOEXEC, 0);
    return open_beneath(root_fd, parent, std::vector<std::string>(parts.begin(), parts.end() - 1),
                        O_RDONLY | O_DIRECTORY, 0);
}

// Removes the file this process made at rel (O_EXCL), by its name beneath the same directory.
void unlink_made(int root_fd, const std::vector<std::string>& parts) {
    const Fd dir(open_parent(root_fd, parts));
    if (dir.fd >= 0) (void)::unlinkat(dir.fd, parts.back().c_str(), 0);
}

}  // namespace

bool confined_sync_parent(const std::string& root, const std::string& rel) {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) return false;
    const Fd root_fd(open_root(root));
    if (root_fd.fd < 0) return false;
    const Fd dir(open_parent(root_fd.fd, parts));
    return dir.fd >= 0 && ::fsync(dir.fd) == 0;
}

// Two descriptors are open while the bytes go (the file's and its copy's): each root is closed once its file is.
bool confined_copy_new(const std::string& from_root, const std::string& from_rel, std::uint64_t max_bytes,
                       const std::string& to_root, const std::string& to_rel, const std::string& want_sha256,
                       const std::atomic<bool>& cancel, ConfinedCopy& out) {
    const auto open_in = [](const std::string& root, const std::string& rel, const std::vector<std::string>& parts,
                            int flags, bool& no_root, int& why_not) {
        const Fd root_fd(open_root(root));
        no_root = root_fd.fd < 0;
        const int fd = no_root ? -1 : open_beneath(root_fd.fd, rel, parts, flags, 0600);
        why_not = errno;  // before the root's close
        return fd;
    };
    out = ConfinedCopy{};
    out.from_source = true;
    bool no_root = false;
    int err = 0;
    std::vector<std::string> from, to;
    if (!split_rel(from_rel, from)) return out.why = "not a plain path", false;
    Fd sfd(open_in(from_root, from_rel, from, O_RDONLY | O_NONBLOCK, no_root, err));
    if (sfd.fd < 0) {
        out.why = no_root ? "its directory cannot be opened" :
                  err == ENOENT ? "no such file" :
                  (err == ELOOP || err == ENOTDIR || err == EMLINK || err == EXDEV) ?
                      "goes through a symbolic link" : "cannot be read";
        return false;
    }
    struct stat st {};
    if (::fstat(sfd.fd, &st) != 0 || !S_ISREG(st.st_mode)) return out.why = "is not a regular file", false;
    if (st.st_nlink != 1) return out.why = "has other hard links", false;
    if (static_cast<std::uint64_t>(st.st_size) > max_bytes) {
        out.too_large = true;
        out.size = static_cast<std::uint64_t>(st.st_size);
        return out.why = "is over the limit", false;
    }
    const int fl = ::fcntl(sfd.fd, F_GETFL);
    if (fl >= 0) (void)::fcntl(sfd.fd, F_SETFL, fl & ~O_NONBLOCK);
    out.from_source = false;
    if (!split_rel(to_rel, to)) return out.why = "not a plain path", false;
    Fd dfd(open_in(to_root, to_rel, to, O_WRONLY | O_CREAT | O_EXCL, no_root, err));
    if (dfd.fd < 0) {
        out.exists = !no_root && err == EEXIST;
        out.why = no_root ? "the directory cannot be opened" : out.exists ? "is already there" : "cannot be written";
        return false;
    }
    const auto fail = [&](bool from_source, const char* why) {
        if (const Fd root_fd(open_root(to_root)); root_fd.fd >= 0) unlink_made(root_fd.fd, to);
        out.from_source = from_source;
        out.why = why;
        return false;
    };
    ::nexus::core::crypto::Sha256Stream sha;
    std::vector<char> buf(64u * 1024u);
    for (;;) {
        if (cancel.load()) return fail(false, "was cancelled");
        const ssize_t n = ::read(sfd.fd, buf.data(), buf.size());
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            return fail(true, "cannot be read");
        }
        if (out.size + static_cast<std::uint64_t>(n) > max_bytes) {  // it grew since it was opened
            out.size += static_cast<std::uint64_t>(n);
            out.too_large = true;
            return fail(true, "is over the limit");
        }
        for (ssize_t off = 0; off < n;) {
            const ssize_t w = ::write(dfd.fd, buf.data() + off, static_cast<std::size_t>(n - off));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) return fail(false, "could not be written in full");
            off += w;
        }
        sha.update(std::string_view(buf.data(), static_cast<std::size_t>(n)));
        out.size += static_cast<std::uint64_t>(n);
    }
    out.sha256 = sha.finish_hex();
    if (!want_sha256.empty() && out.sha256 != want_sha256) return fail(true, "does not hold the bytes it was given");
    if (::fsync(dfd.fd) != 0) return fail(false, "could not be written in full");
    return true;
}

bool confined_read_bytes(const std::string& root, const std::string& rel, std::uint64_t max_bytes, std::string& out,
                         bool& too_large, std::string& why) {
    out.clear();
    too_large = false;
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "not a plain path";
        return false;
    }
    Fd root_fd(open_root(root));
    if (root_fd.fd < 0) {
        why = "its directory cannot be opened";
        return false;
    }
    Fd sfd(open_beneath(root_fd.fd, rel, parts, O_RDONLY | O_NONBLOCK, 0));
    if (sfd.fd < 0) {
        why = errno == ENOENT ? "no such file" :
              (errno == ELOOP || errno == ENOTDIR || errno == EMLINK || errno == EXDEV) ? "goes through a symbolic link" :
              "cannot be read";
        return false;
    }
    struct stat st {};
    if (::fstat(sfd.fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        why = "is not a regular file";
        return false;
    }
    if (st.st_nlink != 1) {
        why = "has other hard links";
        return false;
    }
    if (static_cast<std::uint64_t>(st.st_size) > max_bytes) {
        too_large = true;
        why = "is over the limit";
        return false;
    }
    const int fl = ::fcntl(sfd.fd, F_GETFL);
    if (fl >= 0) (void)::fcntl(sfd.fd, F_SETFL, fl & ~O_NONBLOCK);
    char buf[16384];
    for (;;) {
        const ssize_t n = ::read(sfd.fd, buf, sizeof(buf));
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            why = "cannot be read";
            out.clear();
            return false;
        }
        if (out.size() + static_cast<std::size_t>(n) > max_bytes) {
            too_large = true;
            why = "is over the limit";
            out.clear();
            return false;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    return true;
}

bool confined_exists(const std::string& root, const std::string& rel) {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) return true;
    Fd root_fd(open_root(root));
    if (root_fd.fd < 0) return true;
    int dir = root_fd.fd;
    if (parts.size() > 1) {
        std::vector<std::string> up(parts.begin(), parts.end() - 1);
        std::string up_rel;
        for (const std::string& p : up) up_rel += (up_rel.empty() ? "" : "/") + p;
        dir = open_beneath(root_fd.fd, up_rel, up, O_RDONLY | O_DIRECTORY, 0);
        if (dir < 0) return errno != ENOENT;
    }
    struct stat st {};
    const bool there = ::fstatat(dir, parts.back().c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT;
    if (dir != root_fd.fd) ::close(dir);
    return there;
}

bool confined_create_new(const std::string& root, const std::string& rel, const std::string& bytes, bool& exists,
                         std::string& why) {
    exists = false;
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "not a plain path";
        return false;
    }
    Fd root_fd(open_root(root));
    if (root_fd.fd < 0) {
        why = "the directory cannot be opened";
        return false;
    }
    Fd dfd(open_beneath(root_fd.fd, rel, parts, O_WRONLY | O_CREAT | O_EXCL, 0600));
    if (dfd.fd < 0) {
        exists = errno == EEXIST;
        why = exists ? "is already there" : "cannot be written";
        return false;
    }
    std::size_t off = 0;
    bool ok = true;
    while (ok && off < bytes.size()) {
        const ssize_t w = ::write(dfd.fd, bytes.data() + off, bytes.size() - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) ok = false;
        else off += static_cast<std::size_t>(w);
    }
    ok = ok && ::fsync(dfd.fd) == 0;
    if (!ok) {
        unlink_made(root_fd.fd, parts);  // made by this call (O_EXCL)
        why = "could not be written in full";
        return false;
    }
    return true;
}

#else  // _WIN32

bool confined_stage_copy_to(const std::string& root, const std::string& rel, const std::string& staged_path,
                            std::string& why, const std::atomic<bool>* cancel, bool keep_mode, std::uint64_t most,
                            bool* too_large) {
    if (too_large != nullptr) *too_large = false;
    (void)cancel;
    (void)keep_mode;
    (void)most;
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "SSH REFUSED: copy_to source is not a plain path below its workspace root";
        return false;
    }
    std::vector<Handle> held;
    Handle sh = win_open_beneath(root, parts, GENERIC_READ, kFileOpen, held);
    if (!sh.ok()) {
        why = "SSH REFUSED: copy_to source cannot be reached below its workspace root without a reparse point";
        return false;
    }
    if (!win_plain_single_file(sh.h)) {
        why = "SSH REFUSED: copy_to source must be a regular file with one link and no reparse point";
        return false;
    }
    Handle dh(CreateFileW(u8_to_w(staged_path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!dh.ok()) {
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
                               std::string& why, const std::atomic<bool>* cancel) {
    (void)cancel;
    Handle sh(CreateFileW(u8_to_w(staged_path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!sh.ok()) {
        why = "SSH REFUSED: copy_from staged payload missing or unreadable";
        return false;
    }
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "SSH REFUSED: copy_from destination is not a plain path below its workspace root";
        return false;
    }
    std::vector<Handle> held;
    // FILE_OPEN_IF, not overwrite: the file is checked first, then truncated, so a refused file is left as it was.
    Handle dh = win_open_beneath(root, parts, GENERIC_WRITE, kFileOpenIf, held);
    if (!dh.ok()) {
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

bool confined_sync_parent(const std::string&, const std::string&) {
    return true;  // NTFS journals a name with its file's flush
}

bool confined_copy_new(const std::string& from_root, const std::string& from_rel, std::uint64_t max_bytes,
                       const std::string& to_root, const std::string& to_rel, const std::string& want_sha256,
                       const std::atomic<bool>& cancel, ConfinedCopy& out) {
    out = ConfinedCopy{};
    out.from_source = true;
    std::vector<std::string> from, to;
    if (!split_rel(from_rel, from)) return out.why = "not a plain path", false;
    std::vector<Handle> from_held, to_held;
    Handle sh = win_open_beneath(from_root, from, GENERIC_READ, kFileOpen, from_held);
    if (!sh.ok()) return out.why = "cannot be reached without a reparse point, or no such file", false;
    if (!win_plain_single_file(sh.h)) return out.why = "is not a regular file with one link", false;
    LARGE_INTEGER had{};
    if (!GetFileSizeEx(sh.h, &had)) return out.why = "cannot be read", false;
    if (static_cast<std::uint64_t>(had.QuadPart) > max_bytes) {
        out.too_large = true;
        out.size = static_cast<std::uint64_t>(had.QuadPart);
        return out.why = "is over the limit", false;
    }
    out.from_source = false;
    if (!split_rel(to_rel, to)) return out.why = "not a plain path", false;
    // FILE_CREATE: fails when anything is there, so nothing is ever written over.
    Handle dh = win_open_beneath(to_root, to, GENERIC_WRITE | DELETE, kFileCreate, to_held);
    if (!dh.ok()) {
        out.exists = confined_exists(to_root, to_rel);
        return out.why = out.exists ? "is already there" : "cannot be written", false;
    }
    const auto fail = [&](bool from_source, const char* why) {
        FILE_DISPOSITION_INFO del{TRUE};
        (void)SetFileInformationByHandle(dh.h, FileDispositionInfo, &del, sizeof(del));
        out.from_source = from_source;
        out.why = why;
        return false;
    };
    ::nexus::core::crypto::Sha256Stream sha;
    std::vector<char> buf(64u * 1024u);
    for (;;) {
        if (cancel.load()) return fail(false, "was cancelled");
        DWORD n = 0;
        if (!ReadFile(sh.h, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr)) return fail(true, "cannot be read");
        if (n == 0) break;
        if (out.size + n > max_bytes) {
            out.size += n;
            out.too_large = true;
            return fail(true, "is over the limit");
        }
        for (DWORD off = 0; off < n;) {
            DWORD w = 0;
            if (!WriteFile(dh.h, buf.data() + off, n - off, &w, nullptr) || w == 0)
                return fail(false, "could not be written in full");
            off += w;
        }
        sha.update(std::string_view(buf.data(), n));
        out.size += n;
    }
    out.sha256 = sha.finish_hex();
    if (!want_sha256.empty() && out.sha256 != want_sha256) return fail(true, "does not hold the bytes it was given");
    if (!FlushFileBuffers(dh.h)) return fail(false, "could not be written in full");
    return true;
}

bool confined_read_bytes(const std::string& root, const std::string& rel, std::uint64_t max_bytes, std::string& out,
                         bool& too_large, std::string& why) {
    out.clear();
    too_large = false;
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "not a plain path";
        return false;
    }
    std::vector<Handle> held;
    Handle sh = win_open_beneath(root, parts, GENERIC_READ, kFileOpen, held);
    if (!sh.ok()) {
        why = "cannot be reached without a reparse point, or no such file";
        return false;
    }
    if (!win_plain_single_file(sh.h)) {
        why = "is not a regular file with one link";
        return false;
    }
    char buf[16384];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(sh.h, buf, static_cast<DWORD>(sizeof(buf)), &n, nullptr)) {
            why = "cannot be read";
            out.clear();
            return false;
        }
        if (n == 0) break;
        if (out.size() + n > max_bytes) {
            too_large = true;
            why = "is over the limit";
            out.clear();
            return false;
        }
        out.append(buf, n);
    }
    return true;
}

bool confined_exists(const std::string& root, const std::string& rel) {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) return true;
    std::string p = root;
    for (const std::string& part : parts) p += "\\" + part;
    for (char& c : p) if (c == '/') c = '\\';
    return GetFileAttributesW(u8_to_w(p).c_str()) != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND;
}

bool confined_create_new(const std::string& root, const std::string& rel, const std::string& bytes, bool& exists,
                         std::string& why) {
    exists = false;
    std::vector<std::string> parts;
    if (!split_rel(rel, parts)) {
        why = "not a plain path";
        return false;
    }
    if (confined_exists(root, rel)) {
        exists = true;
        why = "is already there";
        return false;
    }
    std::vector<Handle> held;
    // FILE_CREATE: fails when anything is there, so nothing is ever written over.
    Handle dh = win_open_beneath(root, parts, GENERIC_WRITE | DELETE, kFileCreate, held);
    if (!dh.ok()) {
        exists = confined_exists(root, rel);
        why = exists ? "is already there" : "cannot be written";
        return false;
    }
    std::size_t off = 0;
    bool ok = true;
    while (ok && off < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - off, 1u << 20));
        DWORD w = 0;
        if (!WriteFile(dh.h, bytes.data() + off, chunk, &w, nullptr) || w == 0) ok = false;
        off += w;
    }
    if (!ok || !FlushFileBuffers(dh.h)) {
        FILE_DISPOSITION_INFO del{TRUE};
        (void)SetFileInformationByHandle(dh.h, FileDispositionInfo, &del, sizeof(del));
        why = "could not be written in full";
        return false;
    }
    return true;
}

#endif

}  // namespace nexus::app::broker
