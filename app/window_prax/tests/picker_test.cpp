// The pickers (elements/selector.cpp in elements/card.cpp, scripts/views/window_pickers.star) through the real Prax window
// and the game's own scripts: where the card and its rows stand, which row is lit, how a long list follows the light, what
// a press says, and a word, a colour and a layout changed while nexus runs. v1.0.80 src/view.cpp accountSelector.
//
// Unit test: a held clock, no window, its own copy of the scripts. The pickers' facts are made up.
#include "prax_window.h"
#include "starlark.h"

#include "json_lite.h"

#include "core/interface/interface.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {

namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
namespace jl = nexus::starlark::detail;
using nexus::app::window_prax::NodeBox;
using nexus::app::window_prax::Pixels;
using nexus::app::window_prax::PraxWindow;

int failures = 0;

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

bool near(const std::array<int, 3>& got, int r, int g, int b, int tolerance = 3) {
    return std::abs(got[0] - r) <= tolerance && std::abs(got[1] - g) <= tolerance && std::abs(got[2] - b) <= tolerance;
}

struct Rig {
    fs::path root;
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    PraxWindow window{1.0f};
    std::string layer = "{}";
    float width = 1000;
    double now = 100;

    explicit Rig(const char* name) : root(fs::current_path() / name) {
        fs::remove_all(root);
        fs::create_directories(root);
        fs::copy(fs::path(NEXUS_REPO_ROOT) / "scripts", root / "scripts", fs::copy_options::recursive);
        const auto loaded = game.load_game_tree(root.string());
        check(loaded.ok, "the game compiles: " + loaded.error);
    }
    bool show(const std::string& picker) {
        const std::string state = R"({"window":{"width":)" + std::to_string(static_cast<int>(width)) +
            R"(,"height":780,"platform":"linux"},"lock":{"locked":false},"link":{"ready":true},"modal":{"open":""},)"
            R"("session":{"id":"1","ai":"ada"},"prompt":{"empty":true},"find":{"open":false},"terminal":{},)"
            R"("menu":{"open":"","sessions":[]},"tabs":{"tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"}],"selected":"2"},)"
            R"("picker":)" + picker + "}";
        const auto made = game.call("scripts/views/window.star", "frame", "[" + state + "," + layer + "]");
        jl::JsonValue frame;
        std::string error;
        const bool good = made.ok && jl::parse_json(made.result_json, frame, error) &&
                          window.set_theme(jl::json_dump(frame.as_object()->at("theme")), error) &&
                          window.set_tree(jl::json_dump(frame.as_object()->at("view")), error);
        check(good, "the picker is taken: " + made.error + error);
        run();
        return good;
    }
    void run(double seconds = 1.0 / 60.0) {
        now += seconds;
        std::string error;
        check(window.run(now, width, 780, error), "a frame: " + error);
    }
    std::string click(float x, float y) {
        (void)window.take_events();
        for (const auto kind : {ci::InputKind::pointer_down, ci::InputKind::pointer_up}) {
            ci::Input e;
            e.kind = kind;
            e.x = x;
            e.y = y;
            if (!window.offer(e)) window.push(e);
            run();
        }
        std::string out;
        for (const auto& e : window.take_events()) out += e;
        return out;
    }
    NodeBox box(const std::string& key) {
        const auto b = window.box(key);
        check(b.has_value(), "there is a node " + key);
        return b.value_or(NodeBox{});
    }
    std::array<int, 3> pixel(float x, float y) {
        Pixels p;
        std::string error;
        check(window.render(p, error), "drawn: " + error);
        const std::size_t at = (static_cast<std::size_t>(y) * p.width_px + static_cast<std::size_t>(x)) * 4u;
        if (at + 2 >= p.rgba.size()) return {-1, -1, -1};
        return {p.rgba[at], p.rgba[at + 1], p.rgba[at + 2]};
    }
};

const std::string kModel =
    R"({"kind":"model","value":"","model":"deep","effort":"","catalog":{"order":["fast","deep"],)"
    R"("models":{"fast":["low"],"deep":["low","high"]},"labels":{"deep":"Deep"},"resolved":{},"default_efforts":{}}})";

std::string load(int count, int lit, const std::string& label = "session ") {
    std::string rows;
    for (int i = 0; i < count; ++i) {
        rows += (i == 0 ? "" : ",") + std::string(R"({"id":")") + std::to_string(i) + R"(","label":")" + label + std::to_string(i) + "\"}";
    }
    return R"({"kind":"load","value":")" + std::to_string(lit) + R"(","archived":[)" + rows + R"(],"archived_end":true})";
}

void the_card_and_its_rows() {
    Rig rig("picker-card");
    (void)rig.show(R"({"kind":""})");
    check(!rig.window.box("picker_card"), "with none open there is no card");
    if (!rig.show(kModel)) return;
    const auto card = rig.box("picker_card"), face = rig.box("picker_card/face");
    check(std::fabs(card.x + card.w / 2 - 500) < 1 && std::fabs(card.y + card.h / 2 - 390) < 1 && std::fabs(card.w - 448) < 0.5f,
          "in the window's middle, selector_width_em wide");
    check(std::fabs(face.w - card.w * 1.4f) < 1 && std::fabs(face.h - card.h * 1.2f) < 1 && std::fabs(face.x + face.w / 2 - 500) < 1,
          "its face reaches past it by side_extension and vertical_extension");
    check(near(rig.pixel(face.x + 12, face.y + face.h / 2), 0x30, 0x30, 0x30), "in message_card.fill");
    const auto heading = rig.box("picker:heading:0"), fast = rig.box("picker:row:fast"), deep = rig.box("picker:row:deep");
    check(heading.text == "Model" && fast.text == "fast" && deep.text == "Deep", "the heading and the models' names");
    check(std::fabs(fast.h - 39.76f * 1.45f) < 0.6f && std::fabs(fast.y - (heading.y + heading.h) - 0.8f * 39.76f) < 0.6f &&
              std::fabs(deep.y - (fast.y + fast.h) - 0.15f * 39.76f) < 0.6f,
          "each row row_height lines tall, heading_gap and row_gap apart");
    for (int i = 0; i < 300; ++i) rig.run();   // past the flash of its choosing
    const auto lit = rig.pixel(deep.x + 14, deep.y + deep.h / 2), other = rig.pixel(fast.x + 14, fast.y + fast.h / 2);
    check(lit[2] > lit[0] + 20 && near(other, 0x30, 0x30, 0x30), "the current model's row is lit, and it alone");
    check(rig.window.wants_frame(rig.now), "and breathes");
    rig.layer = R"({"transcript_style":{"idle_animations":false}})";
    (void)rig.show(kModel);
    // #86c5ff at half over #303030.
    check(near(rig.pixel(deep.x + 14, deep.y + deep.h / 2), 0x5b, 0x7a, 0x97), "still, with idle animations off");
}

void presses() {
    Rig rig("picker-presses");
    if (!rig.show(kModel)) return;
    const auto fast = rig.box("picker:row:fast"), face = rig.box("picker_card/face");
    check(has(rig.click(fast.x + 20, fast.y + 10), R"({"kind":"row_picked","list":"picker","row":"fast"})"), "a press on a row picks it");
    check(!has(rig.click(face.x + 20, face.y + 10), "card_outside"), "one on the card's face is not outside");
    check(has(rig.click(5, 700), R"("kind":"card_outside","card":"picker_card")"), "one beside it is");
    // The tab strip stays the person's over these, and is under the accounts' card.
    const auto tab = rig.box("tab:2");
    check(!has(rig.click(tab.x + 4, tab.y + tab.h / 2), "card_outside"), "a press on the strip is the strip's");
    if (!rig.show(R"({"kind":"account","account":"a","accounts":[{"name":"a","email":"a@example.com"},{"name":"b","label":"Work"}]})")) return;
    check(rig.box("picker:row:a").text == "a@example.com" && rig.box("picker:row:b").text == "Work", "the accounts as a person knows them");
    check(has(rig.click(tab.x + 4, tab.y + tab.h / 2), "card_outside"), "the accounts' card has the strip's presses too");
}

// v1.0.80 src/view.cpp accountSelector: "a tall menu centred in the whole window never reaches up over the tabs".
void a_tall_card_is_clear_of_the_strip() {
    Rig rig("picker-tall");
    rig.layer = R"({"message_card":{"visible_rows":30}})";
    if (!rig.show(load(30, 0))) return;
    const auto face = rig.box("picker_card/face"), header = rig.box("header_row");
    check(face.y >= header.y + header.h - 1, "its face stops under the tabs: " + std::to_string(face.y));
}

void a_long_list_follows_its_light() {
    Rig rig("picker-long");
    if (!rig.show(load(30, 0))) return;
    const auto shown = [&](int i) { return rig.window.box("picker:row:" + std::to_string(i)).has_value(); };
    check(rig.box("picker:heading:0").text == "Load Session", "Load's own heading");
    check(shown(0) && shown(9) && !shown(10), "visible_rows rows at once");
    (void)rig.show(load(30, 9));
    check(shown(0) && shown(9) && !shown(10), "the list stays while the light is in sight");
    (void)rig.show(load(30, 10));
    check(!shown(0) && shown(1) && shown(10) && !shown(11), "and moves only as far as keeps it so");
    (void)rig.show(load(30, 4));
    check(shown(1) && shown(10), "back up within them it stays");
    (void)rig.show(load(30, 0));
    check(shown(0) && !shown(10), "and above them it follows");
    (void)rig.show(load(30, 29));
    check(shown(20) && shown(29) && !shown(19), "to the end");
    (void)rig.show(load(3, 2));
    check(shown(0) && shown(2), "a list that shrank shows from its start");
}

void a_narrow_window() {
    Rig rig("picker-narrow");
    rig.width = 420;
    if (!rig.show(kModel)) return;
    const auto face = rig.box("picker_card/face");
    check(face.x >= -0.5f && face.x + face.w <= 420.5f, "the face stays inside a narrow window");
}

// The owner's goal: a colour, a layout and a word changed while the window runs, each on the next frame.
void live_edits() {
    Rig rig("picker-live");
    rig.layer = R"({"message_card":{"fill":"#104020","visible_rows":3}})";
    if (!rig.show(load(30, 0))) return;
    const auto face = rig.box("picker_card/face");
    check(near(rig.pixel(face.x + 12, face.y + face.h / 2), 0x10, 0x40, 0x20), "message_card.fill colours it");
    check(rig.window.box("picker:row:2") && !rig.window.box("picker:row:3"), "message_card.visible_rows says how many");
    const fs::path words = rig.root / "scripts" / "views" / "window_words.star";
    std::ifstream in(words, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    in.close();
    const std::string from = R"("model": "Model")";
    const auto at = text.find(from);
    check(at != std::string::npos, "window_words.star names the model picker");
    if (at == std::string::npos) return;
    text.replace(at, from.size(), R"("model": "Which mind?")");
    std::ofstream(words, std::ios::binary | std::ios::trunc) << text;
    bool changed = false;
    const auto loaded = rig.game.reload_game_tree_if_changed(rig.root.string(), &changed);
    check(loaded.ok && changed, "the edit compiles: " + loaded.error);
    (void)rig.show(kModel);
    check(rig.box("picker:heading:0").text == "Which mind?", "the heading is the edited word");
}

void cuts_and_refusals() {
    Rig rig("picker-refused");
    const auto tree = [](const std::string& fields) {
        return R"({"kind":"panel","key":"w","children":[{"kind":"selector","key":"s","row_height":40)" + fields + "}]}";
    };
    std::string error;
    (void)rig.show(kModel);
    check(rig.window.set_tree(tree(R"(,"text_max":120,"rows":[{"id":"1","mark":"*","text":"a name far too long for its row"}])"), error), error);
    rig.run();
    const auto row = rig.box("s:row:1");
    check(row.text.rfind("* a", 0) == 0 && has(row.text, "…"), "a long row is cut, its mark whole: " + row.text);
    const auto refused = [&](const std::string& fields, const std::string& why) {
        check(!rig.window.set_tree(tree(fields), error) && has(error, why), "refused: " + fields + ": " + error);
    };
    refused(R"(,"rows":5)", "is not a list");
    refused(R"(,"rows":[{"text":"x"}])", "has no id");
    refused(R"(,"rows":[{"id":"1"},{"id":"1"}])", "twice");
    refused(R"(,"visible_rows":0)", "range");
    refused(R"(,"headings":{})", "is not a list");
    refused(R"(,"selected":{"color":"#ffffff"})", "needs");
}

}  // namespace

int main() {
    the_card_and_its_rows();
    presses();
    a_tall_card_is_clear_of_the_strip();
    a_long_list_follows_its_light();
    a_narrow_window();
    live_edits();
    cuts_and_refusals();
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "pickers: all checks passed\n";
    return 0;
}
