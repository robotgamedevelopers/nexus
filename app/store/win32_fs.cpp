#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include "fs.h"
#include "win32_fs_detail.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace nexus::app::store {

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

Status win_error(const char* what, const std::string& path, DWORD err = ::GetLastError()) {
    const std::string msg = std::string(what) + " " + path + ": win32 error " + std::to_string(err);
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
        return Status::not_found(msg);
    }
    if (err == ERROR_LOCK_VIOLATION || err == ERROR_SHARING_VIOLATION) {
        return Status::busy(msg);
    }
    return Status::failed(msg);
}

class WinHandle {
public:
    explicit WinHandle(HANDLE h = INVALID_HANDLE_VALUE) : h_(h) {}
    ~WinHandle() { reset(); }
    WinHandle(const WinHandle&) = delete;
    WinHandle& operator=(const WinHandle&) = delete;
    WinHandle(WinHandle&& o) noexcept : h_(o.release()) {}
    WinHandle& operator=(WinHandle&& o) noexcept {
        if (this != &o) reset(o.release());
        return *this;
    }

    HANDLE get() const { return h_; }
    bool valid() const { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }
    void reset(HANDLE h = INVALID_HANDLE_VALUE) {
        if (valid()) ::CloseHandle(h_);
        h_ = h;
    }
    HANDLE release() {
        HANDLE r = h_;
        h_ = INVALID_HANDLE_VALUE;
        return r;
    }

private:
    HANDLE h_;
};

SECURITY_ATTRIBUTES non_inheritable() {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    return sa;
}

Status check_no_reparse_path(const std::wstring& w, const std::string& path) {
    const DWORD attrs = ::GetFileAttributesW(w.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return Status::refused("reparse point or symlink refused: " + path);
    }
    return Status::ok();
}

Status check_no_reparse_handle(HANDLE h, const std::string& path) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info)) return win_error("GetFileInformationByHandle", path);
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return Status::refused("reparse point or symlink refused: " + path);
    }
    return Status::ok();
}

Status write_all_win(HANDLE h, ByteSpan data, const std::string& path) {
    std::size_t done = 0;
    while (done < data.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - done, 0x40000000u));
        DWORD wrote = 0;
        if (!::WriteFile(h, data.data() + done, chunk, &wrote, nullptr)) {
            return win_error("WriteFile", path);
        }
        done += wrote;
    }
    return Status::ok();
}

class WinAppendFile : public AppendFile {
public:
    WinAppendFile(WinHandle h, std::string path) : h_(std::move(h)), path_(std::move(path)) {}
    Status append(ByteSpan data) override {
        LARGE_INTEGER zero{};
        if (!::SetFilePointerEx(h_.get(), zero, nullptr, FILE_END)) {
            return win_error("SetFilePointerEx", path_);
        }
        return write_all_win(h_.get(), data, path_);
    }
    Status sync() override {
        if (!::FlushFileBuffers(h_.get())) {
            return win_error("FlushFileBuffers", path_);
        }
        return Status::ok();
    }

private:
    WinHandle h_;
    std::string path_;
};

static_assert(win32_detail::kMoveFileReplaceExisting == MOVEFILE_REPLACE_EXISTING,
              "kMoveFileReplaceExisting must match MOVEFILE_REPLACE_EXISTING");
static_assert(win32_detail::kMoveFileWriteThrough == MOVEFILE_WRITE_THROUGH,
              "kMoveFileWriteThrough must match MOVEFILE_WRITE_THROUGH");

win32_detail::FileIdentity file_identity_from_info(const BY_HANDLE_FILE_INFORMATION& info) {
    win32_detail::FileIdentity id;
    id.volume_serial = static_cast<std::uint32_t>(info.dwVolumeSerialNumber);
    id.index_high = static_cast<std::uint32_t>(info.nFileIndexHigh);
    id.index_low = static_cast<std::uint32_t>(info.nFileIndexLow);
    id.is_reparse = (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    return id;
}

class WinLock : public FileLock {
public:
    WinLock(WinHandle h, std::string dir) : h_(std::move(h)), dir_(std::move(dir)) {}
    ~WinLock() override { unlock(); }

    Status alive() const override {
        const std::wstring w = widen(dir_);
        const DWORD attrs = ::GetFileAttributesW(w.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return Status::failed("store " + dir_ + ": directory was removed while held");
        }
        return Status::ok();
    }

    int descriptor() const override {
        if (!h_.valid()) return -1;
        if (crt_fd_ >= 0) return crt_fd_;
        HANDLE dup = INVALID_HANDLE_VALUE;
        if (!::DuplicateHandle(::GetCurrentProcess(), h_.get(), ::GetCurrentProcess(), &dup, 0, FALSE,
                               DUPLICATE_SAME_ACCESS)) {
            return -1;
        }
        const int fd = ::_open_osfhandle(reinterpret_cast<std::intptr_t>(dup), _O_RDWR | _O_BINARY);
        if (fd < 0) {
            ::CloseHandle(dup);
            return -1;
        }
        crt_fd_ = fd;
        return crt_fd_;
    }

    void abandon_for_test() override {
        if (crt_fd_ >= 0) {
            (void)::_close(crt_fd_);
            crt_fd_ = -1;
        }
        h_.reset();
    }

private:
    void unlock() {
        if (crt_fd_ >= 0) {
            (void)::_close(crt_fd_);
            crt_fd_ = -1;
        }
        if (h_.valid()) {
            OVERLAPPED ov{};
            ov.OffsetHigh = 1;
            ::UnlockFileEx(h_.get(), 0, 1, 0, &ov);
            h_.reset();
        }
    }

    WinHandle h_;
    std::string dir_;
    mutable int crt_fd_ = -1;
};

bool is_remote_dir_win(const std::string& dir) {
    if (dir.size() >= 2 && ((dir[0] == '\\' && dir[1] == '\\') || (dir[0] == '/' && dir[1] == '/'))) {
        return true;
    }
    const std::wstring w = widen(dir);
    if (w.empty()) return false;
    wchar_t full[MAX_PATH] = {};
    if (::GetFullPathNameW(w.c_str(), MAX_PATH, full, nullptr) == 0) return false;
    wchar_t root[MAX_PATH] = {};
    if (!::GetVolumePathNameW(full, root, MAX_PATH)) return false;
    return ::GetDriveTypeW(root) == DRIVE_REMOTE;
}

class Win32Fs : public Fs {
public:
    explicit Win32Fs(PosixFsOptions options) : options_(std::move(options)) {}

    Status make_dir(const std::string& dir) override {
        const std::wstring w = widen(dir);
        Status rp = check_no_reparse_path(w, dir);
        if (!rp.is_ok()) return rp;
        if (!::CreateDirectoryW(w.c_str(), nullptr)) {
            const DWORD err = ::GetLastError();
            if (err != ERROR_ALREADY_EXISTS) return win_error("CreateDirectoryW", dir, err);
        }
        return check_no_reparse_path(w, dir);
    }

    Status list(const std::string& dir, std::vector<std::string>& names) override {
        names.clear();
        Status rp = check_no_reparse_path(widen(dir), dir);
        if (!rp.is_ok()) return rp;
        const std::wstring w = widen(dir + "\\*");
        WIN32_FIND_DATAW fd{};
        HANDLE h = ::FindFirstFileW(w.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            return win_error("FindFirstFileW", dir);
        }
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const int n = ::WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), nullptr, 0, nullptr, nullptr);
            if (n > 0) {
                std::string s(static_cast<std::size_t>(n), '\0');
                ::WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), s.data(), n, nullptr, nullptr);
                names.push_back(std::move(s));
            }
        } while (::FindNextFileW(h, &fd));
        ::FindClose(h);
        return Status::ok();
    }

    Status read_whole(const std::string& path, Bytes& out) override {
        out.clear();
        SECURITY_ATTRIBUTES sa = non_inheritable();
        WinHandle h(::CreateFileW(widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!h.valid()) return win_error("CreateFileW(read)", path);
        if (Status rp = check_no_reparse_handle(h.get(), path); !rp.is_ok()) return rp;
        LARGE_INTEGER sz{};
        if (!::GetFileSizeEx(h.get(), &sz)) return win_error("GetFileSizeEx", path);
        if (sz.QuadPart <= 0) return Status::ok();
        out.resize(static_cast<std::size_t>(sz.QuadPart));
        std::size_t got = 0;
        while (got < out.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(out.size() - got, 0x40000000u));
            DWORD rd = 0;
            if (!::ReadFile(h.get(), out.data() + got, chunk, &rd, nullptr)) return win_error("ReadFile", path);
            if (rd == 0) break;
            got += rd;
        }
        out.resize(got);
        return Status::ok();
    }

    Status write_new(const std::string& path, ByteSpan data) override {
        SECURITY_ATTRIBUTES sa = non_inheritable();
        if (Status rp = check_no_reparse_path(widen(path), path); !rp.is_ok()) return rp;
        WinHandle h(::CreateFileW(widen(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!h.valid()) return win_error("CreateFileW(write)", path);
        if (Status rp = check_no_reparse_handle(h.get(), path); !rp.is_ok()) return rp;
        Status w = write_all_win(h.get(), data, path);
        if (!w.is_ok()) return w;
        if (!::FlushFileBuffers(h.get())) return win_error("FlushFileBuffers", path);
        return Status::ok();
    }

    Status rename(const std::string& from, const std::string& to) override {
        if (Status rp = check_no_reparse_path(widen(from), from); !rp.is_ok()) return rp;
        if (Status rp = check_no_reparse_path(widen(to), to); !rp.is_ok()) return rp;
        // Use MOVEFILE_WRITE_THROUGH so rename durability does not rely solely on directory FlushFileBuffers (state.md M10).
        if (!::MoveFileExW(widen(from).c_str(), widen(to).c_str(),
                           static_cast<DWORD>(win32_detail::kDurableRenameFlags))) {
            return win_error("MoveFileExW", from);
        }
        return Status::ok();
    }

    Status remove(const std::string& path) override {
        if (Status rp = check_no_reparse_path(widen(path), path); !rp.is_ok()) return rp;
        if (!::DeleteFileW(widen(path).c_str())) {
            return win_error("DeleteFileW", path);
        }
        return Status::ok();
    }

    Status sync_dir(const std::string& dir) override {
        SECURITY_ATTRIBUTES sa = non_inheritable();
        WinHandle h(::CreateFileW(widen(dir).c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                                  OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!h.valid()) return win_error("CreateFileW(dir)", dir);
        if (Status rp = check_no_reparse_handle(h.get(), dir); !rp.is_ok()) return rp;
        if (!::FlushFileBuffers(h.get())) return win_error("FlushFileBuffers(dir)", dir);
        return Status::ok();
    }

    Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out,
                       std::uint64_t* size_out) override {
        out.reset();
        SECURITY_ATTRIBUTES sa = non_inheritable();
        WinHandle h(::CreateFileW(widen(path).c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!h.valid()) return win_error("CreateFileW(append)", path);
        if (Status rp = check_no_reparse_handle(h.get(), path); !rp.is_ok()) return rp;
        LARGE_INTEGER sz{};
        if (!::GetFileSizeEx(h.get(), &sz)) return win_error("GetFileSizeEx", path);
        if (size_out != nullptr) *size_out = sz.QuadPart > 0 ? static_cast<std::uint64_t>(sz.QuadPart) : 0;
        out = std::make_unique<WinAppendFile>(std::move(h), path);
        return Status::ok();
    }

    Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override {
        SECURITY_ATTRIBUTES sa = non_inheritable();
        WinHandle h(::CreateFileW(widen(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!h.valid()) return win_error("CreateFileW(truncate)", path);
        if (Status rp = check_no_reparse_handle(h.get(), path); !rp.is_ok()) return rp;
        LARGE_INTEGER off{};
        off.QuadPart = static_cast<LONGLONG>(bytes);
        if (!::SetFilePointerEx(h.get(), off, nullptr, FILE_BEGIN) || !::SetEndOfFile(h.get())) {
            return win_error("SetEndOfFile", path);
        }
        if (!::FlushFileBuffers(h.get())) return win_error("FlushFileBuffers", path);
        return Status::ok();
    }

    Status lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) override {
        out.reset();
        if (!options_.test_fs_type.empty()) {
            return Status::failed(dir + " is on " + options_.test_fs_type + "; keep nexus store on a local disk");
        }
        if (is_remote_dir_win(dir)) {
            return Status::failed(dir + " is on a network filesystem; keep nexus store on a local disk");
        }
        SECURITY_ATTRIBUTES sa = non_inheritable();
        const std::string lock_path = dir + "/lock";
        if (Status rp = check_no_reparse_path(widen(dir), dir); !rp.is_ok()) return rp;
        WinHandle h(::CreateFileW(widen(lock_path).c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!h.valid()) return win_error("CreateFileW(lock)", lock_path);
        if (Status rp = check_no_reparse_handle(h.get(), lock_path); !rp.is_ok()) return rp;
        OVERLAPPED ov{};
        ov.OffsetHigh = 1;
        const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (mode == LockMode::Exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
        if (!::LockFileEx(h.get(), flags, 0, 1, 0, &ov)) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_LOCK_VIOLATION) {
                return Status::busy(dir + " is locked by another process");
            }
            return win_error("LockFileEx", lock_path, err);
        }
        out = std::make_unique<WinLock>(std::move(h), dir);
        return Status::ok();
    }

    Status adopt_lock(const std::string& dir, int descriptor, std::unique_ptr<FileLock>& out) override {
        out.reset();
        if (!options_.test_fs_type.empty()) {
            return Status::failed(dir + " is on " + options_.test_fs_type + "; keep nexus store on a local disk");
        }
        if (is_remote_dir_win(dir)) {
            return Status::failed(dir + " is on a network filesystem; keep nexus store on a local disk");
        }
        if (descriptor < 0) {
            return win32_detail::decide_adopt_lock(dir, descriptor, false, {}, {},
                                                   win32_detail::HandedUnlockResult::Failed,
                                                   win32_detail::ProbeLockResult::NotAttempted);
        }
        const std::intptr_t osf = ::_get_osfhandle(descriptor);
        HANDLE handed = (osf == -1) ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(osf);
        const bool handed_valid = (handed != INVALID_HANDLE_VALUE && handed != nullptr);
        if (!handed_valid) {
            return win32_detail::decide_adopt_lock(dir, descriptor, false, {}, {},
                                                   win32_detail::HandedUnlockResult::Failed,
                                                   win32_detail::ProbeLockResult::NotAttempted);
        }

        if (Status rp = check_no_reparse_path(widen(dir), dir); !rp.is_ok()) return rp;
        const std::string lock_path = dir + "/lock";
        if (Status rp = check_no_reparse_path(widen(lock_path), lock_path); !rp.is_ok()) return rp;

        BY_HANDLE_FILE_INFORMATION handed_info{};
        if (!::GetFileInformationByHandle(handed, &handed_info)) {
            return win_error("GetFileInformationByHandle(handed)", dir);
        }

        // Open a fresh independent FILE_OBJECT for dir/lock before transferring the lock range so the
        // adopter owns its own lock range independently of the old holder (state.md M10).
        SECURITY_ATTRIBUTES sa = non_inheritable();
        WinHandle probe(::CreateFileW(widen(lock_path).c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!probe.valid()) return win_error("CreateFileW(adopt_lock)", lock_path);

        BY_HANDLE_FILE_INFORMATION named_info{};
        if (!::GetFileInformationByHandle(probe.get(), &named_info)) {
            return win_error("GetFileInformationByHandle(lock)", lock_path);
        }

        const win32_detail::FileIdentity handed_id = file_identity_from_info(handed_info);
        const win32_detail::FileIdentity named_id = file_identity_from_info(named_info);
        // Validate non-reparse and exact file identity BEFORE touching any lock.
        if (Status pre = win32_detail::decide_adopt_lock(dir, descriptor, handed_valid, handed_id, named_id,
                                                         win32_detail::HandedUnlockResult::Unlocked,
                                                         win32_detail::ProbeLockResult::Acquired);
            !pre.is_ok()) {
            return pre;
        }

        // Contract: same-process handover only; the old holder MUST have stopped writing before
        // handing its lock descriptor to adopt_lock (Win32 byte-range locks are per-process +
        // FILE_OBJECT and are not inherited across CreateProcess).
        //
        // Prove that `handed` ITSELF (its kernel FILE_OBJECT) holds the exclusive lock:
        // UnlockFileEx succeeds ONLY on the locking FILE_OBJECT; any separate unlocked CreateFileW
        // handle fails with ERROR_NOT_LOCKED while leaving the real holder's lock untouched.
        OVERLAPPED ov{};
        ov.OffsetHigh = 1;
        win32_detail::HandedUnlockResult unlock_res = win32_detail::HandedUnlockResult::Failed;
        Status unlock_err = Status::ok();
        win32_detail::ProbeLockResult probe_res = win32_detail::ProbeLockResult::NotAttempted;
        Status probe_err = Status::ok();
        win32_detail::HandedRelockResult relock_res = win32_detail::HandedRelockResult::NotNeeded;

        if (::UnlockFileEx(handed, 0, 1, 0, &ov)) {
            unlock_res = win32_detail::HandedUnlockResult::Unlocked;
            if (::LockFileEx(probe.get(), LOCKFILE_FAIL_IMMEDIATELY | LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov)) {
                probe_res = win32_detail::ProbeLockResult::Acquired;
            } else {
                const DWORD err = ::GetLastError();
                if (err == ERROR_LOCK_VIOLATION) {
                    probe_res = win32_detail::ProbeLockResult::LockViolation;
                } else {
                    probe_res = win32_detail::ProbeLockResult::Failed;
                    probe_err = win_error("LockFileEx(adopt_lock)", lock_path, err);
                }
                // Best-effort restore of the old holder's lock so the caller knows whether the lock survived.
                if (::LockFileEx(handed, LOCKFILE_FAIL_IMMEDIATELY | LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov)) {
                    relock_res = win32_detail::HandedRelockResult::Restored;
                } else {
                    relock_res = win32_detail::HandedRelockResult::Lost;
                }
            }
        } else {
            const DWORD err = ::GetLastError();
            if (err == ERROR_NOT_LOCKED) {
                unlock_res = win32_detail::HandedUnlockResult::NotLocked;
            } else {
                unlock_res = win32_detail::HandedUnlockResult::Failed;
                unlock_err = win_error("UnlockFileEx(adopt_lock)", lock_path, err);
            }
        }

        Status decision = win32_detail::decide_adopt_lock(dir, descriptor, handed_valid, handed_id, named_id,
                                                          unlock_res, probe_res, std::move(unlock_err),
                                                          std::move(probe_err), relock_res);
        if (!decision.is_ok()) return decision;

        out = std::make_unique<WinLock>(std::move(probe), dir);
        return Status::ok();
    }
private:
    PosixFsOptions options_;
};

} // namespace

std::unique_ptr<Fs> make_os_fs(PosixFsOptions options) {
    return std::make_unique<Win32Fs>(std::move(options));
}

} // namespace nexus::app::store

#endif // _WIN32
