// Whether an AI can run, looked at before anything is started: v1.0.80's health check up to its probe
// (src/server/ai_health.h before()). It looks, in v1's order, at what a session's start needs and stops at the first
// thing missing: its instance is on this machine; it has a harness, with a program in driver-launch.json; an account;
// the program is there and executable; its directory is one and can be listed by this process (on macOS never opened
// where privacy guards it with no grant yet, so that no prompt comes up); its provider can be reached; its account is
// signed in. What it finds is facts (sync::AiReadyCause); scripts/views/ai_readiness.star words them.
//
// v1 then starts the driver with --check. v2's drivers have no check mode yet, so with nothing above in the way the
// verdict is Ready only for an AI that has answered a turn since these facts last changed (AiSubject::proven), and
// Unknown ("unproven") otherwise: never a guess. What v1 looks at here and v2's wall decides at a start (a work
// directory the wall refuses) is left to the wall.
#pragma once

#include "app/sync/ai_readiness.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::engine {

// What one AI's check looks at (v1 health::Subject).
struct AiSubject {
    std::string name;
    std::string harness;         // the harness its driver runs, else its account's provider
    bool needs_program = true;   // false for the Mock harness, which has none
    std::string binary;          // the harness's program; empty: driver-launch.json has none
    std::string account;         // the account its sessions run on, else the one a new session starts on
    bool signed_in = true;       // false once the account's provider refused its login
    bool credits_out = false;    // its account is out of credits, which is no break
    bool unreachable = false;    // its account's provider could not be reached and none has answered since
    std::string cwd;             // where its sessions work
    std::string machine;         // its default instance's machine; empty: no instance
    bool here = true;            // that instance is on this machine (or it has none)
    std::vector<std::string> reads;  // directories it is given to read (its old homes)
    std::string default_home;
    bool proven = false;         // it answered a turn since the facts above last changed
};

// A subject's facts as one string, `proven` left out: a change of it is a change the book is told of.
[[nodiscard]] std::string ai_subject_fingerprint(const AiSubject& s);

enum class AiPlace { Ordinary, OtherVolume, NetworkVolume, ProtectedFolder };
enum class AiGrant { Granted, Refused, Unasked };

// The files, as this process sees them (v1 health::FileLook). Each may touch a disk, so the engine calls them off its
// loop.
class AiFileLook {
public:
    virtual ~AiFileLook() = default;
    virtual int listable(const std::string& dir) = 0;       // 0, or the errno opening and reading it gave
    virtual int executable(const std::string& path) = 0;    // 0, or the errno
    virtual AiPlace place(const std::string& path) = 0;     // asks macOS privacy nothing
    virtual AiGrant privacy(const std::string& path, AiPlace place) = 0;  // a preflight: never a prompt
    virtual bool mac() const = 0;
};
[[nodiscard]] AiFileLook& real_ai_files();

// The system's name for an errno the checks meet ("ENOENT"), else its number.
[[nodiscard]] std::string errno_name(int err);

// How long a check may take before it is given up as Unknown (v1 kProbeMs): a directory on a dead network mount.
inline constexpr std::uint64_t kAiCheckMs = 20'000;

[[nodiscard]] sync::AiVerdict check_ai(const AiSubject& s, AiFileLook& files);

}  // namespace nexus::app::engine
