// v1 parity, PORTS row 17 (v1.0.22 #1033, v1.0.20 #973): `/agents` and the post-switch "go on" prompt.
//
// Drives v2's home for the row, the A8 session coordinator (app/drivers/sessions.h DriverSessionManager), with the
// fixtures in tests/fixtures/v1-parity/row-17/ (v1's expected behaviour, cited there):
//   agents-cases.json: a session's own turn and the child-agents line its driver reports, then the person's
//     `/agents`; the notice it answers must be v1's table to the byte (policy/rules/server/conversation.star
//     _agents_table on main 01058c7a).
//   switch-cases.json: a person's switch of the session's account; the AI must be sent
//     "Switched to another account. Please continue" exactly as often as v1 sends it (src/server/supervisor.cpp
//     Supervisor::accountSwitched on main 01058c7a), and never as the person's own transcript entry.
//
// Expected on v2 today (2542e007f): FAILS. submit_user_command answers "/agents" with "Executed `/agents`", and
// create_or_update_session with a new account sends nothing. Cases that v2 already meets by doing nothing (a switch
// into an open turn, the same account, a model change) pass; they are the negative controls for a port that sends
// the prompt too often.
//
// No real time, sockets or network: a MockProcessHost, an in-memory store, Mock-harness protocol lines.

#include "sessions.h"
#include "json.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_ROW17_DIR
#error "NEXUS_V1_PARITY_ROW17_DIR must name tests/fixtures/v1-parity/row-17"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

// One counted check; its case is <group>/<name>.
void report(bool ok, const std::string& group, const std::string& name, const std::string& detail = {}) {
    v1p::Case kase(group + "/" + name);
    if (CHECK_V1(ok, detail)) std::printf("PASS %s/%s\n", group.c_str(), name.c_str());
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    SETUP(static_cast<bool>(in), "cannot read fixture " + path);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

JsonValue load_fixture(const char* file) {
    JsonValue doc;
    const std::string path = std::string(NEXUS_V1_PARITY_ROW17_DIR) + "/" + file;
    SETUP(parse_json(read_file(path), doc, 16u << 20).is_ok() && doc.is_object(),
          "fixture " + path + " is not a JSON object");
    return doc;
}

const JsonValue::Array& array_of(const JsonValue& v, std::string_view key) {
    static const JsonValue::Array empty;
    const JsonValue* a = v.get(key);
    return (a && a->is_array()) ? *a->as_array() : empty;
}

std::string str_of(const JsonValue& v, std::string_view key) { return v.get_str(key).value_or(""); }

bool bool_of(const JsonValue& v, std::string_view key) {
    const JsonValue* b = v.get(key);
    return b && b->as_bool().value_or(false);
}

std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string json_strings(const std::vector<std::string>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? "," : "") + json_string(v[i]);
    return out + "]";
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

// One coordinator over an in-memory store, its driver a MockProcessHost whose written lines are kept.
struct Rig {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> written;
    std::unique_ptr<MockProcessHost> host;
    std::unique_ptr<DriverSessionManager> mgr;
    proto::LineReader reader{proto::kMaxLineBytes};
    std::uint64_t now = 1000;

    explicit Rig(const std::string& tag) {
        host = std::make_unique<MockProcessHost>([this](std::string_view line) -> std::vector<std::string> {
            written.emplace_back(line);
            return {};
        });
        SETUP(st::Store::open(fs, "row17-" + tag, st::OpenOptions{}, store).is_ok() &&
                  DriverSessionManager::open(*store, *host, "row17-guid", "/srv/row17", mgr, {}, now).is_ok(),
              "cannot open the coordinator for " + tag);
        mgr->set_wall_wrapper(pass_through_wall);
    }

    Status feed(const std::string& session, const std::string& line) {
        now += 10;
        return mgr->feed_raw_chunk(session, reader, line + "\n", now);
    }
};

SessionConfig mock_session(const std::string& id) {
    SessionConfig cfg;
    cfg.session_id = id;
    cfg.ai_name = "ada";                       // synthetic
    cfg.harness = Harness::Mock;
    cfg.binary = "/opt/row17/mock-driver";     // never run: the host is a mock
    cfg.account = "first";
    cfg.account_home = "/srv/row17/home";
    return cfg;
}

// ---- /agents -----------------------------------------------------------------------------------------------------

void agents_case(const JsonValue& c) {
    const std::string name = str_of(c, "name");
    Rig rig("agents-" + name);
    const std::string id = "s-agents";
    SessionConfig cfg = mock_session(id);
    const JsonValue* session = c.get("session");
    cfg.model = session ? str_of(*session, "model") : "";
    cfg.effort = session ? str_of(*session, "effort") : "";
    SETUP(rig.mgr->create_or_update_session(cfg).is_ok(), "agents/" + name + ": session refused");
    if (bool_of(c, "turn_open")) {
        Status s = rig.mgr->submit_prompt(id, "start the work", nullptr, false, rig.now);
        if (!s.is_ok() || rig.mgr->session(id)->open_turn == 0)
            return report(false, "agents", name, "could not open the AI's own turn: " + s.message());
    }
    const JsonValue* kids = c.get("children");
    const std::uint64_t count = kids ? kids->get_u64("count").value_or(0) : 0;
    if (count > 0) {
        std::vector<std::string> models, efforts;
        bool any_model = false, any_effort = false;
        for (const JsonValue& run : array_of(*kids, "runs")) {
            const auto* r = run.as_array();
            if (!r || r->size() != 3) continue;
            const std::string m = *(*r)[0].as_string();
            const std::string e = *(*r)[1].as_string();
            const std::uint64_t n = (*r)[2].as_u64().value_or(0);
            for (std::uint64_t i = 0; i < n; ++i) {
                models.push_back(m);
                efforts.push_back(e);
            }
            any_model = any_model || !m.empty();
            any_effort = any_effort || !e.empty();
        }
        std::string line = "{\"kind\":\"child-agents\",\"count\":" + std::to_string(count);
        if (any_model) line += ",\"models\":" + json_strings(models);
        if (any_effort) line += ",\"efforts\":" + json_strings(efforts);
        line += "}";
        Status fs = rig.feed(id, line);
        if (!fs.is_ok() || rig.mgr->session(id)->child_count != count)
            return report(false, "agents", name, "child-agents line not taken: " + fs.message());
    }
    std::string notice;
    Status cs = rig.mgr->submit_user_command(id, "/agents", &notice);
    const std::string expected = str_of(c, "expected");
    if (!cs.is_ok()) return report(false, "agents", name, "/agents refused: " + cs.message());
    report(notice == expected, "agents", name, "--- expected (v1)\n" + expected + "\n--- got (v2)\n" + notice);
}

// ---- the post-switch prompt ----------------------------------------------------------------------------------------

void switch_case(const JsonValue& c, const std::string& prompt) {
    const std::string name = str_of(c, "name");
    Rig rig("switch-" + name);
    const std::string id = "s-switch";
    SessionConfig cfg = mock_session(id);
    cfg.model = "model-a";
    SETUP(rig.mgr->create_or_update_session(cfg).is_ok(), "switch/" + name + ": session refused");
    // The AI has a driver and has worked: idle (its turn done) or still in its turn.
    Status ps = rig.mgr->submit_prompt(id, "build it", nullptr, false, rig.now);
    if (!ps.is_ok() || rig.mgr->session(id)->open_turn == 0)
        return report(false, "switch", name, "could not open a turn: " + ps.message());
    const JsonValue* before = c.get("before");
    if (!(before && bool_of(*before, "turn_open"))) {
        const std::uint64_t turn = rig.mgr->session(id)->open_turn;
        rig.feed(id, "{\"kind\":\"done\",\"turn\":" + std::to_string(turn) + ",\"outcome\":\"ok\"}");
        if (rig.mgr->session(id)->open_turn != 0) return report(false, "switch", name, "turn did not end");
    }
    const std::size_t mark = rig.written.size();
    for (const JsonValue& step : array_of(c, "steps")) {
        if (const JsonValue* sw = step.get("switch")) {
            // The person's switch: only the session's account changes (its home is kept, so no wall input changes
            // and no restart is forced; a port may restart, the test reads what is written either way).
            cfg.account = str_of(*sw, "to");
            rig.mgr->create_or_update_session(cfg);   // a refusal (an open turn) is v2's to make: what is sent counts
        } else if (const JsonValue* m = step.get("model")) {
            cfg.model = *m->as_string();
            rig.mgr->create_or_update_session(cfg);
        } else if (step.get("turn_ends")) {
            const std::uint64_t turn = rig.mgr->session(id)->open_turn;
            if (turn != 0) rig.feed(id, "{\"kind\":\"done\",\"turn\":" + std::to_string(turn) + ",\"outcome\":\"ok\"}");
        }
    }
    // What the AI was sent after the steps: Mock `send` lines whose prompt is (or ends with) the switch prompt.
    std::size_t told = 0;
    std::string sends;
    for (std::size_t i = mark; i < rig.written.size(); ++i) {
        JsonValue doc;
        if (!parse_json(rig.written[i], doc).is_ok() || str_of(doc, "kind") != "send") continue;
        const std::string p = str_of(doc, "prompt");
        sends += "  send: " + p + "\n";
        if (p == prompt || (p.size() > prompt.size() + 2 && p.compare(p.size() - prompt.size() - 2, std::string::npos,
                                                                       "\n\n" + prompt) == 0))
            ++told;
    }
    const std::size_t want = array_of(c, "sent").size();
    bool shown_as_person = false;
    for (const auto& item : rig.mgr->session(id)->transcript)
        if (item.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && item.text.find(prompt) != std::string::npos)
            shown_as_person = true;
    report(told == want && !shown_as_person, "switch", name,
           "expected the switch prompt sent " + std::to_string(want) + " time(s), got " + std::to_string(told) +
               (shown_as_person ? "; and it shows as the person's own entry" : "") + "\n" + sends);
}

} // namespace

int main() {
    v1p::card("v1_parity_row17");
    // /agents and the post-switch go on are not v1s (row 2.11).
    v1p::expected_fail({
        {"agents/nothing_at_work", "slash-agents and the post-switch go on are not v1s"},
        {"agents/mixed_models_and_efforts", "slash-agents and the post-switch go on are not v1s"},
        {"agents/no_effort_reported_ties_by_name", "slash-agents and the post-switch go on are not v1s"},
        {"agents/own_turn_only", "slash-agents and the post-switch go on are not v1s"},
        {"agents/short_model_names", "slash-agents and the post-switch go on are not v1s"},
        {"agents/effort_order_and_unlisted_level", "slash-agents and the post-switch go on are not v1s"},
        {"agents/markdown_escaped_model_name", "slash-agents and the post-switch go on are not v1s"},
        {"agents/children_past_reported_models", "slash-agents and the post-switch go on are not v1s"},
        {"switch/idle_switch_tells_ai_to_go_on", "slash-agents and the post-switch go on are not v1s"},
        {"switch/switch_into_open_turn_sends_nothing", "slash-agents and the post-switch go on are not v1s"},
        {"switch/two_switches_while_idle_send_one", "slash-agents and the post-switch go on are not v1s"},
        {"switch/same_account_is_no_switch", "slash-agents and the post-switch go on are not v1s"},
        {"switch/model_change_is_no_switch", "slash-agents and the post-switch go on are not v1s"},
    });
    const JsonValue agents = load_fixture("agents-cases.json");
    for (const JsonValue& c : array_of(agents, "cases")) {
        if (bool_of(c, "v2_drivable")) agents_case(c);
        else std::printf("SKIP agents/%s (fixture only: v1 resolves it by harness from the catalog)\n",
                         str_of(c, "name").c_str());
    }
    const JsonValue switches = load_fixture("switch-cases.json");
    const std::string prompt = str_of(switches, "prompt");
    for (const JsonValue& c : array_of(switches, "cases")) {
        if (bool_of(c, "v2_drivable")) switch_case(c, prompt);
        else std::printf("SKIP switch/%s (fixture only: %s)\n", str_of(c, "name").c_str(),
                         str_of(c, "v2_note").c_str());
    }
    return v1p::finish();
}
