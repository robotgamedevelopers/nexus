// /restart: the window quits and starts itself again, so that a window gone wrong (its sounds stopped, say) recovers
// without the person leaving the keyboard. Only the window restarts: nexus-server, the link's server side and every
// AI's session keep running, and the new window links to the same server as the old one did.
//
// The handshake (models/ClientRestart.tla). The old window saves what a quit would lose, starts the new one and waits;
// it ends only once the new one says it is up, so there is never a moment with no window:
//
//   1. save      every AI tab's held message and draft go into the composers' file (tab_order.h ComposerKeeper),
//                which the new window gives back held as held and the draft as the draft, as a launch does (only
//                where that file cannot be written are they joined into one draft through the kept drafts,
//                KeptDraftsStore, and restart.txt); restart.txt in the window's home says whether the overlay showed
//                and where a normal window stood; the selected tab, the layout and the terminals are already saved
//                as they change. Every waiting write is made, then the old window's writer holds the rest.
//   2. spawn     the same executable (inside the same app bundle), with the same arguments but --tab, a new process
//                group, and one end of a socket pair as NEXUS_RESTART_FD. The old window's hotkey is released.
//                On Windows the socket pair is an anonymous pipe and a handle to the old window's process, both
//                inherited by the new one alone (its handle list) and named in NEXUS_RESTART_FD as "<pipe>,<process>"
//                (restartHandles): "R" goes up the pipe, and the old window's end is its process handle signalled.
//   3. release   the old window lets go of the client home's lock (client_home.h claimClientHome), which the new
//                one waits for (a launch without NEXUS_RESTART_FD that finds it held exits, as before).
//   4. wait      the new window takes the lock, reads restart.txt, opens and writes one byte, "R", on its socket.
//   5. exit      on "R" the old window ends. The new one sees its socket close, and then shows the overlay if it
//                showed. Should the old one not end within a few seconds, it shows anyway.
//
// If the new window cannot be started, ends, or says nothing before the deadline, the old one stops it (and waits
// until it has ended), takes the lock and the hotkey back, takes back the drafts it kept, lets its writer go on, and
// says why: the old window stays, as it was.
//
// The rules (ClientRestart) are pure: the processes, the lock, the socket and time come in through RestartPorts and
// as arguments. tests/window/test_client_restart.cpp drives them with fakes; restart_functional.py restarts a built
// client in a home of its own.

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "model.h"

namespace nexus {

// The environment variable that hands the new window its end of the socket.
inline constexpr const char* kRestartFdVariable = "NEXUS_RESTART_FD";
// The file in the window's home that carries what the old window showed.
inline constexpr const char* kRestartStateFile = "restart.txt";
// How long the old window waits for the new one's "R", and for a stopped one to end before it is killed.
inline constexpr double kRestartReadySeconds = 20;
inline constexpr double kRestartStopSeconds = 2;
// How long the new window waits for the old one's lock, and then for the old one to end before it shows.
inline constexpr double kRestartLockSeconds = 10;
inline constexpr double kRestartShowSeconds = 3;

// What the old window showed, for the new one: restart.txt.
struct RestartState {
    bool overlayVisible = false;
    // A normal window's place: its content's position on a display and its extent, in logical px.
    bool havePosition = false;
    std::uint64_t display = 0;
    float x = 0, y = 0;
    unsigned width = 0, height = 0;
    std::vector<std::pair<std::string, std::string>> drafts;   // AI name, unsent text
    bool operator==(const RestartState&) const = default;
};

// The file's text: a header line, then "overlay visible" or "overlay hidden", an optional "window <display> <x> <y>
// <width> <height>", and per draft "draft <ai> <bytes>", that many bytes, a line feed. Pure.
std::string formatRestartState(const RestartState& state);
// Reads the text into `state`. False, with `error` saying what is wrong, for text that is not a restart file. Pure.
bool parseRestartState(std::string_view text, RestartState* state, std::string* error);

// The unsent text of every AI tab with any, by AI name, in tab order: its held message and its draft, joined by
// kKeptJoin when it has both. Pure.
std::vector<std::pair<std::string, std::string>> restartDrafts(const Model& model);

// The drafts the new window gives back: `kept` (from the kept drafts' file) with each of `carried` added whose AI the
// file kept nothing for, so that a draft is given back once whether the file held it or not. Pure.
void carryRestartDrafts(std::map<std::string, std::string>* kept,
    const std::vector<std::pair<std::string, std::string>>& carried);

// The new window's arguments: `args` (the old one's, after the program) without --tab and its number, which would
// open the tab it named rather than the one the person had selected. Pure.
std::vector<std::string> restartArguments(const std::vector<std::string>& args);

// The descriptor a new window was handed, from NEXUS_RESTART_FD's value: a whole number from 3 to 1023, else none.
// Pure.
std::optional<int> restartFd(const char* value);

// Windows: the new window's two inherited handles, from NEXUS_RESTART_FD's value "<pipe>,<process>", each a whole
// number from 1 to 2^32 - 1 (a handle's value fits in 32 bits, even in a 64-bit process), else none. Pure.
struct RestartHandles {
    std::uint64_t pipe = 0;     // the pipe's write end: "R" goes up it
    std::uint64_t process = 0;  // the old window's process, signalled once it has ended
    bool operator==(const RestartHandles&) const = default;
};
std::optional<RestartHandles> restartHandles(const char* value);
std::string formatRestartHandles(const RestartHandles& handles);

// What the new window's socket said since the last poll.
enum class RestartSignal {
    None,   // nothing yet
    Ready,  // "R": the new window is up
    Gone,   // it ended, or its socket closed, without "R"
};

// The old window's side, the OS's part. Every call is made on the window's thread.
struct RestartPorts {
    // Step 1. False, with why, stops the restart before anything started; what it saved is taken back (reclaim).
    std::function<bool(std::string* why)> save;
    // Step 2. False, with why, if the new window could not be started.
    std::function<bool(std::string* why)> spawn;
    // Step 3.
    std::function<void()> release;
    // Step 4.
    std::function<RestartSignal()> poll;
    // Stops the new window: a request, or with `force` a kill.
    std::function<void(bool force)> stop;
    // Whether the stopped window has ended (and been waited for).
    std::function<bool()> ended;
    // Takes the lock and the hotkey back, takes back the kept drafts and lets the writer go on. False, with why, if the
    // lock is now another window's.
    std::function<bool(std::string* why)> reclaim;
    // Step 5.
    std::function<void()> exit;
    // Says why the restart failed; the old window carries on.
    std::function<void(const std::string& why)> failed;
};

enum class RestartPhase {
    Idle,       // no restart, or one that failed and is over
    Waiting,    // the new window is starting; the old one holds no lock
    Stopping,   // the new window failed and is being stopped
    Exiting,    // the new window is up; the old one ends
};

class ClientRestart {
public:
    explicit ClientRestart(RestartPorts ports) : ports_(std::move(ports)) {}

    // /restart at `now` (seconds). False, with the port's reason told through failed, if it could not start; also false
    // while a restart is already under way.
    bool begin(double now);
    // Time is `now`: polls the new window, and acts on what it said, its deadline or a stopped window's end.
    void tick(double now);

    RestartPhase phase() const { return phase_; }
    // Whether a restart is under way: the window plays no sound and saves nothing meanwhile.
    bool busy() const { return phase_ == RestartPhase::Waiting || phase_ == RestartPhase::Stopping; }

private:
    void fail(double now, std::string why);
    RestartPorts ports_;
    RestartPhase phase_ = RestartPhase::Idle;
    double deadline_ = 0;
    bool killed_ = false;
    std::string why_;
};

// The OS's part. macOS and Linux: a socket pair, posix_spawn, signals and waitpid. Windows: an anonymous pipe, the old
// window's process handle, CreateProcessW with a handle list, and TerminateProcess; the handshake's rules are the same
// (ClientRestart, models/ClientRestart.tla). Windows has no request to end that a window honours (its overlay hides on a
// close, AGENTS.md), so there stop is the kill either way: the model's OldKills, taken at once.
// The executable this process runs, as it was started: inside the app bundle on macOS. UTF-8. Empty if unknown.
std::string currentExecutable();

// A new window started from `program` with `args`, with one end of a socket pair as NEXUS_RESTART_FD, in a process
// group of its own (so that the end of the old window's launchd job does not end it), and only stdin, stdout and stderr
// open besides. The other end stays here, non-blocking. On Windows `program` is UTF-8 and `args` are as main's argv
// read them (the ANSI code page); the new window inherits the pipe's write end and a handle to this process and nothing
// else, breaks away from this process's job where the job allows it, and may take the foreground.
class RestartChild {
public:
    RestartChild() = default;
    ~RestartChild();
    RestartChild(const RestartChild&) = delete;
    RestartChild& operator=(const RestartChild&) = delete;
    bool start(const std::string& program, const std::vector<std::string>& args, std::string* why);
    RestartSignal poll();
    void stop(bool force);
    bool ended();
private:
#if defined(_WIN32)
    void* process_ = nullptr;   // HANDLE
    void* pipe_ = nullptr;      // HANDLE: the read end
#else
    int pid_ = -1;
    int fd_ = -1;
    bool reaped_ = false;
#endif
};

// The new window's end: the descriptor from NEXUS_RESTART_FD, taken from the environment (so the window's own
// children never see it) and closed on exec.
class RestartParent {
public:
    // Takes NEXUS_RESTART_FD from the environment. False if there is none: a launch that is no restart.
    bool take();
#if defined(_WIN32)
    bool restarting() const { return pipe_ != nullptr; }
#else
    bool restarting() const { return fd_ >= 0; }
#endif
    // Step 4: "R".
    void ready();
    // Whether the old window has ended (its end of the socket closed), after ready.
    bool parentGone();
    void close();
#if defined(_WIN32)
    RestartParent() = default;
    ~RestartParent() { close(); }
    RestartParent(RestartParent&& other) noexcept;
    RestartParent& operator=(RestartParent&& other) noexcept;
    RestartParent(const RestartParent&) = delete;
    RestartParent& operator=(const RestartParent&) = delete;
private:
    void* pipe_ = nullptr;      // HANDLE: the write end
    void* parent_ = nullptr;    // HANDLE: the old window's process
#else
private:
    int fd_ = -1;
#endif
};

} // namespace nexus
