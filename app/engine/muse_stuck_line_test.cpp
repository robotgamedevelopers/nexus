// A Muse session's stuck line, said (row 2.13, part 2): app/engine/muse_stuck_line.cpp with the session manager's
// say_muse_stuck_line (app/drivers/muse_stuck_line.cpp) and the words of scripts/tools/driver_lines.star. Ported from
// v1's drivers/rpc/test_spawn_slots.py Stuck (main at e83970d9a, #2149): said in the running turn once a host; with no
// turn open, owed to the next turn on the same host; lost with its host, and owed again on the next only by a failure
// seen there. A mock driver process (MockProcessHost) and an in-memory store: no real time, files, sockets or programs.
#include "app/engine/muse_stuck_line.h"

#include "app/drivers/muse_spawns.h"
#include "app/drivers/child_process.h"
#include "app/starlark/json_lite.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_REPO_ROOT
#error "NEXUS_REPO_ROOT must name the repository (scripts/tools/driver_lines.star)"
#endif

namespace {

using namespace nexus::app::drivers;
namespace eng = nexus::app::engine;
namespace st = nexus::app::store;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

const std::string kSid = "m1";

std::string js(const std::string& s) { return JsonValue(s).dump(); }

std::string notify(const std::string& method, const std::string& item) {
    return R"({"jsonrpc":"2.0","method":")" + method + R"(","params":{"sessionId":"s","item":)" + item + "}}";
}

// A spawn that Muse admitted and then failed with its admission conflict: the call, its child's item, its answer.
std::vector<std::string> conflicted_spawn(const std::string& name) {
    const std::string args = js(R"({"command_id":"spawn-)" + name + R"(","role":"worker","task_name":")" + name +
                                R"(","objective":"work"})");
    const std::string call = R"({"itemId":"call-)" + name + R"(","kind":"toolCall","tool":"subagent_spawn","args":)" +
                             args;
    const std::string why = "background task failed: " + std::string(kMuseAdmissionConflict);
    return {
        notify("item/started", call + R"(,"status":"inProgress"})"),
        notify("item/started", R"({"itemId":"item-)" + name + R"(","kind":"subagent","status":"inProgress",)"
                               R"("agentPath":"main/)" + name + R"(/1","controlStatus":"accepted"})"),
        notify("item/completed", call + R"(,"status":"failed","failureReason":)" + js(why) + "}"),
    };
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> written;  // every line written to the mock Muse, in order
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    nexus::starlark::CapabilityHost caps;
    nexus::starlark::StarlarkHost star{caps};
    std::uint64_t now = 1000;
    bool names_turns = true;
    bool refuses = false;

    explicit Rig(bool words = true) {
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            // Muse's answers: a turn/start gives the turn's id; a turn/steer is taken, or refused as an ended turn's.
            JsonValue doc;
            CHECK(parse_json(line, doc).is_ok());
            const std::string id = std::to_string(doc.get_u64("id").value_or(0));
            const std::string head = R"({"jsonrpc":"2.0","id":)" + id;
            if (doc.get_str("method") == "turn/start" && names_turns) {
                return std::vector<std::string>{head + R"(,"result":{"status":"accepted","turnId":"turn-)" + id + "\"}}"};
            }
            if (doc.get_str("method") == "session/start" || doc.get_str("method") == "session/resume") {
                return std::vector<std::string>{head + R"(,"result":{"session":{"sessionId":"s"}}})"};
            }
            if (doc.get_str("method") == "turn/steer") {
                if (refuses) return std::vector<std::string>{head + R"(,"error":{"code":-32030,"message":"already_terminal"}})"};
                return std::vector<std::string>{head + R"(,"result":{}})"};
            }
            return std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "muse-stuck", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        mgr->set_admin_authority([](const std::string&) { return true; });
        if (words) {
            const std::string name = eng::kDriverLinesModule;
            const auto loaded = star.load_modules({nexus::starlark::ModuleSource{
                name, read_file(std::string(NEXUS_REPO_ROOT) + "/" + name)}});
            CHECK(loaded.ok);
        }
        SessionConfig cfg;
        cfg.session_id = kSid;
        cfg.ai_name = "maya";
        cfg.harness = Harness::Muse;
        cfg.binary = "/bin/muse";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver(kSid).is_ok());
        CHECK(mgr->poll_session(kSid, 0, ++now).is_ok());  // its session is open: a prompt goes at once
    }

    void muse_says(const std::vector<std::string>& lines) {
        for (const auto& l : lines) host.enqueue_stdout_all(l);
        CHECK(mgr->poll_session(kSid, 0, ++now).is_ok());
    }
    void turn() {
        std::uint64_t t = 0;
        CHECK(mgr->submit_prompt(kSid, "go on", &t, false, ++now).is_ok());
        CHECK(t != 0 && mgr->session(kSid)->open_turn == t);
        muse_says({});  // its answer is read
    }
    void turn_ends() {
        muse_says({R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"s","terminal":"completed"}})"});
        CHECK(mgr->session(kSid)->open_turn == 0);
    }
    // Whether the line was written; Muse's answer to it is read too.
    bool say() {
        const bool wrote = eng::say_muse_stuck_line(*mgr, &star, kSid, ++now);
        muse_says({});
        return wrote;
    }
    MuseSpawns::Stuck stuck() const { return mgr->adapter(kSid)->muse_spawns().stuck(); }

    // The texts of the turn/steer lines written to Muse.
    std::vector<std::string> steers() const {
        std::vector<std::string> out;
        for (const auto& l : written) {
            JsonValue doc;
            if (!parse_json(l, doc).is_ok() || doc.get_str("method") != "turn/steer") continue;
            const JsonValue* params = doc.get("params");
            const JsonValue* input = params ? params->get("input") : nullptr;
            const auto* parts = input ? input->as_array() : nullptr;
            if (parts && !parts->empty()) out.push_back((*parts)[0].get_str("text").value_or(""));
        }
        return out;
    }

    // The words Starlark gives for this session's Muse: its error, and its 64 slots (1,024 sub-agents asked).
    std::string words() const {
        const auto r = star.call(eng::kDriverLinesModule, "muse_stuck_line",
                                 "[" + js(std::string(kMuseAdmissionConflict)) + ",64]");
        nexus::starlark::detail::JsonValue v;
        std::string why;
        CHECK(r.ok && nexus::starlark::detail::parse_json(r.result_json, v, why) && v.as_string());
        return *v.as_string();
    }
};

void test_said_in_the_running_turn_once_a_host() {
    Rig r;
    r.turn();
    CHECK(!r.say());  // nothing owed yet: no spawn has failed
    r.muse_says(conflicted_spawn("a"));
    CHECK(r.stuck() == MuseSpawns::Stuck::Owed);
    CHECK(r.say());
    CHECK((r.steers() == std::vector<std::string>{r.words()}));
    CHECK(r.stuck() == MuseSpawns::Stuck::Said);
    CHECK(r.words().find("one fewer of its 64 for good") != std::string::npos);
    // Once a host: another failure, another turn, nothing more.
    r.muse_says(conflicted_spawn("b"));
    CHECK(!r.say());
    r.turn_ends();
    r.turn();
    CHECK(!r.say());
    CHECK(r.steers().size() == 1);
}

void test_with_no_turn_open_it_is_owed_to_the_next_turn_on_the_host() {
    Rig r;
    r.muse_says(conflicted_spawn("a"));  // between turns: Muse's own sub-agent work
    CHECK(r.stuck() == MuseSpawns::Stuck::Owed);
    CHECK(!r.say());
    CHECK(r.steers().empty() && r.stuck() == MuseSpawns::Stuck::Owed);
    r.turn();
    CHECK(r.say());
    CHECK((r.steers() == std::vector<std::string>{r.words()}));
    CHECK(r.stuck() == MuseSpawns::Stuck::Said);
}

void test_a_new_host_owes_it_only_when_a_spawn_fails_on_it() {
    // A line still owed is lost with its host (v1: accepted; the next such failure on the next host says it again).
    Rig r;
    r.muse_says(conflicted_spawn("a"));
    CHECK(r.stuck() == MuseSpawns::Stuck::Owed);
    r.host.exit_all(0);
    CHECK(r.mgr->poll_session(kSid, 0, ++r.now).is_ok());
    CHECK(!r.mgr->session(kSid)->driver_alive);
    CHECK(r.mgr->start_driver(kSid).is_ok());
    CHECK(r.mgr->poll_session(kSid, 0, ++r.now).is_ok());  // its session is open
    CHECK(r.stuck() == MuseSpawns::Stuck::No);
    r.turn();
    CHECK(!r.say());
    r.muse_says(conflicted_spawn("b"));
    CHECK(r.say());
    CHECK((r.steers() == std::vector<std::string>{r.words()}));
}

void test_a_refused_line_stays_owed_and_fails_no_turn() {
    // v1's muse_say: Muse refuses a steer to a turn that has ended; that is logged, the line stays owed, and the next
    // turn is asked (recorded: drivers/rpc/fixtures/muse-1.4.25-steer-late.json, -32030 already_terminal).
    Rig r;
    r.turn();
    r.muse_says(conflicted_spawn("a"));
    r.refuses = true;
    const std::uint64_t t = r.mgr->session(kSid)->open_turn;
    CHECK(r.say());
    CHECK(r.mgr->session(kSid)->open_turn == t && !r.mgr->session(kSid)->last_turn_errored);
    CHECK(r.stuck() == MuseSpawns::Stuck::Owed);
    CHECK(!r.say());  // once a turn
    CHECK(r.steers().size() == 1);
    r.turn_ends();
    r.refuses = false;
    r.turn();
    CHECK(r.say());
    CHECK(r.stuck() == MuseSpawns::Stuck::Said && r.steers().size() == 2);
}

void test_waits_for_the_turns_id_and_names_it() {
    Rig r;
    r.names_turns = false;
    r.turn();
    r.muse_says(conflicted_spawn("a"));
    CHECK(!r.say() && r.steers().empty());
    r.turn_ends();
    r.names_turns = true;
    r.turn();
    CHECK(r.say());
    JsonValue doc;
    std::string started;
    for (const auto& l : r.written) {
        CHECK(parse_json(l, doc).is_ok());
        if (doc.get_str("method") == "turn/start") started = "turn-" + std::to_string(doc.get_u64("id").value_or(0));
    }
    CHECK(doc.get_str("method") == "turn/steer");
    CHECK(doc.get("params")->get_str("expectedTurnId") == started);
    CHECK(doc.get("params")->get_str("commandId").value_or("").size() == 36);
}

void test_no_words_says_nothing_and_keeps_it_owed() {
    // A Starlark tree without the module (or a call that fails) gives no words: nothing is steered, and the line stays
    // owed for when the words can be had.
    Rig r(/*words=*/false);
    r.turn();
    r.muse_says(conflicted_spawn("a"));
    CHECK(!r.say());
    CHECK(!eng::say_muse_stuck_line(*r.mgr, nullptr, kSid, ++r.now));
    CHECK(r.steers().empty() && r.stuck() == MuseSpawns::Stuck::Owed);
    CHECK(!r.mgr->say_muse_stuck_line(kSid, "", ++r.now));  // no empty steer either
    CHECK(r.steers().empty() && r.stuck() == MuseSpawns::Stuck::Owed);
}

void test_only_a_muse_session_that_owes_it() {
    Rig r;
    r.turn();
    CHECK(!eng::say_muse_stuck_line(*r.mgr, &r.star, "no-such-session", ++r.now));
    CHECK(!r.mgr->say_muse_stuck_line("no-such-session", "text", ++r.now));
    CHECK(!r.mgr->say_muse_stuck_line(kSid, "text", ++r.now));  // owed nothing
    CHECK(r.steers().empty());
}

} // namespace

int main() {
    test_said_in_the_running_turn_once_a_host();
    test_with_no_turn_open_it_is_owed_to_the_next_turn_on_the_host();
    test_a_new_host_owes_it_only_when_a_spawn_fails_on_it();
    test_a_refused_line_stays_owed_and_fails_no_turn();
    test_waits_for_the_turns_id_and_names_it();
    test_no_words_says_nothing_and_keeps_it_owed();
    test_only_a_muse_session_that_owes_it();
    std::printf("app_engine_muse_stuck_line: %d checks passed\n", g_checks);
    return 0;
}
