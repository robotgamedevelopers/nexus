// v1 parity, PORTS row 35 (server half): /model and /effort change only the session they are typed in, take the
// forms v1 takes ("/model <model> <effort>", "/effort <level>") and print nothing when they take. Driven against v2's
// A8 session manager (app/drivers DriverSessionManager::submit_user_command), the place v2 answers a typed command
// today. Fixture: tests/fixtures/v1-parity/row-35/session_settings.json (v1 sync_test.cpp settings_are_the_sessions_own,
// PR #1035, and model_command_forms).
//
// /account is left out on purpose: in v2 a session's account is its sign-in home (SessionConfig account/account_home),
// which is credential handling, out of this card's scope (see the fixture README).
//
// v1 validates a model against the harness's catalog; v2's manager takes no catalog here, so the fixture uses only
// models the fixture's catalog lists, and this test checks the session state and the transcript alone.
//
// Expected on v2 at 2542e007f (sessions.cpp submit_user_command): the per-session isolation holds (each Runtime has its
// own config), but "/model <model> <effort>" stores the whole tail as the model, "/effort" is not a command (answered
// "Executed `/effort ...`" and nothing set), a model change leaves the old effort, and every command appends a notice
// to the transcript where v1 prints nothing. Those cases FAIL.
//
// Pure: in-memory store, mock process host, no driver started, no clock, sockets or network.

#include "../../../../app/drivers/sessions.h"
#include "../../../../app/store/fs.h"
#include "../../../../scripts/views/host/json_lite.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
namespace detail = nexus::views::detail;
using detail::JsonArray;
using detail::JsonObject;
using detail::JsonValue;
namespace fs = std::filesystem;

int g_pass = 0;
int g_fail = 0;

void report(const std::string& id, bool ok, const std::string& why = {}) {
    if (ok) {
        ++g_pass;
        std::printf("PASS row-35 %s\n", id.c_str());
    } else {
        ++g_fail;
        std::printf("FAIL row-35 %s: %s\n", id.c_str(), why.c_str());
    }
}

const JsonValue* field(const JsonValue& obj, const std::string& key) {
    const JsonObject* o = obj.as_object();
    if (!o) return nullptr;
    const auto it = o->find(key);
    return it == o->end() ? nullptr : &it->second;
}

std::string str(const JsonValue* v) { return v ? v->as_string_or("") : std::string(); }

const JsonArray& arr(const JsonValue* v) {
    static const JsonArray empty;
    const JsonArray* a = v ? v->as_array() : nullptr;
    return a ? *a : empty;
}

// start_driver fails closed without a wall; no driver starts here, but the manager is opened as the A8 tests open it.
Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    std::string root, fixtures;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--root") root = argv[i + 1];
        if (a == "--fixtures") fixtures = argv[i + 1];
    }
    if (fixtures.empty()) {
        if (root.empty()) {
            std::fprintf(stderr, "usage: %s --root <repo> | --fixtures <dir>\n", argv[0]);
            return 2;
        }
        fixtures = (fs::path(root) / "tests/fixtures/v1-parity/row-35").string();
    }
    nexus::views::detail::JsonValue fx;
    {
        std::ifstream in(fs::path(fixtures) / "session_settings.json", std::ios::in | std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string err;
        if (!in.is_open() || !detail::parse_json(ss.str(), fx, err)) {
            std::fprintf(stderr, "row-35: fixture session_settings.json: %s\n", err.c_str());
            return 2;
        }
    }

    // The manager's home: a fresh directory under the system temp dir, removed at the end.
    std::error_code ec;
    const fs::path home = fs::temp_directory_path() / ("nexus-v1-parity-row-35-" + std::to_string(std::random_device{}()));
    fs::create_directories(home, ec);

    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    if (!st::Store::open(mem, "row35", st::OpenOptions{}, store).is_ok() ||
        !DriverSessionManager::open(*store, host, "g-row35", home.string(), mgr).is_ok() || !mgr) {
        std::fprintf(stderr, "row-35: cannot open the A8 session manager\n");
        return 2;
    }
    mgr->set_wall_wrapper(pass_through_wall);

    for (const auto& s : arr(field(fx, "sessions"))) {
        SessionConfig cfg;
        cfg.session_id = str(field(s, "id"));
        cfg.ai_name = str(field(s, "ai"));
        cfg.harness = Harness::Claude;
        cfg.model = str(field(s, "model"));
        cfg.effort = str(field(s, "effort"));
        cfg.project_dir = home.string();
        cfg.include_project_tools = false;
        const Status cs = mgr->create_or_update_session(cfg);
        if (!cs.is_ok()) {
            std::fprintf(stderr, "row-35: create session %s: %s\n", cfg.session_id.c_str(), cs.message().c_str());
            return 2;
        }
    }

    for (const auto& step : arr(field(fx, "steps"))) {
        const std::string id = str(field(step, "id"));
        const std::string session = str(field(step, "session"));
        const std::string text = str(field(step, "text"));
        const SessionSnapshot* typed = mgr->session(session);
        const std::size_t before = typed ? typed->transcript.size() : 0;
        std::string notice;
        const Status st = mgr->submit_user_command(session, text, &notice);
        report(id + " taken", st.is_ok(), st.message());

        const JsonObject* expect = field(step, "expect") ? field(step, "expect")->as_object() : nullptr;
        for (const auto& [sid, want] : expect ? *expect : JsonObject{}) {
            const SessionSnapshot* snap = mgr->session(sid);
            if (!snap) {
                report(id + " " + sid, false, "no session");
                continue;
            }
            const std::string scope = sid == session ? "typed" : "untouched";
            if (const nexus::views::detail::JsonValue* m = field(want, "model"))
                report(id + " " + sid + " model (" + scope + ")", snap->config.model == m->as_string_or(""),
                       "model \"" + snap->config.model + "\", v1 \"" + m->as_string_or("") + "\"");
            if (const nexus::views::detail::JsonValue* e = field(want, "effort"))
                report(id + " " + sid + " effort (" + scope + ")", snap->config.effort == e->as_string_or(""),
                       "effort \"" + snap->config.effort + "\", v1 \"" + e->as_string_or("") + "\"");
        }
        if (const nexus::views::detail::JsonValue* lines = field(step, "new_transcript_lines"); lines && lines->is_int()) {
            const SessionSnapshot* after = mgr->session(session);
            const std::size_t added = after && after->transcript.size() >= before ? after->transcript.size() - before : 0;
            const auto want = static_cast<std::size_t>(std::get<std::int64_t>(lines->data));
            report(id + " prints nothing", added == want,
                   std::to_string(added) + " transcript line(s) added (\"" + notice + "\"), v1 " +
                       std::to_string(want));
        }
    }

    mgr.reset();
    fs::remove_all(home, ec);
    std::printf("row-35 sessions: %d passed, %d failed\n", g_pass, g_fail);
    parity_line("v1_parity_row35_sessions", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
