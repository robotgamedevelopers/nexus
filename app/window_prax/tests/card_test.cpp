// The cards through the real Prax window and the game's own scripts (elements/card.h, scripts/views/window_cards.star):
// where each stands, what it takes, that the locked window's tree holds the lock's card alone, and that what is typed is
// in no tree, no event and no error. Pixels on the CPU renderer; no window is opened.

#include "app/engine/window_element_facts.h"
#include "core/interface/interface.h"
#include "prax_window.h"

#include "json_lite.h"
#include "starlark.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::window_prax;
namespace ci = nexus::core::interface;
namespace engine = nexus::app::engine;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "card_test: %s\n", what.c_str());
        ++failures;
    }
}
bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

constexpr char kTyped[] = "fakeQm8vTrXwPq5LnZk3";
constexpr float kW = 1000.0f, kH = 780.0f;

// The secret dialog's side, made up: what the field reads and writes.
struct Dialog final : engine::WindowFacts, engine::WindowEdits {
    std::string typed;
    int writes = 0;
    bool full = false;
    std::string_view secret_text() const override { return typed; }
    bool set_secret(std::string_view text) override {
        ++writes;
        if (full) return false;
        typed.assign(text);
        return true;
    }
};

struct Rig {
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    PraxWindow window{1.0f};
    Dialog dialog;
    double now = 1.0;
    std::string view;

    Rig() {
        const auto loaded = game.load_game_tree(NEXUS_REPO_ROOT);
        check(loaded.ok, "the game compiles: " + loaded.error);
        window.set_facts(&dialog);
        window.set_edits(&dialog);
    }
    bool show(const std::string& state, const std::string& layer = "{}") {
        const auto made = game.call("scripts/views/window.star", "frame", "[" + state + "," + layer + "]");
        check(made.ok, "window.star frame: " + made.error);
        nexus::starlark::detail::JsonValue value;
        std::string error;
        if (!made.ok || !nexus::starlark::detail::parse_json(made.result_json, value, error)) return false;
        const auto& object = *value.as_object();
        check(window.set_theme(nexus::starlark::detail::json_dump(object.at("theme")), error), "theme: " + error);
        view = nexus::starlark::detail::json_dump(object.at("view"));
        now += 0.01;
        const bool ok = window.frame(view, now, kW, kH, error);
        check(ok, "frame: " + error);
        return ok;
    }
    std::vector<std::string> input(ci::Input in) {
        (void)window.offer(in);
        return window.take_events();
    }
    std::vector<std::string> press(float x, float y) {
        ci::Input in;
        in.kind = ci::InputKind::pointer_down;
        in.x = x;
        in.y = y;
        return input(in);
    }
};

std::string state(const std::string& modal, const std::string& ask) {
    return R"({"window":{"width":1000,"height":780,"platform":"linux"},"lock":{"locked":false},"link":{"ready":true},)"
           R"("tabs":{"tabs":[{"id":"1","kind":"ai","ai":"ada","title":"ada"}],"selected":"1"},"modal":)" +
           modal + R"(,"secrets":{"ask":)" + ask + "}}";
}
const std::string kAsk =
    R"({"kind":"secret","id":"4","account":"acct-a","what":"oauth-token","asker":"ada","why":"to sign in","own":"","provider":""})";

void places() {
    Rig rig;
    if (!rig.show(state(R"({"open":"archive","session":"tidy up"})", "null"))) return;
    const auto card = rig.window.box("archive");
    check(card.has_value(), "the question's card is there");
    if (!card) return;
    // message_card.selector_width_em x ui_style.body_size wide, in the window's own middle.
    check(std::fabs(card->w - 16 * 28) < 0.5f && std::fabs(card->x + card->w / 2 - kW / 2) < 1.0f &&
              std::fabs(card->y + card->h / 2 - kH / 2) < 1.0f,
          "centred on the whole window: " + std::to_string(card->x) + " " + std::to_string(card->y) + " " +
              std::to_string(card->w) + "x" + std::to_string(card->h));
    check(rig.window.wants_frame(rig.now), "its outline breathes");
    // A press on it says nothing; one beside it, over the tabs too, is the card's.
    check(rig.press(kW / 2, kH / 2).empty(), "a press on a question does nothing");
    for (const float y : {10.0f, kH - 10.0f}) {
        const auto said = rig.press(10.0f, y);
        check(said.size() == 1 && has(said[0], "card_outside") && has(said[0], "archive"), "a press beside it backs out");
    }
    // The ask is the wide one, and one setting changes it live.
    check(rig.show(state(R"({"open":"secret"})", kAsk)), "the ask");
    const auto ask = rig.window.box("secret");
    check(ask && ask->w > 900.0f && ask->x >= 23.5f, "the ask's card, at most the window less its margins");
    check(rig.show(state(R"({"open":"secret"})", kAsk), R"({"message_card":{"ask_width_em":20}})"), "a narrower one");
    const auto narrow = rig.window.box("secret");
    check(narrow && std::fabs(narrow->w - 20 * 28) < 0.5f, "as wide as the layer says");
    // The question's, which has no field (a caret blinks for itself), over a window with no tab (one that shows pulses).
    std::string bare = state(R"({"open":"archive","session":"tidy up"})", "null");
    const std::string one = R"([{"id":"1","kind":"ai","ai":"ada","title":"ada"}],"selected":"1")";
    bare.replace(bare.find(one), one.size(), R"([],"selected":"")");
    // Held lit, one frame is the next; breathing, it is not.
    for (const bool lit : {true, false}) {
        Rig over;
        const std::string layer = std::string(R"({"transcript_style":{"idle_animations":)") + (lit ? "false}}" : "true}}");
        check(over.show(bare, layer), "a card over a bare window");
        std::string error;
        Pixels first, later;
        check(over.window.frame(over.view, over.now + 1.0, kW, kH, error) && over.window.render(first, error) &&
                  over.window.frame(over.view, over.now + 3.0, kW, kH, error) && over.window.render(later, error),
              "drawn " + error);
        check((first.rgba == later.rgba) == lit, lit ? "a still outline does not move" : "an outline breathes");
        // Drawn (Prax's compositor asks for a frame until its last tree has been played), a still card costs nothing.
        check(over.window.wants_frame(over.now + 3.0) == !lit, lit ? "a still card asks for no frame" : "a breathing one does");
    }
}

// The server is lost: the card over the tab, still, what it shades taking nothing, and the strip beside it working.
void disconnected() {
    Rig rig;
    std::string lost = state(R"({"open":""})", "null");
    const std::string up = R"("link":{"ready":true})";
    lost.replace(lost.find(up), up.size(), R"("link":{"ready":false,"holds":true})");
    if (!rig.show(lost)) return;
    const auto card = rig.window.box("disconnected");
    check(card && std::fabs(card->x + card->w / 2 - kW / 2) < 1.0f && std::fabs(card->y + card->h / 2 - kH / 2) < 1.0f,
          "in the whole window's middle");
    check(rig.window.box("header").has_value(), "the strip is there");
    ci::Input in;
    in.kind = ci::InputKind::pointer_down;
    in.x = 40.0f;
    for (const float y : {70.0f, kH - 5.0f}) {
        in.y = y;
        check(rig.window.offer(in) && rig.window.take_events().empty(), "a press on the shaded tab is taken, and nothing");
    }
    in.kind = ci::InputKind::scroll;
    in.dy = 10.0f;
    check(rig.window.offer(in), "nor does it scroll");
    in.kind = ci::InputKind::pointer_down;
    in.y = 20.0f;
    in.x = kW - 20.0f;
    check(!rig.window.offer(in), "a press on the strip is the strip's");
}

void help() {
    Rig rig;
    const std::string open = state(R"({"open":"help"})", "null");
    if (!rig.show(open)) return;
    const auto card = rig.window.box("help");
    check(card && card->w > 300.0f && card->w < kW && card->h <= kH && std::fabs(card->x + card->w / 2 - kW / 2) < 1.0f,
          "the sheet's card, in the window's middle");
    bool titled = false;
    for (const auto& box : rig.window.boxes()) titled = titled || (box.key == "help-sheet/title" && box.text == "nexus help");
    check(titled, "its title");
    check(rig.press(kW / 2, kH / 2).empty(), "a press on it is nothing");
    ci::Input key;
    key.kind = ci::InputKind::key_down;
    key.key_sym = key.key_code = 0xFF54u;    // Down
    check(rig.window.offer(key), "the arrows scroll it");
    key.key_sym = key.key_code = 0xFF1Bu;
    check(!rig.window.offer(key), "Escape is the game's");
    // Edited live: a word, a colour, and a layout.
    check(rig.show(open, R"({"help":{"title":"KEYS","colors":{"title":"#ff0000"},"layout":{"max_columns":1}}})"), "a layer of its own");
    check(rig.window.box("help").has_value(), "it is still there");
    // Small enough for two columns of any machine's font.
    const auto columns = [&](const char* most) {
        check(rig.show(open, std::string(R"({"help":{"layout":{"text_size":7,"key_size":7,"heading_size":7,"max_columns":)") + most + "}}}"),
              "a layout of its own");
        const auto sheet = rig.window.box("help");
        return sheet ? sheet->w : 0.0f;
    };
    const float two = columns("2"), one = columns("1");
    check(one > 0.0f && one < two, "one column is narrower");
    // Where the system says nothing of scroll bars they have room of their own, as v1.0.80's window has on Linux; the host
    // with no system at all, which the reference pictures come from, lays them over the content.
    const auto sheet = [&](std::optional<bool> overlay, bool offscreen) {
        Rig over;
        nexus::app::engine::WindowComfort system;
        system.overlay_scrollbars = overlay;
        system.offscreen = offscreen;
        over.window.set_comfort(system, over.now);
        Pixels drawn;
        std::string error;
        check(over.show(open, R"({"transcript_style":{"idle_animations":false},"help":{"layout":{"max_columns":1}}})") &&
                  over.window.render(drawn, error), "a sheet that scrolls " + error);
        return drawn.rgba;
    };
    const auto unsaid = sheet(std::nullopt, false);
    check(unsaid == sheet(false, false), "nothing said: bars that take room, always there");
    check(unsaid != sheet(std::nullopt, true), "not as with no system at all");
    // Another family for the interface, while the sheet is open, is measured and drawn at once.
    check(rig.show(open), "v1's fonts");
    const auto sans = rig.window.box("help");
    check(rig.show(open, R"({"ui_fonts":{"ui":"monospace"}})"), "another family");
    const auto mono = rig.window.box("help");
    check(sans && mono && std::fabs(sans->w - mono->w) + std::fabs(sans->h - mono->h) > 1.0f, "the sheet follows it");
    const auto bad = rig.game.call("scripts/views/window.star", "frame", "[" + open + R"(,{"help":{"colors":{"title":"red"}}}])");
    nexus::starlark::detail::JsonValue value;
    std::string error;
    if (bad.ok && nexus::starlark::detail::parse_json(bad.result_json, value, error)) {
        const auto tree = nexus::starlark::detail::json_dump(value.as_object()->at("view"));
        check(!rig.window.frame(tree, rig.now, kW, kH, error) && has(error, "title"), "a colour it cannot read is refused: " + error);
    }
}

void typing() {
    Rig rig;
    if (!rig.show(state(R"({"open":"secret"})", kAsk))) return;
    ci::Input text;
    text.kind = ci::InputKind::text;
    text.text = kTyped;
    check(rig.window.keyboard(text), "the field has the keyboard as soon as it shows");
    rig.window.push(text);
    check(rig.show(state(R"({"open":"secret"})", kAsk)), "the next frame");
    check(rig.dialog.typed == kTyped && rig.dialog.writes == 1, "what is typed is the dialog's, written once");
    for (const auto& said : rig.window.take_events()) check(!has(said, kTyped), "no event holds it");
    check(!has(rig.view, kTyped) && has(rig.view, "secret_field"), "nor does the tree");
    for (const auto& box : rig.window.boxes()) check(!has(box.text, kTyped), "nor what the window says it shows");
    check(rig.window.output().has_caret && rig.window.output().secret, "the platform is told a secret is typed");
    // More than one line is refused whole, not joined; a line end at the end is only dropped.
    text.text = "first\nsecond";
    check(rig.window.offer(text) && rig.show(state(R"({"open":"secret"})", kAsk)) && rig.dialog.typed == kTyped &&
              rig.dialog.writes == 1, "no part of two lines");
    text.text = "NAME\tvalue";
    check(rig.window.offer(text), "nor of one with a tab");
    text.text = "\r\n";
    check(!rig.window.offer(text), "a line end alone is the field's to drop");
    // One the dialog refuses stays as it was.
    rig.dialog.full = true;
    text.text = "more";
    rig.window.push(text);
    check(rig.show(state(R"({"open":"secret"})", kAsk)) && rig.dialog.typed == kTyped, "a refused edit changes nothing");
}

void locked() {
    Rig rig;
    check(rig.show(state(R"({"open":""})", "null")), "unlocked first, with a tab named");
    check(rig.window.box("header").has_value(), "its header is there");
    const std::string shut =
        R"({"window":{"width":1000,"height":780,"platform":"linux"},"lock":{"locked":true,"prompting":false,"reason":"idle","detail":""},"link":{"ready":true}})";
    if (!rig.show(shut)) return;
    check(!rig.window.box("header") && !rig.window.box("page") && !has(rig.view, "ada") && !has(rig.view, "legacy"),
          "a locked window has no header, no page and no name: " + rig.view);
    const auto card = rig.window.box("lock");
    check(card && std::fabs(card->x + card->w / 2 - kW / 2) < 1.0f, "the lock's card, in the middle");
    const auto said = card ? rig.press(card->x + card->w / 2, card->y + card->h / 2) : std::vector<std::string>{};
    check(said.size() == 1 && has(said[0], "card_pressed"), "a press on it is the lock's");
}

void refused() {
    Rig rig;
    check(rig.show(state(R"({"open":""})", "null")), "a good window");
    for (const char* bad : {
             R"({"kind":"card"})",
             R"({"kind":"card","key":"c","width":-1})",
             R"({"kind":"card","key":"c","outline":{"width":3}})",
             R"({"kind":"card","key":"c","outline":{"width":3,"ink":"#ff801f","seconds":7,"floor":0,"dim":0,"peak":1,"curve":[[0.5,1],[0.2,0]]}})",
             R"({"kind":"card","key":"c","dim":{"top":3}})",
             R"({"kind":"secret_field","key":"s"})",
         }) {
        std::string error;
        const std::string tree = std::string(R"({"kind":"panel","key":"w","children":[)") + bad + "]}";
        check(!rig.window.frame(tree, rig.now, kW, kH, error) && !error.empty(), std::string("refused: ") + bad);
    }
}

}  // namespace

int main() {
    places();
    disconnected();
    help();
    typing();
    locked();
    refused();
    return failures == 0 ? 0 : 1;
}
