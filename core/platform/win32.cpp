// nexus core, layer 1: the platform on Windows. platform.h says what each call promises; the comments here say how.
// Paths and names are UTF-8 in the interface and UTF-16 to the OS.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "handoff.h"
#include "internal.h"
#include "platform/local_timeout.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>
#include <tlhelp32.h>

namespace nexus::core::platform {
namespace {

HANDLE as_handle(native_handle h) { return reinterpret_cast<HANDLE>(h); }
native_handle as_native(HANDLE h) { return h == nullptr ? invalid_handle : reinterpret_cast<native_handle>(h); }

Code code_for(DWORD err) {
    switch (err) {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND:
        case ERROR_BAD_NETPATH: case ERROR_DIRECTORY: return Code::not_found;
        case ERROR_LOCK_VIOLATION: case ERROR_SHARING_VIOLATION: case ERROR_PIPE_BUSY: return Code::busy;
        case ERROR_FILENAME_EXCED_RANGE: return Code::too_long;
        case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return Code::exists;
        case ERROR_INVALID_NAME: return Code::invalid;
        case ERROR_BROKEN_PIPE: case ERROR_NO_DATA: case ERROR_PIPE_NOT_CONNECTED: return Code::closed;
        default: return Code::os;
    }
}

Status refuse(Code code, DWORD err, const std::string& what) {
    Status s;
    s.code = code;
    s.os_error = static_cast<int>(err);
    s.what = what;
    if (err != 0) {
        char text[512] = {};
        DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0, text,
                                 sizeof text, nullptr);
        while (n > 0 && (text[n - 1] == '\r' || text[n - 1] == '\n' || text[n - 1] == ' ')) text[--n] = '\0';
        s.what += ": " + (n > 0 ? std::string(text, n) : "error " + std::to_string(err));
    }
    return s;
}

Status from_last(const std::string& what) {
    DWORD err = GetLastError(); return refuse(code_for(err), err, what);
}

bool has_nul(const std::string& s) { return s.find('\0') != std::string::npos; }

bool widen(const std::string& s, std::wstring& out) {
    out.clear();
    if (s.empty()) return true;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return false;
    out.resize(static_cast<std::size_t>(n));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), &out[0], n) == n;
}

std::string narrow(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n, nullptr, nullptr);
    return out;
}

// A file path, checked and in UTF-16: refuses an empty path, a NUL, a trailing separator and invalid UTF-8.
Status file_path(const std::string& call, const std::string& path, std::wstring& out) {
    if (path.empty() || has_nul(path) || path.back() == '/' || path.back() == '\\' || !widen(path, out)) {
        return refuse(Code::invalid, 0, call + ": not a file path");
    }
    return Status{};
}

bool is_reparse(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool is_directory(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0 && (a & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool is_regular_non_reparse(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION info = {};
    return GetFileType(h) == FILE_TYPE_DISK && GetFileInformationByHandle(h, &info) != 0 &&
           (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
}
bool pipe_gone(DWORD err) { return err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED || err == ERROR_NO_DATA; }
bool not_found_err(DWORD err) { return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND; }

// The user a process runs as (its token's TokenUser, which holds the SID), into `out`. False when the OS refuses.
bool token_user(HANDLE process, std::vector<unsigned char>& out) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return false;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    out.resize(size);
    BOOL got = size > 0 && GetTokenInformation(token, TokenUser, out.data(), size, &size);
    DWORD err = GetLastError();
    CloseHandle(token);
    SetLastError(err);
    return got != FALSE;
}

PSID user_sid(std::vector<unsigned char>& user) { return reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid; }

// Security attributes that let only the current user open what they guard (the local endpoints), never inherited.
// get() is nullptr when they could not be made, and every caller refuses then: never the default security instead.
class OwnerOnly {
public: OwnerOnly() {
        if (!token_user(GetCurrentProcess(), user_)) return;
        PSID sid = user_sid(user_);
        acl_.resize(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(sid));
        PACL acl = reinterpret_cast<PACL>(acl_.data());
        if (!InitializeAcl(acl, static_cast<DWORD>(acl_.size()), ACL_REVISION) ||
            !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, sid) ||
            !InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor_, TRUE, acl, FALSE)) {
            return;
        }
        attributes_.nLength = sizeof attributes_; attributes_.lpSecurityDescriptor = &descriptor_; attributes_.bInheritHandle = FALSE; ok_ = true;
    }
    SECURITY_ATTRIBUTES* get() { return ok_ ? &attributes_ : nullptr; }

private: std::vector<unsigned char> user_;
    std::vector<unsigned char> acl_;
    SECURITY_DESCRIPTOR descriptor_ = {};
    SECURITY_ATTRIBUTES attributes_ = {};
    bool ok_ = false;
};

// A handle staged for another process (send_handle), or for this one (claim, ack, peer and wait all nullptr: the
// receiver in this process takes it with take_staged). Cross-process, the entry holds the handoff's two objects
// (handoff.h), the receiving process (to know when it has died) and the threadpool wait that settles the entry when the
// ACK is set or its deadline passes. Exactly one caller removes an entry from the pool, under the pool's lock, and that
// caller alone closes what it holds (retire): the staged duplicate is closed by its owner, once.
// Residuals, known and kept:
// - "The receiver is alive" (SenderView::receiver_alive) asks about the pipe's original client process (or the pinned
//   inherited peer), the process send_handle saw at the other end; a process that took the pipe end over later is not
//   what is asked about.
// - A threadpool wait must not outlive the module its callback is in: SetThreadpoolCallbackLibrary only keeps the
//   module loaded while a callback runs, not while a wait is armed. A module that is unloaded with entries still staged
//   would leave an armed wait pointing at freed code; core and the application module stay loaded for the process's
//   life.
// - arm_if_staged finds its entry by the PTP_WAIT address: if the entry was retired and a new entry's wait got the same
//   address in between, it re-arms that other entry, which at worst moves that entry's deadline (60 s from now).
struct Staged { native_handle channel, handle; HANDLE claim, ack, peer; PTP_WAIT wait; };
struct StagedPool { CRITICAL_SECTION cs; std::atomic<std::size_t> count; Staged* items; std::size_t size, cap; };
StagedPool* make_staged_pool() {
    auto* sp = static_cast<StagedPool*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(StagedPool)));
    if (sp != nullptr) { InitializeCriticalSection(&sp->cs); sp->count.store(0, std::memory_order_relaxed); sp->cap = 32; sp->items = static_cast<Staged*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Staged) * sp->cap)); }
    return sp;
}
// One pool per process, shared by every module of it that carries this code (core and the application module): the
// names carry the Staged layout's version (2: the handoff's claim, peer and wait), so a module of another layout never
// shares a pool it would misread.
StagedPool& staged_pool() {
    static StagedPool* p = [] {
        StagedPool* sp = nullptr; OwnerOnly owner; const DWORD pid = GetCurrentProcessId();
        HANDLE mu = owner.get() ? CreateMutexW(owner.get(), FALSE, (L"Local\\nx-sm2-" + std::to_wstring(pid)).c_str()) : nullptr;
        if (mu != nullptr) {
            (void)WaitForSingleObject(mu, INFINITE);
            HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, owner.get(), PAGE_READWRITE, 0, sizeof(void*), (L"Local\\nx-sp2-" + std::to_wstring(pid)).c_str());
            if (map != nullptr) {
                const bool created = GetLastError() != ERROR_ALREADY_EXISTS;
                if (void* v = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(void*))) {
                    auto** slot = static_cast<StagedPool**>(v); if (*slot == nullptr) *slot = make_staged_pool();
                    sp = *slot; UnmapViewOfFile(v);
                }
                if (!created) CloseHandle(map);
            }
            ReleaseMutex(mu); CloseHandle(mu);
        }
        return sp ? sp : make_staged_pool();
    }();
    return *p;
}
void remove_staged_at(StagedPool& pool, std::size_t i) {
    pool.items[i] = pool.items[--pool.size]; pool.count.store(pool.size, std::memory_order_release);
}

// How long a staged handle waits for the receiver's ACK before the sender withdraws it (internal.h sets it for tests).
std::atomic<int> staged_deadline_ms{60000};

// A handoff object's name in the session's namespace (handoff.h object_name: ASCII).
std::wstring handoff_name(handoff::Object object, DWORD sender_pid, const handoff::Frame& frame) {
    const std::string name = handoff::object_name(object, static_cast<std::uint32_t>(sender_pid), frame);
    return L"Local\\" + std::wstring(name.begin(), name.end());
}

// The sender's view of one staged handoff, for handoff::settle.
struct SenderView {
    const Staged& s;
    bool acked() const { return WaitForSingleObject(s.ack, 0) == WAIT_OBJECT_0; }
    bool take_claim() const { return WaitForSingleObject(s.claim, 0) == WAIT_OBJECT_0; }
    bool receiver_alive() const { return WaitForSingleObject(s.peer, 0) == WAIT_TIMEOUT; }
};

// Waits for the entry's ACK, or its deadline, once.
void arm_staged(const Staged& s) {
    const LONGLONG due = -static_cast<LONGLONG>(staged_deadline_ms.load(std::memory_order_relaxed)) * 10000;  // relative, 100 ns units
    ULARGE_INTEGER u; u.QuadPart = static_cast<ULONGLONG>(due);
    FILETIME ft; ft.dwLowDateTime = u.LowPart; ft.dwHighDateTime = u.HighPart;
    SetThreadpoolWait(s.wait, s.ack, &ft);
}

// Closes what an entry holds, once it is out of the pool. `in_wait`: from the entry's own wait callback, which has run
// and is not armed again (waiting for it there would wait for itself). `close_handle` false: the caller closes the
// staged handle (send_handle's guard).
void retire_staged(const Staged& s, bool close_handle, bool in_wait) {
    if (s.wait != nullptr) {
        if (!in_wait) { SetThreadpoolWait(s.wait, nullptr, nullptr); WaitForThreadpoolWaitCallbacks(s.wait, TRUE); }
        CloseThreadpoolWait(s.wait);
    }
    if (close_handle) CloseHandle(as_handle(s.handle));
    for (HANDLE h : {s.claim, s.ack, s.peer}) if (h != nullptr) CloseHandle(h);
}

// An entry's wait ended: its ACK was set, or its deadline passed. Settle it (handoff::settle): close the staged
// duplicate, or keep it and wait again while the receiver, holding the claim, is between its duplicate and its ACK.
// The pool's lock is never held across a wait for a callback, so this cannot deadlock with retire_staged.
VOID CALLBACK staged_wait_ended(PTP_CALLBACK_INSTANCE, PVOID, PTP_WAIT wait, TP_WAIT_RESULT result) {
    StagedPool& pool = staged_pool(); Staged gone{}; bool found = false; EnterCriticalSection(&pool.cs);
    for (std::size_t i = 0; i < pool.size; ++i) {
        if (pool.items[i].wait != wait) continue;
        SenderView view{pool.items[i]};
        if (handoff::settle(view, result != WAIT_OBJECT_0) == handoff::Settle::keep) { arm_staged(pool.items[i]); break; }
        gone = pool.items[i]; remove_staged_at(pool, i); found = true; break;
    }
    LeaveCriticalSection(&pool.cs);
    if (found) retire_staged(gone, true, true);
}

// The wait for one entry, its callback kept in this module: the threadpool holds the module loaded while a callback of
// it is outstanding.
const char module_marker = 0;
PTP_WAIT make_staged_wait() {
    TP_CALLBACK_ENVIRON env; InitializeThreadpoolEnvironment(&env);
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&module_marker), &self))
        SetThreadpoolCallbackLibrary(&env, self);
    PTP_WAIT w = CreateThreadpoolWait(staged_wait_ended, nullptr, &env);
    DestroyThreadpoolEnvironment(&env);
    return w;
}

// A channel closes: what it staged and nobody has taken is settled now as at its deadline (a receiver holding the
// claim keeps its entry, which its wait settles later). An intra-process entry on it is closed.
void sweep_staged(native_handle closing_channel) {
    StagedPool& pool = staged_pool(); if (closing_channel == invalid_handle || pool.count.load(std::memory_order_acquire) == 0) return;
    std::vector<Staged> gone; EnterCriticalSection(&pool.cs);
    for (std::size_t i = 0; i < pool.size;) {
        Staged& s = pool.items[i];
        if (s.channel != closing_channel) { ++i; continue; }
        if (s.wait != nullptr) {
            SenderView view{s};
            if (handoff::settle(view, true) == handoff::Settle::keep) { s.channel = invalid_handle; ++i; continue; }
        }
        gone.push_back(s); remove_staged_at(pool, i);
    }
    LeaveCriticalSection(&pool.cs);
    for (const Staged& s : gone) retire_staged(s, true, false);
}
// The receiver in this process takes an intra-process entry: the handle is its own from then on.
bool take_staged(native_handle h) {
    StagedPool& pool = staged_pool(); bool found = false; EnterCriticalSection(&pool.cs);
    for (std::size_t i = 0; i < pool.size; ++i) {
        if (pool.items[i].handle == h && pool.items[i].wait == nullptr) { remove_staged_at(pool, i); found = true; break; }
    }
    LeaveCriticalSection(&pool.cs); return found;
}
// send_handle could not write its frame: the entry comes out and its objects and wait close; the caller's guard closes
// the staged handle. False when a sweep took it first (and closed it).
bool unstage(native_handle h) {
    StagedPool& pool = staged_pool(); Staged gone{}; bool found = false; EnterCriticalSection(&pool.cs);
    for (std::size_t i = 0; i < pool.size; ++i) {
        if (pool.items[i].handle == h) { gone = pool.items[i]; remove_staged_at(pool, i); found = true; break; }
    }
    LeaveCriticalSection(&pool.cs);
    if (found) retire_staged(gone, false, false);
    return found;
}
// send_handle wrote its frame: start the entry's wait, if it is still staged.
void arm_if_staged(PTP_WAIT wait) {
    StagedPool& pool = staged_pool(); EnterCriticalSection(&pool.cs);
    for (std::size_t i = 0; i < pool.size; ++i) {
        if (pool.items[i].wait == wait) { arm_staged(pool.items[i]); break; }
    }
    LeaveCriticalSection(&pool.cs);
}

}  // namespace

void Handle::reset(native_handle h) {
    child_.reset();
    if (h_ != invalid_handle) { sweep_staged(h_); CloseHandle(as_handle(h_)); }
    h_ = h;
}

namespace internal {
void set_staged_deadline_for_test(int ms) { staged_deadline_ms.store(ms, std::memory_order_relaxed); }
std::size_t staged_count_for_test() { return staged_pool().count.load(std::memory_order_acquire); }
}  // namespace internal

// ---- Durable files ----

namespace internal {

// The directory a path is in, for flushing: what precedes the last separator; empty when the OS cannot say.
// The path is made full first (GetFullPathNameW: a drive-relative "C:x" is that drive's directory, not ours). A root
// keeps its separator, as CreateFileW needs: "C:\\", "\\\\server\\share\\".
std::wstring parent_of(const std::wstring& path) {
    std::wstring full(32768, L'\0');
    DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), &full[0], nullptr);
    if (n == 0 || n >= full.size()) return std::wstring();  // the caller refuses
    full.resize(n);
    std::size_t cut = full.find_last_of(L"\\/");
    if (cut == std::wstring::npos) return std::wstring();
    std::wstring dir = full.substr(0, cut);
    bool drive_root = dir.size() == 2 && dir[1] == L':';
    bool share_root = dir.size() > 2 && dir.compare(0, 2, L"\\\\") == 0 && std::count(dir.begin() + 2, dir.end(), L'\\') == 1;
    if (drive_root || share_root) dir += L'\\';
    return dir;
}

bool is_win_root(const std::wstring& p) {
    return p == L"/" || p == L"\\" || (p.size() == 3 && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) &&
            p[1] == L':' && (p[2] == L'\\' || p[2] == L'/'));
}

// Whether a handle was opened for overlapped I/O: a child's C runtime reads and writes its standard handles with no
// OVERLAPPED, which on an overlapped handle can report a wrong count, so spawn refuses one. The OS says so through
// NtQueryInformationFile's FileModeInformation (ntdll, always loaded; found by name, so no import is added). A handle
// that is not a file (a console) cannot be asked, and is not overlapped.
bool nt_query_file(HANDLE h, int info_class, void* out, ULONG out_size) {
    struct IoStatus { void* pointer; ULONG_PTR information; };
    using Query = LONG(WINAPI*)(HANDLE, IoStatus*, void*, ULONG, int);
    static const Query query = [] {
        Query q = nullptr;
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        FARPROC found = ntdll != nullptr ? GetProcAddress(ntdll, "NtQueryInformationFile") : nullptr;
        static_assert(sizeof found == sizeof q, "function pointers of one size");
        if (found != nullptr) std::memcpy(&q, &found, sizeof q);
        return q;
    }();
    IoStatus io = {};
    return query != nullptr && query(h, &io, out, out_size, info_class) >= 0;
}

bool is_overlapped(HANDLE h) {
    ULONG mode = 0;
    if (!nt_query_file(h, 16, &mode, sizeof mode)) return false;
    return (mode & (0x10u | 0x20u)) == 0;  // FILE_SYNCHRONOUS_IO_ALERT, FILE_SYNCHRONOUS_IO_NONALERT
}

void query_sync_pipe_write(HANDLE h, DWORD& avail, bool& closed, bool& supported) {
    avail = 0; closed = false; supported = false;
    if (GetFileType(h) != FILE_TYPE_PIPE) return;
    struct PipeLocalInfo {
        ULONG type, config, max_inst, cur_inst, in_quota, read_avail, out_quota, write_avail, state, end;
    } info = {};
    if (!nt_query_file(h, 24, &info, sizeof info)) return;
    const ULONG quota = (info.end == 1u) ? info.out_quota : info.in_quota;
    if (quota == 0 || (info.type & 1u) != 0) return;
    supported = true;
    if (info.state != 3u) { closed = true; return; }  // FILE_PIPE_CONNECTED_STATE == 3
    avail = info.write_avail;
}

// Flushes the directory `path` is in: opened with backup semantics, FlushFileBuffers commits NTFS's log, the entries
// in it.
Status flush_parent(const std::string& call, const std::wstring& path) {
    const std::wstring wdir = parent_of(path);
    if (wdir.empty()) return from_last(call + ": the directory it is in");
    Handle dir(as_native(CreateFileW(wdir.c_str(), GENERIC_READ | GENERIC_WRITE,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS, nullptr)));
    if (!dir.valid()) return from_last(call + ": open the directory to flush it");
    if (!FlushFileBuffers(as_handle(dir.get()))) return from_last(call + ": flush the directory");
    return Status{};
}

// FlushFileBuffers puts the temporary's bytes on stable storage. MoveFileExW's MOVEFILE_WRITE_THROUGH is documented
// only for a move that copies, so the rename is made durable as on POSIX: the directory is opened (backup semantics)
// and flushed, which commits NTFS's log, the rename in it.
Status durable_replace_until(const std::string& path, const void* data, std::size_t size, int stop_after,
                             StepSeen seen, void* context, bool /*executable: Windows has no such bit*/) {
    const std::string call = "durable_replace " + path;
    std::wstring wpath, wtemp;
    if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    if (is_directory(wpath) || is_reparse(wpath)) return refuse(Code::invalid, 0, call + ": unsafe target");
    const std::string temp = temp_path(path);
    widen(temp, wtemp);
    if (is_reparse(wtemp)) return refuse(Code::exists, 0, call + ": unsafe temporary path " + temp);
    auto reached = [&](int step) { if (seen != nullptr) seen(step, context); return stop_after == step; };
    auto stopped = [&](int step) { return refuse(Code::os, 0, call + ": stopped after step " + std::to_string(step)); };
    OwnerOnly owner;
    if (owner.get() == nullptr) return from_last(call + ": owner security");
    if (DWORD pre = GetFileAttributesW(wtemp.c_str()); pre != INVALID_FILE_ATTRIBUTES) {
        if ((pre & FILE_ATTRIBUTE_DIRECTORY) != 0) RemoveDirectoryW(wtemp.c_str());
        else { if ((pre & FILE_ATTRIBUTE_READONLY) != 0) SetFileAttributesW(wtemp.c_str(), pre & ~FILE_ATTRIBUTE_READONLY); DeleteFileW(wtemp.c_str()); }
    }
    Handle file(as_native(CreateFileW(wtemp.c_str(), GENERIC_WRITE, 0, owner.get(), CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)));
    if (!file.valid()) return from_last(call + ": open " + temp);
    if (!is_regular_non_reparse(as_handle(file.get()))) return refuse(Code::invalid, 0, call + ": not a regular file");
    if (reached(open_temp)) return stopped(open_temp);
    auto give_up = [&](const std::string& step) { Status r = from_last(call + ": " + step); file.reset(); DeleteFileW(wtemp.c_str()); return r; };
    const char* bytes = static_cast<const char*>(data);
    for (std::size_t done = 0; done < size;) {
        DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 1u << 30)), wrote = 0;
        if (!WriteFile(as_handle(file.get()), bytes + done, chunk, &wrote, nullptr) || wrote == 0) return give_up("write " + temp);
        done += wrote;
    }
    if (reached(write_temp)) return stopped(write_temp);
    if (!FlushFileBuffers(as_handle(file.get()))) return give_up("flush " + temp);
    if (reached(sync_temp)) return stopped(sync_temp);
    if (!CloseHandle(as_handle(file.release()))) return give_up("close " + temp);
    if (reached(close_temp)) return stopped(close_temp);
    bool renamed = false;
#if defined(FILE_RENAME_FLAG_POSIX_SEMANTICS)
    // Win10+ POSIX semantics replace the target even while concurrent readers hold it open with FILE_SHARE_DELETE.
    std::wstring wfull(32768, L'\0');
    DWORD fn = GetFullPathNameW(wpath.c_str(), static_cast<DWORD>(wfull.size()), &wfull[0], nullptr);
    if (fn > 0 && fn < wfull.size()) {
        wfull.resize(fn);
        Handle rh(as_native(CreateFileW(wtemp.c_str(), DELETE | SYNCHRONIZE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr)));
        if (rh.valid()) {
            const DWORD name_bytes = static_cast<DWORD>(wfull.size() * sizeof(wchar_t));
            std::vector<unsigned char> buf(sizeof(FILE_RENAME_INFO) + name_bytes);
            auto* ri = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
            ri->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
            ri->FileNameLength = name_bytes;
            std::memcpy(ri->FileName, wfull.data(), name_bytes);
            renamed = SetFileInformationByHandle(as_handle(rh.get()), FileRenameInfoEx, ri, static_cast<DWORD>(buf.size())) != FALSE;
            if (!renamed) {
                DWORD err = GetLastError();
                if (err != ERROR_INVALID_PARAMETER && err != ERROR_NOT_SUPPORTED && err != ERROR_CALL_NOT_IMPLEMENTED) {
                    Status r = refuse(code_for(err), err, call + ": rename " + temp);
                    rh.reset();
                    DeleteFileW(wtemp.c_str());
                    return r;
                }
            }
        }
    }
#endif
    if (!renamed && !MoveFileExW(wtemp.c_str(), wpath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return give_up("rename " + temp);
    if (reached(rename_temp)) return stopped(rename_temp);
    if (Status fs = flush_parent(call, wpath); !fs.ok()) return fs;
    if (reached(sync_dir)) return stopped(sync_dir);
    return Status{};
}

}  // namespace internal

Status durable_make_directory(const std::string& path) {
    const std::string call = "durable_make_directory " + path;
    std::wstring wpath; if (path.empty() || has_nul(path) || !widen(path, wpath)) return refuse(Code::invalid, 0, call + ": not a directory path");
    while (wpath.size() > 1 && !internal::is_win_root(wpath) && (wpath.back() == L'/' || wpath.back() == L'\\')) wpath.pop_back();
    if (internal::is_win_root(wpath)) {
        return is_directory(wpath) ? Status{} : refuse(Code::not_found, 0, call + ": no such root directory");
    }
    OwnerOnly owner;
    if (owner.get() == nullptr) return from_last(call + ": owner security");
    bool existed = false;
    if (!CreateDirectoryW(wpath.c_str(), owner.get())) {
        DWORD err = GetLastError();
        if (err == ERROR_ALREADY_EXISTS || (err == ERROR_ACCESS_DENIED && is_directory(wpath))) {
            if (!is_directory(wpath)) return refuse(Code::exists, 0, call + ": something that is not a directory is there");
            existed = true;
        } else {
            return refuse(code_for(err), err, call + ": CreateDirectory");
        }
    }
    // Found or made, the parent is flushed; if it already existed under a read-only parent, FlushFileBuffers denies GENERIC_WRITE.
    Status s = internal::flush_parent(call, wpath);
    if (!s.ok() && existed && s.os_error == ERROR_ACCESS_DENIED) return Status{};
    return s;
}

Status read_file(const std::string& path, std::size_t limit, std::string& out) {
    const std::string call = "read_file " + path;
    std::wstring wpath; if (path.empty() || has_nul(path) || !widen(path, wpath)) return refuse(Code::invalid, 0, call + ": not a file path");
    if (is_directory(wpath) || is_reparse(wpath)) return refuse(Code::invalid, 0, call + ": unsafe path");
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)));
    if (!file.valid()) return from_last(call);
    if (!is_regular_non_reparse(as_handle(file.get()))) return refuse(Code::invalid, 0, call + ": not a regular file");
    std::string bytes;
    char buffer[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(as_handle(file.get()), buffer, sizeof buffer, &got, nullptr)) return from_last(call + ": read");
        if (got == 0) break;
        if (got > limit - bytes.size()) return refuse(Code::too_long, 0, call + ": larger than " + std::to_string(limit) + " bytes");
        bytes.append(buffer, got);
    }
    out = std::move(bytes); return Status{};
}

Status read_file_tail(const std::string& path, std::size_t limit, std::string& out) {
    out.clear(); const std::string call = "read_file_tail " + path; std::wstring wpath;
    if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    if (is_directory(wpath) || is_reparse(wpath)) return refuse(Code::invalid, 0, call + ": not a regular file");
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)));
    if (!file.valid()) return from_last(call);
    if (!is_regular_non_reparse(as_handle(file.get()))) return refuse(Code::invalid, 0, call + ": not a regular file");
    LARGE_INTEGER sz{}; if (!GetFileSizeEx(as_handle(file.get()), &sz)) return from_last(call + ": size");
    if (limit == 0 || sz.QuadPart <= 0) return Status{};
    LARGE_INTEGER pos{}; pos.QuadPart = static_cast<std::uint64_t>(sz.QuadPart) > limit ? sz.QuadPart - static_cast<LONGLONG>(limit) : 0;
    if (pos.QuadPart > 0 && !SetFilePointerEx(as_handle(file.get()), pos, nullptr, FILE_BEGIN)) return from_last(call + ": seek");
    std::string bytes; char buffer[65536];
    while (bytes.size() < limit) {
        DWORD got = 0, want = static_cast<DWORD>(std::min<std::size_t>(sizeof buffer, limit - bytes.size()));
        if (!ReadFile(as_handle(file.get()), buffer, want, &got, nullptr)) return from_last(call + ": read");
        if (got == 0) break;
        bytes.append(buffer, got);
    }
    out = std::move(bytes); return Status{};
}

bool is_no_space(const Status& status) {
    return status.os_error == ERROR_DISK_FULL || status.os_error == ERROR_HANDLE_DISK_FULL;
}

Status list_directory(const std::string& path, std::vector<std::string>& entries) {
    entries.clear();
    const std::string call = "list_directory " + path;
    std::wstring wpath; if (path.empty() || has_nul(path) || !widen(path, wpath)) return refuse(Code::invalid, 0, call + ": not a directory path");
    while (wpath.size() > 1 && !internal::is_win_root(wpath) && (wpath.back() == L'/' || wpath.back() == L'\\')) wpath.pop_back();
    if (!is_directory(wpath)) {
        DWORD attrs = GetFileAttributesW(wpath.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) return from_last(call);
        return refuse(Code::not_found, 0, call + ": not a directory");
    }
    WIN32_FIND_DATAW fd{};
    HANDLE search = FindFirstFileW((wpath + L"\\*").c_str(), &fd);
    if (search == INVALID_HANDLE_VALUE) return from_last(call);
    do {
        if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) continue;
        entries.push_back(narrow(fd.cFileName));
    } while (FindNextFileW(search, &fd));
    DWORD err = GetLastError();
    FindClose(search);
    if (err != ERROR_NO_MORE_FILES) return refuse(code_for(err), err, call);
    return Status{};
}

namespace {
Status remove_tree_wide(const std::wstring& wpath, const std::string& call) {
    DWORD attrs = GetFileAttributesW(wpath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) { DWORD err = GetLastError(); return not_found_err(err) ? Status{} : refuse(code_for(err), err, call); }
    if ((attrs & FILE_ATTRIBUTE_READONLY) != 0) SetFileAttributesW(wpath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        WIN32_FIND_DATAW fd{}; HANDLE search = FindFirstFileW((wpath + L"\\*").c_str(), &fd);
        if (search != INVALID_HANDLE_VALUE) {
            do {
                if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) continue;
                if (Status cs = remove_tree_wide(wpath + L"\\" + fd.cFileName, call); !cs.ok()) { FindClose(search); return cs; }
            } while (FindNextFileW(search, &fd));
            FindClose(search);
        }
        if (!RemoveDirectoryW(wpath.c_str())) { DWORD err = GetLastError(); if (!not_found_err(err)) return refuse(code_for(err), err, call + ": RemoveDirectory"); }
        return Status{};
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return RemoveDirectoryW(wpath.c_str()) ? Status{} : from_last(call + ": RemoveDirectory");
    if (!DeleteFileW(wpath.c_str())) { DWORD err = GetLastError(); if (!not_found_err(err)) return refuse(code_for(err), err, call + ": DeleteFile"); }
    return Status{};
}
}  // namespace

Status remove_tree(const std::string& path) {
    const std::string call = "remove_tree " + path;
    std::wstring wpath; if (path.empty() || has_nul(path) || !widen(path, wpath)) return refuse(Code::invalid, 0, call + ": invalid path");
    while (wpath.size() > 1 && !internal::is_win_root(wpath) && (wpath.back() == L'/' || wpath.back() == L'\\')) wpath.pop_back();
    if (internal::is_win_root(wpath)) return refuse(Code::invalid, 0, call + ": root path");
    return remove_tree_wide(wpath, call);
}

Status file_size(const std::string& path, std::uint64_t& size_out) {
    size_out = 0;
    const std::string call = "file_size " + path;
    std::wstring wpath; if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    if (is_directory(wpath)) return refuse(Code::invalid, 0, call + ": a directory");
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &data)) return from_last(call);
    ULARGE_INTEGER sz{}; sz.LowPart = data.nFileSizeLow; sz.HighPart = data.nFileSizeHigh; size_out = sz.QuadPart; return Status{};
}

namespace internal {
Status preallocate_file_until(const std::string& path, std::uint64_t bytes, std::uint64_t fail_after_chunks) {
    const std::string call = "preallocate_file " + path;
    auto open_reg = [&](const std::string& p, DWORD acc, DWORD disp, LPSECURITY_ATTRIBUTES sa, Handle& out_h, std::wstring& wp) -> Status {
        if (Status s = file_path(call, p, wp); !s.ok()) return s;
        if (is_directory(wp)) return refuse(Code::invalid, 0, call + ": a directory");
        out_h = Handle(as_native(CreateFileW(wp.c_str(), acc, FILE_SHARE_READ | FILE_SHARE_WRITE, sa, disp, FILE_ATTRIBUTE_NORMAL, nullptr)));
        return out_h.valid() ? Status{} : from_last(call);
    };
    OwnerOnly owner;
    if (owner.get() == nullptr) return from_last(call + ": owner security");
    std::wstring wpath; Handle file;
    if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    const bool existed = (GetFileAttributesW(wpath.c_str()) != INVALID_FILE_ATTRIBUTES);
    if (Status s = open_reg(path, GENERIC_READ | GENERIC_WRITE, OPEN_ALWAYS, owner.get(), file, wpath); !s.ok()) return s;
    LARGE_INTEGER cur{};
    if (!GetFileSizeEx(as_handle(file.get()), &cur)) return from_last(call + ": GetFileSizeEx");
    std::uint64_t off = static_cast<std::uint64_t>(cur.QuadPart);
    if (off < bytes) {
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(off);
        if (!SetFilePointerEx(as_handle(file.get()), pos, nullptr, FILE_BEGIN)) return from_last(call + ": seek");
        static constexpr char kZeros[16384]{};
        std::uint64_t chunks = 0;
        while (off < bytes) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::uint64_t>(bytes - off, sizeof kZeros));
            DWORD wrote = 0;
            const bool injected = fail_after_chunks > 0 && chunks >= fail_after_chunks;
            if (injected) SetLastError(ERROR_DISK_FULL);
            if (injected || !WriteFile(as_handle(file.get()), kZeros, chunk, &wrote, nullptr) || wrote == 0) {
                Status r = from_last(call + ": WriteFile");
                if (existed && SetFilePointerEx(as_handle(file.get()), cur, nullptr, FILE_BEGIN)) {
                    (void)SetEndOfFile(as_handle(file.get()));
                }
                file.reset();
                if (!existed) DeleteFileW(wpath.c_str());
                return r;
            }
            off += wrote;
            ++chunks;
        }
    }
    if (!FlushFileBuffers(as_handle(file.get()))) return from_last(call + ": FlushFileBuffers");
    return internal::flush_parent(call, wpath);
}
}  // namespace internal

Status preallocate_file(const std::string& path, std::uint64_t bytes) {
    return internal::preallocate_file_until(path, bytes, 0);
}

Status overwrite_file_inplace(const std::string& path, const void* data, std::size_t size) {
    const std::string call = "overwrite_file_inplace " + path;
    std::wstring wpath; if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    if (is_directory(wpath)) return refuse(Code::invalid, 0, call + ": a directory");
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)));
    if (!file.valid()) return from_last(call);
    LARGE_INTEGER cur{};
    if (!GetFileSizeEx(as_handle(file.get()), &cur)) return from_last(call + ": GetFileSizeEx");
    if (static_cast<std::uint64_t>(size) > static_cast<std::uint64_t>(cur.QuadPart)) {
        return refuse(Code::too_long, 0, call + ": payload exceeds preallocated slot");
    }
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(as_handle(file.get()), zero, nullptr, FILE_BEGIN)) return from_last(call + ": seek");
    const auto* bytes = static_cast<const char*>(data);
    std::size_t done = 0;
    while (done < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 1u << 24));
        DWORD wrote = 0;
        if (!WriteFile(as_handle(file.get()), bytes + done, chunk, &wrote, nullptr) || wrote == 0) {
            return from_last(call + ": WriteFile");
        }
        done += wrote;
    }
    if (!FlushFileBuffers(as_handle(file.get()))) return from_last(call + ": FlushFileBuffers");
    return Status{};
}

Status truncate_file(const std::string& path, std::uint64_t size) {
    const std::string call = "truncate_file " + path;
    std::wstring wpath; if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    if (is_directory(wpath)) return refuse(Code::invalid, 0, call + ": a directory");
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)));
    if (!file.valid()) return from_last(call);
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(size);
    if (!SetFilePointerEx(as_handle(file.get()), pos, nullptr, FILE_BEGIN) || !SetEndOfFile(as_handle(file.get()))) {
        return from_last(call + ": SetEndOfFile");
    }
    if (!FlushFileBuffers(as_handle(file.get()))) return from_last(call + ": FlushFileBuffers");
    return internal::flush_parent(call, wpath);
}

Status remove_file(const std::string& path) {
    const std::string call = "remove_file " + path;
    std::wstring wpath; if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    if (!DeleteFileW(wpath.c_str())) { DWORD err = GetLastError(); return not_found_err(err) ? Status{} : refuse(code_for(err), err, call); }
    return internal::flush_parent(call, wpath);
}

bool directory_exists(const std::string& path) {
    std::wstring wpath; if (path.empty() || has_nul(path) || !widen(path, wpath)) return false;
    return is_directory(wpath);
}

Status random_bytes(void* dst, std::size_t count) {
    if (count == 0) return Status{};
    if (dst == nullptr) return refuse(Code::invalid, 0, "random_bytes: null destination");
    using RtlGenRandomFn = BOOLEAN(WINAPI*)(PVOID, ULONG);
    static const RtlGenRandomFn fn = [] {
        RtlGenRandomFn r = nullptr;
        HMODULE mod = LoadLibraryW(L"advapi32.dll");
        FARPROC p = mod != nullptr ? GetProcAddress(mod, "SystemFunction036") : nullptr;
        if (p != nullptr) std::memcpy(&r, &p, sizeof r);
        return r;
    }();
    if (fn == nullptr) return refuse(Code::os, 0, "random_bytes: SystemFunction036 unavailable");
    if (!fn(dst, static_cast<ULONG>(count))) return refuse(Code::os, 0, "random_bytes: RtlGenRandom failed");
    return Status{};
}

std::int64_t current_process_id() { return static_cast<std::int64_t>(GetCurrentProcessId()); }
std::int64_t process_session_id(std::int64_t) { return 0; }
bool has_open_path_under(const std::string&) { return false; }
bool handle_open(native_handle h) { DWORD info = 0; return h != invalid_handle && h != 0 && GetHandleInformation(as_handle(h), &info) != 0; }
Status ancestor_pids(std::vector<std::int64_t>& out) {
    out.clear();
    Handle snap(as_native(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)));
    if (!snap.valid()) return from_last("ancestor_pids: CreateToolhelp32Snapshot");
    std::vector<std::pair<DWORD, DWORD>> table;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    if (Process32FirstW(as_handle(snap.get()), &pe)) {
        do {
            table.emplace_back(pe.th32ProcessID, pe.th32ParentProcessID);
        } while (Process32NextW(as_handle(snap.get()), &pe));
    }
    DWORD cur = GetCurrentProcessId();
    for (int depth = 0; depth < 64 && cur != 0; ++depth) {
        DWORD parent = 0;
        for (const auto& entry : table) {
            if (entry.first == cur) { parent = entry.second; break; }
        }
        if (parent == 0 || parent == cur) break;
        out.push_back(static_cast<std::int64_t>(parent));
        cur = parent;
    }
    return Status{};
}

namespace {
OVERLAPPED lock_range() { OVERLAPPED r = {}; r.OffsetHigh = 1; return r; }
std::string read_lock_pid_str(HANDLE h) {
    char buf[32] = {}; DWORD n = 0; OVERLAPPED z = {};
    if (!ReadFile(h, buf, sizeof buf - 1, &n, &z) || n == 0) return {};
    std::string who(buf, n);
    who.erase(std::remove_if(who.begin(), who.end(), [](char c) { return c == '\n' || c == '\r'; }), who.end());
    return who;
}
}  // namespace

Status read_lock_holder_pid(const std::string& path, bool& held, std::int64_t& pid) {
    held = false; pid = 0;
    const std::string call = "read_lock_holder " + path;
    std::wstring wpath; if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)));
    if (!file.valid()) { DWORD err = GetLastError(); return not_found_err(err) ? Status{} : refuse(code_for(err), err, call); }
    OVERLAPPED range = lock_range();
    if (LockFileEx(as_handle(file.get()), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &range)) { UnlockFileEx(as_handle(file.get()), 0, 1, 0, &range); return Status{}; }
    DWORD err = GetLastError();
    if (err != ERROR_LOCK_VIOLATION && err != ERROR_IO_PENDING) return refuse(code_for(err), err, call + ": LockFileEx");
    held = true;
    const std::string who = read_lock_pid_str(as_handle(file.get()));
    char* end = nullptr; long parsed = who.empty() ? 0 : std::strtol(who.c_str(), &end, 10);
    if (end != who.c_str() && parsed > 0) pid = static_cast<std::int64_t>(parsed);
    return Status{};
}

namespace internal {
Status open_spare_handle(Handle& out) {
    HANDLE h = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return from_last("reserve_fd: open NUL");
    out = Handle(as_native(h));
    return Status{};
}
}  // namespace internal

// ---- The single-owner lock ----
// LockFileEx on one byte at 4 GiB, past the holder's id at the start (a locked range cannot be read by others).

Status Lock::try_acquire(const std::string& path, Lock& out) {
    const std::string call = "lock " + path;
    std::wstring wpath; if (Status s = file_path(call, path, wpath); !s.ok()) return s;
    if (is_directory(wpath) || is_reparse(wpath)) return refuse(Code::invalid, 0, call + ": unsafe lock path");
    // No FILE_SHARE_DELETE: while anyone has it open the file cannot be deleted or renamed away, so a second process
    // can never lock a new file at the same path (the "unlink" witness).
    OwnerOnly owner;
    if (owner.get() == nullptr) return from_last(call + ": owner security");
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      owner.get(), OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)));
    if (!file.valid()) return from_last(call);
    if (!is_regular_non_reparse(as_handle(file.get()))) return refuse(Code::invalid, 0, call + ": lock path not regular");
    OVERLAPPED range = lock_range();
    if (!LockFileEx(as_handle(file.get()), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &range)) {
        DWORD err = GetLastError();
        if (err != ERROR_LOCK_VIOLATION && err != ERROR_IO_PENDING) return refuse(code_for(err), err, call + ": LockFileEx");
        const std::string who = read_lock_pid_str(as_handle(file.get()));
        return refuse(Code::busy, 0, call + ": held" + (who.empty() ? std::string() : " by process " + who));
    }
    const std::string pid = std::to_string(GetCurrentProcessId()) + "\n";
    DWORD wrote = 0;
    LARGE_INTEGER zero = {};
    if (!SetFilePointerEx(as_handle(file.get()), zero, nullptr, FILE_BEGIN) || !SetEndOfFile(as_handle(file.get()))) {
        return from_last(call + ": write the holder's process id");
    }
    if (!WriteFile(as_handle(file.get()), pid.data(), static_cast<DWORD>(pid.size()), &wrote, nullptr) || wrote != pid.size()) {
        const DWORD err = GetLastError();
        if (err != ERROR_DISK_FULL && err != ERROR_HANDLE_DISK_FULL) {
            return refuse(code_for(err), err, call + ": write the holder's process id");
        }
    }
    out.release();
    out.file_ = std::move(file);
    return Status{};
}

Status Lock::release() {
    if (!file_.valid()) return Status{};
    HANDLE h = as_handle(file_.get());
    LARGE_INTEGER zero = {};
    // Empty the holder's id while still holding.
    const bool emptied = SetFilePointerEx(h, zero, nullptr, FILE_BEGIN) && SetEndOfFile(h);
    const auto error = emptied ? 0 : static_cast<int>(GetLastError());
    OVERLAPPED range = lock_range();
    UnlockFileEx(h, 0, 1, 0, &range);
    file_.reset();
    return emptied ? Status{} : Status{Code::os, error, "lock: take out the holder's process id"};
}

// ---- Processes ----

namespace {

// One argument quoted so that the C runtime's parser gives it back unchanged (backslashes are literal except before
// a quote).
void append_argument(std::wstring& line, const std::wstring& arg) {
    if (!line.empty()) line += L' ';
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) { line += arg; return; }
    line += L'"';
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            line.append(backslashes * 2 + 1, L'\\');
            line += L'"';
            backslashes = 0;
        } else {
            line.append(backslashes, L'\\');
            line += c;
            backslashes = 0;
        }
    }
    line.append(backslashes * 2, L'\\');
    line += L'"';
}

bool absolute(const std::string& p) {
    return (p.size() >= 3 && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' &&
            (p[2] == '\\' || p[2] == '/')) || (p.size() >= 2 && (p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/'));
}

}  // namespace

// The child is created suspended, put in a job object of its own (which kills every process in it when the job is
// closed), and only then started, so nothing it starts escapes the group. It inherits exactly the handles named:
// inheritable copies listed in PROC_THREAD_ATTRIBUTE_HANDLE_LIST.

Status Process::spawn(const SpawnOptions& options, Process& out) {
    return spawn_windows(options, out, nullptr);
}

Status Process::spawn_windows(const SpawnOptions& options, Process& out, void* console) {
    const std::string call = "spawn " + (options.argv.empty() ? std::string("(nothing)") : options.argv[0]); if (options.argv.empty()) return refuse(Code::invalid, 0, call + ": no program");
    if (!absolute(options.argv[0])) return refuse(Code::invalid, 0, call + ": the program is not an absolute path");
    if (options.terminal || (console && !options.handles.empty()))
        return refuse(Code::invalid, 0, call + ": use a pseudoconsole without inherited standard handles");
    std::wstring program, line, directory, wide;
    for (const auto& a : options.argv) {
        if (has_nul(a) || !widen(a, wide)) return refuse(Code::invalid, 0, call + ": an argument is not text");
        append_argument(line, wide);
    }
    widen(options.argv[0], program);
    std::wstring environment;
    if (!options.inherit_environment) {
        for (const auto& e : options.environment) {
            if (has_nul(e) || e.find('=') == std::string::npos || !widen(e, wide)) {
                return refuse(Code::invalid, 0, call + ": an environment entry is not NAME=value");
            }
            environment += wide;
            environment += L'\0';
        }
        if (environment.empty()) environment += L'\0';
        environment += L'\0';
    }
    if (has_nul(options.directory) || !widen(options.directory, directory)) {
        return refuse(Code::invalid, 0, call + ": the directory is not text");
    }
    HANDLE standard[3] = {nullptr, nullptr, nullptr};
    std::vector<Handle> copies; std::vector<HANDLE> inherit;
    for (const auto& hd : options.handles) {
        int target = hd.first;
        if (target < 0 || target > 2) return refuse(Code::invalid, 0, call + ": descriptor " + std::to_string(target) + " (only 0, 1 and 2 on Windows)");
        if (standard[target] != nullptr) return refuse(Code::invalid, 0, call + ": descriptor " + std::to_string(target) + " given twice");
        HANDLE copy = nullptr; DWORD info = 0; native_handle given = hd.second;
        if (given == invalid_handle || given == 0 || !GetHandleInformation(as_handle(given), &info) ||
            !DuplicateHandle(GetCurrentProcess(), as_handle(given), GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS))
            return refuse(Code::invalid, GetLastError(), call + ": descriptor " + std::to_string(target) + " is given no open handle");
        copies.emplace_back(as_native(copy));
        if (internal::is_overlapped(copy))
            return refuse(Code::invalid, 0, call + ": descriptor " + std::to_string(target) + " is an overlapped handle (a child's runtime needs a synchronous one: local_pair's b)");
        standard[target] = copy; inherit.push_back(copy);
    }
    Handle job(as_native(CreateJobObjectW(nullptr, nullptr)));
    if (!job.valid()) return from_last(call + ": CreateJobObject");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (options.limits.max_memory_bytes > 0) {
        if (options.limits.max_memory_bytes > std::numeric_limits<SIZE_T>::max()) return refuse(Code::invalid, 0, call + ": max_memory_bytes overflows SIZE_T");
        limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.ProcessMemoryLimit = static_cast<SIZE_T>(options.limits.max_memory_bytes);
    }
    if (options.limits.max_processes > 0) {
        limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit = static_cast<DWORD>(options.limits.max_processes);
    }
    if (!SetInformationJobObject(as_handle(job.get()), JobObjectExtendedLimitInformation, &limits, sizeof limits))
        return from_last(call + ": SetInformationJobObject");
    STARTUPINFOEXW info = {};
    // Explicit null standard handles let ConPTY supply its own. Otherwise Windows
    // duplicates redirected parent streams, including the daemon's lifeline.
    info.StartupInfo.cb = sizeof info;
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    info.StartupInfo.hStdInput = standard[0]; info.StartupInfo.hStdOutput = standard[1]; info.StartupInfo.hStdError = standard[2];
    std::vector<unsigned char> list;
    if (console || !inherit.empty()) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        list.resize(size);
        info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
        if (!InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size)) return from_last(call + ": attribute list");
        const BOOL configured = console
            ? UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console,
                                        sizeof(HPCON), nullptr, nullptr)
            : UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                        inherit.size() * sizeof(HANDLE), nullptr, nullptr);
        if (!configured) {
            Status r = from_last(call + (console ? ": pseudoconsole" : ": handle list"));
            DeleteProcThreadAttributeList(info.lpAttributeList);
            return r;
        }
    }
    PROCESS_INFORMATION created = {};
    DWORD flags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    if (!console) flags |= CREATE_NO_WINDOW;
    // No message box from the OS for a program it cannot load (an incompatible or damaged image): with one, the
    // call would wait for a click nobody can give.
    DWORD old_mode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX, &old_mode);
    BOOL made = CreateProcessW(program.c_str(), &line[0], nullptr, nullptr, inherit.empty() ? FALSE : TRUE, flags,
                               options.inherit_environment ? nullptr : &environment[0],
                               directory.empty() ? nullptr : directory.c_str(), &info.StartupInfo, &created);
    DWORD err = GetLastError();
    SetThreadErrorMode(old_mode, nullptr);
    if (info.lpAttributeList != nullptr) DeleteProcThreadAttributeList(info.lpAttributeList);
    if (!made) return refuse(code_for(err), err, call);
    Handle process(as_native(created.hProcess));
    Handle thread(as_native(created.hThread));
    if (!AssignProcessToJobObject(as_handle(job.get()), created.hProcess)) {
        Status r = from_last(call + ": AssignProcessToJobObject");
        TerminateProcess(created.hProcess, 1);
        WaitForSingleObject(created.hProcess, INFINITE);
        return r;
    }
    if (ResumeThread(created.hThread) == static_cast<DWORD>(-1)) {
        Status r = from_last(call + ": ResumeThread");
        TerminateJobObject(as_handle(job.get()), 1);
        WaitForSingleObject(created.hProcess, INFINITE);
        return r;
    }
    out = Process();
    out.pid_ = created.dwProcessId;
    out.process_ = std::move(process);
    out.job_ = std::move(job);
    return Status{};
}

Process::Process(Process&& other) noexcept
    : pid_(other.pid_), reaped_(other.reaped_), process_(std::move(other.process_)), job_(std::move(other.job_)),
      killed_(other.killed_) {
    other.pid_ = 0;
}

Process& Process::operator=(Process&& other) noexcept {
    if (this != &other) { drop(); pid_ = other.pid_; reaped_ = other.reaped_; process_ = std::move(other.process_); job_ = std::move(other.job_); killed_ = other.killed_; other.pid_ = 0; }
    return *this;
}
Process::~Process() { drop(); }
void Process::abandon_unreaped() noexcept { job_.reset(); process_.reset(); pid_ = 0; reaped_ = false; killed_ = false; }
Status Process::soft_terminate() { return running() ? Status{} : refuse(Code::closed, 0, "soft_terminate: not ours"); }
void Process::drop() {
    if (running()) { (void)kill_group(); (void)WaitForSingleObject(as_handle(process_.get()), 250); }
    abandon_unreaped();
}

namespace {
Status ended_status(Process& p, HANDLE process, bool killed, ExitStatus& status) {
    DWORD code = 0;
    if (!GetExitCodeProcess(process, &code)) return from_last("process " + std::to_string(p.pid()) + ": exit code");
    status.signaled = killed;
    status.code = static_cast<int>(code);
    return Status{};
}
}  // namespace

Status Process::poll(bool& ended, ExitStatus& status) {
    ended = false;
    if (!running()) return refuse(Code::closed, 0, "poll process " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    DWORD r = WaitForSingleObject(as_handle(process_.get()), 0);
    if (r == WAIT_TIMEOUT) return Status{};
    if (r != WAIT_OBJECT_0) return from_last("poll process " + std::to_string(pid_));
    if (Status s = ended_status(*this, as_handle(process_.get()), killed_, status); !s.ok()) return s;
    reaped_ = ended = true; return Status{};
}

Status Process::wait(ExitStatus& status) {
    if (!running()) return refuse(Code::closed, 0, "wait process " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    if (WaitForSingleObject(as_handle(process_.get()), INFINITE) != WAIT_OBJECT_0) {
        return from_last("wait process " + std::to_string(pid_));
    }
    if (Status s = ended_status(*this, as_handle(process_.get()), killed_, status); !s.ok()) return s;
    reaped_ = true; return Status{};
}

Status Process::kill_group() {
    if (!running()) return refuse(Code::closed, 0, "kill group " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    // Ended by this kill only if it had not ended already: one that exited first keeps its own exit code as its status.
    bool was_running = WaitForSingleObject(as_handle(process_.get()), 0) == WAIT_TIMEOUT;
    if (!TerminateJobObject(as_handle(job_.get()), 1)) return from_last("kill group " + std::to_string(pid_));
    if (was_running) killed_ = true;
    return Status{};
}

Status self_path(std::string& out) {
    std::wstring path(260, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, &path[0], static_cast<DWORD>(path.size()));
        if (n == 0) return from_last("self_path: GetModuleFileName");
        if (n < path.size()) {
            path.resize(n);
            out = narrow(path);
            return Status{};
        }
        path.resize(path.size() * 2);
    }
}

bool is_lifeline_handle(native_handle h) { return h != invalid_handle && GetFileType(as_handle(h)) == FILE_TYPE_PIPE; }

native_handle standard_handle(int which) {
    static const DWORD ids[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    if (which < 0 || which > 2) return invalid_handle;
    HANDLE h = GetStdHandle(ids[which]);
    DWORD info = 0;
    if (h == nullptr || h == INVALID_HANDLE_VALUE || !GetHandleInformation(h, &info) || internal::is_overlapped(h)) {
        return invalid_handle;
    }
    return as_native(h);
}

bool environment_value(const std::string& name, std::string& value) {
    value.clear();
    std::wstring wname;
    if (name.empty() || has_nul(name) || name.find('=') != std::string::npos || !widen(name, wname)) return false;
    for (;;) {
        DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
        if (needed == 0) {
            if (GetLastError() == ERROR_ENVVAR_NOT_FOUND) return false;
            value.clear();
            return true;
        }
        std::wstring buf(needed, L'\0');
        DWORD got = GetEnvironmentVariableW(wname.c_str(), &buf[0], needed);
        if (got == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return false;
        if (got < needed) {
            buf.resize(got);
            value = narrow(buf);
            return true;
        }
    }
}

std::vector<std::string> environment_entries() {
    std::vector<std::string> out;
    LPWCH block = GetEnvironmentStringsW();
    if (block == nullptr) return out;
    for (const wchar_t* p = block; *p != L'\0';) {
        std::wstring entry(p);
        p += entry.size() + 1;
        std::size_t eq = entry.find(L'=');
        if (eq != std::wstring::npos && eq > 0) out.push_back(narrow(entry));
    }
    FreeEnvironmentStringsW(block);
    return out;
}

std::int64_t process_group_id() { return 0; }

// ---- Local connections: named pipes ----

// Every pipe end core keeps is overlapped (FILE_FLAG_OVERLAPPED): Windows serializes the I/O of a synchronous handle,
// so on one a thread blocked in read_some would hold up another's write_all, and the connection would not be the
// full-duplex stream platform.h promises. Reads, writes and connects pass an OVERLAPPED and wait for its result
// (no clock: until the OS answers). The same calls work on a synchronous handle, which completes at once.
// local_pair's `b` is the exception: synchronous, because it is the end given to a child as its standard input or
// output, and a child's C runtime and plain ReadFile/WriteFile need a synchronous handle.

namespace {

constexpr DWORD pipe_buffer = 65536;

Status pipe_name(const std::string& call, const std::string& name, std::wstring& out) {
    std::wstring wide;
    if (name.empty() || has_nul(name) || name.find('\\') != std::string::npos || !widen(name, wide)) {
        return refuse(Code::invalid, 0, call + ": not a pipe name");
    }
    out = L"\\\\.\\pipe\\" + wide;
    if (out.size() > 256) return refuse(Code::too_long, 0, call + ": longer than the 256 characters a pipe name can hold");
    return Status{};
}

// One pipe instance, owner only, overlapped. INVALID_HANDLE_VALUE and the last error set when it cannot be made, and
// when the owner-only security cannot be made (never the default security instead).
HANDLE make_instance(const std::wstring& full, bool first) {
    OwnerOnly owner;
    if (owner.get() == nullptr) {
        if (GetLastError() == ERROR_SUCCESS) SetLastError(ERROR_INVALID_SECURITY_DESCR);
        return INVALID_HANDLE_VALUE;
    }
    DWORD open = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    return CreateNamedPipeW(full.c_str(), open, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES, pipe_buffer, pipe_buffer, 0, owner.get());
}

// One overlapped operation, bounded by `timeout_ms` (INFINITE waits without cancellation).
template <typename Start>
bool overlapped_timeout(HANDLE h, Start start, DWORD timeout_ms, DWORD& done, bool& timed_out) {
    done = 0; timed_out = false;
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (event == nullptr) return false;
    OVERLAPPED o = {}; o.hEvent = event;
    bool ok = start(&o) != FALSE;
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        DWORD w = WaitForSingleObject(event, timeout_ms);
        if (w == WAIT_OBJECT_0) ok = GetOverlappedResult(h, &o, &done, TRUE) != FALSE;
        else {
            if (w == WAIT_TIMEOUT) timed_out = true;
            CancelIoEx(h, &o);
            DWORD cancel_done = 0;
            if (GetOverlappedResult(h, &o, &cancel_done, TRUE)) { done = cancel_done; ok = true; timed_out = false; }
        }
    } else if (ok) ok = GetOverlappedResult(h, &o, &done, TRUE) != FALSE;
    DWORD err = GetLastError(); CloseHandle(event); SetLastError(err);
    return ok;
}
template <typename Start>
bool overlapped(HANDLE h, Start start, DWORD& done) { bool ignored = false; return overlapped_timeout(h, start, INFINITE, done, ignored); }

// Waits for a client on an instance. A client that connected (ERROR_PIPE_CONNECTED), and one that connected and
// already closed (ERROR_NO_DATA: its first read is the end), are both a connection.
bool connect_instance(HANDLE h) {
    DWORD ignored = 0;
    if (overlapped(h, [&](OVERLAPPED* o) { return ConnectNamedPipe(h, o) != FALSE; }, ignored)) return true;
    DWORD err = GetLastError(); return err == ERROR_PIPE_CONNECTED || err == ERROR_NO_DATA;
}

Status open_client(const std::string& call, const std::wstring& full, bool overlapped_end, int timeout_ms, Handle& out) {
    const auto deadline = timeout_ms > 0
                              ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms)
                              : std::chrono::steady_clock::time_point{};
    int retries = 0;
    for (;;) {
        HANDLE h = CreateFileW(full.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               (overlapped_end ? FILE_FLAG_OVERLAPPED : 0) | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            out = Handle(as_native(h));
            return Status{};
        }
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) return refuse(Code::not_found, err, call + ": nobody listens there");
        if (err != ERROR_PIPE_BUSY) return refuse(code_for(err), err, call);
        if (timeout_ms < 0) {
            // Every instance is taken this moment: wait for one to come free (no clock: until the OS says so).
            if (!WaitNamedPipeW(full.c_str(), NMPWAIT_WAIT_FOREVER)) {
                DWORD e = GetLastError();
                if (e == ERROR_FILE_NOT_FOUND) return refuse(Code::not_found, e, call + ": nobody listens there");
                return refuse(code_for(e), e, call + ": WaitNamedPipe");
            }
            continue;
        }
        if (timeout_ms == 0) {
            return Status{Code::busy, ERROR_TIMEOUT, "busy"};
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return refuse(Code::busy, ERROR_TIMEOUT, call + ": timed out waiting for pipe instance");
        }
        // WaitNamedPipeW interprets 0 as NMPWAIT_USE_DEFAULT_WAIT and 0xffffffff as NMPWAIT_WAIT_FOREVER:
        // clamp strictly to [1, 60000] so every wait is bounded by our monotonic steady_clock deadline.
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const DWORD wait_ms = static_cast<DWORD>(std::max<std::int64_t>(1, std::min<std::int64_t>(rem, 60000)));
        if (!WaitNamedPipeW(full.c_str(), wait_ms)) {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND) return refuse(Code::not_found, e, call + ": nobody listens there");
            if (e == ERROR_SEM_TIMEOUT || e == WAIT_TIMEOUT || e == ERROR_TIMEOUT) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    return refuse(Code::busy, e, call + ": timed out waiting for pipe instance");
                }
                continue;
            }
            return refuse(code_for(e), e, call + ": WaitNamedPipe");
        }
        // Windows rounds Sleep(1) up to a 12-16 ms timer tick: only back off when the deadline leaves room for a tick.
        if (retries++ > 0 && std::chrono::steady_clock::now() + std::chrono::milliseconds(16) < deadline) {
            Sleep(1);
        }
    }
}

}  // namespace

// Two instances are kept: the one accept waits on, and a spare, so a client that arrives while accept hands one out
// finds the other. An instance that could not be made is made again by the next accept.
Status Listener::listen(const std::string& name, Listener& out) {
    const std::string call = "listen " + name;
    std::wstring full;
    if (Status s = pipe_name(call, name, full); !s.ok()) return s;
    HANDLE first = make_instance(full, true);
    if (first == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED || err == ERROR_PIPE_BUSY) return refuse(Code::busy, err, call + ": a live listener has it");
        return refuse(code_for(err), err, call);
    }
    Handle a(as_native(first));
    HANDLE second = make_instance(full, false);
    if (second == INVALID_HANDLE_VALUE) return from_last(call + ": second instance");
    out.close();
    out.handle_ = std::move(a);
    out.spare_ = Handle(as_native(second));
    out.name_ = name;
    return Status{};
}

struct Listener::PendingAccept {
    OVERLAPPED op{};
    Handle event;
};

Status Listener::accept(Handle& out) {
    bool got = false;
    return accept_pipe(out, true, got);
}

Status Listener::accept_ready(Handle& out, bool& got) {
    return accept_pipe(out, false, got);
}

Status Listener::accept_pipe(Handle& out, bool wait, bool& got) {
    got = false;
    if (name_.empty()) return refuse(Code::closed, 0, "accept: not listening");
    std::wstring full;
    if (Status s = pipe_name("accept", name_, full); !s.ok()) return s;
    if (!handle_.valid()) {
        handle_ = std::move(spare_);
        if (!handle_.valid()) {
            HANDLE h = make_instance(full, false);
            if (h == INVALID_HANDLE_VALUE) return from_last("accept " + name_ + ": an instance to wait on");
            handle_ = Handle(as_native(h));
        }
    }
    if (!spare_.valid()) {
        HANDLE h = make_instance(full, false);
        if (h != INVALID_HANDLE_VALUE) spare_ = Handle(as_native(h));  // else made again by the next accept
    }
    HANDLE pipe = as_handle(handle_.get());
    if (!pending_) {
        auto request = std::make_shared<PendingAccept>();
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (event == nullptr) return from_last("accept " + name_ + ": CreateEvent");
        request->event = Handle(as_native(event));
        request->op.hEvent = event;
        if (!ConnectNamedPipe(pipe, &request->op)) {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                pending_ = std::move(request);
            } else if (err != ERROR_PIPE_CONNECTED && err != ERROR_NO_DATA) {
                handle_.reset();
                return refuse(code_for(err), err, "accept " + name_);
            }
        }
    }
    if (pending_) {
        DWORD transferred = 0;
        if (!GetOverlappedResult(pipe, &pending_->op, &transferred, wait ? TRUE : FALSE)) {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_INCOMPLETE) return Status{};
            if (err != ERROR_PIPE_CONNECTED && err != ERROR_NO_DATA) {
                pending_.reset();
                handle_.reset();
                return refuse(code_for(err), err, "accept " + name_);
            }
        }
        pending_.reset();
    }
    out = std::move(handle_);
    handle_ = std::move(spare_);
    if (!spare_.valid()) {
        HANDLE h = make_instance(full, false);
        if (h != INVALID_HANDLE_VALUE) spare_ = Handle(as_native(h));
    }
    got = true;
    return Status{};
}

void Listener::close() {
    if (pending_) {
        HANDLE pipe = as_handle(handle_.get());
        CancelIoEx(pipe, &pending_->op);
        // Cancellation can race a connection. Keep the operation alive until either completes.
        DWORD transferred = 0;
        GetOverlappedResult(pipe, &pending_->op, &transferred, TRUE);
        pending_.reset();
    }
    handle_.reset();
    spare_.reset();
    (void)lock_.release();
    name_.clear();
}

// The pipe namespace is the machine's: anyone can create a name first. So the server at the other end must run as the
// same user, or the connection is refused (exists: something not ours is in the way).
Status connect_local_timeout(const std::string& name, int timeout_ms, Handle& out) {
    const std::string call = "connect " + name;
    std::wstring full;
    Status s = pipe_name(call, name, full); if (!s.ok()) return s;
    Handle client;
    if (!(s = open_client(call, full, true, timeout_ms, client)).ok()) return s;
    ULONG server = 0;
    if (!GetNamedPipeServerProcessId(as_handle(client.get()), &server)) return from_last(call + ": the server's process");
    Handle process(as_native(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, server)));
    std::vector<unsigned char> theirs, ours;
    if (!process.valid() || !token_user(as_handle(process.get()), theirs)) {
        // Not proof of another user: an elevated server of the same user also keeps its token from a client that is
        // not elevated. Refused all the same (os), and said as it is.
        DWORD err = GetLastError(); return refuse(Code::os, err, call + ": cannot read the server's user (another user, or a server running elevated)");
    }
    if (!token_user(GetCurrentProcess(), ours)) return from_last(call + ": our user");
    if (!EqualSid(user_sid(theirs), user_sid(ours))) return refuse(Code::exists, 0, call + ": the server runs as another user");
    out = std::move(client); return Status{};
}

Status connect_local(const std::string& name, Handle& out) {
    return connect_local_timeout(name, -1, out);
}

// A pipe of a name no one else has (FILE_FLAG_FIRST_PIPE_INSTANCE refuses a name already taken: then the next one),
// its one instance connected to a client end at once. `a`, the server end, is overlapped; `b` is synchronous, the end
// to give a child.
void give_room(const Handle&) {}

Status local_pair(Handle& a, Handle& b) {
    static std::atomic<unsigned> counter{0};
    for (int attempt = 0; attempt < 64; ++attempt) {
        std::wstring full = L"\\\\.\\pipe\\nexus-core-pair-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                            std::to_wstring(counter.fetch_add(1));
        HANDLE server = make_instance(full, true);
        if (server == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_PIPE_BUSY) continue;
            return from_last("local_pair: CreateNamedPipe");
        }
        Handle first(as_native(server));
        Handle second;
        if (Status s = open_client("local_pair", full, false, -1, second); !s.ok()) return s;
        if (!connect_instance(server)) return from_last("local_pair: connect");
        a = std::move(first);
        b = std::move(second);
        return Status{};
    }
    return refuse(Code::os, 0, "local_pair: no free pipe name in 64 tries");
}

Status write_all(const Handle& connection, const void* data, std::size_t size) {
    if (!connection.valid()) return refuse(Code::closed, 0, "write: closed");
    if (size > 0 && data == nullptr) return refuse(Code::invalid, 0, "write: null data");
    const char* bytes = static_cast<const char*>(data);
    HANDLE h = as_handle(connection.get());
    const bool async = internal::is_overlapped(h);
    std::size_t done = 0;
    while (done < size) {
        DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, pipe_buffer));
        DWORD wrote = 0;
        BOOL ok = async ? (overlapped(h, [&](OVERLAPPED* o) { return WriteFile(h, bytes + done, chunk, nullptr, o) != FALSE; }, wrote) ? TRUE : FALSE)
                        : WriteFile(h, bytes + done, chunk, &wrote, nullptr);
        if (!ok) return from_last("write");
        if (wrote == 0) return refuse(Code::closed, 0, "write: zero bytes written");
        done += wrote;
    }
    return Status{};
}

Status read_some(const Handle& connection, void* data, std::size_t capacity, std::size_t& got) {
    got = 0;
    if (capacity == 0) return Status{};
    HANDLE h = as_handle(connection.get());
    DWORD n = 0;
    DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(capacity, 1u << 30));
    BOOL ok = internal::is_overlapped(h)
                  ? (overlapped(h, [&](OVERLAPPED* o) { return ReadFile(h, data, chunk, nullptr, o) != FALSE; }, n) ? TRUE : FALSE)
                  : ReadFile(h, data, chunk, &n, nullptr);
    if (!ok) {
        DWORD err = GetLastError();
        if (pipe_gone(err)) { sweep_staged(connection.get()); return Status{}; }
        return refuse(code_for(err), err, "read");
    }
    got = n;
    return Status{};
}



Status write_some_now(const Handle& connection, const void* data, std::size_t size, std::size_t& wrote) {
    wrote = 0;
    Status s = write_all_timeout(connection, data, size, 5000);
    if (s.ok()) wrote = size;
    else if (s.code == Code::busy) s.code = Code::closed;   // some of it may have gone: the connection is of no more use
    return s;
}

void wait_ready(const Handle&, bool, int timeout_ms) { std::this_thread::sleep_for(std::chrono::milliseconds(std::min(timeout_ms, 1))); }

Status write_all_timeout(const Handle& connection, const void* data, std::size_t size, int timeout_ms) {
    if (!connection.valid()) return refuse(Code::os, ERROR_INVALID_HANDLE, "write: invalid handle");
    if (size > 0 && data == nullptr) return refuse(Code::invalid, 0, "write: null data");
    if (timeout_ms < 0) return write_all(connection, data, size);
    const char* bytes = static_cast<const char*>(data);
    HANDLE h = as_handle(connection.get());
    const bool async = internal::is_overlapped(h);
    if (!async) {
        DWORD avail = 0; bool closed = false, supported = false;
        internal::query_sync_pipe_write(h, avail, closed, supported);
        if (!supported) return refuse(Code::invalid, 0, "write: synchronous handle does not support timed writes");
        if (closed) return refuse(Code::closed, ERROR_NO_DATA, "write: closed");
    }
    const auto start = std::chrono::steady_clock::now();
    std::size_t done = 0;
    while (done < size) {
        if (!async) {
            DWORD avail = 0; bool closed = false, supported = false;
            for (;;) {
                internal::query_sync_pipe_write(h, avail, closed, supported);
                if (!supported) return refuse(Code::invalid, 0, "write: synchronous handle does not support timed writes");
                if (closed) return refuse(Code::closed, ERROR_NO_DATA, "write: closed");
                if (avail > 0) break;
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
                if (timeout_ms == 0) return Status{Code::busy, ERROR_TIMEOUT, "busy"};
                if (elapsed >= timeout_ms) return refuse(Code::busy, ERROR_TIMEOUT, "write: timed out");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, std::min<std::size_t>(avail, pipe_buffer)));
            DWORD wrote = 0;
            if (!WriteFile(h, bytes + done, chunk, &wrote, nullptr)) return from_last("write");
            if (wrote == 0) return refuse(Code::closed, 0, "write: zero progress");
            done += wrote;
            continue;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (timeout_ms > 0 && elapsed >= timeout_ms) return refuse(Code::busy, ERROR_TIMEOUT, "write: timed out");
        const DWORD rem = timeout_ms == 0 ? 0u : static_cast<DWORD>(std::max<std::int64_t>(0, timeout_ms - elapsed));
        DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 1u << 24));
        DWORD wrote = 0;
        bool timed_out = false;
        if (!overlapped_timeout(h, [&](OVERLAPPED* o) { return WriteFile(h, bytes + done, chunk, nullptr, o); }, rem,
                                wrote, timed_out)) {
            if (timed_out) return timeout_ms == 0 ? Status{Code::busy, ERROR_TIMEOUT, "busy"} : refuse(Code::busy, ERROR_TIMEOUT, "write: timed out");
            return from_last("write");
        }
        if (wrote == 0) return refuse(Code::closed, 0, "write: zero progress");
        done += wrote;
    }
    return Status{};
}

Status read_some_timeout(const Handle& connection, void* data, std::size_t capacity, int timeout_ms, std::size_t& got) {
    if (timeout_ms < 0) return read_some(connection, data, capacity, got);
    got = 0;
    if (!connection.valid()) return refuse(Code::closed, 0, "read: closed");
    if (capacity == 0 || data == nullptr) return refuse(Code::invalid, 0, "read: invalid buffer");
    HANDLE h = as_handle(connection.get());
    DWORD avail = 0;
    auto peek_or = [&]() -> Status {
        if (PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) return Status{};
        DWORD err = GetLastError(); return pipe_gone(err) ? Status{Code::closed, 0, ""} : refuse(code_for(err), err, "read");
    };
    if (Status ps = peek_or(); ps.code == Code::closed) return Status{}; else if (!ps.ok()) return ps;
    if (avail == 0 && !internal::is_overlapped(h)) {
        const auto start = std::chrono::steady_clock::now();
        while (avail == 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            if (timeout_ms == 0) return Status{Code::busy, ERROR_TIMEOUT, "busy"}; if (elapsed >= timeout_ms) return refuse(Code::busy, ERROR_TIMEOUT, "read: timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (Status ps = peek_or(); ps.code == Code::closed) return Status{}; else if (!ps.ok()) return ps;
        }
    }
    if (!internal::is_overlapped(h)) return read_some(connection, data, capacity, got);
    if (avail == 0 && timeout_ms == 0) return Status{Code::busy, ERROR_TIMEOUT, "busy"};
    DWORD n = 0, chunk = static_cast<DWORD>(std::min<std::size_t>(capacity, 1u << 24)); bool timed_out = false;
    if (!overlapped_timeout(h, [&](OVERLAPPED* o) { return ReadFile(h, data, chunk, nullptr, o); }, static_cast<DWORD>(timeout_ms), n, timed_out)) {
        DWORD err = GetLastError();
        if (timed_out) return timeout_ms == 0 ? Status{Code::busy, ERROR_TIMEOUT, "busy"} : refuse(Code::busy, ERROR_TIMEOUT, "read: timed out");
        return pipe_gone(err) ? Status{} : refuse(code_for(err), err, "read");
    }
    got = n;
    return Status{};
}

// For inherited pipes GetNamedPipeClientProcessId still identifies the process
// that created the client end. Pin the spawned child itself for handle transfers.
Status Process::bind_inherited_peer(Handle& server_end) const {
    if (!running() || !server_end.valid() || server_end.child_)
        return refuse(Code::invalid, 0, "bind inherited peer: expected a child and a fresh pipe");
    DWORD flags = 0;
    ULONG creator = 0;
    HANDLE pipe = as_handle(server_end.get());
    if (!GetNamedPipeInfo(pipe, &flags, nullptr, nullptr, nullptr) || !(flags & PIPE_SERVER_END) ||
        !GetNamedPipeClientProcessId(pipe, &creator) || creator != GetCurrentProcessId())
        return refuse(Code::invalid, 0, "bind inherited peer: expected the server end of a local pair");
    auto pinned = std::make_unique<Handle>();
    HANDLE copy = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), as_handle(process_.get()), GetCurrentProcess(), &copy,
                         PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0))
        return from_last("bind inherited peer: duplicate child process");
    pinned->reset(as_native(copy));
    server_end.child_ = std::move(pinned);
    return Status{};
}

namespace {
Status peer_process(const Handle& connection, const char* call, DWORD access, Handle& proc, ULONG& peer) {
    HANDLE pipe = as_handle(connection.get());
    if (connection.inherited_peer() != invalid_handle) {
        HANDLE child = as_handle(connection.inherited_peer());
        peer = GetProcessId(child);
        if (!peer || WaitForSingleObject(child, 0) != WAIT_TIMEOUT)
            return refuse(Code::closed, 0, std::string(call) + ": inherited peer has ended");
        HANDLE copy = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), child, GetCurrentProcess(), &copy, access | SYNCHRONIZE, FALSE, 0))
            return from_last(std::string(call) + ": inherited peer");
        proc.reset(as_native(copy));
        return Status{};
    }
    DWORD flags = 0; if (!GetNamedPipeInfo(pipe, &flags, nullptr, nullptr, nullptr)) return from_last(std::string(call) + ": pipe info");
    BOOL ok = (flags & PIPE_SERVER_END) != 0 ? GetNamedPipeClientProcessId(pipe, &peer) : GetNamedPipeServerProcessId(pipe, &peer);
    if (!ok) return from_last(std::string(call) + ": the other end's process");
    if (peer == GetCurrentProcessId()) return Status{};
    proc = Handle(as_native(OpenProcess(access | SYNCHRONIZE, FALSE, peer)));
    if (!proc.valid()) return from_last(std::string(call) + ": open process " + std::to_string(peer));
    if (WaitForSingleObject(as_handle(proc.get()), 0) != WAIT_TIMEOUT) return refuse(Code::closed, 0, std::string(call) + ": the process at the other end has ended");
    return Status{};
}
}  // namespace

// Pull-model [C-02] handle transfer (handoff.h): the sender stages a non-inheritable duplicate in its own process and
// writes a frame naming it with a fresh nonce; the receiver duplicates it into itself and sets the ACK. Only the sender
// closes its staged duplicate: on the ACK, or at its deadline or its channel's close when it takes the claim, or when
// the receiver that took the claim has died. Within one process the receiver takes the staged handle itself.
Status send_handle(const Handle& connection, native_handle handle) { return send_handle_timeout(connection, handle, -1); }

Status send_handle_timeout(const Handle& connection, native_handle handle, int timeout_ms) {
    DWORD info = 0;
    if (handle == invalid_handle || handle == 0 || !GetHandleInformation(as_handle(handle), &info)) return refuse(Code::invalid, 0, "send_handle: not an open handle");
    HANDLE pipe = as_handle(connection.get()); Handle peer_proc; ULONG peer = 0;
    if (Status ps = peer_process(connection, "send_handle", 0, peer_proc, peer); !ps.ok()) return ps;
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, nullptr, nullptr)) { Status ps = from_last("send_handle: the other end"); if (ps.code == Code::closed) sweep_staged(connection.get()); return ps; }
    HANDLE staged = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), as_handle(handle), GetCurrentProcess(), &staged, 0, FALSE, DUPLICATE_SAME_ACCESS)) return from_last("send_handle: DuplicateHandle");
    Handle guard(as_native(staged));
    Staged entry{connection.get(), guard.get(), nullptr, nullptr, nullptr, nullptr};
    handoff::Frame frame; frame.handle = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(staged));
    if (peer != GetCurrentProcessId()) {
        if (Status rs = random_bytes(frame.nonce.data(), frame.nonce.size()); !rs.ok()) return rs;
        OwnerOnly owner;
        if (owner.get() == nullptr) { if (GetLastError() == ERROR_SUCCESS) SetLastError(ERROR_INVALID_SECURITY_DESCR); return from_last("send_handle: security"); }
        // The claim: auto-reset and made signalled, so exactly one wait on it succeeds. The ACK: manual-reset, unset.
        // Either name existing already is somebody else's object (the nonce is fresh): refused.
        auto make = [&](handoff::Object object, BOOL manual, BOOL initial, HANDLE& out) -> Status {
            out = CreateEventW(owner.get(), manual, initial, handoff_name(object, GetCurrentProcessId(), frame).c_str());
            if (out == nullptr) return from_last("send_handle: handoff event");
            if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(out); out = nullptr; return refuse(Code::busy, 0, "send_handle: handoff event exists"); }
            return Status{};
        };
        Status ms = make(handoff::Object::claim, FALSE, TRUE, entry.claim);
        if (ms.ok()) ms = make(handoff::Object::ack, TRUE, FALSE, entry.ack);
        if (ms.ok() && (entry.wait = make_staged_wait()) == nullptr) ms = from_last("send_handle: threadpool wait");
        if (!ms.ok()) { retire_staged(entry, false, false); return ms; }
        entry.peer = as_handle(peer_proc.release());
    }
    {
        StagedPool& pool = staged_pool(); EnterCriticalSection(&pool.cs);
        if (pool.size == pool.cap) {
            const std::size_t ncap = pool.cap ? pool.cap * 2 : 32;
            if (auto* ni = static_cast<Staged*>(pool.items ? HeapReAlloc(GetProcessHeap(), 0, pool.items, sizeof(Staged) * ncap) : HeapAlloc(GetProcessHeap(), 0, sizeof(Staged) * ncap))) { pool.items = ni; pool.cap = ncap; }
        }
        bool ok = pool.size < pool.cap && pool.items != nullptr;
        if (ok) { pool.items[pool.size++] = entry; pool.count.store(pool.size, std::memory_order_release); }
        LeaveCriticalSection(&pool.cs);
        if (!ok) { retire_staged(entry, false, false); return refuse(Code::os, ERROR_OUTOFMEMORY, "send_handle: out of memory"); }
    }
    unsigned char message[handoff::frame_bytes];
    handoff::encode(frame, message);
    Status s = write_all_timeout(connection, message, sizeof message, timeout_ms);
    if (!s.ok()) { if (!unstage(guard.get())) (void)guard.release(); return s; }
    (void)guard.release();
    if (entry.wait != nullptr) arm_if_staged(entry.wait);
    return Status{};
}

namespace {
// The receiver's view of the handoff a frame names, for handoff::take: never DUPLICATE_CLOSE_SOURCE, so nothing in
// the sender (or in any process that has its pid since) is ever closed from here.
struct ReceiverView {
    ReceiverView(DWORD s, const handoff::Frame& f, HANDLE src) : sender(s), frame(f), source(src) {}
    DWORD sender; const handoff::Frame& frame; HANDLE source;
    HANDLE claim = nullptr, ack = nullptr, fresh = nullptr; DWORD err = 0;
    bool open() {
        claim = OpenEventW(SYNCHRONIZE, FALSE, handoff_name(handoff::Object::claim, sender, frame).c_str());
        if (claim == nullptr) return false;
        ack = OpenEventW(EVENT_MODIFY_STATE, FALSE, handoff_name(handoff::Object::ack, sender, frame).c_str());
        if (ack == nullptr) { CloseHandle(claim); claim = nullptr; return false; }
        return true;
    }
    bool take_claim() { return WaitForSingleObject(claim, 0) == WAIT_OBJECT_0; }
    bool duplicate() {
        HANDLE wire = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(frame.handle));
        if (DuplicateHandle(source, wire, GetCurrentProcess(), &fresh, 0, FALSE, DUPLICATE_SAME_ACCESS)) return true;
        err = GetLastError(); fresh = nullptr; return false;
    }
    void set_ack() { SetEvent(ack); }
    void close() { CloseHandle(claim); CloseHandle(ack); claim = ack = nullptr; }
};
}  // namespace

Status recv_handle_timeout(const Handle& connection, Handle& out, int timeout_ms) {
    out.reset(); unsigned char tag = 0; std::size_t got = 0;
    const auto start = std::chrono::steady_clock::now();
    if (Status ts = read_some_timeout(connection, &tag, 1, timeout_ms, got); !ts.ok()) return ts;
    if (got == 0) return refuse(Code::closed, 0, "recv_handle: the other end closed");
    if (tag != handoff::frame_tag) return refuse(Code::invalid, 0, "recv_handle: the message carried no handle");
    unsigned char message[handoff::frame_bytes] = {tag};
    for (std::size_t have = 1; have < sizeof message; have += got) {
        int rem = timeout_ms < 0 ? -1 : static_cast<int>(std::max<std::int64_t>(1, timeout_ms - std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()));
        if (Status s = read_some_timeout(connection, message + have, sizeof message - have, rem, got); !s.ok()) return s;
        if (got == 0) return refuse(Code::closed, 0, "recv_handle: the other end closed");
    }
    handoff::Frame frame;
    if (!handoff::decode(message, frame) || reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(frame.handle)) == INVALID_HANDLE_VALUE)
        return refuse(Code::invalid, 0, "recv_handle: the message carried no handle");
    Handle source; ULONG peer = 0;
    if (Status ps = peer_process(connection, "recv_handle", PROCESS_DUP_HANDLE, source, peer); !ps.ok()) return ps;
    if (peer == GetCurrentProcessId()) {
        const native_handle wire = static_cast<native_handle>(static_cast<std::uintptr_t>(frame.handle));
        if (!take_staged(wire)) return refuse(Code::invalid, 0, "recv_handle: the message carried no handle");
        out = Handle(wire); return Status{};
    }
    // core.md H13 and its follow-up: the frame's handoff objects are named by the sender's pid, the handle value and
    // the nonce, so a forged, replayed or stale frame (one naming a value the sender has since reused) opens nothing;
    // the claim lets exactly one of the receiver and the sender's withdrawal act; and the duplicate never closes the
    // source, so this never closes a handle in another process.
    ReceiverView view(peer, frame, as_handle(source.get()));
    switch (handoff::take(view)) {
        case handoff::Take::taken: out = Handle(as_native(view.fresh)); return Status{};
        case handoff::Take::unknown: return refuse(Code::invalid, 0, "recv_handle: the message carried no staged handle");
        case handoff::Take::claimed: return refuse(Code::invalid, 0, "recv_handle: the staged handle was already taken or withdrawn");
        case handoff::Take::failed: {
            const DWORD err = view.err; const bool bad = (err == ERROR_INVALID_HANDLE || err == ERROR_INVALID_PARAMETER || err == ERROR_NOT_SUPPORTED);
            return refuse(bad ? Code::invalid : code_for(err), err, bad ? "recv_handle: the message carried no handle" : "recv_handle: DuplicateHandle");
        }
    }
    return refuse(Code::invalid, 0, "recv_handle: the message carried no handle");
}
Status recv_handle(const Handle& connection, Handle& out) { return recv_handle_timeout(connection, out, -1); }

Status DynamicLibrary::open(const std::string& path, DynamicLibrary& out) {
    std::wstring w;
    if (Status s = file_path("DynamicLibrary::open", path, w); !s.ok()) return s;
    HMODULE m = LoadLibraryW(w.c_str());
    if (m == nullptr) return from_last("LoadLibrary " + path);
    out.close(); out.h_ = static_cast<void*>(m); return Status{};
}

Status DynamicLibrary::symbol(const char* name, void*& out) const {
    if (h_ == nullptr || name == nullptr || name[0] == '\0') return refuse(Code::invalid, 0, "DynamicLibrary::symbol: invalid");
    FARPROC p = GetProcAddress(static_cast<HMODULE>(h_), name);
    if (p == nullptr) return refuse(Code::not_found, GetLastError(), std::string("GetProcAddress ") + name);
    void* sym = nullptr; static_assert(sizeof sym == sizeof p, "fn ptr size"); std::memcpy(&sym, &p, sizeof sym);
    out = sym; return Status{};
}

void DynamicLibrary::close() noexcept { if (h_ != nullptr) { FreeLibrary(static_cast<HMODULE>(h_)); h_ = nullptr; } }


Status free_space(const std::string& path, std::uint64_t& bytes) {
    std::wstring wide;
    if (!widen(path, wide)) {
        return refuse(Code::invalid, 0, "free_space " + path + ": not text");
    }
    ULARGE_INTEGER avail{};
    if (!GetDiskFreeSpaceExW(wide.c_str(), &avail, nullptr, nullptr)) {
        return from_last("free_space " + path);
    }
    bytes = static_cast<std::uint64_t>(avail.QuadPart);
    return Status{};
}

Status system_command_processor(std::string& path) {
    std::wstring directory(32768, L'\0');
    const UINT len = GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
    if (!len || len >= directory.size()) return from_last("GetSystemDirectoryW");
    directory.resize(len);
    path = narrow(directory) + "\\cmd.exe";
    return Status{};
}

namespace {
// Older Windows builds can still run the daemon and accept recovery commands.
template <typename T>
T console_function(const char* name) {
    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    const FARPROC entry = kernel ? GetProcAddress(kernel, name) : nullptr;
    T function = nullptr;
    static_assert(sizeof entry == sizeof function);
    if (entry) std::memcpy(&function, &entry, sizeof entry);
    return function;
}
const auto create_console = console_function<decltype(&CreatePseudoConsole)>("CreatePseudoConsole");
const auto close_console = console_function<decltype(&ClosePseudoConsole)>("ClosePseudoConsole");
}  // namespace

PseudoConsole::~PseudoConsole() { close(); }

void PseudoConsole::close() {
    // The console can write a final frame while closing. Release its reader before
    // ClosePseudoConsole so that shutdown cannot wait for this same thread to drain it.
    output_.reset();
    input_.reset();
    if (console_) close_console(static_cast<HPCON>(console_));
    console_ = nullptr;
}

Status PseudoConsole::start(std::uint16_t cols, std::uint16_t rows, const SpawnOptions& options, Process& child) {
    if (!create_console || !close_console) return refuse(Code::os, 0, "ConPTY unavailable on this Windows version");
    if (console_ || child.running()) return refuse(Code::busy, 0, "terminal already running");
    if (!cols || !rows || cols > 32767 || rows > 32767)
        return refuse(Code::invalid, 0, "invalid terminal dimensions");
    // ConPTY requires synchronous pipe ends. Keep the overlapped ends for the daemon loop.
    Handle in, out, reader, writer;
    if (Status s = local_pair(in, reader); !s.ok()) return s;
    if (Status s = local_pair(out, writer); !s.ok()) return s;
    HPCON console = nullptr;
    const COORD size{static_cast<SHORT>(cols), static_cast<SHORT>(rows)};
    const HRESULT hr = create_console(size, as_handle(reader.get()), as_handle(writer.get()), 0, &console);
    if (FAILED(hr)) return refuse(Code::os, static_cast<DWORD>(hr), "CreatePseudoConsole");
    console_ = console;
    input_ = std::move(in);
    output_ = std::move(out);
    reader.reset();
    writer.reset();
    Status s = Process::spawn_windows(options, child, console_);
    if (!s.ok()) close();
    return s;
}

Status PseudoConsole::read(void* data, std::size_t capacity, std::size_t& got) {
    return read_some_timeout(output_, data, capacity, 0, got);
}

Status PseudoConsole::write(const void* data, std::size_t size) {
    return write_all_timeout(input_, data, size, 50);
}

}  // namespace nexus::core::platform
