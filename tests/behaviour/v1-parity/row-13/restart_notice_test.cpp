// v1 parity, PORTS row 13 (v1.0.21, PR #935, commit 4430e1f89 on main 01058c7a):
// "The restart notice is given only after a real restart, on every harness."
//
// Drives v2's home for the row, app/drivers DriverSessionManager (sessions.cpp: the RETURNED/restart text that
// turn_prompt puts before a prompt), with the scenarios in tests/fixtures/v1-parity/row-13/cases.json, and compares
// the prompt text each harness is given against v1's. Every vendor process is a MockProcessHost stand-in that answers
// the harness protocol the adapter speaks; no OS process, socket, clock or network is used.
//
// Expected on v2 today (2542e007f): S1, S2, S4, S6 pass; S3 (Antigravity's reload note) and S5 (Claude's stopped
// note) fail, because v2 has no v1 "there was no restart" note. The process exits 1 on any failed scenario and names
// each one; it never aborts on the first.

#include "sessions.h"
#include "json.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#ifndef ROW13_FIXTURE
#define ROW13_FIXTURE "tests/fixtures/v1-parity/row-13/cases.json"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

struct Result {
    std::string scenario;
    std::string harness;
    bool ok = true;
    std::vector<std::string> why;
    void fail(std::string w) {
        ok = false;
        why.push_back(std::move(w));
    }
};

std::string quoted(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '\n') o += "\\n";
        else if (c == '"') o += "\\\"";
        else o += c;
    }
    return o + "\"";
}

Harness harness_of(const std::string& h) {
    if (h == "antigravity") return Harness::Antigravity;
    if (h == "grok") return Harness::Grok;
    if (h == "codex") return Harness::Codex;
    if (h == "muse") return Harness::Muse;
    return Harness::Claude;
}

// A stand-in for the engine's wall: it puts the command inside a test wall program, as the real wall does
// (sandbox-exec ... -- <command> or nexus-wall-exec ... -- <command>), so start_driver sees a wrapped command;
// Claude's permission bypass is given only then (row 1.13). The mock host runs nothing.
Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

// A stand-in vendor CLI: answers each request the adapter writes, and records the prompt text each turn carried and
// the session-open methods (a new conversation or a loaded one).
struct FakeVendor {
    Harness harness = Harness::Claude;
    bool hold_turn = false;            // leave the turn open (no reply): the server dies under it
    std::vector<std::string> prompts;  // the text each turn gave the AI, in order
    std::vector<std::string> opens;    // session/new, session/load, thread/start, thread/resume
    std::uint64_t turns = 0;

    std::vector<std::string> reply(std::string_view line) {
        JsonValue doc;
        if (!parse_json(line, doc).is_ok() || !doc.is_object()) return {};
        std::vector<std::string> out;
        const auto method = doc.get_str("method").value_or("");
        const auto id = doc.get_u64("id");
        auto result = [&](const std::string& body) {
            out.push_back(R"({"jsonrpc":"2.0","id":)" + std::to_string(id.value_or(0)) + R"(,"result":)" + body + "}");
        };
        if (harness == Harness::Claude) {
            if (doc.get_str("type").value_or("") != "user") return out;
            const JsonValue* msg = doc.get("message");
            prompts.push_back(msg ? msg->get_str("content").value_or("") : "");
            out.push_back(R"({"type":"system","subtype":"init","session_id":"claude-sess-0001"})");
            if (!hold_turn) out.push_back(R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})");
            return out;
        }
        if (method == "initialize") {
            result("{}");
        } else if (method == "account/read") {
            result(R"({"account":{"type":"chatgpt","planType":"plus"}})");
        } else if (method == "session/new") {
            opens.push_back(method);
            result(R"({"sessionId":"acp-sess-0001"})");
        } else if (method == "session/load") {
            opens.push_back(method);
            result("{}");
        } else if (method == "account/read") {
            // Codex reads its account before it opens a thread (v1 backends.py:1736-1745): a signed-in, paid one.
            result(R"({"account":{"type":"chatgpt","email":"person@example.com","planType":"plus"},"requiresOpenaiAuth":true})");
        } else if (method == "thread/start" || method == "thread/resume") {
            opens.push_back(method);
            result(R"({"thread":{"id":"thr-0001"}})");
        } else if (method == "session/prompt") {
            const JsonValue* params = doc.get("params");
            const JsonValue* parts = params ? params->get("prompt") : nullptr;
            const auto* arr = parts ? parts->as_array() : nullptr;
            // The prompt's text part: Grok's first prompt has the standing instructions before it, as a resource
            // (row 1.16; v1 backends.py:2678-2689).
            std::string said;
            for (std::size_t i = 0; arr && i < arr->size(); ++i) {
                if ((*arr)[i].get_str("type").value_or("") != "text") continue;
                said = (*arr)[i].get_str("text").value_or("");
                break;
            }
            prompts.push_back(said);
            if (!hold_turn) result(R"({"stopReason":"end_turn"})");
        } else if (method == "turn/start") {
            const JsonValue* params = doc.get("params");
            const JsonValue* parts = params ? params->get("input") : nullptr;
            const auto* arr = parts ? parts->as_array() : nullptr;
            prompts.push_back(arr && !arr->empty() ? (*arr)[0].get_str("text").value_or("") : "");
            if (!hold_turn) {
                const std::string tid = "t-" + std::to_string(++turns);
                result(R"({"turn":{"id":")" + tid + R"("}})");
                out.push_back(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"threadId":"thr-0001","turn":{"id":")" +
                              tid + R"(","status":"completed"}}})");
            }
        }
        return out;
    }
};

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<MockProcessHost> host;
    std::unique_ptr<DriverSessionManager> mgr;
    FakeVendor vendor;
    std::uint64_t now = 1000;
    std::string sid = "row13";
    std::string home;

    Status open() {
        if (!store) {
            Status s = st::Store::open(mem, "row13", st::OpenOptions{}, store);
            if (!s.is_ok()) return s;
        }
        host = std::make_unique<MockProcessHost>([this](std::string_view l) { return vendor.reply(l); });
        Status s = DriverSessionManager::open(*store, *host, "guid-row13", home, mgr, {}, now);
        if (s.is_ok() && mgr) mgr->set_wall_wrapper(pass_through_wall);
        return s;
    }

    Status create(Harness h) {
        vendor.harness = h;
        SessionConfig cfg;
        cfg.session_id = sid;
        cfg.ai_name = "example-ai";
        cfg.harness = h;
        cfg.binary = "/bin/example-harness";
        cfg.account_home = home;
        cfg.project_dir = home;
        cfg.include_project_tools = false;
        return mgr->create_or_update_session(cfg);
    }

    Status poll() { return mgr->poll_session(sid, 0, now += 10); }

    // One turn to its end: submit, then poll until it closes (bounded: a turn that never closes is a failure).
    bool turn(const std::string& prompt, Result& r) {
        if (mgr->session(sid)->driver_down) {
            Status a = mgr->admin_start(sid, true, now += 10);
            if (!a.is_ok()) {
                r.fail("admin_start refused: " + a.message());
                return false;
            }
        }
        Status s = mgr->submit_prompt(sid, prompt, nullptr, false, now += 10);
        if (!s.is_ok()) {
            r.fail("submit_prompt " + quoted(prompt) + " refused: " + s.message());
            return false;
        }
        // A prompt may wait in the queue while the harness opens its session (row 2.3): poll until it has run.
        for (int i = 0; i < 8 && (mgr->session(sid)->open_turn != 0 || !mgr->session(sid)->queue.empty()); ++i) {
            if (!poll().is_ok()) break;
        }
        if (mgr->session(sid)->open_turn != 0) {
            r.fail("turn " + quoted(prompt) + " never closed");
            return false;
        }
        return true;
    }

    // The vendor process ends by itself between turns (v1: driver.parked_idle, ENDED_EXITED).
    void host_exits() {
        host->exit_all(0);
        for (int i = 0; i < 4 && mgr->session(sid)->driver_alive; ++i) (void)poll();
    }
};

std::vector<std::string> strs(const JsonValue* v) {
    std::vector<std::string> out;
    if (const auto* a = v ? v->as_array() : nullptr) {
        for (const auto& e : *a) {
            if (const auto* s = e.as_string()) out.push_back(*s);
        }
    }
    return out;
}

bool starts_with(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool ends_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

// Blocks put before the AI's own prompt, joined by the blank line v1 uses (driver.ts notes.join, reload_note + "\n\n").
std::size_t notices_before(const std::string& sent, const std::string& prompt) {
    const std::string tail = "\n\n" + prompt;
    if (sent == prompt || !ends_with(sent, tail)) return 0;
    std::string head = sent.substr(0, sent.size() - tail.size());
    std::size_t n = 1;
    for (std::size_t p = head.find("\n\n"); p != std::string::npos; p = head.find("\n\n", p + 2)) ++n;
    return n;
}

void expect_prompt(Result& r, const FakeVendor& v, std::size_t i, const std::string& want) {
    if (v.prompts.size() <= i) {
        r.fail("turn " + std::to_string(i + 1) + " was never given to the harness");
        return;
    }
    if (v.prompts[i] != want) {
        r.fail("turn " + std::to_string(i + 1) + ": want " + quoted(want) + ", got " + quoted(v.prompts[i]));
    }
}

// recorded: the prompt the recording ends with, where another carries the notice.
void expect_shape(Result& r, const FakeVendor& v, std::size_t i, const JsonValue& want, const std::string& prompt,
                  const std::string& recorded = {}) {
    if (v.prompts.size() <= i) {
        r.fail("turn " + std::to_string(i + 1) + " was never given to the harness");
        return;
    }
    const std::string& got = v.prompts[i];
    const auto n = want.get_u64("notices");
    if (n && notices_before(got, prompt) != *n) {
        r.fail("turn " + std::to_string(i + 1) + ": want " + std::to_string(*n) + " notice(s), got " +
               std::to_string(notices_before(got, prompt)) + " in " + quoted(got));
    }
    if (auto p = want.get_str("starts_with"); p && !starts_with(got, *p)) {
        r.fail("turn " + std::to_string(i + 1) + ": want it to start " + quoted(*p) + ", got " + quoted(got));
    }
    auto end = want.get_str("ends_with");
    if (end && !recorded.empty() && ends_with(*end, recorded)) end = end->substr(0, end->size() - recorded.size()) + prompt;
    if (const auto& p = end; p && !ends_with(got, *p)) {
        r.fail("turn " + std::to_string(i + 1) + ": want it to end " + quoted(*p) + ", got " + quoted(got));
    }
    if (auto p = want.get_str("mentions"); p && got.find(*p) == std::string::npos) {
        r.fail("turn " + std::to_string(i + 1) + ": want a mention of " + quoted(*p) + ", got " + quoted(got));
    }
    for (const auto& bad : strs(want.get("must_not_contain"))) {
        if (got.find(bad) != std::string::npos) {
            r.fail("turn " + std::to_string(i + 1) + ": must not say " + quoted(bad) + ", got " + quoted(got));
        }
    }
}

// Within the server's life no prompt may claim a server restart (v1: NoFalseNotice), except inside v1's own
// Antigravity note, which quotes agy's claim to deny it.
void expect_no_false_restart(Result& r, const FakeVendor& v, const JsonValue& strings) {
    const std::string tmpl = strings.get_str("reload_note_template").value_or("");
    const std::string quote_of_agy = tmpl.substr(0, tmpl.find("there was no restart."));
    for (std::size_t i = 0; i < v.prompts.size(); ++i) {
        std::string p = v.prompts[i];
        if (const auto at = p.find(quote_of_agy); !quote_of_agy.empty() && at != std::string::npos) {
            p.erase(at, quote_of_agy.size());
        }
        for (const auto& phrase : strs(strings.get("false_restart_phrases"))) {
            if (p.find(phrase) != std::string::npos) {
                r.fail("turn " + std::to_string(i + 1) + " claims a restart that did not happen (" + quoted(phrase) +
                       "): " + quoted(v.prompts[i]));
            }
        }
    }
}

Result run_scenario(const JsonValue& sc, const std::string& h, const JsonValue& strings) {
    Result r;
    r.scenario = sc.get_str("id").value_or("?");
    r.harness = h;
    const std::string kind = sc.get_str("kind").value_or("");
    const auto prompts = strs(sc.get("prompts"));

    Rig rig;
    // A real directory of the test's own (in its working directory): a Grok, Antigravity or Muse start writes its
    // profiles or room in the account home (row 1.16, app/drivers/rooms.h), and a path that cannot be made fails it.
    char cwd[4096];
    SETUP(::getcwd(cwd, sizeof cwd) != nullptr, r.scenario + "[" + h + "]: could not read the working directory");
    rig.home = std::string(cwd) + "/.row13-home-" + h;
    (void)::mkdir(rig.home.c_str(), 0700);
    SETUP(rig.open().is_ok() && rig.create(harness_of(h)).is_ok(),
          r.scenario + "[" + h + "]: could not open the manager or create the session");

    if (kind == "plain") {
        for (const auto& p : prompts) {
            if (!rig.turn(p, r)) return r;
        }
        const auto want = strs(sc.get("expect_prompts"));
        for (std::size_t i = 0; i < want.size(); ++i) expect_prompt(r, rig.vendor, i, want[i]);
        if (rig.host->spawned_specs().size() != 1) {
            r.fail("want one vendor process for turns with no restart, got " +
                   std::to_string(rig.host->spawned_specs().size()));
        }
        return r;
    }

    if (kind == "server_restart_mid_turn") {
        // Turn 1 is open when nexus-server dies (the store's lock abandoned, the disk rebooted clean).
        rig.vendor.hold_turn = true;
        if (!rig.mgr->submit_prompt(rig.sid, prompts.at(0), nullptr, false, rig.now += 10).is_ok()) {
            r.fail("turn 1 refused");
            return r;
        }
        for (int i = 0; i < 4 && rig.mgr->session(rig.sid)->open_turn == 0; ++i) (void)rig.poll();  // Codex boots first
        rig.store->abandon_lock_for_test();
        rig.mgr.reset();
        rig.host.reset();
        rig.store.reset();
        rig.mem.clean_reboot();
        rig.vendor = FakeVendor{};
        rig.vendor.harness = harness_of(h);
        SETUP(rig.open().is_ok(), r.scenario + "[" + h + "]: could not reopen after the restart");
        // The recording is of v1's driver alone. v1's server tells the AI to go on by itself (supervisor.cpp:171-192), as
        // v2's does: that prompt is the next one given, and carries the notice the recording has on the next prompt.
        const std::string go_on = "The session was interrupted. Please continue";
        for (int i = 0; i < 8 && (rig.vendor.prompts.empty() || rig.mgr->session(rig.sid)->open_turn != 0); ++i)
            (void)rig.poll();
        if (!rig.turn(prompts.at(1), r) || !rig.turn(prompts.at(2), r)) return r;
        const JsonValue* second = sc.get("expect_second");
        if (second) expect_shape(r, rig.vendor, 0, *second, go_on, prompts.at(1));
        expect_prompt(r, rig.vendor, 1, prompts.at(1));
        expect_prompt(r, rig.vendor, 2, sc.get_str("expect_third").value_or(""));
        return r;
    }

    if (kind == "idle_host_exit" || kind == "idle_host_exit_with_children") {
        if (!rig.turn(prompts.at(0), r)) return r;
        if (kind == "idle_host_exit_with_children") {
            // Claude Code reports a background sub-agent between turns (v1: driver.ts children; v2: task_started).
            rig.host->enqueue_stdout_all(
                R"({"type":"system","subtype":"task_started","task_id":"task-example-1","run_id":"run-1","task_type":"local_agent","is_backgrounded":true,"description":"example background agent"})");
            (void)rig.poll();
            if (rig.mgr->session(rig.sid)->child_count == 0) {
                r.fail("the background sub-agent was not counted before the process ended");
            }
        }
        rig.host_exits();
        for (std::size_t i = 1; i < prompts.size(); ++i) {
            if (!rig.turn(prompts[i], r)) return r;
        }
        if (rig.host->spawned_specs().size() != 2) {
            r.fail("want a second vendor process after the first ended, got " +
                   std::to_string(rig.host->spawned_specs().size()) + " in all");
        }
        if (const JsonValue* want = sc.get("expect_prompts")) {
            const auto w = strs(want);
            for (std::size_t i = 0; i < w.size(); ++i) expect_prompt(r, rig.vendor, i, w[i]);
        }
        if (const JsonValue* second = sc.get("expect_second")) {
            expect_shape(r, rig.vendor, 1, *second, prompts.at(1));
        }
        if (auto third = sc.get_str("expect_third")) expect_prompt(r, rig.vendor, 2, *third);
        const auto opens = strs(sc.get("expect_open_methods"));
        if (!opens.empty() && rig.vendor.opens != opens) {
            std::string got;
            for (const auto& o : rig.vendor.opens) got += (got.empty() ? "" : ",") + o;
            r.fail("want the conversation opened then loaded, got [" + got + "]");
        }
        expect_no_false_restart(r, rig.vendor, strings);
        return r;
    }

    SETUP(false, r.scenario + ": unknown scenario kind " + quoted(kind));
    return r;
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row13");
    // S3 and S5 fail on v2 today (row 2.9): the restart notice only after a real restart.
    v1p::expected_fail({
        {"S3-antigravity-new-host-within-life[antigravity]",
         "v2 sends the bare prompt to the reloaded Antigravity host (no note)"},
        {"S5-claude-new-process-with-background-work[claude]",
         "v2 prefixes [RETURNED: driver exited while turn/background work was open] instead of v1's stopped note"},
    });
    const std::string path = argc > 1 ? argv[1] : ROW13_FIXTURE;
    std::ifstream in(path, std::ios::binary);
    SETUP(static_cast<bool>(in), "row-13: cannot read the fixture " + path);
    std::stringstream ss;
    ss << in.rdbuf();
    JsonValue doc;
    SETUP(parse_json(ss.str(), doc).is_ok() && doc.is_object(), "row-13: the fixture " + path + " is not JSON");
    const JsonValue* strings = doc.get("strings");
    const JsonValue* scenarios = doc.get("scenarios");
    SETUP(strings && scenarios && scenarios->as_array(), "row-13: the fixture has no strings or scenarios");
    // Each scenario on each harness is a case (<scenario>[<harness>]), one check; its Rig ends inside run_scenario.
    for (const auto& sc : *scenarios->as_array()) {
        for (const auto& h : strs(sc.get("harnesses"))) {
            Result r = run_scenario(sc, h, *strings);
            const std::string expected = sc.get_str("v2_today").value_or("");
            std::string why = "(expected on v2 today: " + expected + ")";
            for (const auto& w : r.why) why += "\n    " + w;
            v1p::Case c(r.scenario + "[" + r.harness + "]");
            CHECK_V1(r.ok, why);
        }
    }
    return v1p::finish();
}
