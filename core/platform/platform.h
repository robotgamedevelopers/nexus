// nexus core, layer 1: the platform. Every OS call core makes goes through this interface; POSIX (posix.cpp) and
// Win32 (win32.cpp) implement it, and no other layer of core names an OS header (docs/design/nexus-2.md,
// "Portability"). Plain C++17 and the C and C++ standard libraries; nothing else.
//
// What it owns, and the model that holds each to its rules (core/models):
//   durable_replace   write a whole file so that a crash or a power loss at any point leaves the old bytes or the new
//                     ones, never a mix (CoreDurable.tla, a layout model of the temp, the rename and the crash points);
//                     an executable one too (layer 2 places a core build so)
//   durable_make_directory   a directory whose entry in its parent survives a power loss (CoreBoot.tla's placing of a
//                     build: its "noplacesync" witness is the parent left unflushed)
//   Lock              the single-owner lock: one live holder at most, released by the OS when its holder dies, never
//                     inherited by a child, so a crash never leaves a lock nobody holds (CoreLock.tla)
//   Process           spawn a child in a group of its own with exactly the descriptors named, read its exit status
//                     once, kill its group only while it is ours to kill, and never leave a zombie (CoreReap.tla)
//   local sockets     a Unix domain socket (POSIX) or a named pipe (Windows) to listen on, accept and connect, and a
//                     connected pair
//   handle passing    a descriptor sent over a local connection: SCM_RIGHTS (POSIX), DuplicateHandle (Windows)
//
// Every call returns a Status: ok, or a refusal that says what was refused and why, with the OS's own error. Nothing
// here waits on a clock; a call that blocks (accept, read, wait) blocks until the OS answers.
#pragma once

#include <cstddef>
#include <cstdint>
#if defined(_WIN32)
#include <memory>
#endif
#include <string>
#include <utility>
#include <vector>

namespace nexus::core::platform {

enum class Code { ok, invalid, not_found, busy, exists, too_long, closed, os };

struct [[nodiscard]] Status {
    Code code = Code::ok;
    int os_error = 0;  // errno on POSIX, GetLastError() on Windows; 0 when the refusal is core's own
    std::string what;  // "<call> <subject>: <reason>"
    bool ok() const { return code == Code::ok; }
};

const char* code_name(Code code);

// A descriptor (POSIX) or a HANDLE (Windows), owned: closed once, when the Handle is reset or destroyed.
using native_handle = std::intptr_t;
constexpr native_handle invalid_handle = -1;

class Handle {
public: Handle() = default;
    explicit Handle(native_handle h) : h_(h) {}
    Handle(Handle&& other) noexcept { *this = std::move(other); }
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            reset(std::exchange(other.h_, invalid_handle));
#if defined(_WIN32)
            child_ = std::move(other.child_);
#endif
        }
        return *this;
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }

    native_handle get() const { return h_; }
    bool valid() const { return h_ != invalid_handle; }
    [[nodiscard]] native_handle release() {
#if defined(_WIN32)
        child_.reset();
#endif
        return std::exchange(h_, invalid_handle);
    }
    void reset(native_handle h = invalid_handle);

#if defined(_WIN32)
    native_handle inherited_peer() const { return child_ ? child_->get() : invalid_handle; }
private:
    friend class Process;
    std::unique_ptr<Handle> child_;
#endif
private: native_handle h_ = invalid_handle;
};

// ---- Durable files ----

// Replaces the file at `path` with `size` bytes from `data`, durably: the bytes go to a temporary file beside it
// (`<path>.tmp`), which is flushed to stable storage, renamed over `path`, and then the directory is flushed. When it
// returns ok the new bytes survive a power loss; if it fails or the process dies part way, `path` holds the old bytes
// or the new ones, never a mix, and a leftover temporary is overwritten by the next replace. One writer per path at a
// time (core writes under its Lock). The file is created readable and writable by its owner alone.
// Refusals: invalid (empty path, a NUL, a path ending in a separator), not_found (no such directory), os.
// `executable`: POSIX makes the file readable, writable and executable by its owner alone (Windows has no such bit).
Status durable_replace(const std::string& path, const void* data, std::size_t size, bool executable = false);

// Makes the directory at `path` (its owner's alone), or finds one there, and flushes its parent, so that the entry
// survives a power loss: a file then written into it with durable_replace is reachable after one. Refusals: invalid
// (empty path, a NUL), not_found (no such parent), exists (something that is not a directory is there), os.
Status durable_make_directory(const std::string& path);

// Reads the whole file at `path` into `out`. Refusals: invalid, not_found, too_long (larger than `limit` bytes), os.
Status read_file(const std::string& path, std::size_t limit, std::string& out);
Status read_file_tail(const std::string& path, std::size_t limit, std::string& out);
bool is_no_space(const Status& status);
Status list_directory(const std::string& path, std::vector<std::string>& entries);
Status remove_tree(const std::string& path);
Status file_size(const std::string& path, std::uint64_t& size_out);
Status preallocate_file(const std::string& path, std::uint64_t bytes);
// The bytes free to this user on the volume that holds `path` (a directory or a file).
Status free_space(const std::string& path, std::uint64_t& bytes);
Status overwrite_file_inplace(const std::string& path, const void* data, std::size_t size);
Status truncate_file(const std::string& path, std::uint64_t size);
Status remove_file(const std::string& path);
bool directory_exists(const std::string& path);
Status random_bytes(void* dst, std::size_t count);
Status ancestor_pids(std::vector<std::int64_t>& out);
Status read_lock_holder_pid(const std::string& path, bool& held, std::int64_t& pid);
std::int64_t current_process_id();
std::int64_t process_session_id(std::int64_t pid = 0);
bool has_open_path_under(const std::string& dir);
bool handle_open(native_handle h);

// ---- The single-owner lock ----

// An exclusive lock on the file at `path` (created if missing, never deleted): flock on POSIX, LockFileEx on Windows.
// The OS releases it when the holding process dies, however it dies; its descriptor is never inherited by a child.
// While held, the file holds the holder's process id, for the refusal's message only.
class Lock {
public: Lock() = default;
    Lock(Lock&&) noexcept = default;
    Lock& operator=(Lock&& other) noexcept;
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    ~Lock() { release(); }

    // Takes the lock or refuses at once: busy (another holder; `what` names its process id when it wrote one),
    // invalid, not_found (no such directory), os. Never waits.
    static Status try_acquire(const std::string& path, Lock& out);
    bool held() const { return file_.valid(); }
    // Not ok: the holder's id could not be taken out of the file. The lock is let go all the same.
    Status try_release();
    void release() { (void)try_release(); }

    // Test only: closes the descriptor without the release steps, as the OS does when the holder dies.
    void abandon_for_test() { file_.reset(); }

private: Handle file_;
};

// ---- Processes ----

struct ExitStatus { bool signaled = false; int code = 0; };

struct ResourceLimits { std::uint64_t max_memory_bytes = 0; std::uint32_t max_processes = 0, max_open_files = 0; };

struct SpawnOptions {
    // argv[0] is the program: an absolute path (no search of PATH). On Windows argv is joined into one command line
    // with the quoting the C runtime parses back into the same argv.
    std::vector<std::string> argv;
    // The child's environment, "NAME=value" each, when inherit_environment is false.
    bool inherit_environment = true;
    std::vector<std::string> environment;
    // The child's working directory; empty for the parent's. (iOS: refused, invalid; it has no such spawn action.)
    std::string directory;
    // The descriptors the child gets: {child's descriptor number, the parent's handle}. The child gets these and no
    // other: every other descriptor of the parent is closed in the child. On Windows only 0, 1 and 2 (standard input,
    // output and error) can be given; a number past 2 is refused.
    std::vector<std::pair<int, native_handle>> handles;
    ResourceLimits limits;
    // The child leads a session of its own, with its handle 0 (a terminal from open_terminal) as its controlling
    // terminal, so the terminal's interrupt reaches what runs in it. POSIX only; refused elsewhere.
    bool terminal = false;
    // Reserve a POSIX reaper handoff before spawning for callers with a bounded stop.
    bool defer_reap = false;
};

// A child process in a group of its own (POSIX: a process group it leads; Windows: a job object that kills the
// group when closed). The object owns the child: destroying an unreaped Process kills its group and reaps it, so no
// zombie and no orphaned group outlives it.
//
// POSIX precondition: nothing else in the process reaps children (no waitpid(-1, ...), no SIGCHLD set to SIG_IGN, no
// SA_NOCLDWAIT): a child reaped behind this object's back frees its id for a stranger while the object still calls it
// ours (CoreReap). spawn refuses when SIGCHLD's disposition says so; a waitpid(-1) elsewhere it cannot see.
class Process {
public: Process() = default;
    Process(Process&& other) noexcept;
    Process& operator=(Process&& other) noexcept;
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    ~Process();

    // Refusals: invalid (empty argv, a relative program path, a NUL, a Windows handle number past 2, a negative
    // number or the same number twice; POSIX: SIGCHLD ignored or SA_NOCLDWAIT set), not_found (no such program), os
    // (the OS refused the program or the fork). The child starts with every signal at its default and none blocked.
    static Status spawn(const SpawnOptions& options, Process& out);
#if defined(_WIN32)
    // Call after giving the client end of a private local_pair to this child at spawn.
    Status bind_inherited_peer(Handle& server_end) const;
#endif

    std::int64_t pid() const { return pid_; }
    bool running() const { return pid_ > 0 && !reaped_; }

    // Whether the child has ended, without blocking; when it has, reaps it and sets `status` (once: the child is then
    // no longer ours). Refusals: closed (already reaped, or never spawned), os.
    Status poll(bool& ended, ExitStatus& status);
    // Blocks until the child ends, reaps it and sets `status`. Refusals: closed, os.
    Status wait(ExitStatus& status);
    // Kills every process in the child's group, and the child itself even if it left the group. Only before the
    // child is reaped: after that its process id may name another process, so this refuses with closed.
    Status soft_terminate();
    Status kill_group();
    // After signaling has finished, relinquish the process without waiting. Requires defer_reap on POSIX, where
    // the reaper waits only for this child and discards its exit status. Windows closes the job and process handles.
    void abandon_unreaped() noexcept;

private: std::int64_t pid_ = 0;
    bool reaped_ = false;
#if defined(_WIN32)
    friend class PseudoConsole;
    static Status spawn_windows(const SpawnOptions& options, Process& out, void* console);
    Handle process_;
    Handle job_;  // kills the whole group when closed
    bool killed_ = false;
#else
    struct DeferredReap;
    DeferredReap* deferred_reap_ = nullptr;
#endif
    void drop();
};

// The path of the running program, for a program that starts another copy of itself. Refusals: os.
Status self_path(std::string& out);

// The process's own standard input, output or error (0, 1, 2), not owned (never close it), for a child to be given
// in SpawnOptions::handles; invalid_handle when it has none (Windows: a process started with no console).
native_handle standard_handle(int which);
bool is_lifeline_handle(native_handle h);

// Reads `name` from the process environment (false when unset or invalid name). No NUL or '=' in `name`.
bool environment_value(const std::string& name, std::string& value);
// Snapshot of the current process environment as `"NAME=value"` entries.
std::vector<std::string> environment_entries();
// Current process group id (POSIX), or 0 where OS process groups do not apply (Windows).
std::int64_t process_group_id();

// ---- Local connections ----

// A listening endpoint: a Unix domain socket at a path (POSIX), a named pipe \\.\pipe\<name> (Windows; `name` is
// what follows the prefix). Only the same user may connect.
class Listener {
public: Listener() = default;
    Listener(Listener&&) noexcept = default;
    Listener& operator=(Listener&& other) noexcept;
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;
    ~Listener();

    // Refusals: invalid, too_long (past the OS's socket path limit), busy (a live listener has the name), exists (a
    // file that is not a socket is at the path), not_found (no such directory), os. A socket left at the path by a
    // listener that died is replaced. POSIX: the listener holds a Lock on `<name>.lock` beside the socket while it
    // listens (that file stays, as every Lock's does); a socket at the path is replaced only by the lock's holder.
    static Status listen(const std::string& name, Listener& out);
    // Blocks until a client connects. Refusals: closed (not listening), os.
    Status accept(Handle& out);
    // Takes a waiting client without blocking. got is false if none has arrived.
    Status accept_ready(Handle& out, bool& got);
    void close();

private:
#if defined(_WIN32)
    // Windows keeps a pointer to the request until completion, even if the listener moves.
    struct PendingAccept;
    std::shared_ptr<PendingAccept> pending_;
    Status accept_pipe(Handle& out, bool wait, bool& got);
#endif
    Handle handle_;
    Handle spare_;  // Windows: a second pipe instance, so a client never finds the name with none listening
    Lock lock_;     // POSIX: `<name>.lock`, held while listening, so only a dead listener's socket is ever replaced
    std::string name_;
};

// Connects to a Listener. Refusals: invalid, too_long, not_found (nobody listens there), exists (Windows: the pipe's
// server runs as another user; the pipe namespace is the machine's, so a name can be taken first by anyone), os.
Status connect_local(const std::string& name, Handle& out);
// A connected pair, each end a full-duplex byte stream. `a` is the caller's end; `b` is the end to give a child as its
// standard input or output: on Windows `b` is a synchronous handle, as a child's C runtime needs, so there one thread
// blocked reading `b` holds up another writing it (every other connection end core makes is overlapped, and is not
// held up so). Refusals: os.
Status local_pair(Handle& a, Handle& b);
// Room for a few frames of what passes, for an end that is written with write_some_now: macOS gives a pair 8 KiB, and a
// sender that does not wait would get no more than that through in each turn of its loop. For both ends of a pair, before one
// goes to its child. Not for ends that block in both directions at once: with this room macOS did not get through that
// (platform_torture_test's full duplex, 28 December 2026). The system may give less; Windows has its own room.
void give_room(const Handle& connection);

// Writes all `size` bytes. Refusals: closed (the other end is gone), os.
Status write_all(const Handle& connection, const void* data, std::size_t size);
// Reads at least one byte and at most `capacity`, blocking until some arrive; `got` 0 means the other end closed.
// Refusals: os.
Status read_some(const Handle& connection, void* data, std::size_t capacity, std::size_t& got);
Status write_all_timeout(const Handle& connection, const void* data, std::size_t size, int timeout_ms);
// Writes what the connection takes now, and says how much that was; busy when it is nothing. POSIX never waits. Windows
// writes all of it, waiting up to 5 s: a timed write there does not say how much of it went.
Status write_some_now(const Handle& connection, const void* data, std::size_t size, std::size_t& wrote);
// Waits until the connection can be read (or written, where that is asked for), or `timeout_ms` has gone by.
void wait_ready(const Handle& connection, bool or_written, int timeout_ms);
Status read_some_timeout(const Handle& connection, void* data, std::size_t capacity, int timeout_ms, std::size_t& got);

// Sends a duplicate of `handle` over the connection: SCM_RIGHTS on POSIX; on Windows the sender stages a private
// non-inheritable duplicate and writes its id with a fresh nonce so the receiver pulls a fresh copy from the sender's
// handle table (handoff.h). The sender keeps its own, and alone closes the staged duplicate: once the receiver's ACK
// comes, or when the receiver has not taken it 60 s on or the connection closes first. Refusals: invalid (not a valid
// handle), closed, busy (Windows: the handoff's named objects exist already), os.
Status send_handle(const Handle& connection, native_handle handle);
// The same, waiting at most `timeout_ms` for a connection that is full: busy then, and nothing was sent.
Status send_handle_timeout(const Handle& connection, native_handle handle, int timeout_ms);
// Receives one handle sent by send_handle; it is the receiver's to close, and never inherited by a child. Refusals:
// closed (the other end closed first), invalid (the message carried no handle or more than one: every handle it
// carried is closed), os. Windows: pulls with DuplicateHandle strictly from the peer process's handle table (or the
// intra-process staged table), never with DUPLICATE_CLOSE_SOURCE: it never closes a handle in another process. A frame
// whose nonce names no live handoff (forged, replayed, stale, or withdrawn by the sender) is refused as invalid.
Status recv_handle(const Handle& connection, Handle& out);
Status recv_handle_timeout(const Handle& connection, Handle& out, int timeout_ms);

// ---- A terminal ----

#if defined(_WIN32)
// ConPTY has two independent streams and a launch attribute, not an inheritable terminal fd.
class PseudoConsole {
public:
    PseudoConsole() = default;
    PseudoConsole(const PseudoConsole&) = delete;
    PseudoConsole& operator=(const PseudoConsole&) = delete;
    ~PseudoConsole();
    Status start(std::uint16_t cols, std::uint16_t rows, const SpawnOptions& options, Process& child);
    Status read(void* data, std::size_t capacity, std::size_t& got);
    Status write(const void* data, std::size_t size);
    void close();

private:
    Handle input_, output_;
    void* console_ = nullptr;
};
Status system_command_processor(std::string& path);
#else
// A pseudo-terminal of `cols` by `rows`: `controller` is core's end (it never blocks: a read with nothing there is
// refused busy), `terminal` the program's, to give a child as handles 0, 1 and 2 with SpawnOptions::terminal.
Status open_terminal(Handle& controller, Handle& terminal, std::uint16_t cols, std::uint16_t rows);
Status resize_terminal(const Handle& controller, std::uint16_t cols, std::uint16_t rows);
// Reads what the program wrote, without waiting: busy when nothing is there; ok with `got` 0 when its end is gone.
Status read_terminal(const Handle& controller, void* data, std::size_t capacity, std::size_t& got);

#endif

class DynamicLibrary {
public: DynamicLibrary() = default;
    DynamicLibrary(DynamicLibrary&& o) noexcept : h_(o.h_) { o.h_ = nullptr; }
    DynamicLibrary& operator=(DynamicLibrary&& o) noexcept { if (this != &o) { close(); h_ = o.h_; o.h_ = nullptr; } return *this; }
    DynamicLibrary(const DynamicLibrary&) = delete; DynamicLibrary& operator=(const DynamicLibrary&) = delete;
    ~DynamicLibrary() { close(); }
    static Status open(const std::string& path, DynamicLibrary& out);
    Status symbol(const char* name, void*& out) const;
    void close() noexcept;
    // Forgets the handle. The mapping stays, so code still running in the library is not unmapped.
    void keep_loaded() noexcept { h_ = nullptr; }
private: void* h_ = nullptr;
};

class EmergencyFdReserve {
public: EmergencyFdReserve() = default;
    EmergencyFdReserve(const EmergencyFdReserve&) = delete; EmergencyFdReserve& operator=(const EmergencyFdReserve&) = delete;
    ~EmergencyFdReserve() { clear(); }
    Status reserve(std::size_t count = 8); Status replenish(); void clear();
    std::size_t available() const { return fds_.size(); } std::size_t target() const { return target_; }
    class ScopedLoan {
    public: explicit ScopedLoan(EmergencyFdReserve& reserve, std::size_t need = 4);
        ScopedLoan(const ScopedLoan&) = delete; ScopedLoan& operator=(const ScopedLoan&) = delete;
        ~ScopedLoan();
    private: EmergencyFdReserve& reserve_;
    };
private: std::size_t target_ = 0; std::vector<Handle> fds_;
};

}  // namespace nexus::core::platform
