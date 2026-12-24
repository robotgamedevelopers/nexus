// Seeded trace walk of the turns Claude begins itself: the real DriverSessionManager and Claude adapter over an in-memory
// store and a fake process, with the walk playing Claude. Claude runs one turn at a time; a prompt written while its own
// turn runs is folded into that turn and gets no result of its own. Each step is one event; the code's state is recorded
// after it, and TLC checks the trace against models/AppOwnTurn.tla through models/AppOwnTurnTrace.tla.
//
// Usage: app_drivers_own_turn_walk SEED STEPS OUT.tla [--faulty-KIND]
//   KIND: writesatonce, stopforgets (DriverFaultToggles); the un-faulted model must refuse each.
#include "sessions.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

namespace {

const char* tb(bool b) { return b ? "TRUE" : "FALSE"; }
constexpr const char* kResult = R"({"type":"result","subtype":"success","is_error":false})";

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t steps = std::strtoull(argv[2], nullptr, 10);
    DriverFaultToggles faults;
    if (argc >= 5) {
        if (std::strcmp(argv[4], "--faulty-writesatonce") == 0) faults.prompt_into_own_turn = true;
        else if (std::strcmp(argv[4], "--faulty-stopforgets") == 0) faults.stop_forgets_unsent = true;
        else {
            std::fprintf(stderr, "own_turn_walk: unknown argument %s\n", argv[4]);
            return 2;
        }
    }
    auto next_rand = [&seed]() -> std::uint32_t {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((seed >> 32) & 0xFFFFFFFFu);
    };

    enum class Runs { Idle, Own, Prompt };
    Runs claude = Runs::Idle;
    std::uint64_t asked = 0;    // the person's prompts so far; each names its number
    std::uint64_t written = 0;  // the last of them that reached Claude
    MockProcessHost host([&](std::string_view line) {
        if (line.find("PERSON-") != std::string_view::npos) {
            written = asked;
            if (claude == Runs::Idle) claude = Runs::Prompt;  // else folded into what runs
        }
        return std::vector<std::string>{};
    });
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<DriverSessionManager> mgr;
    if (!st::Store::open(mem, "own-turn-walk", st::OpenOptions{}, store).is_ok() ||
        !DriverSessionManager::open(*store, host, "srv-own-turn", "/srv", mgr, faults).is_ok()) {
        return 1;
    }
    mgr->set_admin_authority([](const std::string&) { return true; });
    SessionConfig cfg;
    cfg.session_id = "s";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    cfg.account_home = "/srv/fixture-account";
    cfg.include_project_tools = false;
    if (!mgr->create_or_update_session(cfg).is_ok()) return 1;

    std::uint64_t now = 1000;  // ms
    std::uint64_t reset_s = 0, said = 0;
    bool had = false;
    int held_done = 0;  // the walk keeps to the model's bound
    std::vector<std::string> trace;
    std::map<std::string, int> kinds;
    const auto say = [&](const std::string& line) {
        host.enqueue_stdout_all(line);
        return mgr->poll_session("s", 0, now).is_ok();
    };
    const auto text = [&] {
        return R"({"type":"assistant","message":{"id":"m)" + std::to_string(++said) +
               R"(","content":[{"type":"text","text":"words"}]}})";
    };
    const auto record = [&](const std::string& op) {
        const SessionSnapshot& s = *mgr->session("s");
        const char* turn = s.open_turn == 0 ? "none" : s.open_turn_is_wake ? "wake" : "person";
        const bool waits = s.open_turn != 0 && !s.open_turn_is_wake && written != asked && !s.stopped_by_person;
        const bool held = !s.held_wake.empty();
        if (!held) held_done = 0;
        trace.push_back("[op |-> \"" + op + "\", claude |-> \"" +
                        (claude == Runs::Idle ? "idle" : claude == Runs::Own ? "own" : "prompt") + "\", turn |-> \"" +
                        turn + "\", waits |-> " + tb(waits) + ", hold |-> " + tb(s.credits.holds(now)) +
                        ", stopped |-> " + tb(s.stopped_by_person) + ", held |-> " + tb(held) + ", busy |-> " +
                        tb(!mgr->upgrade_work("s").empty()) + "]");
        ++kinds[op];
    };
    for (std::uint64_t n = 0; n < steps * 50 && trace.size() < steps; ++n) {
        now += 10;
        const SessionSnapshot& s = *mgr->session("s");
        const std::uint32_t roll = next_rand() % 100;
        if (roll < 25) {
            if (claude != Runs::Idle || s.open_turn != 0 || !had || held_done >= 2) continue;
            claude = Runs::Own;
            if (!say(text())) return 1;
            record("ownstart");
        } else if (roll < 50) {
            if (claude == Runs::Idle) continue;
            const bool own = claude == Runs::Own;
            const bool throttled = !own && next_rand() % 2 == 0;
            claude = Runs::Idle;  // before its result is read: what is written on it is a turn of its own
            if (own && s.open_turn == 0 && !s.held_wake.empty()) ++held_done;
            if (throttled) {
                reset_s = now / 1000 + 1000;
                if (!say(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"overage_window","resetsAt":)" +
                         std::to_string(reset_s) + "}}") ||
                    !say(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"rate limited"})"))
                    return 1;
            } else {
                if (!own && !say(text())) return 1;
                if (!say(kResult)) return 1;
            }
            record(own ? "ownend" : throttled ? "throttled" : "promptend");
        } else if (roll < 72) {
            if (s.open_turn != 0) continue;
            ++asked;
            if (!mgr->submit_prompt("s", "PERSON-" + std::to_string(asked), nullptr, false, now).is_ok()) return 1;
            had = true;
            record("person");
        } else if (roll < 84) {
            if (!mgr->blank_slate("s").is_ok()) return 1;
            record("stop");
        } else if (roll < 94) {
            if (!s.credits.holds(now)) continue;
            now = reset_s * 1000 + 1;
            if (!mgr->poll_session("s", 0, now).is_ok()) return 1;
            record("holdends");
        } else {
            if (!had) continue;
            host.exit_all(1);
            claude = Runs::Idle;
            had = false;
            for (int i = 0; i < 4; ++i) (void)mgr->poll_session("s", 0, now += 300);
            if (mgr->session("s")->driver_alive) return 1;
            record("dies");
        }
    }
    if (trace.size() < steps) {
        std::fprintf(stderr, "own_turn_walk: stuck after %zu records\n", trace.size());
        if (argc < 5) return 1;
    }
    std::ofstream f(argv[3]);
    f << "------------------------- MODULE AppOwnTurnTraceData -------------------------\n"
         "\\* Written by app/drivers/tests/own_turn_walk.cpp, for AppOwnTurnTrace.tla.\n"
         "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) f << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    f << ">>\n=============================================================================\n";
    f.close();
    for (const auto& [k, v] : kinds) std::printf("%s %d, ", k.c_str(), v);
    std::printf("\nrecords %zu\n", trace.size());
    return f ? 0 : 1;
}
