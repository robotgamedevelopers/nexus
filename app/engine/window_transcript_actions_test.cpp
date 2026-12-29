// The transcript's actions (window_transcript_actions.h) over the real window shell: what the game may ask of the
// transcript, whose find bar it is as tabs and sessions change (v1.0.80 src/view.cpp followSession), and what a
// quote does with what an element handed over. No clock, no sync.
#include "app/engine/window_actions.h"
#include "app/engine/window_clip.h"
#include "app/engine/window_facts_reader.h"
#include "app/engine/window_state.h"
#include "app/window/window_shell.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

using namespace nexus::app;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
}

struct Rig {
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    engine::WindowEditsWriter edits;
    Rig() { edits.set_target(shell); }

    // The host follows the shell before each call of the game; here, by hand.
    void show(std::uint64_t tab, std::uint64_t session) { shell.transcript_control().follow(tab, session); }
    engine::WindowActionResult run(const std::string& action) {
        engine::WindowActionContext c{shell, 0.0, nullptr, nullptr, &edits};
        return engine::run_window_actions(c, "[" + action + "]");
    }
    bool does(const std::string& action) { return run(action).done == 1; }
    std::string find() const { return engine::window_sections::find(engine::WindowStateInput{shell}); }
    bool open() const { return find().find("\"open\":true") != std::string::npos; }
};

void requests() {
    Rig r;
    check(!r.does(R"({"do":"scroll_transcript","what":"top"})"), "with no conversation shown there is nothing to scroll");
    r.show(1, 10);
    check(r.does(R"({"do":"scroll_transcript","what":"page_up"})"), "a page up");
    check(r.shell.transcript_control().what == "page_up" && r.shell.transcript_control().serial == 1 &&
              r.shell.transcript_control().asked_session == 10,
          "is asked of the session shown, once");
    check(!r.does(R"({"do":"scroll_transcript","what":"sideways"})") && r.shell.transcript_control().serial == 1,
          "a way it does not go is refused");
    check(!r.does(R"({"do":"find","what":"next"})") || r.shell.transcript_control().serial == 1,
          "with no bar open, next asks for nothing");
}

void the_find_bar_is_its_sessions() {
    Rig r;
    r.show(1, 10);
    check(r.does(R"({"do":"find","what":"open"})") && r.open(), "the bar opens");
    (void)r.does(R"({"do":"find","what":"query","text":"pie"})");
    (void)r.does(R"({"do":"find","what":"count","session":"10","current":2,"total":3,"capped":false})");
    check(r.find().find(R"("query":"pie","focus":1,"current":2,"total":3)") != std::string::npos, "its state: " + r.find());
    (void)r.does(R"({"do":"find","what":"count","session":"9","current":7,"total":7,"capped":false})");
    check(r.find().find("\"total\":3") != std::string::npos, "another session's count is not this one's");
    r.show(1, 11);
    check(!r.open(), "another session of the tab puts it away");
    r.show(1, 10);
    check(r.open() && r.find().find("\"query\":\"pie\"") != std::string::npos, "and it comes back with its own");
    r.show(2, 20);
    check(!r.open(), "another tab in front closes it");
    r.show(1, 10);
    check(!r.open(), "for good");
    (void)r.does(R"({"do":"find","what":"open"})");
    check(r.find().find("\"query\":\"pie\"") != std::string::npos, "opened again, it offers the last query");
    (void)r.does(R"({"do":"find","what":"close"})");
    check(!r.open(), "it closes");
    r.shell.transcript_control().set_query(std::string(255, 'q') + "\xc3\xa9");
    check(r.shell.transcript_control().query.size() == 255, "a query is cut at 256 bytes, before a whole character");
}

void quotes() {
    Rig r;
    r.show(1, 10);
    check(!r.does(R"({"do":"quote","clip":"c1"})"), "nothing was handed over");
    r.edits.hand_over("c1", engine::WindowClip{"words", {}, nullptr, {}, {}, {}, nullptr});
    auto& draft = r.shell.draft_for_session(10);
    draft.text = "Hi";
    check(r.does(R"({"do":"quote","clip":"c1"})") && draft.text == "Hi\n\n> words\n\n" &&
              draft.caret == draft.text.size() && draft.selection_anchor == draft.caret,
          "a quote goes to the draft's end, the caret under it: " + draft.text);
    r.edits.hand_over("c2", engine::WindowClip{std::string(40000, 'x'), {}, nullptr, {}, {}, {}, nullptr});
    (void)r.does(R"({"do":"quote","clip":"c2"})");
    check(draft.text.size() == 32 * 1024, "a prompt holds 32 KiB");
    const auto session = [&] {
        r.shell.prompt_notes().settle(draft.text);
        return r.shell.prompt_notes().cut();
    };
    const auto cut = session();
    check(cut && cut->session == 10 && cut->given > 40000 && cut->given - cut->omitted == 32 * 1024 - std::string("Hi\n\n> words\n\n").size(),
          "what was left out is told");
    check(r.shell.transcript_control().what == "bottom", "and the conversation goes to its end, where that stands");
    const std::string full = draft.text;
    draft.text += "x";
    check(!session(), "until the draft changes");
    draft.text = full;
    check(!session(), "for good");
    check(r.does(R"({"do":"image_not_copied","image":"/a/b.png"})") && r.shell.prompt_notes().image(10) == "/a/b.png" &&
              r.shell.prompt_notes().image(11).empty(), "an image that was not copied is its session's");
    r.shell.own_prompt_sent(10);
    check(r.shell.prompt_notes().image(10).empty(), "until the person sends");
    check(window::cut_to_room("ab\xc3\xa9", 3) == "ab" && window::cut_to_room("ab", 0).empty(), "a cut falls before a character");
    const auto bytes = std::make_shared<const std::string>(std::string("\x89PNG\r\n\x1a\n", 8) + "x");
    r.edits.hand_over("c3", engine::WindowClip{"[Image]", {}, bytes, "image/png", "/a/b.png", "b", nullptr});
    check(r.does(R"({"do":"quote","clip":"c3"})") && draft.quoted_images.size() == 1 &&
              draft.quoted_images[0].path == "/a/b.png" && draft.quoted_images[0].original_bytes.size() == bytes->size() &&
              draft.text.size() == 32 * 1024,
          "an image is attached as its own bytes, the text as it was");
    window::WindowShell locked{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, true};
    check(!locked.client_lock().draws_content(), "a window with a lock starts locked");
    r.edits.set_target(locked);
    check(r.edits.clip("c1") == nullptr, "the lock lets go of what was handed over");
    r.edits.hand_over("c4", engine::WindowClip{"words", {}, nullptr, {}, {}, {}, nullptr});
    check(r.edits.clip("c4") == nullptr, "and takes nothing while it holds");
    check(!r.edits.copy(engine::WindowClip{"words", {}, nullptr, {}, {}, {}, nullptr}), "nor copies");
}

}  // namespace

int main() {
    requests();
    the_find_bar_is_its_sessions();
    quotes();
    if (failures == 0) std::printf("app_engine_window_transcript_actions_test: all passed\n");
    return failures == 0 ? 0 : 1;
}
