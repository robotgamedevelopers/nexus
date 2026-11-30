#pragma once

// When the window tries an installed client module (client_reload.mm; models/ReloadRetry.tla). The installed app's
// marker names a revision; each install is a new marker file (its inode). The window tries each install it sees once,
// and an attempt ends one of three ways:
//
//   loaded        the module is in use: never tried again until another install
//   incompatible  it can never load in this window (another client host, another entry point): never tried again
//   failed        it may load later (the install was still being written, a read or a load failed): tried again,
//                 kReloadRetryFirstMs after the first failure, doubling, at most kReloadAttempts tries in all; then
//                 left until another install
//
// The window's own revision, which its executable holds, counts as loaded from the start, under any marker.
//
// No clock and no files: time is an argument (milliseconds of one clock that never goes back). The walk
// tests/model/reload_walk.cpp binds it to the model by a trace.

#include <cstdint>
#include <optional>
#include <string>

namespace nexus {

inline constexpr unsigned kReloadAttempts = 4;
inline constexpr std::uint64_t kReloadRetryFirstMs = 1000;

enum class ReloadOutcome : std::uint8_t { Loaded, Incompatible, Failed };
enum class ReloadState : std::uint8_t { Loaded, Incompatible, Trying, Retrying, GivenUp };

class ReloadAttempts {
public:
    explicit ReloadAttempts(std::string builtIn) : revision_(std::move(builtIn)) {}

    // The installed app names `revision` under the marker file `marker`: true when the window tries it now (a new
    // install, or a retry that is due), and the try counts. A call while a try runs is false.
    bool due(const std::string& revision, std::uint64_t marker, std::uint64_t now);
    // The end of the try `due` started.
    void ended(ReloadOutcome outcome, std::uint64_t now);
    // How long until a retry is due; nothing when none waits.
    std::optional<std::uint64_t> retryIn(std::uint64_t now) const;

    ReloadState state() const { return state_; }
    unsigned attempts() const { return attempts_; }
    const std::string& revision() const { return revision_; }
    std::uint64_t marker() const { return marker_; }

private:
    std::string revision_;
    std::uint64_t marker_ = 0;      // 0: any marker (the window's own revision)
    ReloadState state_ = ReloadState::Loaded;
    unsigned attempts_ = 0;
    std::uint64_t retryAt_ = 0;
};

}  // namespace nexus
