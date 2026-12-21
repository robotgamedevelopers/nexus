// v1 parity, PORTS row 34: Load (Command-L and /load, one selector headed "Load Session") and the archive question
// ("Archive <session name>?", Enter and Escape, no buttons, the selection sound), driven against v2's homes:
//   S3   scripts/views/workspace.star (the window's command table and key dispatcher, through the views host), and
//   A9   app/bus BusEngine (the server's sessions: a load brings an archived session back under its own id).
//   A11  WindowShell (native question rendering, pointer and keyboard input, and cue dispatch).
// Expected values come from tests/fixtures/v1-parity/row-34/cases.json, from v1 main 01058c7a.
#include "bus.h"
#include "composer_key_event.h"
#include "views_host.h"
#include "window_shell.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef NEXUS_ROW34_REPO_ROOT
#define NEXUS_ROW34_REPO_ROOT "."
#endif

namespace {

namespace views = nexus::views;
namespace json = nexus::views::detail;
namespace bus = nexus::app::bus;

const char* const kWorkspace = "scripts/views/workspace.star";

int g_pass = 0;
int g_fail = 0;
int g_missing = 0;

void pass(const std::string& id) {
    ++g_pass;
    std::printf("PASS    %s\n", id.c_str());
}
void fail(const std::string& id, const std::string& why) {
    ++g_fail;
    std::printf("FAIL    %s: %s\n", id.c_str(), why.c_str());
}
void missing(const std::string& id, const std::string& what) {
    ++g_missing;
    std::printf("MISSING %s: %s\n", id.c_str(), what.c_str());
}

const json::JsonValue& member(const json::JsonValue& v, const std::string& key) {
    static const json::JsonValue kNull;
    const auto* o = v.as_object();
    if (o == nullptr) return kNull;
    const auto it = o->find(key);
    return it == o->end() ? kNull : it->second;
}
bool has(const json::JsonValue& v, const std::string& key) {
    const auto* o = v.as_object();
    return o != nullptr && o->count(key) != 0;
}
std::string str(const json::JsonValue& v) { return v.as_string_or(""); }
std::string dump(const json::JsonValue& v) { return json::json_dump(v); }

// One call into the views host: the parsed result, or why it could not be made (a function v2 lacks says so).
struct Call {
    bool ok = false;
    json::JsonValue result;
    std::string error;
};

Call call(const views::ViewsHost& host, const char* fn, const json::JsonValue& args) {
    Call out;
    const views::CallOutcome r = host.call(kWorkspace, fn, dump(args));
    if (!r.ok) {
        out.error = r.error;  // a function v2 does not define yet, or one that failed: the error says which
        return out;
    }
    std::string err;
    if (!json::parse_json(r.result_json, out.result, err)) {
        out.error = "unparsable result: " + err;
        return out;
    }
    out.ok = true;
    return out;
}

json::JsonValue arr(std::vector<json::JsonValue> items) { return json::JsonValue(json::JsonArray(std::move(items))); }
json::JsonValue s(const std::string& v) { return json::JsonValue(v); }
json::JsonValue b(bool v) { return json::JsonValue(v); }

// ---- S3: keys ----------------------------------------------------------------------------------------------------

std::string commandLIntent(const views::ViewsHost& host) {
    const Call r = call(host, "dispatch_key", arr({s("Command+L"), s("ai"), b(true), b(false)}));
    return r.ok ? str(member(r.result, "intent")) : std::string();
}

void keys(const views::ViewsHost& host, const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const bool mac = has(c, "mac_mode") ? member(c, "mac_mode").as_bool_or(true) : true;
        const Call r = call(host, "dispatch_key",
                            arr({member(c, "chord"), member(c, "tab_kind"), b(mac), member(c, "repeat")}));
        if (!r.ok) { missing(id, "dispatch_key: " + r.error); continue; }
        const auto& want = member(c, "expect");
        const bool handled = member(r.result, "handled").as_bool_or(false);
        if (handled != member(want, "handled").as_bool_or(false)) {
            fail(id, str(member(c, "chord")) + " on a " + str(member(c, "tab_kind")) + " tab: handled " +
                         (handled ? "true" : "false") + ", v1 " + dump(want) + " (got " + dump(r.result) + ")");
            continue;
        }
        const auto intent = str(member(r.result, "intent"));
        if (handled && (intent == "open_session_loader" ? "archived_sessions" : intent) != str(member(want, "intent"))) {
            fail(id, "intent \"" + str(member(r.result, "intent")) + "\", v1 \"" + str(member(want, "intent")) + "\"");
            continue;
        }
        pass(id);
    }
}

void helpRow(const views::ViewsHost& host, const json::JsonValue& row) {
    const std::string id = str(member(row, "id"));
    const Call r = call(host, "build_command_palette", arr({arr({}), s("")}));
    if (!r.ok) { missing(id, "build_command_palette: " + r.error); return; }
    for (const auto& cmd : *r.result.as_array()) {
        if (str(member(cmd, "shortcut")) != str(member(row, "shortcut"))) continue;
        const auto intent = str(member(cmd, "handler_intent"));
        if ((intent == "open_session_loader" ? "archived_sessions" : intent) != str(member(row, "intent")) ||
            str(member(cmd, "title")) != str(member(row, "title"))) {
            fail(id, "the Command-L row is " + dump(cmd) + ", v1 \"" + str(member(row, "title")) + "\" running " +
                         str(member(row, "intent")));
            return;
        }
        const Call help = call(host, "help_rows", arr({}));
        if (!help.ok) { missing(id, "help_rows: " + help.error); return; }
        const auto* rows = help.result.as_array();
        const auto heading = dump(arr({s(""), member(row, "group")}));
        const auto shortcut = dump(arr({member(row, "shortcut"), member(row, "title")}));
        const auto slash = dump(arr({member(row, "slash"), member(row, "slash_title")}));
        for (std::size_t i = 0; rows && i + 2 < rows->size(); ++i) {
            if (dump((*rows)[i]) == heading && dump((*rows)[i + 1]) == shortcut && dump((*rows)[i + 2]) == slash) {
                pass(id);
                return;
            }
        }
        fail(id, "expected " + heading + " to begin with " + shortcut + " and " + slash);
        return;
    }
    missing(id, "the command table has no Command-L row (\"Load session\", archived_sessions)");
}

// ---- S3: /load in the prompt -------------------------------------------------------------------------------------

void prompt(const views::ViewsHost& host, const json::JsonValue& cases) {
    const std::string commandL = commandLIntent(host);
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        // Both submit chords reach the same composer API, which takes no key argument.
        const auto key = str(member(c, "key"));
        if (key != "Enter" && key != "Command+Enter") { fail(id, "unexpected submit key " + key); continue; }
        const Call r = call(host, "dispatch_composer_command",
                            arr({member(c, "text"), member(c, "tab_kind"), member(c, "primary")}));
        if (!r.ok) { missing(id, "dispatch_composer_command: " + r.error); continue; }
        const auto& want = member(c, "expect");
        std::string why;
        const auto intent = str(member(r.result, "intent"));
        const bool handled = member(r.result, "handled").as_bool_or(false);
        const std::string op = !handled ? "prompt" : intent == "open_session_loader" ? "load" :
                               intent == "show_notice" ? "notice" : "unknown";
        const auto text = str(member(member(r.result, "args"), "text"));
        const bool keepDraft = !member(r.result, "clear_draft_on_open").as_bool_or(false);
        if (!has(r.result, "handled") || op != str(member(want, "op")))
            why = "composer returned " + dump(r.result) + ", v1 " + dump(want);
        else if (op == "load" && (intent != commandL || str(member(want, "intent")) != "archived_sessions"))
            why = "/load runs " + intent + ", Command-L runs " + commandL + ", v1 " + dump(want);
        else if (has(want, "text") && text != str(member(want, "text")))
            why = "notice " + text + ", v1 " + dump(member(want, "text"));
        else if ((!handled) != member(want, "sent_to_ai").as_bool_or(false))
            why = "handled " + dump(member(r.result, "handled")) + ", v1 sent_to_ai " + dump(member(want, "sent_to_ai"));
        else if (has(want, "keep_draft") && keepDraft != member(want, "keep_draft").as_bool_or(false))
            why = "clear_draft_on_open " + dump(member(r.result, "clear_draft_on_open")) +
                  ", v1 keep_draft " + dump(member(want, "keep_draft"));
        if (why.empty()) pass(id);
        else fail(id, "\"" + str(member(c, "text")) + "\" + " + str(member(c, "key")) + ": " + why);
    }
}

// ---- A11/S3: the Load selector -----------------------------------------------------------------------------------

bool sameItems(const json::JsonValue& panel, const json::JsonValue& want, std::string& why) {
    using json::JsonObject;
    const auto& props = member(panel, "props");
    const auto* body = member(panel, "children").as_array();
    if (str(member(panel, "type")) != "modal" || !member(props, "open").as_bool_or(false) ||
        str(member(props, "dismiss_command")) != "session.load.dismiss" || !body || body->size() > 1) {
        why = "expected an open Load modal, got " + dump(panel);
        return false;
    }
    json::JsonArray items;
    items.emplace_back(JsonObject{{"text", member(props, "title")}});
    if (!body->empty()) {
        const auto& node = body->front();
        const auto& content = member(node, "props");
        const auto& pick = member(content, "on_select");
        const auto* rows = member(content, "rows").as_array();
        if (str(member(node, "type")) == "text") {
            items.emplace_back(JsonObject{{"text", member(content, "value")}});
        } else if (str(member(node, "type")) == "data_table" && rows && !rows->empty() &&
                   str(member(pick, "command")) == "session.load.pick" &&
                   str(member(member(pick, "args"), "tab_id")) == "ai-a") {
            for (const auto& row : *rows) {
                const auto& id = member(row, "id");
                items.emplace_back(JsonObject{{"text", member(row, "label")}, {"action", s("choose:" + str(id))},
                                              {"selected", b(id == member(content, "selected_id"))}});
            }
        } else {
            why = "unexpected loader body or selection action " + dump(node);
            return false;
        }
    }
    const json::JsonValue got(std::move(items));
    if (got == want) return true;
    why = "items " + dump(got) + ", v1 " + dump(want);
    return false;
}

void selector(const views::ViewsHost& host, const json::JsonValue& cases, const json::JsonValue& neverBinds) {
    using json::JsonObject;
    using json::JsonValue;
    const JsonValue tab(JsonObject{{"id", s("ai-a")}, {"kind", s("ai")}});
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const auto& ui = member(c, "ui");
        const auto& config = member(c, "config");
        const auto& text = member(config, "ui_text");
        const auto& rows = *member(ui, "archived").as_array();
        std::int64_t index = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (member(rows[i], "id") == member(ui, "choice_value")) index = static_cast<std::int64_t>(i);
        JsonObject fields{{"tab_id", s("ai-a")}, {"rows", member(ui, "archived")}, {"index", JsonValue(index)},
                          {"complete", member(ui, "archived_end")}, {"failed", b(member(ui, "archived_failed").as_bool_or(false))}};
        if (has(text, "load_title")) fields["title"] = member(text, "load_title");
        if (has(text, "load_empty")) fields["empty_text"] = member(text, "load_empty");
        const auto& flags = member(config, "ui_flags");
        if (has(flags, "selector_wrap")) fields["wrap"] = member(flags, "selector_wrap");
        const JsonValue loader(std::move(fields));
        const JsonValue state(JsonObject{{"active_tab", s("ai-a")}, {"tabs", arr({tab})}, {"session_loader", loader}});
        const Call r = call(host, "render_workspace", arr({state}));
        if (!r.ok) { missing(id, "render_workspace: " + r.error); continue; }
        const auto* children = member(member(r.result, "root"), "children").as_array();
        if (!children || children->empty()) { fail(id, "missing workspace children"); continue; }
        const auto& want = member(c, "expect");
        std::string why;
        if (!sameItems(children->back(), member(want, "items"), why)) {
            fail(id, str(member(c, "note")) + ": " + why);
            continue;
        }

        JsonObject keys;
        auto check = [&](const std::string& chord) {
            const Call key = call(host, "dispatch_session_loader_key", arr({loader, s(chord)}));
            const auto& args = member(key.result, "args");
            const auto intent = str(member(key.result, "intent"));
            if (!key.ok || !member(key.result, "handled").as_bool_or(false) ||
                (intent != "noop" && str(member(args, "tab_id")) != "ai-a")) {
                why = chord + ": " + (key.ok ? dump(key.result) : key.error);
                return;
            }
            if (intent == "dismiss_session_loader") keys[chord] = s("picker:close");
            else if (intent == "restore_session") keys[chord] = s("choose:" + str(member(args, "session_id")));
            else if ((chord == "ArrowUp" || chord == "ArrowDown") && !rows.empty() &&
                     (intent == "step_session_loader" || intent == "noop")) {
                // At a clamped edge v2 consumes the key and keeps the current selection.
                const auto next = intent == "noop" ? index : member(args, "index").as_int_or(-1);
                if (next < 0 || static_cast<std::size_t>(next) >= rows.size()) why = chord + ": invalid index";
                else keys[chord] = s("point:" + str(member(rows[static_cast<std::size_t>(next)], "id")));
            } else if (intent != "noop") why = chord + ": " + dump(key.result);
        };
        for (const auto* chord : {"Escape", "ArrowUp", "ArrowDown", "Enter"}) check(chord);
        for (const auto& chord : *neverBinds.as_array()) check(str(chord));
        const JsonValue actual(std::move(keys));
        if (actual != member(want, "keys")) why = "keys " + dump(actual) + ", v1 " + dump(member(want, "keys"));
        if (!why.empty()) { fail(id, str(member(c, "note")) + ": " + why); continue; }
        pass(id);
    }
}

// ---- A11: the archive question -----------------------------------------------------------------------------------

namespace archive_test {
using namespace nexus::app::window;

struct Question {
    std::vector<CueSlot> cues;
    std::vector<std::uint64_t> submissions;
    WindowShell shell{{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false};
    Rect card{};
    std::string title;
    TextAlign align = TextAlign::Start;

    bool open(const std::string& label) {
        TabState tab;
        tab.tab_id = 41;
        tab.session_id = 101;
        tab.title = "Emma";
        if (!shell.open_tab(tab).is_ok()) return false;
        shell.set_session_archive_handlers(
            [label](std::uint64_t tab_id, std::uint64_t requested) -> std::optional<SessionArchiveTarget> {
                if (tab_id != 41 || (requested && requested != 101)) return std::nullopt;
                return SessionArchiveTarget{101, label, true};
            },
            [this](std::uint64_t tab_id, std::uint64_t session_id) {
                submissions.push_back(session_id);
                return tab_id == 41;
            });
        shell.audio().set_sink([this](CueSlot cue, SynthesizedCue) { cues.push_back(cue); });
        const auto before = shell.render_active_frame().cmd_count;
        KeyEvent close{KeyCode::CharW};
        close.super_or_cmd = true;
        if (shell.key_press(close, 1.0).action_id != "ask_archive_session" ||
            !shell.archive_question_open() || !shell.is_prompt_suppressed() || !submissions.empty()) return false;
        const auto frame = shell.render_active_frame();
        // Exactly a scrim, card and title. No extra lines or buttons.
        if (frame.cmd_count != before + 3 || frame.cmds[before].kind != DrawCmdKind::FillRect ||
            frame.cmds[before + 1].kind != DrawCmdKind::RoundedRect ||
            frame.cmds[before + 2].kind != DrawCmdKind::TextRun) return false;
        card = frame.cmds[before + 1].rect;
        title = frame.cmds[before + 2].text;
        align = frame.cmds[before + 2].text_align;
        return true;
    }

    bool answer(const std::string& input, const std::string& expected, const std::string& cue,
                const std::string& action = "archive_session") {
        cues.clear();
        UiAction result;
        if (input == "press_outside") result = shell.click(0, 0, 2.0);
        else if (input == "press_on_card") result = shell.click(card.x + 1, card.y + 1, 2.0);
        else {
            nexus::core::interface::Input key;
            if (input == "Enter" || input == "Shift+Enter") key.key_sym = 13;
            else if (input == "Escape") key.key_sym = 27;
            else if (input == "Y" || input == "N") key.key_sym = input.front();
            else return false;
            if (input == "Shift+Enter") key.modifiers = nexus::core::interface::mod::shift;
            result = shell.key_press(window_key_event(key), 2.0);
        }
        std::vector<CueSlot> expected_cues;
        if (cue == "select") expected_cues.push_back(CueSlot::Select);
        else if (cue == "cancel") expected_cues.push_back(CueSlot::Close);
        else if (!cue.empty()) return false;
        if (cues != expected_cues) return false;
        if (shell.archive_question_open() != (expected == "none")) return false;
        if (expected == "yes")
            return result.kind == UiActionKind::ActivateWidget && result.action_id == action &&
                   submissions == std::vector<std::uint64_t>{101};
        if (!submissions.empty()) return false;
        if (expected == "no") return result.kind == UiActionKind::DismissModal;
        return expected == "none" && result.kind == UiActionKind::None;
    }
};
}  // namespace archive_test

void modal(const views::ViewsHost& host, const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const auto& want = member(c, "expect");
        const auto label = str(member(member(c, "fields"), "session"));
        const auto spec = call(host, "archive_question_spec", arr({s(label), member(c, "config")}));
        if (!spec.ok) { missing(id, spec.error); continue; }
        if (member(spec.result, "ok") != member(want, "ok")) {
            fail(id, "unexpected archive configuration result " + dump(spec.result));
            continue;
        }
        if (!member(want, "ok").as_bool_or(false)) {
            if (member(spec.result, "error") != member(want, "error")) fail(id, dump(spec.result));
            else pass(id);
            continue;
        }
        archive_test::Question question;
        if (!question.open(label) || question.title != str(member(spec.result, "title")) ||
            question.title != str(member(want, "title"))) {
            fail(id, "expected a title-only archive question " + dump(want) + ", got " + question.title);
            continue;
        }
        if (has(want, "action")) {
            using namespace nexus::app::window;
            archive_test::Question cancel;
            if (!member(want, "lines").as_array()->empty() || !member(want, "buttons").as_array()->empty() ||
                str(member(want, "title_align")) != "center" || question.align != TextAlign::Center ||
                !member(want, "open_cue").as_bool_or(false) || member(want, "own_cue").as_bool_or(true) ||
                question.cues != std::vector<CueSlot>{CueSlot::Open} ||
                !question.answer("Enter", "yes", str(member(want, "accept_cue")), str(member(want, "action"))) ||
                !member(want, "cancel_cue").as_bool_or(false) || !cancel.open(label) ||
                !cancel.answer("Escape", "no", "cancel")) {
                fail(id, "archive layout, submission or audio differs from " + dump(want));
                continue;
            }
        }
        pass(id);
    }
}

void modalKeys(const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const auto& want = member(c, "expect");
        const auto input = str(member(c, "input"));
        archive_test::Question question;
        if (!question.open("Fix the CI") ||
            !question.answer(input, str(member(want, "answer")), str(member(want, "cue")))) {
            fail(id, input + " on the archive question: expected " + dump(want));
            continue;
        }
        pass(id);
    }
}

// ---- A9: a load brings the archived session back -----------------------------------------------------------------

void loads(const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        bus::MemoryStoreBackend store;
        bus::ManualClock clock(1'796'000'000'000ull);
        bus::BuiltinSecretScanner scanner;
        bus::NullWakeSink sink;
        bus::BusEngine engine(store, clock, scanner, sink);
        if (!engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok || !engine.add_ai("rowan").ok) {
            fail(id, "setup: init_home or add_ai refused");
            continue;
        }
        std::map<std::string, std::uint64_t> ids;
        bool setup = true;
        for (const auto& label : *member(c, "sessions").as_array()) {
            std::uint64_t sid = 0;
            setup = setup && engine.open_session("rowan", sid, str(label)).ok;
            ids[str(label)] = sid;
        }
        if (!member(c, "archive").is_null()) setup = setup && engine.archive_session(ids[str(member(c, "archive"))]).ok;
        if (!setup) { fail(id, "setup: open_session or archive_session refused"); continue; }
        const std::string target = str(member(c, "load"));
        const std::uint64_t sid = ids.count(target) ? ids[target] : 9'999'999ull;
        const auto before = engine.snapshot();
        const bus::Status st = engine.restore_session(sid, "rowan");
        const auto& want = member(c, "expect");
        if (st.ok != member(want, "ok").as_bool_or(false)) {
            fail(id, str(member(c, "note")) + ": load " + (st.ok ? "accepted" : "refused (" + st.message + ")") +
                         ", v1 " + (member(want, "ok").as_bool_or(false) ? "accepts" : "refuses"));
            continue;
        }
        const auto after = engine.snapshot();
        std::string why;
        if (has(want, "why")) {
            auto message = str(member(want, "why"));
            const auto placeholder = message.find("{id}");
            if (placeholder != std::string::npos) message.replace(placeholder, 4, std::to_string(sid));
            if (st.message != message) why = "expected " + message + ", got " + st.message;
        }
        if (after.sessions.size() != before.sessions.size())
            why = "a load made or dropped a session record: the same id comes back";
        if (why.empty() && has(want, "archived")) {
            const auto restored = std::find_if(after.sessions.begin(), after.sessions.end(),
                                               [sid](const auto& sess) { return sess.id == sid; });
            if (restored == after.sessions.end()) why = "target session disappeared";
            else if (restored->archived != member(want, "archived").as_bool_or(false))
                why = "target session has the wrong archived flag";
        }
        if (why.empty() && has(want, "new_session")) {
            const bool created = std::any_of(after.sessions.begin(), after.sessions.end(), [&](const auto& sess) {
                return std::none_of(before.sessions.begin(), before.sessions.end(),
                                    [&](const auto& old) { return old.id == sess.id; });
            });
            if (created != member(want, "new_session").as_bool_or(false))
                why = "new_session differs from v1";
        }
        if (why.empty() && has(want, "live_ids_by_creation")) {
            std::vector<std::string> live;
            for (const auto& [label, num] : ids)
                for (const auto& sess : after.sessions)
                    if (sess.id == num && !sess.archived) live.push_back(label);
            std::vector<std::pair<std::uint64_t, std::string>> ordered;
            for (const auto& label : live) ordered.push_back({ids[label], label});
            std::sort(ordered.begin(), ordered.end());
            std::vector<std::string> got;
            for (const auto& o : ordered) got.push_back(o.second);
            std::vector<std::string> wantLive;
            for (const auto& l : *member(want, "live_ids_by_creation").as_array()) wantLive.push_back(str(l));
            if (got != wantLive) {
                why = "live sessions by creation:";
                for (const auto& g : got) why += " " + g;
                why += "; v1:";
                for (const auto& w : wantLive) why += " " + w;
            }
        }
        if (why.empty()) pass(id);
        else fail(id, str(member(c, "note")) + ": " + why);
    }
}

bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string root = NEXUS_ROW34_REPO_ROOT;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--root") root = argv[i + 1];

    std::string text;
    const std::string fixture = root + "/tests/fixtures/v1-parity/row-34/cases.json";
    if (!readFile(fixture, text)) {
        std::fprintf(stderr, "cannot read %s\n", fixture.c_str());
        return 2;
    }
    json::JsonValue cases;
    std::string err;
    if (!json::parse_json(text, cases, err)) {
        std::fprintf(stderr, "%s: %s\n", fixture.c_str(), err.c_str());
        return 2;
    }

    views::ViewsHost host;
    const views::CompileReport rep = host.load_from_directory(root, false);
    if (!rep.ok) {
        std::fprintf(stderr, "the views host could not load v2's window modules: %s\n", rep.error.c_str());
        return 2;
    }

    keys(host, member(cases, "keys"));
    helpRow(host, member(cases, "help_row"));
    prompt(host, member(cases, "prompt"));
    selector(host, member(cases, "selector"), member(cases, "selector_never_binds"));
    modal(host, member(cases, "modal"));
    modalKeys(member(cases, "modal_keys"));
    loads(member(cases, "load_session"));

    std::printf("row 34: %d passed, %d failed, %d missing in v2\n", g_pass, g_fail, g_missing);
    return g_fail == 0 && g_missing == 0 ? 0 : 1;
}
