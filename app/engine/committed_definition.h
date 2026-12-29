// Row 1.16 part 2b (t-sp-instructions): each AI's committed definition, read with git inside that AI's own wall.
//
// v1.0.80's launcher composes an AI's standing instructions from its registry row and the files of its home checkout
// as committed at HEAD^{commit} (policy/ai_identity.py resolve: `git -C <home>` rev-parse --show-toplevel, rev-parse
// --verify HEAD^{commit}, then per file ls-tree, cat-file -s and cat-file blob). v2 keeps that text in one place,
// drivers::read_committed_instructions; this loader runs the git it asks for through the walled runner
// (WalledProcessRunner, SeatWorkspace mode, as the AI's own seat), never on the engine loop and never unwalled for a
// walled AI. Each run's answer is kept, and the reader is run again over the answers so far: it either asks for the
// next git command or finishes, so the reader stays the one statement of v1's rules and the loop never waits.
//
// load_from_registry() is v1's whole resolve: the AI's row first, asked of nova-config through `registry` (off the loop
// too), then the git runs for the home and files it names. The registry's run counts as one of the load's runs.
//
// One load per session at a time. A new load for a session supersedes the one before (its runs' answers are dropped
// when they land); forget() drops a session's load. The state machine is app/engine/models/CommittedLoad.tla, bound
// to this code by app/tests/committed_definition_walk.cpp.
#pragma once

#include "app/drivers/memory_loader.h"
#include "app/engine/walled_runner.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::engine {

// v1's output(): each git run has 10 seconds (subprocess.run timeout=10).
inline constexpr std::uint64_t kCommittedGitTimeoutMs = 10000;
// The most runs one load makes: the registry's, two rev-parse, then three per file for at most 32 files (v1 resolve's
// bound).
inline constexpr std::size_t kCommittedMaxRuns = 1 + 2 + 3 * 32;

// Asks nova-config for `ai`'s row off the loop and gives its answer on the loop, once: ok with what it printed, or why
// it could not. A refusal returned here is a run that never went out, and `landed` is not called.
using RegistryLanded = std::function<void(bool ok, std::string answer_or_why)>;
using RegistryRead = std::function<core::platform::Status(const std::string& session_id, const std::string& ai,
                                                          RegistryLanded landed)>;

struct CommittedLoadConfig {
    // git's absolute path, found at engine open (find_git_program). Empty: every load is refused, saying so.
    std::string git_program;
    std::uint64_t timeout_ms = kCommittedGitTimeoutMs;
    // v1 resolve's own bound, as runs; the trace walk sets it lower to reach it.
    std::size_t max_runs = kCommittedMaxRuns;
};

enum class CommittedLoadPhase : std::uint8_t { Waiting = 0, Done = 1 };

struct CommittedLoadView {
    std::uint64_t generation = 0;
    CommittedLoadPhase phase = CommittedLoadPhase::Waiting;
    std::size_t runs = 0;           // git runs submitted for this load
    bool in_flight = false;         // a run of this load is out
    std::uint64_t stale_in_flight = 0;  // runs of superseded loads still out (their answers are dropped)
    std::string pronouns;           // the definition's, once it is known
};

// What a finished load gives: ok with the committed text, or the refusal, for the session it was for.
using CommittedLoadDone = std::function<void(const std::string& session_id, std::uint64_t generation,
                                             const drivers::Status& status,
                                             const drivers::CommittedInstructionsResult& result)>;

// The absolute path of `name` in the server's PATH, empty when it is not there.
std::string find_on_path(const std::string& name);

// git's absolute path, empty when there is none. It runs inside each AI's wall, so only one the wall lets it run counts, not
// the first a person's shell finds in his own folders: Homebrew's, /usr/local's, one of the PATH's, and last /usr/bin's,
// which on macOS is a shim that may start what the wall denies.
std::string find_git_program();
// The same, for a PATH, the wall's system roots, and what says that a file can be run.
std::string git_of(const std::string& path, const std::vector<std::string>& reach,
                   const std::function<bool(const std::string&)>& runs);

// The connection a session's runs go on: one bound to that session, so the walled runner resolves the seat and its
// directories from the session's own configuration (an AI with several tabs is never given another tab's roots).
using CommittedLoadConnection = std::function<AsyncConnectionTag(const std::string& session_id, const std::string& ai)>;

class CommittedDefinitionLoader {
public:
    CommittedDefinitionLoader(WalledProcessRunner& runner, CommittedLoadConnection conn, CommittedLoadConfig config,
                              CommittedLoadDone done, drivers::RealpathFn realpath_fn = nullptr,
                              RegistryRead registry = nullptr);

    // Starts (or supersedes) the load for `session_id`, whose AI is `def.ai_name`, run as that AI's seat. Returns the
    // load's generation. A load refused before any run (no git, a run the wall refuses) is finished at once, through
    // `done`, before this returns.
    std::uint64_t load(const std::string& session_id, drivers::CommittedInstructionsRequest def);

    // The same with the definition read from the registry first, for the AI whose configured driver is `harness`.
    std::uint64_t load_from_registry(const std::string& session_id, const std::string& ai, const std::string& harness);

    // Drops the session's load; an answer still out is dropped when it lands.
    void forget(const std::string& session_id);

    [[nodiscard]] std::optional<CommittedLoadView> view(const std::string& session_id) const;

private:
    struct Load {
        std::uint64_t generation = 0;
        drivers::CommittedInstructionsRequest def;
        std::map<std::vector<std::string>, drivers::GitExecResult> answers;
        CommittedLoadPhase phase = CommittedLoadPhase::Waiting;
        std::size_t runs = 0;
        bool in_flight = false;
        bool registry_owed = false;  // def names only the AI and its driver's harness until the registry answers
    };

    std::uint64_t begin(const std::string& session_id, Load fresh);
    void ask_registry(const std::string& session_id, Load& load);
    void registry_landed(const std::string& session_id, std::uint64_t generation, bool ok, std::string answer);
    // Drops an answer that belongs to a superseded or forgotten load; true when it did.
    bool drop_stale(const std::string& session_id, std::uint64_t generation);
    void advance(const std::string& session_id);
    void finish(const std::string& session_id, Load& load, const drivers::Status& status,
                const drivers::CommittedInstructionsResult& result);
    void landed(const std::string& session_id, std::uint64_t generation, std::vector<std::string> git_args,
                WalledRunResult result);

    WalledProcessRunner& runner_;
    CommittedLoadConnection conn_;
    CommittedLoadConfig config_;
    CommittedLoadDone done_;
    drivers::RealpathFn realpath_fn_;
    RegistryRead registry_;
    std::map<std::string, Load> loads_;
    std::map<std::string, std::uint64_t> stale_in_flight_;
    std::uint64_t next_generation_ = 1;
    // Each run's callback holds this weakly: one landing after the loader is gone does nothing.
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

}  // namespace nexus::app::engine
