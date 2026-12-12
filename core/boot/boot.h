// nexus core, layer 2: boot and fallback core (docs/design/nexus-2.md, "Updating core from home"). Plain C++ over
// layer 1 (platform/platform.h); held to its rules by core/models/CoreBoot.tla, and bound to it by the trace check of
// core/tests/boot_walk.cpp (CoreBootTrace.tla).
//
// The layout under the root (~/.nexus/core):
//   boot                 the launcher: a copy of a core executable, placed once by install_boot and run by launchd or
//                        systemd as `boot boot <root>`; it is not replaced by `core install`
//   cores/<id>/core      a placed build (core.exe on Windows); <id> is its content's 64-bit FNV-1a, 16 hex digits.
//                        A placed build is never changed. Beside it, its marks: `tried` (written before its first
//                        start), `good` (written by the build itself, through mark_good, once its own checks pass),
//                        `refused` (why its first start failed; it is never started again)
//   current, fallback    links: each a file naming one build. `current` is written only by install; `fallback` only
//                        by the launcher, and only ever to a build with its `good` mark
//   boot.lock, install.lock   one launcher at a time; one install at a time
//
// The launcher starts `current` when it is good. When `current` has never been started it writes `tried`, starts it,
// and waits for its `good` mark: the mark makes it the fallback; an exit before the mark, or no mark by the
// deadline (its group killed and reaped first), refuses it and starts the fallback instead. A `current` that is
// `tried` but neither good nor refused had its first start cut short (the launcher or the host died): it is refused.
// A build is started as `<root>/cores/<id>/core run <root> <id>`, its standard input the launcher's lifeline (the
// other end of a pair the launcher holds): when its input ends, the launcher is gone and the build exits.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "platform/platform.h"

namespace nexus::core::boot {

using platform::Status;

extern const char* const launchd_label;  // the launchd job, and its plist's name with ".plist"
extern const char* const systemd_unit;   // the systemd user unit's file name

// Time, passed in: the launcher's deadline is measured on it, and tests and the walk pass their own.
class Clock {
public: virtual ~Clock() = default;
    virtual std::int64_t now_ms() = 0;
    virtual void sleep_ms(int ms) = 0;
};
Clock& system_clock();  // a monotonic clock and a real sleep

// The steps the code reports as it completes each, named as CoreBoot.tla's actions are.
enum class Step { start = 1, prepromote, spawnfirst, spawn, seen, ended, deadline, judge, promote, place, link, termstop, judgebusy };

// Tests and the walk only: told each step with the build it names and, after start and judge, the launcher's next
// step ("prepromote", "spawn", "spawnfirst", "promote"). With stop_after n the call returns right after the n-th step,
// as a process that died there would stop (its core is then killed and reaped as the lifeline would end it).
class Observer {
public: virtual ~Observer() = default;
    virtual void seen(Step step, const std::string& id, const char* next) = 0;
    int stop_after = 0;
};

struct LaunchOptions {
    std::int64_t deadline_ms = 60000;  // a first start's time to write its `good` mark
    int poll_ms = 100;                 // how often a first start is looked at
};

// `core install`: places the build at `executable` under the root (made if missing; a build already placed is kept)
// and points `current` at it; `id` is set to its id. The switch is at the launcher's next start. Refusals: busy
// (another install), not_found (no such executable, no such parent of the root), invalid (a build refused before),
// exists (already current), too_long (past 256 MiB), os.
Status install(const std::string& root, const std::string& executable, std::string& id, Observer* observer = nullptr);

// Places the launcher at <root>/boot (boot.exe on Windows) from `executable`. Refusals: as install's.
Status install_boot(const std::string& root, const std::string& executable);

// Called by a build in its first start once its own checks pass. Refusals: invalid (not an id; a refused build),
// not_found (no such build placed), os.
Status mark_good(const std::string& root, const std::string& id);

// Reads the first-start attempt count from <root>/cores/<id>/tried (0 if absent/unreadable).
int first_starts(const std::string& root, const std::string& id);

// Advisory marker written by `launch` when `judge.lock` contention forces booting `fallback` without writing
// `refused` (cleared on any subsequent launch of `current` or non-busy fallback).
struct FallbackStatus {
    bool active = false;
    bool judge_lock_busy = false;
    std::string current_id;
    std::string fallback_id;
    std::string detail;
};
Status read_fallback_status(const std::string& root, FallbackStatus& out);

// Signal hooks for graceful SIGTERM/SIGINT stop and child reap in launch().
void install_stop_signals();
void clear_stop_signal();
void request_stop();

// One start: decides, starts a build, and returns when it has ended (`ended` its exit). Refusals: busy (another
// launcher), invalid (poll_ms <= 0 or deadline_ms < 0), not_found (no bootable build: no good `current` and no good
// `fallback`), os.
Status launch(const std::string& root, Clock& clock, const LaunchOptions& options, platform::ExitStatus& ended,
              Observer* observer = nullptr);

// The two service files, launchd's plist and systemd's user unit, each running `<boot> boot <root>` at login and
// again whenever it ends. Core writes them and never parses them. Refusals: invalid (not an absolute POSIX path, or a
// control character in one).
enum class Service { launchd, systemd };
Status service_text(Service kind, const std::string& boot, const std::string& root, std::string& out);

// The one program's verbs of this layer, `args` after the program's name: `boot ROOT` (the launcher: launch, again
// and again, a second apart), `install ROOT EXECUTABLE`, `install-boot ROOT EXECUTABLE`, `mark-good ROOT ID`,
// `service launchd|systemd PATH BOOT ROOT`. Returns the exit code: 0, 1 for a refusal (said on standard error), 2
// for a usage error.
int verb(const std::vector<std::string>& args);

}  // namespace nexus::core::boot
