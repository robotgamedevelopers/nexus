// Trace walk: the prompt's history in the real WindowShell, for TLC to check against models/PromptHistory.tla
// (v1.0.80 tests/model/prompt_history_walk.cpp, over the shell in place of the class alone).
//
//   app_window_prompt_history_walk <seed> <steps> <out.tla> [--faulty-overwrite]
//
// One AI tab over two sessions: the person types, deletes to empty, moves the caret, sends (a message, or a command, which
// the transcript never shows), presses Escape, switches session, and presses Up and Down, each through key_press.
//
// --faulty-overwrite empties the draft before an Up that starts a browse, so that it recalls over what was typed.
#include "window_shell.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <utility>

using namespace nexus::app::window;

namespace {

constexpr std::size_t kMaxHist = 4;
// The model's texts and the code's: "m" is the entry of two lines.
const std::array<std::pair<const char*, const char*>, 3> kTexts{{{"a", "alpha"}, {"b", "beta"}, {"m", "multi\nline"}}};
constexpr std::uint64_t kSessions[] = {101, 202};

void need(bool ok, const char* why) {
    if (ok) return;
    std::fprintf(stderr, "prompt_history_walk: %s\n", why);
    std::exit(1);
}

std::string model_name(const std::string& text) {
    if (text.empty()) return "";
    for (const auto& [name, code] : kTexts)
        if (text == code) return name;
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    need(argc >= 4, "usage: <seed> <steps> <out.tla> [--faulty-overwrite]");
    std::mt19937 rng(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::strcmp(argv[4], "--faulty-overwrite") == 0;
    need(argc == 4 || faulty, "an unknown fault");
    bool fault_fired = false;

    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    need(shell.open_ai_named_session(1, kSessions[0], "ada", "").is_ok(), "open the tab");
    need(shell.set_tab_sessions(1, {kSessions[0], kSessions[1]}).is_ok(), "its sessions");
    need(shell.select_tab(1, 0.0).is_ok(), "select it");
    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    const auto id = tree.add_node(std::move(composer));
    shell.set_panel_tree(1, std::move(tree));
    std::uint64_t frame = 0;
    double now = 0;
    const auto draw = [&] {
        (void)shell.render_active_frame(++frame);
        shell.renderer().set_focused_widget_id(id);
    };
    draw();
    std::size_t at = 0;      // the session shown
    const auto draft = [&]() -> DraftState& { return shell.draft_for_session(kSessions[at]); };
    const auto press = [&](KeyCode code) { (void)shell.key_press(KeyEvent{code}, ++now); };

    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE PromptHistoryTraceData ----\nTraceMaxHist == " << kMaxHist << "\nTrace == <<\n";
    int records = 0;
    const auto record = [&](const char* op, const std::string& text) {
        const auto list = shell.prompt_history(kSessions[at]);
        const auto& recall = shell.prompt_recall();
        out << (records++ != 0 ? ",\n" : "") << "[op |-> \"" << op << "\", text |-> \"" << model_name(text)
            << "\", session |-> " << at + 1 << ", draft |-> \"" << model_name(draft().text) << "\", hist |-> <<";
        for (std::size_t k = 0; k < list.size(); ++k) out << (k != 0 ? ", " : "") << '"' << model_name(list[k]) << '"';
        out << ">>, browsing |-> " << (recall.browsing() ? "TRUE" : "FALSE") << ", idx |-> "
            << (recall.browsing() ? recall.index() + 1 : 0) << "]";
    };
    record("init", "");
    while (records <= steps) {
        const int pick = static_cast<int>(rng() % 100);
        if (pick < 50) {
            const bool older = pick < 30;
            if (faulty && older && !shell.browsing_prompts() && !draft().text.empty() && !shell.prompt_history(kSessions[at]).empty()) {
                draft() = {};
                fault_fired = true;
            }
            press(older ? KeyCode::Up : KeyCode::Down);
            record(older ? "older" : "newer", "");
        } else if (pick < 60) {
            // An edit to any other text; "" is deleting to empty.
            const auto k = rng() % 4;
            const std::string to = k == 3 ? std::string() : std::string(kTexts[k].second);
            if (to == draft().text) continue;
            draft().selection_anchor = 0;
            draft().caret = draft().text.size();
            if (to.empty()) press(KeyCode::Backspace);
            else need(shell.insert_committed_text(to, ++now), "type");
            shell.observe_prompt();
            record("type", to);
        } else if (pick < 68) {
            if (draft().text.empty()) continue;      // the caret has nowhere to go
            press(KeyCode::Home);
            shell.observe_prompt();
            record("move", "");
        } else if (pick < 75) {
            press(KeyCode::End);
            shell.observe_prompt();
            record("end", "");
        } else if (pick < 88) {
            const auto list = shell.prompt_history(kSessions[at]);
            const std::string text = draft().text;
            if (text.empty() || (list.size() >= kMaxHist && list.front() != text)) continue;
            // A command runs in no transcript: the shell remembers it where it was typed.
            const auto position = shell.prompt_history_position(kSessions[at]);
            draft() = {};
            if (text == kTexts[1].second) shell.remember_slash_submission(kSessions[at], position, text);
            else shell.transcript_for_session(kSessions[at]).append_person_message(text);
            shell.observe_prompt();
            record("send", "");
        } else if (pick < 93) {
            press(KeyCode::Escape);
            record("escape", "");
        } else {
            const std::size_t to = 1 - at;
            const auto carried = draft();
            draft() = {};
            need(shell.select_session(1, kSessions[to], ++now).is_ok(), "show the other session");
            at = to;
            draft() = carried;       // the model's prompt is one: the same words, in the other session
            draw();
            shell.observe_prompt();
            record("switch", "");
        }
    }
    out << "\n>>\n====\n";
    need(!faulty || fault_fired, "the fault never fired");
    need(static_cast<bool>(out), "the trace was not written");
    std::printf("prompt history walk: records %d\n", records);
    return 0;
}
