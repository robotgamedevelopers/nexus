// The server's timers and limits (src/policy/limits.h, docs/policy.md "Server timers and limits"): the shipped policy
// gives today's values; a value outside its range, an unknown key and a value that is not a whole number are refused
// whole, never clamped; and a change read again from the policy (LimitsSource, its clock an argument) reaches the part
// that holds the timer: the readiness book's rechecks, the sign-in desk's deadline, and (tests/server/supervisor_test.cpp
// recover_limits) a supervisor's recovery. Pure logic: no files, no clock, no network, no processes.
#include <cstdio>
#include <string>
#include <vector>

#include "policy/host.h"
#include "policy/limits.h"
#include "server/ai_readiness.h"
#include "sync/signin.h"

namespace {
int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using nexus::policy::ServerLimits;
using nexus::policy::parseServerLimits;

bool refused(const std::string& json, const std::string& mentions) {
    ServerLimits l;
    l.newLimitMs = 12345;  // untouched on a refusal
    std::string why;
    const bool ok = parseServerLimits(json, l, why);
    return !ok && l.newLimitMs == 12345 && why.find(mentions) != std::string::npos;
}
}  // namespace

int main() {
    // The shipped policy (no applied bundle) gives exactly the built-in defaults: today's behaviour, unchanged.
    nexus::policy::Host server("server");
    std::string why;
    const std::string stock = nexus::policy::serverLimitsJson(server, {}, why);
    CHECK(why.empty());
    ServerLimits shipped;
    CHECK(parseServerLimits(stock, shipped, why) && why.empty());
    CHECK(shipped == ServerLimits{});
    // Every key the table knows is in config.json, and the other way round (an unknown key is refused above).
    for (const auto& k : nexus::policy::limitKeys())
        CHECK(stock.find(std::string("\"") + k.name + "\"") != std::string::npos);
    CHECK(stock.find(nexus::policy::kBackoffKey) != std::string::npos);
    // The defaults are the values the parts held as constants.
    CHECK(shipped.readyRecheckMs == nexus::server::kReadyRecheckMs);
    CHECK(shipped.notReadyRecheckMs == nexus::server::kNotReadyRecheckMs);
    CHECK(shipped.signInDeadlineMs == nexus::sync::kSignInDeadlineMs);
    CHECK(shipped.maxRecoveries == 3 && shipped.recoveryWindowMs == 10 * 60'000 && shipped.probeMs == 20'000);

    // Pin the pre-policy intervals independently of the fallback table and stock config.
    CHECK(shipped.newLimitMs == 30000 && shipped.loginCheckMs == 3600000);
    CHECK(shipped.probesAtOnce == 3 && shipped.notReadyRecheckMs == 30000 && shipped.readyRecheckMs == 900000);
    CHECK(shipped.signInDeadlineMs == 600000 && shipped.signInKillGraceMs == 2000);
    CHECK(shipped.signInHelperMs == 2000 && shipped.signInReplayMs == 5000);
    CHECK(shipped.busDeliveryTimeoutMs == 8000 && shipped.busReleaseWaitMs == 5000);
    CHECK(shipped.busRetryMs == 2000 && shipped.busRefusedRetryCapMs == 30000);
    CHECK(nexus::policy::timerText(shipped.probeMs) == "20 s");
    CHECK(nexus::policy::timerText(1501) == "1501 ms");

    // Different values expose swapped keys even where the defaults coincide (helper, grace, retry).
    ServerLimits distinct;
    CHECK(parseServerLimits(R"({
        "new_limit_ms": 1100, "probe_ms": 1200, "probes_at_once": 4,
        "not_ready_recheck_ms": 1300, "ready_recheck_ms": 1400, "login_check_ms": 61000,
        "signin_deadline_ms": 11000, "signin_kill_grace_ms": 1500,
        "signin_helper_ms": 1600, "signin_replay_ms": 1700,
        "bus_delivery_timeout_ms": 1800, "bus_retry_ms": 1900,
        "bus_refused_retry_cap_ms": 2100, "bus_release_wait_ms": 4100
    })", distinct, why));
    CHECK(distinct.newLimitMs == 1100 && distinct.probeMs == 1200 && distinct.probesAtOnce == 4);
    CHECK(distinct.notReadyRecheckMs == 1300 && distinct.readyRecheckMs == 1400 && distinct.loginCheckMs == 61000);
    CHECK(distinct.signInDeadlineMs == 11000 && distinct.signInKillGraceMs == 1500);
    CHECK(distinct.signInHelperMs == 1600 && distinct.signInReplayMs == 1700);
    CHECK(distinct.busDeliveryTimeoutMs == 1800 && distinct.busRetryMs == 1900);
    CHECK(distinct.busRefusedRetryCapMs == 2100 && distinct.busReleaseWaitMs == 4100);

    // Refusals, each naming its key; nothing clamped.
    CHECK(refused("{\"probe_ms\": 999}", "probe_ms"));
    CHECK(refused("{\"probe_ms\": 600001}", "refused, not clamped"));
    CHECK(refused("{\"max_recoveries\": -1}", "max_recoveries"));
    CHECK(refused("{\"max_recoveries\": 1.5}", "whole number"));
    CHECK(refused("{\"max_recoveries\": \"3\"}", "whole number"));
    CHECK(refused("{\"probe_secs\": 20}", "probe_secs"));
    CHECK(refused("{\"bus_release_wait_ms\": 3999}", "bus_release_wait_ms"));
    CHECK(refused("{\"recovery_backoff_ms\": []}", "recovery_backoff_ms"));
    CHECK(refused("{\"recovery_backoff_ms\": [10, 3600001]}", "recovery_backoff_ms"));
    CHECK(refused("[1]", "object"));
    // A good partial edit keeps the defaults of the keys it leaves out.
    ServerLimits edited;
    CHECK(parseServerLimits("{\"probe_ms\": 5000, \"recovery_backoff_ms\": [1, 2]}", edited, why));
    CHECK(edited.probeMs == 5000 && edited.maxRecoveries == 3 && edited.recoveryBackoffMs == std::vector<std::uint64_t>({1, 2}));

    // A nexus_* tool's answer (docs/policy.md "A tool answer too large for one turn"): the drivers' defaults, each
    // bounded, the head never more than the answer, and the line each driver is started with.
    CHECK(shipped.toolAnswerBytes == 65536 && shipped.toolHeadBytes == 8192 && shipped.toolSpillFileBytes == 64ull << 20 &&
          shipped.toolSpillKeep == 32);
    CHECK(nexus::policy::toolAnswerEnv(shipped) == "answer=65536,head=8192,file=67108864,keep=32");
    CHECK(refused("{\"tool_answer_bytes\": 98305}", "tool_answer_bytes"));
    CHECK(refused("{\"tool_spill_keep\": 0}", "tool_spill_keep"));
    CHECK(refused("{\"tool_answer_bytes\": 8192, \"tool_head_bytes\": 8193}", "tool_head_bytes"));
    ServerLimits spill;
    CHECK(parseServerLimits("{\"tool_head_bytes\": 1024, \"tool_spill_keep\": 4}", spill, why));
    CHECK(nexus::policy::toolAnswerEnv(spill) == "answer=65536,head=1024,file=67108864,keep=4");

    // A sub-agent shown stalled after no step for child_stall_ms (15 minutes shipped; at least a minute, at most a day).
    CHECK(shipped.childStallMs == 15 * 60'000);
    CHECK(std::string(nexus::policy::kChildStallVariable) == "NEXUS_CHILD_STALL_MS");
    CHECK(refused("{\"child_stall_ms\": 59999}", "child_stall_ms"));
    CHECK(refused("{\"child_stall_ms\": 86400001}", "child_stall_ms"));
    ServerLimits stall;
    CHECK(parseServerLimits("{\"child_stall_ms\": 120000}", stall, why) && stall.childStallMs == 120000);
    // A turn shown stalled (server/turn_stall.h): 20 minutes and 2 messages shipped; at least a minute and one message.
    CHECK(shipped.turnStallMs == 20 * 60'000 && shipped.turnStallMessages == 2);
    CHECK(refused("{\"turn_stall_ms\": 59999}", "turn_stall_ms"));
    CHECK(refused("{\"turn_stall_messages\": 0}", "turn_stall_messages"));
    CHECK(refused("{\"turn_stall_messages\": 1001}", "turn_stall_messages"));
    CHECK(parseServerLimits("{\"turn_stall_ms\": 300000, \"turn_stall_messages\": 1}", stall, why) &&
          stall.turnStallMs == 300000 && stall.turnStallMessages == 1);

    // A change through the policy, read again on an injected clock: the old values until the clock reaches the next read.
    std::string policyText = "{}";
    std::vector<std::string> said;
    nexus::policy::LimitsSource source(
        [&](std::string&) { return policyText; }, [&](const std::string& w) { said.push_back(w); }, 1000);
    CHECK(source.get(0).readyRecheckMs == 900'000 && source.generation() == 0);
    policyText = "{\"ready_recheck_ms\": 60000, \"not_ready_recheck_ms\": 2000, \"signin_deadline_ms\": 20000}";
    CHECK(source.get(999).readyRecheckMs == 900'000);
    const ServerLimits& now = source.get(1000);
    CHECK(now.readyRecheckMs == 60'000 && source.generation() == 1);

    // The readiness book rechecks at the policy's times from the verdict after the change.
    nexus::server::ReadinessBook book;
    book.notReadyRecheckMs = now.notReadyRecheckMs;
    book.readyRecheckMs = now.readyRecheckMs;
    book.track({"ada", "bo"});
    for (const auto& t : book.due(2))
        book.finish(t, t.ai == "ada" ? nexus::server::Verdict{nexus::sync::Readiness::Ready, {}, {}, {}}
                                     : nexus::server::Verdict{nexus::sync::Readiness::NotReady, "no", "fix", "static"},
                    1000);
    CHECK(book.tick(1000 + 1999).empty());
    CHECK(book.tick(1000 + 2000) == std::vector<std::string>{"bo"});
    CHECK(book.tick(1000 + 60'000) == std::vector<std::string>{"ada"});

    // The sign-in desk's deadline is the policy's from the next claim.
    nexus::sync::SignInDesk desk;
    desk.setDeadlineMs(now.signInDeadlineMs);
    desk.need(1, "work", "claude");
    desk.claim(1, "w1", 5000);
    CHECK(desk.deadline() && *desk.deadline() == 5000 + 20'000);

    // A bad edit is refused: the values in use stay, and it is said once however often it is read.
    policyText = "{\"ready_recheck_ms\": 5}";
    const std::uint64_t generation = source.generation();
    CHECK(source.get(2000).readyRecheckMs == 60'000 && source.get(3000).readyRecheckMs == 60'000);
    CHECK(source.generation() == generation && said.size() == 1 && said[0].find("ready_recheck_ms") != std::string::npos);
    std::string reloadWhy;
    bool changed = true;
    CHECK(!source.reload(reloadWhy, changed) && !changed && reloadWhy.find("ready_recheck_ms") != std::string::npos);
    // Put right, it is taken at the next read.
    policyText = "{\"ready_recheck_ms\": 70000}";
    CHECK(source.reload(reloadWhy, changed) && changed && source.current().readyRecheckMs == 70'000);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("server limits: the shipped policy keeps today's values; bad edits are refused whole; a changed value reaches its part\n");
    return 0;
}
