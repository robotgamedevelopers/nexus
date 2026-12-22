// v1 parity, PORTS row 3 (v1 1.0.72, #1900): the Claude --resume fallback holds only until the process started with
// --resume answers a turn. Drives v2's Claude session path (DriverSessionManager -> HarnessAdapter(Claude) ->
// build_launch_spec's --resume) with tests/fixtures/v1-parity/row-03/resume-walks.json, over MockProcessHost and an
// in-memory store: no processes, sockets, network or real time.
//
// Expected on v2 at 2542e007f: W1, W3 and W4 fail (v2 has no missing-conversation fallback: the error result closes the
// turn and nothing is relaunched); W2 and W5 fail only on the v1 error wording if v2 does not surface it as a notice.
// The default-launch check (--setting-sources= with an empty value, so no settings file loads) passes since row 1.13.
#include "sessions.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef ROW03_FIXTURE_DIR
#error "ROW03_FIXTURE_DIR must name tests/fixtures/v1-parity/row-03"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_failures = 0;
int g_case_pass = 0;
int g_case_total = 0;

void fail(const std::string& where, const std::string& what) {
    ++g_failures;
    std::fprintf(stderr, "FAIL %s: %s\n", where.c_str(), what.c_str());
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// A stand-in for the engine's wall: it puts the command inside a test wall program, as the real wall does
// (sandbox-exec ... -- <command> or nexus-wall-exec ... -- <command>), so start_driver sees a wrapped command;
// Claude's permission bypass is given only then (row 1.13). The mock host runs nothing.
Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

struct Written {
    std::size_t spawn = 0; // how many processes had been spawned when the line was written (1-based process)
    std::string line;
};

struct Rig {
    std::string sid;
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<Written> written;
    MockProcessHost* hostp = nullptr;
    MockProcessHost host{[this](std::string_view line) -> std::vector<std::string> {
        written.push_back(Written{hostp ? hostp->spawned_specs().size() : 0, std::string(line)});
        return {};
    }};
    std::unique_ptr<DriverSessionManager> mgr;
    std::unique_ptr<proto::LineReader> reader = std::make_unique<proto::LineReader>(proto::kMaxLineBytes);
    std::uint64_t now = 1000;

    bool open(const JsonValue& session, const std::string& where) {
        hostp = &host;
        if (!st::Store::open(mem, "row03", st::OpenOptions{}, store).is_ok()) {
            fail(where, "store open");
            return false;
        }
        if (!DriverSessionManager::open(*store, host, "row03-guid", "/srv/row03", mgr).is_ok() || !mgr) {
            fail(where, "manager open");
            return false;
        }
        mgr->set_wall_wrapper(pass_through_wall);
        SessionConfig cfg;
        cfg.session_id = "s-" + session.get_str("ai").value_or("ada");
        cfg.ai_name = session.get_str("ai").value_or("ada");
        cfg.harness = Harness::Claude;
        cfg.binary = session.get_str("binary").value_or("/bin/claude");
        cfg.project_dir = session.get_str("cwd").value_or("/work/ada");
        sid = cfg.session_id;
        if (!mgr->create_or_update_session(cfg).is_ok()) {
            fail(where, "create_or_update_session");
            return false;
        }
        return true;
    }

    const SessionSnapshot* snap() const { return mgr->session(sid); }

    std::optional<std::string> last_resume() const {
        const auto& specs = host.spawned_specs();
        if (specs.empty()) return std::nullopt;
        const auto& argv = specs.back().argv;
        for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
            if (argv[i] == "--resume") return argv[i + 1];
        }
        return std::nullopt;
    }

    // The user prompts (stream-json {"type":"user","message":{"content":...}}) written to the newest process.
    std::vector<std::string> prompts_to_last_spawn() const {
        std::vector<std::string> out;
        const std::size_t n = host.spawned_specs().size();
        for (const auto& w : written) {
            if (w.spawn != n) continue;
            JsonValue doc;
            if (!parse_json(w.line, doc).is_ok()) continue;
            if (doc.get_str("type").value_or("") != "user") continue;
            const JsonValue* m = doc.get("message");
            if (m == nullptr) continue;
            if (auto c = m->get_str("content")) out.push_back(*c);
        }
        return out;
    }

    bool any_notice(std::string_view needle) const {
        for (const auto& t : snap()->transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::Notice && t.text.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    void step(const JsonValue& s, const std::string& where) {
        now += 10;
        if (const JsonValue* ex = s.get("expect")) {
            expect(*ex, where);
            return;
        }
        const std::string what = s.get_str("do").value_or("");
        Status rs = Status::ok();
        if (what == "prompt") {
            rs = mgr->submit_prompt(sid, s.get_str("text").value_or(""), nullptr, false, now);
        } else if (what == "vendor") {
            const JsonValue* line = s.get("line");
            rs = mgr->feed_raw_chunk(sid, *reader, (line ? line->dump() : std::string("{}")) + "\n", now);
        } else if (what == "crash") {
            rs = mgr->handle_driver_crash(sid, "row03: the process is replaced");
            reader = std::make_unique<proto::LineReader>(proto::kMaxLineBytes);
        } else if (what == "stop") {
            rs = mgr->stop_open_turn(sid);
        } else {
            fail(where, "unknown step " + what);
            return;
        }
        if (!rs.is_ok()) fail(where, what + " returned " + rs.message());
    }

    void expect(const JsonValue& ex, const std::string& where) {
        const SessionSnapshot* s = snap();
        if (s == nullptr) {
            fail(where, "no session");
            return;
        }
        if (auto n = ex.get_u64("spawns")) {
            const std::size_t got = host.spawned_specs().size();
            if (got != *n) fail(where, "spawns: want " + std::to_string(*n) + ", got " + std::to_string(got));
        }
        if (const JsonValue* r = ex.get("last_resume")) {
            const auto got = last_resume();
            if (r->is_null() && got) fail(where, "last launch has --resume " + *got + ", want none");
            if (const std::string* want = r->as_string()) {
                if (!got || *got != *want) fail(where, "last launch --resume: want " + *want + ", got " + (got ? *got : "none"));
            }
        }
        if (const JsonValue* p = ex.get("prompts_to_last_spawn"); p && p->as_array()) {
            const auto got = prompts_to_last_spawn();
            const auto& want = *p->as_array();
            bool ok = got.size() == want.size();
            for (std::size_t i = 0; ok && i < want.size(); ++i) {
                const std::string* w = want[i].as_string();
                ok = w != nullptr && got[i].find(*w) != std::string::npos;
            }
            if (!ok) {
                std::string g;
                for (const auto& x : got) g += "[" + x + "]";
                fail(where, "prompts to the newest process: want " + p->dump() + ", got " + g);
            }
        }
        if (auto open = ex.get_bool("turn_open")) {
            if ((s->open_turn != 0) != *open) {
                fail(where, std::string("turn open: want ") + (*open ? "yes" : "no") + ", open_turn " +
                                std::to_string(s->open_turn));
            }
        }
        if (auto v = ex.get_str("vendor_session")) {
            if (s->vendor_session_id != *v) fail(where, "vendor session: want " + *v + ", got " + s->vendor_session_id);
        }
        if (auto v = ex.get_str("vendor_session_not")) {
            if (s->vendor_session_id == *v) fail(where, "vendor session still " + *v);
        }
        if (auto n = ex.get_str("notice_contains")) {
            if (!any_notice(*n)) fail(where, "no notice says: " + *n);
        }
        if (auto n = ex.get_str("notice_absent")) {
            if (any_notice(*n)) fail(where, "a notice says: " + *n);
        }
    }
};

void run_walks(const JsonValue& doc) {
    const JsonValue* session = doc.get("session");
    const JsonValue* prelude = doc.get("prelude");
    const JsonValue* walks = doc.get("walks");
    if (!session || !prelude || !prelude->as_array() || !walks || !walks->as_array()) {
        fail("fixture", "resume-walks.json lacks session, prelude or walks");
        return;
    }
    for (const auto& w : *walks->as_array()) {
        const std::string id = w.get_str("id").value_or("?");
        const int before = g_failures;
        Rig rig;
        if (!rig.open(*session, id)) continue;
        std::size_t k = 0;
        for (const auto& s : *prelude->as_array()) rig.step(s, id + " prelude#" + std::to_string(k++));
        k = 0;
        if (const JsonValue* steps = w.get("steps"); steps && steps->as_array()) {
            for (const auto& s : *steps->as_array()) rig.step(s, id + " step#" + std::to_string(k++));
        }
        if (g_failures == before) ++g_case_pass;
        ++g_case_total;
        std::printf("%s %s\n", g_failures == before ? "PASS" : "FAIL", id.c_str());
    }
}

// v1's default Claude start selects no setting sources (drivers/claude/drivers.example 16-20): the SDK passes
// settingSources [] as --setting-sources= with an empty value, so no user, project or local settings load and
// checkProjectSettings inspects nothing (project-settings.json S1). With the flag left out the CLI loads every source,
// so v2 must pass it, empty (row 1.13, claude_turn_flags).
void default_launch_selects_no_setting_sources() {
    HarnessLaunchOptions o;
    o.harness = Harness::Claude;
    o.binary = "/bin/claude";
    o.account_home = "/srv/row03/accounts/work";
    o.resume_session = "kept";
    o.wall.admin = true;
    o.wall.cwd = "/work/ada";
    HarnessLaunchSpec spec;
    const int before = g_failures;
    if (!build_launch_spec(o, spec).is_ok()) {
        fail("S1-default-launch", "build_launch_spec refused");
    } else {
        bool empty_sources = false;
        for (const auto& a : spec.argv) {
            if (a == "--setting-sources=") empty_sources = true;
            if (a == "--setting-sources" || (a.rfind("--setting-sources=", 0) == 0 && a != "--setting-sources=")) {
                fail("S1-default-launch", "default Claude launch selects a setting source: " + a);
            }
        }
        if (!empty_sources) fail("S1-default-launch", "default Claude launch does not pass --setting-sources= (empty)");
        bool resume = false;
        for (std::size_t i = 0; i + 1 < spec.argv.size(); ++i) resume |= spec.argv[i] == "--resume" && spec.argv[i + 1] == "kept";
        if (!resume) fail("S1-default-launch", "a session id is not passed as --resume <id>");
    }
    if (g_failures == before) ++g_case_pass;
    ++g_case_total;
    std::printf("%s S1-default-launch\n", g_failures == before ? "PASS" : "FAIL");
}

} // namespace

#include "../common/parity_line.h"
int main() {
    const std::string dir = ROW03_FIXTURE_DIR;
    JsonValue walks;
    if (!parse_json(read_file(dir + "/resume-walks.json"), walks).is_ok()) {
        std::fprintf(stderr, "FAIL fixture: cannot read %s/resume-walks.json\n", dir.c_str());
        return 1;
    }
    run_walks(walks);
    default_launch_selects_no_setting_sources();
    std::printf("row-03: %d failure(s)\n", g_failures);
    parity_line("v1_parity_row03", g_case_pass, g_case_total - g_case_pass);
    return g_failures == 0 ? 0 : 1;
}
