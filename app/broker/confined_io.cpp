// nexus application, layer A7: file I/O confined beneath a held workspace root (see confined_io.h).
#include "app/broker/confined_io.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
#include <cwctype>
#include <cstring>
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

#ifdef NEXUS_BROKER_COPY_TEST
bool copy_interrupted(unsigned step);
bool copy_skip_flush(bool publication);
void copy_flushed(bool publication);
#else
static constexpr bool copy_interrupted(unsigned) { return false; }
#endif

namespace {

std::string copy_temp_name(const std::string& leaf) {
    static std::atomic<unsigned long long> sequence{0};
#if defined(_WIN32)
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = ::getpid();
#endif
    const char* prefix = leaf.front() == '.' ? "_nexus-copy-" : ".nexus-copy-";
    return prefix + std::to_string(pid) + "-" + std::to_string(sequence.fetch_add(1));
}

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

// A newly created sibling need not belong to the same user or group as the original.
bool restore_copy_metadata(int fd, const struct stat& old) {
    struct stat current {};
    if (::fstat(fd, &current) != 0) return false;
    if ((current.st_uid != old.st_uid || current.st_gid != old.st_gid) &&
        ::fchown(fd, old.st_uid, old.st_gid) != 0) return false;
    // Change the mode last, since fchown may change permission bits.
    return ::fchmod(fd, old.st_mode & 0777) == 0 && ::fstat(fd, &current) == 0 &&
           current.st_uid == old.st_uid && current.st_gid == old.st_gid &&
           (current.st_mode & 07777) == (old.st_mode & 07777);
}

bool flush_copy_fd(int fd) {
#ifdef F_FULLFSYNC
    if (::fcntl(fd, F_FULLFSYNC) == 0) return true;
    if (errno != EINVAL && errno != ENOTSUP) return false;
#endif
    return ::fsync(fd) == 0;
}

bool sync_copy(int fd) {
#ifdef NEXUS_BROKER_COPY_TEST
    struct stat st {};
    if (::fstat(fd, &st) != 0) return false;
    const bool publication = S_ISDIR(st.st_mode);
    if (copy_skip_flush(publication)) return true;
    if (!flush_copy_fd(fd)) return false;
    copy_flushed(publication);
    return true;
#else
    return flush_copy_fd(fd);
#endif
}

bool copy_fd_all(int src_fd, int dst_fd, bool publishing = false) {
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
            if (w == 0) return false;
            if (publishing && copy_interrupted(2)) return false;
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

bool win_sync_copy(HANDLE file, [[maybe_unused]] bool publication) {
#ifdef NEXUS_BROKER_COPY_TEST
    if (copy_skip_flush(publication)) return true;
#endif
    if (!FlushFileBuffers(file)) return false;
#ifdef NEXUS_BROKER_COPY_TEST
    copy_flushed(publication);
#endif
    return true;
}

bool win_copy_handle_all(HANDLE src, HANDLE dst, bool publishing = false) {
    char buf[16384];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(src, buf, static_cast<DWORD>(sizeof(buf)), &n, nullptr)) return false;
        if (n == 0) return true;
        DWORD off = 0;
        while (off < n) {
            DWORD w = 0;
            if (!WriteFile(dst, buf + off, n - off, &w, nullptr)) return false;
            if (w == 0) return false;
            if (publishing && copy_interrupted(2)) return false;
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
constexpr ULONG kFileCreate = 2UL;
constexpr LONG kNameNotFound = static_cast<LONG>(0xC0000034UL);
constexpr LONG kNameCollision = static_cast<LONG>(0xC0000035UL);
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
                  ULONG options, LONG* status = nullptr) {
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
        if (status) *status = st;
        if (st >= 0) return Handle{out};
        // Only an OS too old for OBJ_DONT_REPARSE retries without it; FILE_OPEN_REPARSE_POINT still holds the name.
        if (!(extra != 0 && st == kStatusInvalidParameter)) return Handle{};
    }
    return Handle{};
}

void discard_copy(HANDLE file) {
    FILE_DISPOSITION_INFO disposition{TRUE};
    (void)SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
}

// A replacement inherits the directory's descriptor. Refuse before copying any bytes if that
// would change the existing owner, group or DACL. Compare the same self-relative projection of
// each descriptor, including ACL control flags. A comparison we cannot make is a refusal.
bool copy_descriptor(HANDLE file, std::vector<unsigned char>& descriptor) {
    constexpr SECURITY_INFORMATION fields = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION |
                                            DACL_SECURITY_INFORMATION;
    DWORD bytes = 0;
    if (GetKernelObjectSecurity(file, fields, nullptr, 0, &bytes) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0) return false;
    descriptor.resize(bytes);
    return GetKernelObjectSecurity(file, fields, descriptor.data(), bytes, &bytes) != 0 &&
           bytes == descriptor.size();
}

// Only the unnamed data stream is copied. Reject named streams, including a list too long
// for this single-entry buffer, rather than quietly dropping them when replacing the file.
bool only_default_stream(HANDLE file) {
    alignas(FILE_STREAM_INFO) unsigned char storage[sizeof(FILE_STREAM_INFO) + 64]{};
    if (!GetFileInformationByHandleEx(file, FileStreamInfo, storage, static_cast<DWORD>(sizeof(storage)))) return false;
    const auto* stream = reinterpret_cast<const FILE_STREAM_INFO*>(storage);
    constexpr wchar_t unnamed[] = L"::$DATA";
    constexpr auto bytes = sizeof(unnamed) - sizeof(wchar_t);
    return stream->NextEntryOffset == 0 && stream->StreamNameLength == bytes &&
           std::memcmp(stream->StreamName, unnamed, bytes) == 0;
}

// Both native rename classes accept a directory handle and a relative leaf.
bool publish_copy(HANDLE file, HANDLE parent, const std::wstring& leaf) {
    using SetInfo = LONG(NTAPI*)(HANDLE, NtIoStatusBlock*, PVOID, ULONG, ULONG);
    const auto module = GetModuleHandleW(L"ntdll.dll");
    if (module == nullptr || leaf.empty() || leaf.size() > 32767u) return false;
    const auto set = reinterpret_cast<SetInfo>(reinterpret_cast<void*>(GetProcAddress(module, "NtSetInformationFile")));
    if (!set) return false;
    const auto bytes = static_cast<DWORD>(leaf.size() * sizeof(wchar_t));
    std::vector<unsigned char> storage(sizeof(FILE_RENAME_INFO) + bytes);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
    // FileRenameInformationEx interprets the first DWORD as flags, even when the SDK
    // declares only the legacy BOOLEAN field. Existing readers keep the old snapshot.
    constexpr ULONG flags = 0x01UL | 0x02UL;  // REPLACE_IF_EXISTS | POSIX_SEMANTICS
    std::memcpy(storage.data(), &flags, sizeof(flags));
    info->RootDirectory = parent;
    info->FileNameLength = bytes;
    std::memcpy(info->FileName, leaf.data(), bytes);
    NtIoStatusBlock io{};
    constexpr ULONG fileRenameInformationEx = 65;
    const LONG status = set(file, &io, info, static_cast<ULONG>(storage.size()), fileRenameInformationEx);
    if (status >= 0) return true;
    constexpr LONG invalidClass = static_cast<LONG>(0xC0000003UL);
    constexpr LONG unsupported = static_cast<LONG>(0xC00000BBUL);
    if (status != invalidClass && status != kStatusInvalidParameter && status != unsupported) return false;
    // Older Windows and filesystems can replace a closed destination with the legacy class.
    // Do not retry sharing, permission or I/O errors and never truncate a live destination.
    constexpr ULONG replace = 1;
    std::memcpy(storage.data(), &replace, sizeof(replace));
    constexpr ULONG fileRenameInformation = 10;
    return set(file, &io, info, static_cast<ULONG>(storage.size()), fileRenameInformation) >= 0;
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
                        ULONG disposition, std::vector<Handle>& held, LONG* status = nullptr) {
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
                          kFileNonDirectoryFile, status);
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
                               std::string& why, bool* published) {
    if (published) *published = false;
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
    // Keep both names relative to the same directory across the whole publication.
    Fd parent;
    int dir = root_fd.fd;
    if (parts.size() > 1) {
        std::vector<std::string> directories(parts.begin(), parts.end() - 1);
        parent.fd = open_beneath(dir, rel.substr(0, rel.rfind('/')), directories, O_RDONLY | O_DIRECTORY, 0);
        if (parent.fd < 0) {
            why = "SSH REFUSED: copy_from destination directory cannot be opened";
            return false;
        }
        dir = parent.fd;
    }
    const auto& leaf = parts.back();
    Fd previous(::openat(dir, leaf.c_str(), O_WRONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat dst {};
    if (previous.fd < 0 && errno != ENOENT) {
        why = "SSH REFUSED: copy_from destination cannot be opened";
        return false;
    }
    if (previous.fd >= 0) {
        if (::fstat(previous.fd, &dst) != 0 || !S_ISREG(dst.st_mode)) {
            why = "SSH REFUSED: copy_from destination must be a regular file";
            return false;
        }
        if ((dst.st_mode & (S_ISUID | S_ISGID | S_ISVTX)) != 0) {
            why = "SSH REFUSED: copy_from cannot preserve special mode bits on replacement";
            return false;
        }
        if (dst.st_nlink != 1) {
            why = "SSH REFUSED: copy_from destination has more than one hard link";
            return false;
        }
    }

    std::string temp;
    Fd pending;
    for (;;) {
        temp = copy_temp_name(leaf);
        pending.fd = ::openat(dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (pending.fd >= 0) break;
        if (errno != EEXIST) {
            why = "SSH REFUSED: cannot create copy_from temporary file in destination directory";
            return false;
        }
    }
    if (copy_interrupted(1)) return false;
    if (!copy_fd_all(sfd.fd, pending.fd, true)) {
        ::unlinkat(dir, temp.c_str(), 0);
        why = "SSH REFUSED: cannot write temporary copy_from file";
        return false;
    }
    if (previous.fd >= 0 && !restore_copy_metadata(pending.fd, dst)) {
        ::unlinkat(dir, temp.c_str(), 0);
        why = "SSH REFUSED: cannot retain copy_from destination owner, group and permissions";
        return false;
    }
    if (!sync_copy(pending.fd)) {
        ::unlinkat(dir, temp.c_str(), 0);
        why = "SSH REFUSED: cannot finish temporary copy_from file";
        return false;
    }
    if (copy_interrupted(3)) return false;
    if (::renameat(dir, temp.c_str(), dir, leaf.c_str()) != 0) {
        ::unlinkat(dir, temp.c_str(), 0);
        why = "SSH REFUSED: cannot publish copy_from destination";
        return false;
    }
    if (published) *published = true;
    if (copy_interrupted(4)) return false;
    if (!sync_copy(dir)) {
        why = "copy_from published but directory sync failed";
        return false;
    }
    return !copy_interrupted(5);
}

#else  // _WIN32

bool confined_stage_copy_to(const std::string& root, const std::string& rel, const std::string& staged_path,
                            std::string& why) {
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
                               std::string& why, bool* published) {
    if (published) *published = false;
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
    // Validate an existing leaf without creating an empty file at the public name.
    LONG status = 0;
    std::vector<unsigned char> original;
    Handle previous = win_open_beneath(root, parts, GENERIC_WRITE | READ_CONTROL, kFileOpen, held, &status);
    if (previous.ok()) {
        if (!win_plain_single_file(previous.h)) {
            why = "SSH REFUSED: copy_from destination must be a regular file with one link and no reparse point";
            return false;
        }
        if (!only_default_stream(previous.h) || !copy_descriptor(previous.h, original)) {
            why = "SSH REFUSED: cannot preserve copy_from destination streams or permissions";
            return false;
        }
        previous = Handle{};
    } else if (status != kNameNotFound) {
        why = "SSH REFUSED: copy_from destination cannot be opened";
        return false;
    }

    HANDLE parent = held.back().h;
    Handle pending;
    for (;;) {
        const auto temp = u8_to_w(copy_temp_name(parts.back()));
        status = 0;
        pending = nt_open_at(parent, temp, GENERIC_WRITE | DELETE | READ_CONTROL, 0, kFileCreate,
                             kFileNonDirectoryFile, &status);
        if (pending.ok()) break;
        if (status != kNameCollision) {
            why = "SSH REFUSED: cannot create copy_from temporary file in destination directory";
            return false;
        }
    }
    if (!original.empty()) {
        std::vector<unsigned char> replacement;
        if (!copy_descriptor(pending.h, replacement) || replacement != original) {
            discard_copy(pending.h);
            why = "SSH REFUSED: replacement would change copy_from destination permissions";
            return false;
        }
    }
    if (copy_interrupted(1)) return false;
    if (!win_copy_handle_all(sh.h, pending.h, true) || !win_sync_copy(pending.h, false)) {
        discard_copy(pending.h);
        why = "SSH REFUSED: cannot finish temporary copy_from file";
        return false;
    }
    if (copy_interrupted(3)) return false;
    if (!publish_copy(pending.h, parent, u8_to_w(parts.back()))) {
        discard_copy(pending.h);
        why = "SSH REFUSED: cannot publish copy_from destination";
        return false;
    }
    if (published) *published = true;
    if (copy_interrupted(4)) return false;
    // Windows has no POSIX directory fsync. Flush the renamed handle before reporting success.
    if (!win_sync_copy(pending.h, true)) {
        why = "copy_from published but final flush failed";
        return false;
    }
    return !copy_interrupted(5);
}

#endif

}  // namespace nexus::app::broker
