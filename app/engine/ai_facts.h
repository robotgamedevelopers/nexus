// The facts of each AI, kept by the server and shown to its windows (PORT.md piece D2): the `ai_info` records
// (app/sync/ai_info.h). Its accounts come from accounts.json and ais.json at open. An account needs a sign-in from the
// moment its provider refuses it in this run of the server until a session on it answers or it signs in (v1
// Hub::refused_): one fact per account, which a session's hold lifted or carried over a restart says nothing of. Whether the AI can run comes from the checks
// (app/engine/ai_checks.h) through v1's readiness book (app/sync/ai_readiness.h). The checks look at the disk, so they
// run as async jobs, off the engine's loop. A record is written only when it changed.
#pragma once

#include "app/drivers/sessions.h"
#include "app/engine/ai_checks.h"
#include "app/engine/async_jobs.h"
#include "app/engine/roster_settings.h"
#include "app/migration/v1_types.h"
#include "app/store/store.h"
#include "app/sync/ai_readiness.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::engine {

struct AiFactsConfig {
    migration::V1Registry registry;
    std::map<std::string, std::string> binaries;   // driver-launch.json: provider to program
    std::string state_dir;
    RosterContext roster;                          // the login's home and this machine's names
    // Null: the real files, off the loop. A test's look (or a mock process host's) is asked on the loop.
    std::shared_ptr<AiFileLook> look;
};

class AiFacts {
public:
    // Submits a check; false when it could not be (the AI is then checked again later).
    using Submit = std::function<bool(AsyncJobSpec spec)>;

    AiFacts(store::Store& store, AiFactsConfig config, Submit submit);

    // Writes each AI's record afresh (nothing a former run found stands) and erases those ais.json no longer names.
    [[nodiscard]] store::Status open();
    // A session as the loop's poll left it. `live`: a tab a window may show, whose account judges its AI; every
    // session's hold counts for its account.
    void session_seen(const drivers::SessionSnapshot& snap, std::uint64_t sid, bool live);
    // The account signed in: nothing refuses it any more.
    void signed_in(const std::string& account);
    // The person prompted the AI: one shown not ready is checked again now.
    void prompted(const std::string& ai);
    // Starts the checks due, and writes what changed.
    [[nodiscard]] store::Status tick(std::uint64_t now_ms);
    // Whether the last check found the AI cannot run (its idle sessions then show down, as v1 Hub::refresh).
    [[nodiscard]] bool not_ready(const std::string& ai) const;

    // The AI's accounts in link order, and of those its subscriptions of its harness's provider that are signed in and
    // that no session found out of credits (v1 Hub::subscriptionsFor, usable).
    [[nodiscard]] std::vector<std::string> linked(const std::string& ai) const;
    [[nodiscard]] std::vector<std::string> usable_subscriptions(const std::string& ai, const std::string& provider) const;
    // Linked to the AI and signed in.
    [[nodiscard]] bool usable(const std::string& ai, const std::string& account) const;

    // What the next check of the AI would look at.
    [[nodiscard]] AiSubject subject(const std::string& ai) const;
    [[nodiscard]] sync::AiInfoRecord record(const std::string& ai) const;

private:
    struct SeenSession {
        std::string ai;
        std::string account;
        std::string harness;
        std::string binary;
        std::string cwd;
        std::vector<std::string> reads;
        bool mock = false;
        bool live = false;
        bool held = false;
        bool credits_out = false;
        bool unreachable = false;
        std::uint64_t answered = 0;   // no turn up to this one is news: answered and counted, failed, or of a former run
        bool operator==(const SeenSession& o) const noexcept {
            return ai == o.ai && account == o.account && harness == o.harness && binary == o.binary && cwd == o.cwd &&
                   reads == o.reads &&
                   mock == o.mock && live == o.live && held == o.held && credits_out == o.credits_out &&
                   unreachable == o.unreachable && answered == o.answered;
        }
    };

    [[nodiscard]] std::size_t index_of(const std::string& ai) const;
    [[nodiscard]] const migration::V1Account* account(const std::string& name) const;
    [[nodiscard]] bool refused(const std::string& account) const { return refused_.count(account) != 0; }
    [[nodiscard]] bool out_of_credits(const std::string& account) const;
    void look_again();   // the book is told of each AI whose subject changed
    void start(const sync::AiCheckTicket& ticket, std::uint64_t now_ms);
    void take(const sync::AiCheckTicket& ticket, const sync::AiVerdict& verdict, std::uint64_t now_ms);
    [[nodiscard]] store::Status publish();

    store::Store& store_;
    AiFactsConfig config_;
    Submit submit_;
    std::vector<RosterAiSettings> settings_;             // by place in registry.ais
    sync::ReadinessBook book_;
    std::map<std::uint64_t, SeenSession> sessions_;
    std::map<std::string, std::string> looked_;          // each AI's subject, as last told to the book
    std::set<std::string> refused_;                      // accounts whose provider refused their login
    std::set<std::string> unreachable_;                  // accounts whose provider could not be reached
    std::set<std::uint64_t> answers_;                    // sessions that answered since the last look
    // AIs that answered since their subject last changed. A change takes the proof away for good: facts that change
    // back are not the facts it was given under (app/engine/models/EngineAiFacts.tla ReadyIsProven).
    std::set<std::string> proven_;
    std::uint64_t now_ms_ = 0;                           // the last tick's
    bool dirty_ = true;
};

}  // namespace nexus::app::engine
