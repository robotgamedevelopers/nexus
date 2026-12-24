// A sprint tick stopped at any point leaves nothing behind, and the next one ends where a tick never stopped ends:
// nothing lost, nothing done twice, no card or claim stuck (app/engine/script_commit.h, models/ScriptCommit.tla).
//
// The real engine, store, bus and sprint scripts. The tick under test deals a card (a card, a consumer and a row, the
// seat's claim, and its DEAL message) and finds a stream with nothing left to do (its record, and the coordinator's
// STREAM DONE). First the script itself is stopped at every reading of its clock, so before and after each of its host
// calls. Then the process ends at every step between the commit and the last message, and is started again.
//
// Unit test: held clocks, no sockets, no network; the state lives in the test's own directory.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;

namespace {

const std::string kSha(40, 'a');
constexpr const char* kVerbs = "scripts/sprint/mcp_verbs.star";
constexpr const char* kRun = "scripts/sprint/run.star";

class FixedClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return 1'796'000'000'000ULL; }
};

// A script's clocks: they stand still, and jump an hour at the reading the test chooses.
struct StopClock {
    std::uint64_t left = 0;   // readings until the jump; 0: never
    std::uint64_t now_us = 1;
    static void read(void* self, std::uint64_t* cpu, std::uint64_t* wall) {
        auto* c = static_cast<StopClock*>(self);
        if (c->left != 0 && --c->left == 0) c->now_us += 3'600'000'000ULL;
        *cpu = *wall = c->now_us;
    }
};

std::string rpc(engine::UnifiedServerEngine& eng, const std::string& caller, const std::string& mod,
                const std::string& fn, const std::string& args) {
    return eng.handle_rpc(caller, "{\"op\":\"starlark.call\",\"module\":\"" + mod + "\",\"fn\":\"" + fn +
                                      "\",\"args\":" + args + "}");
}

bool verb(engine::UnifiedServerEngine& eng, const std::string& caller, const std::string& args) {
    const std::string r = rpc(eng, caller, kVerbs, "dispatch", args);
    const bool ok = r.find("\"ok\":true,\"result\":{\"ok\":true") != std::string::npos ||
                    (r.rfind("{\"ok\":true", 0) == 0 && r.find("\"ok\":false") == std::string::npos);
    if (!ok) std::fprintf(stderr, "%s %s: %s\n", caller.c_str(), args.c_str(), r.c_str());
    return ok;
}

bool tick(engine::UnifiedServerEngine& eng, std::string& answer) {
    answer = rpc(eng, "rowan", kRun, "run_tick", "[1000]");
    return answer.rfind("{\"ok\":true", 0) == 0;
}

// Everything a tick can change, without the store's version numbers.
std::string state_of(engine::UnifiedServerEngine& eng) {
    std::string out;
    for (const auto& r : eng.store().list("sprint")) {
        out += r.key + " = " + std::string(r.value.begin(), r.value.end()) + "\n";
    }
    for (const auto& m : eng.bus().snapshot().messages) {
        if (m.subject != "DEAL" && m.subject.rfind("STREAM", 0) != 0) continue;
        out += "message " + m.from_ai + " > " + m.to_ai + " " + m.subject + " " + m.body + "\n";
    }
    for (const char* seat : {"rowan", "emma"}) {
        for (const auto& e : eng.owned_ledger().list(seat)) out += std::string("claim ") + seat + " " + e.what + "\n";
    }
    return out;
}

std::size_t count_of(const std::string& text, const std::string& part) {
    std::size_t n = 0;
    for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
    return n;
}

bool make_home(const std::string& dir) {
    const std::string accounts =
        "{\"version\":3,\"owner\":\"person\",\"workspace_org\":\"example-org\","
        "\"accounts\":[{\"name\":\"acc-main\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    const std::string ais =
        "{\"version\":2,\"ais\":[{\"name\":\"rowan\",\"accounts\":[\"acc-main\"],\"admin\":true},"
        "{\"name\":\"emma\",\"accounts\":[\"acc-main\"],\"admin\":false}]}";
    return platform::durable_make_directory(dir).ok() && platform::durable_make_directory(dir + "/nexus-config").ok() &&
           platform::durable_replace(dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok() &&
           platform::durable_replace(dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok();
}

struct Server {
    FixedClock clock;
    StopClock script;
    int stop_at = 0;    // the outbox step at which the process ends; 0: never
    int steps = 0;
    std::unique_ptr<engine::UnifiedServerEngine> eng;

    bool open(const std::string& dir) {
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.starlark_clock = NexusA13EvalClock{&script, &StopClock::read};
        cfg.script_outbox_stop = [this](const char*) { return ++steps >= stop_at && stop_at != 0; };
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        if (!st.ok()) std::fprintf(stderr, "open: %s\n", st.what.c_str());
        return st.ok();
    }
    // A sprint with one card to deal, and one stream with no card.
    bool make_sprint() {
        return eng->grant_capability("rowan", "sprint.coordinate").ok() &&
               verb(*eng, "rowan", R"(["hook",{"role":"coordinator"}])") &&
               verb(*eng, "rowan", R"(["identity",{"name":"Rowan","email":"rowan@example.org"}])") &&
               verb(*eng, "emma", R"(["hook",{"role":"worker"}])") &&
               verb(*eng, "rowan", R"(["stream add",{"stream":"s1","repo":"example-org/thing","base_sha":")" + kSha + "\"}]") &&
               verb(*eng, "rowan", R"(["stream add",{"stream":"s2","repo":"example-org/thing","base_sha":")" + kSha + "\"}]") &&
               verb(*eng, "rowan", R"(["add",{"stream":"s1","card":"c1","paths":["a.txt"],"done_when":["true"]}])");
    }
};

}  // namespace

int main() {
    const std::string dir = "script-commit-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    std::string answer;

    // The end every other run is held to: one tick, never stopped, then a second that finds nothing to do.
    std::string uncut;
    {
        Server s;
        CHECK(make_home(dir + "/uncut") && s.open(dir + "/uncut") && s.make_sprint());
        const std::string before = state_of(*s.eng);
        CHECK(tick(*s.eng, answer));
        uncut = state_of(*s.eng);
        CHECK(uncut != before);
        CHECK(count_of(uncut, " DEAL ") == 1u);
        CHECK(count_of(uncut, " STREAM DONE ") == 1u);
        CHECK(count_of(uncut, "claim emma sprint card c1") == 1u);
        CHECK(tick(*s.eng, answer));
        CHECK(state_of(*s.eng) == uncut);
        CHECK(s.eng->bus().snapshot().seen_upstream_ids.empty());
        CHECK(s.eng->store().list("sprint_outbox").empty());
    }

    // The script stopped at every reading of its clock.
    {
        Server s;
        CHECK(make_home(dir + "/cut") && s.open(dir + "/cut") && s.make_sprint());
        const std::string before = state_of(*s.eng);
        std::uint64_t at = 2;   // the first reading is the one the call's time is counted from
        int left_something = 0;
        for (; at < 100'000; ++at) {
            s.script.left = at;
            if (tick(*s.eng, answer)) break;
            if (at < 4) CHECK(answer.find("CPU deadline exceeded") != std::string::npos);
            if (state_of(*s.eng) == before) continue;
            if (++left_something == 1) {
                std::fprintf(stderr, "stopped at reading %llu, a tick left:\n%s\n", static_cast<unsigned long long>(at),
                             state_of(*s.eng).c_str());
            }
        }
        std::printf("a tick stopped at %llu points\n", static_cast<unsigned long long>(at - 2));
        CHECK(at > 50 && at < 100'000);
        CHECK(left_something == 0);
        s.script.left = 0;
        if (state_of(*s.eng) != uncut) std::fprintf(stderr, "stopped, then whole:\n%s\nnever stopped:\n%s\n",
                                                    state_of(*s.eng).c_str(), uncut.c_str());
        CHECK(state_of(*s.eng) == uncut);
    }

    // The process ended at every step of sending what the tick committed, and started again.
    int ends = 0;
    for (int stop = 1; stop < 50; ++stop) {
        const std::string home = dir + "/end" + std::to_string(stop);
        Server s;
        CHECK(make_home(home) && s.open(home) && s.make_sprint());
        s.steps = 0;
        s.stop_at = stop;
        CHECK(tick(*s.eng, answer));
        const bool ended = s.steps >= stop;
        s.eng.reset();
        s.stop_at = 0;
        CHECK(s.open(home));
        if (state_of(*s.eng) != uncut) {
            std::fprintf(stderr, "ended at step %d, then opened:\n%s\n", stop, state_of(*s.eng).c_str());
        }
        CHECK(state_of(*s.eng) == uncut);
        CHECK(s.eng->store().list("sprint_outbox").empty());
        CHECK(tick(*s.eng, answer));
        CHECK(state_of(*s.eng) == uncut);
        if (!ended) break;
        ++ends;
    }
    // Before the first, after each of the claim, DEAL and STREAM DONE, and after the record is erased.
    CHECK(ends == 5);

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_script_commit_test");
}
