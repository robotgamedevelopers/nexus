// The text of a message, drawn from the game's look (scripts/views/window_reply.star, elements/reply.h): v1.0.80's
// spacing, widths, tables, quotes, links and images; a long reply cut into pieces that hold every byte once; a change of
// a word, a colour or a layout in the Starlark drawn on the next frame; a look that is not one refused, with the last
// message still drawn.
//
// Unit test: no clock (a frame's time is an argument), no socket, no network; it works in its own directory, on a copy of
// the scripts. A picture's load is a thread of the drawer's own, waited for with a bound.
//
//   app_window_prax_reply_test [<directory>]      with one, what each part of it last drew is written there as a PNG
#include "elements/reply.h"
#include "prax_window.h"
#include "starlark.h"

#include "app/engine/window_element_facts.h"
#include "core/interface/interface.h"
#include "json_lite.h"

#include "pr/compress_select.h"
#include "pr/image.h"
#include "pr/image_select.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace jl = nexus::starlark::detail;
namespace wp = nexus::app::window_prax;
using nexus::app::engine::ReplyImageHeld;
using wp::NodeBox;
using wp::Pixels;
using wp::PraxWindow;

constexpr float kWidth = 1000.0f, kHeight = 780.0f;
// The shipped sizes the checks below reckon from: the body's line, and what stands between blocks.
constexpr float kPitch = 39.76f;

int failures = 0;

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

bool near(float a, float b, float by = 0.51f) { return std::abs(a - b) <= by; }

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The game from a copy of the repository's scripts, which a test edits as a person would.
struct Game {
    fs::path root = fs::current_path() / "game";
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost host{capabilities};

    Game() {
        std::error_code gone;
        fs::remove_all(root, gone);
        fs::create_directories(root);
        fs::copy(fs::path(NEXUS_REPO_ROOT) / "scripts", root / "scripts", fs::copy_options::recursive);
        load();
    }
    void load() {
        const auto loaded = host.load_game_tree(root.string());
        check(loaded.ok, "the game compiles: " + loaded.error);
    }
    std::string call(const char* fn, const std::string& args) {
        const auto result = host.call("scripts/views/window_reply.star", fn, args);
        check(result.ok, std::string("window_reply.star ") + fn + ": " + result.error);
        return result.ok ? result.result_json : "{}";
    }
    std::string theme(const std::string& layer = "{}") {
        const auto result = host.call("scripts/views/window.star", "frame",
            R"([{"window":{"width":1000,"height":780,"platform":"linux"},"lock":{"locked":false},"link":{"ready":true},)"
            R"("tabs":{"tabs":[],"selected":""},"modal":{"open":"","covers":false}},)" + layer + "]");
        check(result.ok, "window.star frame: " + result.error);
        jl::JsonValue json;
        std::string error;
        if (!result.ok || !jl::parse_json(result.result_json, json, error)) return "{}";
        return jl::json_dump(json.as_object()->at("theme"));
    }
    void edit(const char* file, const std::string& from, const std::string& to) {
        const fs::path path = root / "scripts" / "views" / file;
        std::string text = read_file(path);
        const auto at = text.find(from);
        check(at != std::string::npos, std::string(file) + " has: " + from);
        if (at == std::string::npos) return;
        text.replace(at, from.size(), to);
        std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
        load();
    }
};

// Images as a server would have sent them.
struct Images final : nexus::app::engine::WindowFacts {
    std::map<std::string, ReplyImageHeld, std::less<>> by_path;
    mutable int asks = 0;
    ReplyImageHeld reply_image(std::uint64_t session, std::string_view path, std::string_view) const override {
        ++asks;
        const auto found = by_path.find(path);
        return session == 7 && found != by_path.end() ? found->second : ReplyImageHeld{};
    }
};

struct Look {
    std::string kind = "ai", layer = "{}";
    bool growing = false, pieces = false;
    float width = kWidth;
    std::string beside = {};   // more nodes after the reply
};

struct Screen {
    Game& game;
    PraxWindow window{1.0f};
    double time = 100.0;

    explicit Screen(Game& of_game) : game(of_game) {}

    std::string tree(const std::string& text, const Look& look) {
        return R"({"kind":"panel","key":"window","background":"app","width_percent":100,"height_percent":100,"children":[)"
               R"({"kind":"reply","key":"r","session":"7","link_slop":3,"flex":"fixed","width":)" +
               std::to_string(look.width) + R"(,"growing":)" + (look.growing ? "true" : "false") + R"(,"pieces":)" + (look.pieces ? "true" : "false") + R"(,"text":)" +
               jl::json_escape(text) + R"(,"look":)" +
               game.call("reply_look", "[" + look.layer + "," + jl::json_escape(look.kind) + "]") + "}" + look.beside + "]}";
    }
    void show(const std::string& text, const Look& look = {}) {
        std::string error;
        check(window.set_theme(game.theme(look.layer), error), "the theme: " + error);
        check(window.frame(tree(text, look), time += 0.016, kWidth, kHeight, error), "the frame: " + error);
    }
    NodeBox box(const std::string& key) {
        const auto found = window.box(key);
        check(found.has_value(), "a node " + key);
        return found.value_or(NodeBox{});
    }
    NodeBox part(int n) { return box("r/" + std::to_string(n)); }
    float gap(int below) {
        const auto above = part(below - 1);
        return part(below).y - (above.y + above.h);
    }
    Pixels pixels() {
        Pixels out;
        std::string error;
        check(window.render(out, error), "the picture: " + error);
        return out;
    }
    // Draws until no picture is loading.
    void settle() {
        std::string error;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (window.wants_frame(time) && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            check(window.refresh(time += 0.016, error), "the frame: " + error);
            (void)pixels();   // a frame that is not drawn is still wanted
        }
        check(!window.wants_frame(time), "the picture loaded in time");
    }
    std::vector<std::string> click(float x, float y, float to_x, std::uint32_t clicks = 1) {
        nexus::core::interface::Input input{};
        const auto send = [&](nexus::core::interface::InputKind kind, float at) {
            input.kind = kind;
            input.x = at;
            input.y = y;
            input.button = 0;
            input.clicks = kind == nexus::core::interface::InputKind::pointer_down ? clicks : 0;
            if (!window.offer(input)) window.push(input);
        };
        using nexus::core::interface::InputKind;
        send(InputKind::pointer_down, x);
        if (to_x != x) send(InputKind::pointer_move, to_x);
        send(InputKind::pointer_up, to_x);
        return window.take_events();
    }
};

// How many pixels of a box are within `by` of a colour.
std::size_t count(const Pixels& p, const NodeBox& b, int red, int green, int blue, int by = 2) {
    std::size_t n = 0;
    const auto in = [](float v, std::uint32_t most) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, float(most))); };
    for (std::uint32_t y = in(b.y, p.height_px); y < in(b.y + b.h, p.height_px); ++y) {
        for (std::uint32_t x = in(b.x, p.width_px); x < in(b.x + b.w, p.width_px); ++x) {
            const std::uint8_t* at = &p.rgba[(std::size_t(y) * p.width_px + x) * 4u];
            n += std::abs(at[0] - red) <= by && std::abs(at[1] - green) <= by && std::abs(at[2] - blue) <= by;
        }
    }
    return n;
}

// How far right the ink of the lowest `height` px of a box goes, from its left edge.
float ink_right(const Pixels& p, const NodeBox& b, float height) {
    float right = 0;
    for (auto y = static_cast<std::uint32_t>(b.y + b.h - height); y < static_cast<std::uint32_t>(b.y + b.h); ++y) {
        for (auto x = static_cast<std::uint32_t>(b.x); x < static_cast<std::uint32_t>(b.x + b.w); ++x) {
            if (p.rgba[(std::size_t(y) * p.width_px + x) * 4u] > 120) right = std::max(right, float(x) - b.x);
        }
    }
    return right;
}

std::vector<std::uint8_t> png_of(std::uint32_t w, std::uint32_t h, const std::vector<std::uint8_t>& rgba) {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    const PrPixelView view{rgba.data(), std::size_t(w) * 4u, PrUVec2{w, h}};
    std::size_t size = 0;
    (void)prImageCodecSetEncode(images, {"image/png", 9}, view, nullptr, 0, &size);
    std::vector<std::uint8_t> out(size);
    check(prImageCodecSetEncode(images, {"image/png", 9}, view, out.data(), out.size(), &size) == PrStatus_Ok, "a PNG");
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    return out;
}

std::vector<std::uint8_t> png(std::uint32_t w, std::uint32_t h, std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
    std::vector<std::uint8_t> rgba;
    for (std::size_t i = 0; i < std::size_t(w) * h; ++i) rgba.insert(rgba.end(), {red, green, blue, 255});
    return png_of(w, h, rgba);
}

// What v1.0.80 shipped (policy/rules/config.json, src/window_app.h, src/style.h), by the look the game makes of it.
void the_shipped_look_is_v1s(Screen& s) {
    const auto look = [&](const std::string& kind, const std::string& layer = "{}") {
        jl::JsonValue json;
        std::string error;
        check(jl::parse_json(s.game.call("reply_look", "[" + layer + ",\"" + kind + "\"]"), json, error), error);
        return json;
    };
    // The value at "a.b" of a look, as its JSON.
    const auto at = [](const jl::JsonValue& of, const std::string& path) {
        const auto dot = path.find('.');
        const auto* here = wp::Reader::field(of, path.substr(0, dot).c_str());
        if (here != nullptr && dot != std::string::npos) here = wp::Reader::field(*here, path.substr(dot + 1).c_str());
        return here != nullptr ? jl::json_dump(*here) : std::string("nothing");
    };
    const auto text = [&](const jl::JsonValue& of, const std::string& path, const std::string& want) {
        check(at(of, path) == want, path + " is " + at(of, path) + ", v1's " + want);
    };
    const auto number = [&](const jl::JsonValue& of, const std::string& path, double want) {
        check(std::abs(std::atof(at(of, path).c_str()) - want) < 0.001, path + " is " + at(of, path) + ", v1's " + std::to_string(want));
    };
    const auto ai = look("ai"), person = look("person"), bus = look("bus");
    text(ai, "ink", "\"#ffffff\"");
    text(ai, "link_ink", "\"#86c5ff\"");
    text(ai, "quote.ink", "\"#f3f3f380\"");
    text(ai, "table.highlight_fill", "\"oklch(0.86 0.1 235)\"");
    number(ai, "measure", 2240);
    number(ai, "width_percent", 66.666667);
    number(ai, "column_inset", 1 + 22.4 + 29.96);
    number(ai, "quote.gap", 9.7);
    number(ai, "quote.edge", 0);
    // Another AI's message is in one ink; a person's headings show as they typed them, and a quote stands off the
    // bubble's edge as far as a line of its text.
    text(bus, "ink", "\"#86c5ff\"");
    text(bus, "link_ink", "\"#86c5ff\"");
    text(bus, "keep_breaks", "true");
    text(person, "headings_as_text", "true");
    text(person, "images", "false");
    number(person, "quote.edge", 3.08);
    text(look("ai", R"({"quote_style":{"show_marks":true}})"), "quote.open", "\"\xE2\x80\x9C\"");
}

// v1.0.80: a heading's block stands 0.3 of a line under it, a paragraph leads into its list at half a line, a list's
// items stand a quarter line apart, a quote 21 px from what is round it, and any other two blocks a line apart.
void spacing(Screen& s) {
    s.show("# Title\nUnder it.\n\nA list:\n- one\n- two\n  - inner\n\n> quoted\n> more\n\nLast.");
    check(near(s.gap(1), 0.3f * kPitch), "under a heading: " + std::to_string(s.gap(1)));
    check(near(s.gap(2), kPitch), "between two paragraphs: " + std::to_string(s.gap(2)));
    check(near(s.gap(3), 0.5f * kPitch), "into a list: " + std::to_string(s.gap(3)));
    check(near(s.gap(4), 0.25f * kPitch), "between two items: " + std::to_string(s.gap(4)));
    check(near(s.gap(6), 21.0f), "above a quote: " + std::to_string(s.gap(6)));
    check(near(s.gap(7), 21.0f), "below a quote: " + std::to_string(s.gap(7)));
    // A list's text stands after its marker's column (0.7 em) and the space after it (0.4 em); a list in a list, after both.
    const float left = s.part(1).x;
    check(near(s.part(3).x - left, 1.1f * 28), "an item's gutter: " + std::to_string(s.part(3).x - left));
    check(near(s.part(5).x - left, 2.2f * 28), "an inner item's: " + std::to_string(s.part(5).x - left));
    check(near(s.part(6).x - left, 3 + 9.7f), "a quote's bar and gap: " + std::to_string(s.part(6).x - left));
    check(s.part(6).text == "quoted more", "a quote's text without its bar: " + s.part(6).text);
    check(s.part(3).text == "one", "an item's text without its marker: " + s.part(3).text);
    // The quote's lines are 1.2 of the body's size apart, and its bar is in the link ink.
    check(near(s.part(6).h, 33.6f), "a quote's line: " + std::to_string(s.part(6).h));
    const auto p = s.pixels();
    const auto quote = s.part(6);
    check(count(p, NodeBox{"", quote.x - 12.7f, quote.y, 3.0f, quote.h, ""}, 0x86, 0xc5, 0xff) > 50, "the quote's bar");
}

// Prose wraps at two thirds of the column less the panel's padding; code, at the same share; a person's text at its
// bubble.
void widths(Screen& s) {
    const float room = (kWidth - 53.36f) * 2 / 3;
    std::string words;
    for (int i = 0; i < 60; ++i) words += "word ";
    s.show(words + "\n\n```\n    indented " + words + "\n```\n");
    check(near(s.part(0).w, room), "prose is " + std::to_string(s.part(0).w) + " wide, not " + std::to_string(room));
    check(s.part(1).w <= room + 7 * 28 && s.part(1).h > 28.392f * 2.5f, "a long code line wraps");
    // The measure narrows it further: 40 characters, half the body's size each.
    s.show(words, {.layer = R"({"transcript_style":{"reply_measure":40}})"});
    check(near(s.part(0).w, 560), "a measure of 40: " + std::to_string(s.part(0).w));
    // The first line's text sits on the reply's top edge, whatever the line's height: a line 60 px tall starts above it
    // by half of what the face leaves of it, which a face of 28 px leaves more than 8 px of.
    s.show("Seated.\n\nNot.", {.layer = R"({"ui_style":{"line_pitch":60}})"});
    const float above = s.box("r").y - s.part(0).y;
    check(above > 8 && above < 16, "the first line is seated: " + std::to_string(above));
    check(near(s.gap(1), 60), "the second is not: " + std::to_string(s.gap(1)));
    s.show("Seated.", {.layer = R"({"ui_style":{"line_pitch":60}})"});
    check(near(s.box("r").y - s.part(0).y, above), "nor is one plain line another case");
    s.show("Not.", {.kind = "notice", .layer = R"({"ui_style":{"line_pitch":60}})"});
    check(near(s.box("r").y, s.part(0).y), "a notice's stands in its bubble's padding");
    // A person's message that is just these words is in their ink, and no other is.
    const Look tagged{.kind = "person", .layer = R"({"transcript_style":{"message_inks":{"Ship it":"#ff00ff"}}})"};
    s.show("Ship it", tagged);
    check(count(s.pixels(), s.part(0), 255, 0, 255) > 20, "a message with an ink of its own");
    s.show("Ship `it`", {.kind = "person", .layer = R"({"transcript_style":{"message_inks":{"Ship `it`":"#ff00ff"},"code_fill":"#000000"}})"});
    const auto pixels = s.pixels();
    const auto line = s.part(0);
    check(count(pixels, NodeBox{"", line.x + 66, line.y, 40, line.h, ""}, 255, 0, 255) > 5, "its code too");
    s.show("Ship it now", tagged);
    check(count(s.pixels(), s.part(0), 255, 0, 255) == 0, "and not one that only starts so");
    s.show("Kept\nlines", {.kind = "person"});
    const float two = s.part(0).h;
    s.show("Kept\nlines");
    check(near(two, 2 * kPitch) && near(s.part(0).h, kPitch), "a person's line ends stay, a reply's join");
}

// One short word is not left alone on a closed paragraph's last line; while the reply grows it is (v1: reply_orphan.h).
void orphans(Screen& s) {
    // As many words as wrap with one alone on the second line, whatever the fonts here.
    std::string text = "aa";
    s.show(text, {.growing = true});
    int words = 1;
    while (words < 400 && s.part(0).h < 1.5f * kPitch) {
        text += " aa";
        ++words;
        s.show(text + "\n\n", {.growing = true});
    }
    check(s.part(0).h > 1.5f * kPitch, "the text wrapped");
    const auto alone = ink_right(s.pixels(), s.part(0), kPitch);
    s.show(text + " \n\n");
    const auto joined = ink_right(s.pixels(), s.part(0), kPitch);
    check(alone > 0 && joined > alone * 1.8f,
          "the last word is joined: " + std::to_string(alone) + " then " + std::to_string(joined));
    check(near(s.part(0).h, 2 * kPitch), "on the same two lines");
}

void tables(Screen& s) {
    s.show("| Name | Count |\n|---|---:|\n| alpha | 12 |\n| ==**total**== | a == b |\n");
    const auto table = s.part(0);
    check(table.w > 100 && table.w < 500, "a short table stays short: " + std::to_string(table.w));
    check(near(table.h, 3 * (kPitch + 2 * 8.4f) + 4, 2.0f), "three rows and their rules: " + std::to_string(table.h));
    check(table.text == "NameCountalpha12totala == b", "its cells, the highlight's marks gone: " + table.text);
    const auto p = s.pixels();
    const NodeBox head{"", table.x + 12, table.y + 3, table.w - 24, kPitch, ""};
    check(count(p, head, 0x30, 0x30, 0x30) > 1000, "the header row is filled");
    check(count(p, table, 0x86, 0xd9, 0xff, 14) > 300, "the highlighted cell stands on the working blue");
    check(count(p, NodeBox{"", table.x, table.y, 2, 2, ""}, 0x3a, 0x3a, 0x3a) == 0, "its corners are round");
    // Too wide: it wraps its cells' words inside the reply's share, and never passes it.
    std::string wide = "| one | two | three |\n|---|---|---|\n| ";
    for (int i = 0; i < 30; ++i) wide += "several words here ";
    s.show(wide + "| " + std::string(90, 'x') + " | short |\n");
    check(s.part(0).w <= (kWidth * 2 / 3) + 1, "a wide table keeps the reply's width: " + std::to_string(s.part(0).w));
    s.show("| Name | Count |\n|---|---:|\n| alpha `code` | 12 |\n| ==**total**== | a == b |\n\n" + wide + "| short | *it* |\n");
}

void links(Screen& s) {
    const std::string url = "https://example.com/log";
    s.show("Read the [logs](" + url + ") now, `code`, and <b>raw</b> [no](ftp://example.com).");
    const auto link = s.box("r/" + url);
    check(link.text == "logs", "the link's own words: " + link.text);
    check(count(s.pixels(), link, 0x86, 0xc5, 0xff, 8) > 10, "in the link ink");
    const float x = link.x + link.w / 2, y = link.y + link.h / 2;
    const std::vector<std::string> open{R"({"kind":"link","url":")" + url + "\"}"};
    check(s.click(x, y, x) == open, "a press and a release on it opens it");
    check(s.click(x, y, x + 2) == open, "a hand that shakes too");
    check(s.click(x, y, x, 2).empty(), "the second press of a double-click quotes, and opens nothing");
    check(s.click(x, y, x, 3) == open, "a third is a press again");
    check(s.click(x, y, x + 12).empty(), "a drag from it opens nothing");
    check(s.click(link.x - 40, y, link.x - 40).empty(), "nor a press on the words before it");
    check(s.game.host.call("scripts/views/window.star", "event",
                           R"([{"window":{"width":1000,"height":780,"platform":"linux"},"lock":{"locked":false},"link":{"ready":true},)"
                           R"("tabs":{"tabs":[],"selected":""},"modal":{"open":"","covers":false}},)" + open[0] + ",{}]")
                  .result_json.find("open_link") != std::string::npos,
          "the game asks for it to be opened");
    // Under a layer that covers the window and lets the pointer through, and not under what the layer holds.
    s.show("Read the [logs](" + url + ") now.",
           {.beside = R"(,{"kind":"layer","key":"over","align":"start","children":[{"kind":"label","key":"note","text":"a note","margin_top":400}]})"});
    const auto seen = s.box("r/" + url);
    check(s.click(seen.x + seen.w / 2, seen.y + seen.h / 2, seen.x + seen.w / 2) == open, "a link opens through a layer");
    s.show("Read the [logs](" + url + ") now.",
           {.beside = R"(,{"kind":"layer","key":"over","align":"start","children":[{"kind":"panel","key":"card","fill":"#222222","width":900,"height":300}]})"});
    check(s.click(seen.x + seen.w / 2, seen.y + seen.h / 2, seen.x + seen.w / 2).empty(), "a card over it does not");
}

void images(Screen& s) {
    Images facts;
    s.window.set_facts(&facts);
    const std::string text = "Before.\n\n![a plot](/w/plot.png)\n\nAfter.";
    s.show(text);
    check(s.box("r/image").text == "[Image a plot (/w/plot.png): asking the server for it.]", s.box("r/image").text);
    check(s.window.wants_frame(s.time), "its answer is looked for");
    auto& plot = facts.by_path["/w/plot.png"];
    plot.state = ReplyImageHeld::State::Refused;
    plot.refusal = "image-too-big 9000x10";
    s.show(text);
    check(s.box("r/image").text == "[Image not shown: a plot (/w/plot.png): /w/plot.png is 9000 x 10 pixels, past the 8192 a "
                                   "side and 32 million pixels an image in a reply may be.]", s.box("r/image").text);
    (void)s.pixels();
    check(!s.window.wants_frame(s.time), "a refusal waits for nothing");

    const auto red = png(300, 200, 200, 20, 30);
    const auto set = [&](const std::vector<std::uint8_t>& bytes, std::uint32_t w, std::uint32_t h) {
        plot.state = ReplyImageHeld::State::Shown;
        plot.data = bytes.data();
        plot.size = bytes.size();
        plot.width_px = w;
        plot.height_px = h;
        ++plot.version;
    };
    set(red, 300, 200);
    s.show(text);
    s.settle();
    const auto shown = s.box("r/image");
    check(near(shown.w, 300) && near(shown.h, 200), "at its own size, never larger");
    check(count(s.pixels(), shown, 200, 20, 30) > 55000, "the picture");
    check(count(s.pixels(), NodeBox{"", shown.x, shown.y, 4, 4, ""}, 200, 20, 30) == 0, "its corners are round");
    check(near(s.part(1).y - (shown.y + shown.h), kPitch), "a line from what follows");

    // Named by a reference, as anywhere in Markdown, its other words kept.
    s.show("Before.\n\n![a plot][p]\n\nAfter.\n\n[p]: /w/plot.png");
    s.settle();
    check(near(s.box("r/image").w, 300) && s.box("r/image").text.find("[p]") == std::string::npos, "an image by its reference");
    // On a display of two device pixels to a point it is half as large, a device pixel for each of its own.
    s.window.set_scale(2.0f);
    s.show(text);
    s.settle();
    check(near(s.box("r/image").w, 150) && near(s.box("r/image").h, 100), "never larger than its pixels, on a finer display");
    s.window.set_scale(1.0f);
    s.show(text);
    s.settle();
    // A server that never answered: how often it was asked.
    plot.state = ReplyImageHeld::State::Refused;
    plot.refusal = "unreachable 3";
    s.show(text);
    check(s.box("r/image").text == "[Image not shown: a plot (/w/plot.png): the server could not be reached for it (3 tries).]",
          s.box("r/image").text);
    set(red, 300, 200);

    // The file written again, of the same extent and, as it happens, the same number of bytes: the new picture shows.
    auto blue = png(300, 200, 20, 30, 200);
    blue.resize(std::max(red.size(), blue.size()));
    auto red_again = red;
    red_again.resize(blue.size());
    set(red_again, 300, 200);
    s.show(text);
    s.settle();
    set(blue, 300, 200);
    s.show(text);
    s.settle();
    check(count(s.pixels(), s.box("r/image"), 20, 30, 200) > 55000, "a rewritten file shows its new picture");

    // Named twice, it is there twice, as in v1.0.80 (its own offscreen frame shows both).
    s.show(text + "\n\n![a plot](/w/plot.png)");
    s.settle();
    check(count(s.pixels(), NodeBox{"", 0, 0, kWidth, kHeight, ""}, 20, 30, 200) > 110000, "the same image twice");

    // Wider than the room: the room's width, its shape kept. What does not decode says so.
    const auto wide = png(2000, 100, 10, 200, 10);
    set(wide, 2000, 100);
    s.show(text);
    s.settle();
    const auto fitted = s.box("r/image");
    check(near(fitted.w, (kWidth - 53.36f) * 2 / 3) && near(fitted.h, fitted.w / 20), "fitted to the reply's width");
    const std::vector<std::uint8_t> broken(64, 9);
    set(broken, 10, 10);
    s.show(text);
    s.settle();
    check(s.box("r/image").text.find("it did not decode (") != std::string::npos, s.box("r/image").text);

    // Eight in one reply, and a line for the rest; none at all in anyone else's message, whose path stays words.
    std::string many;
    for (int i = 0; i < 11; ++i) many += "![](/w/" + std::to_string(i) + ".png)\n\n";
    facts.asks = 0;
    s.show(many);
    check(facts.asks % 8 == 0 && facts.asks > 0, "eight are asked for: " + std::to_string(facts.asks));
    const auto boxes = s.window.boxes();
    check(std::count_if(boxes.begin(), boxes.end(), [](const auto& b) {
              return b.text == "[More images not shown: one reply shows at most 8.]"; }) == 1, "the rest are said once");
    facts.asks = 0;
    s.show(text, {.kind = "person"});
    check(facts.asks == 0 && s.part(1).text == "a plot (/w/plot.png)", "a person's image is its words: " + s.part(1).text);
    s.show("gone");
    s.window.set_facts(nullptr);
}

// Every byte a reply draws is in one piece, in order, whatever it is made of (v1: src/view.cpp piecesOf).
void pieces() {
    wp::ReplyDrawer drawer;
    wp::ReplyLook look;
    std::string code, prose, rows;
    for (int i = 0; i < 400; ++i) code += "    line " + std::to_string(i) + ";\n";
    for (int i = 0; i < 1500; ++i) prose += "word" + std::to_string(i) + " ";
    for (int i = 0; i < 200; ++i) rows += "| row " + std::to_string(i) + " | some words of it |\n";
    const std::string text = "# Head\n\nUnder.\n\n```\n" + code + "```\n\n" + prose + "\n\n| a | b |\n|---|---|\n" + rows +
                             "\n- one\n- two\n\n> quoted\n\nEnd.";
    check(drawer.pieces("short", look).size() == 1 && drawer.pieces("short", look)[0].piece.count == 1, "a short reply is whole");
    const auto spans = drawer.pieces(text, look);
    const auto& paragraphs = drawer.markdown(text, false);
    check(spans.size() > 8, "a long reply is cut: " + std::to_string(spans.size()));
    wp::ReplyCut at{};
    for (std::size_t n = 0; n < spans.size(); ++n) {
        const auto& s = spans[n];
        check(s.piece.from == at && s.piece.index == n && s.piece.count == spans.size(), "piece " + std::to_string(n) + " follows");
        check((n == 0) == (s.join == wp::ReplyJoin::Entry), "only the first stands as an entry");
        check(s.join != wp::ReplyJoin::Flush || s.piece.from.at > 0, "a flush piece is inside a paragraph");
        check(s.chars < 2 * wp::kReplyPieceBytes + 64, "piece " + std::to_string(n) + " is about a piece: " + std::to_string(s.chars));
        at = s.piece.to;
    }
    check(at.paragraph >= paragraphs.size(), "the last goes to the end");
    look.markdown = false;
    check(drawer.pieces(text, look).size() == 1, "one label of plain text is whole");
}

// A long reply drawn in its pieces is the reply drawn whole: every block at the same place, as wide and as tall, with the
// same words; and drawn again it shapes nothing.
void drawn_in_pieces(Screen& s) {
    Images facts;
    s.window.set_facts(&facts);
    std::string code, rows, items;
    for (int i = 0; i < 300; ++i) code += "line " + std::to_string(i) + (i % 7 == 0 ? ";\n\n    in\n" : ";\n");
    for (int i = 0; i < 160; ++i) {
        rows += "| row " + std::to_string(i) + " | " + (i == 90 ? "the longest cell of the whole table" : "some words") +
                " | " + (i == 140 ? "alongunbrokenword" : "x") + " |\n";
    }
    for (int i = 0; i < 90; ++i) items += "- item " + std::to_string(i) + " with a few words after it, enough to add up\n";
    std::string images;
    for (int i = 0; i < 9; ++i) images += "\n\n![](/w/" + std::to_string(i) + ".png)";
    const std::string text = "# Head\n\nUnder it." + images + "\n\n```\n" + code + "```\n\nBetween `them` and [on](https://example.com/on).\n\n"
                             "| a | b | c |\n|---|---:|---|\n" + rows + "\nA list:\n" + items + "\n> quoted\n\nEnd." +
                             "\n\n![](/w/last.png)";
    struct Block { float top, bottom, left, width; std::string words; };
    const auto blocks = [&](bool pieces) {
        s.show(text, {.pieces = pieces});
        std::map<std::string, Block> out;
        int drawn = 0;
        for (const auto& b : s.window.boxes()) {
            if (b.key.rfind("r/", 0) != 0 || b.key == "r/shapings") continue;
            const std::string name = b.key == "r/image" ? b.key + std::to_string(drawn++) : b.key;
            auto [at, fresh] = out.try_emplace(name, Block{b.y, b.y + b.h, b.x, b.w, ""});
            at->second.bottom = b.y + b.h;
            check(near(at->second.width, b.w), name + " is as wide in every piece: " + std::to_string(b.w));
            for (const char c : b.text) {
                if (c != '\n') at->second.words += c;   // the line feed at a cut is the next piece's place
            }
        }
        return out;
    };
    const auto whole = blocks(false), cut = blocks(true);
    check(whole.size() == cut.size() && whole.size() > 95, "the same blocks: " + std::to_string(whole.size()) + " and " + std::to_string(cut.size()));
    for (const auto& [name, w] : whole) {
        const auto found = cut.find(name);
        if (found == cut.end()) {
            check(false, "the pieces have " + name);
            continue;
        }
        const auto& c = found->second;
        // A table's sizing rows hold their words too, unseen, in each of its pieces.
        check(c.words == w.words || (name.size() < 7 && c.words.size() > w.words.size() && c.words.find("row 159") != std::string::npos),
              name + " says the same");
        check(near(c.top, w.top, 1.5f) && near(c.bottom, w.bottom, 1.5f) && near(c.left, w.left) && near(c.width, w.width),
              name + " is at " + std::to_string(c.top) + " to " + std::to_string(c.bottom) + ", whole at " +
                  std::to_string(w.top) + " to " + std::to_string(w.bottom));
    }
    check(cut.count("r/image8") == 1 && cut.at("r/image8").words.find("at most 8") != std::string::npos && cut.count("r/image9") == 0,
          "images are counted across the pieces");
    const std::string before = s.box("r/shapings").text;
    std::string error;
    check(s.window.refresh(s.time += 0.016, error) && s.box("r/shapings").text == before && before.rfind("0 ", 0) != 0,
          "drawn again, nothing is shaped or parsed: " + before + " then " + s.box("r/shapings").text);
    // Nor for a text that holds a quote's own bar, which is parsed a second time to tell the two apart.
    s.show("a \xE2\x94\x82 b\n\n> quoted \xE2\x94\x82 c");
    const std::string bars = s.box("r/shapings").text;
    check(s.window.refresh(s.time += 0.016, error) && s.box("r/shapings").text == bars, "literal bars: " + bars + " then " + s.box("r/shapings").text);
    check(s.part(0).text == "a \xE2\x94\x82 b" && s.part(1).text == "quoted \xE2\x94\x82 c" && s.part(1).x > s.part(0).x, "and stay in the text");
    s.show("gone");
    s.window.set_facts(nullptr);
}

// The owner's goal: a word, a colour and a layout changed in the Starlark are drawn on the next frame.
void live_edit(Screen& s) {
    const std::string text = "One.\n\nTwo with `code`.\n\n![](/w/x.png)";
    s.show(text);
    const float before = s.gap(1);
    s.game.edit("theme.star", "[Image {image}: asking the server for it.]", "Fetching {image}");
    s.game.edit("window_reply.star", "\"paragraph_gap\": pitch,", "\"paragraph_gap\": 2 * pitch,");
    s.game.edit("window_reply.star", "\"fill\": style[\"code_fill\"],", "\"fill\": \"#ff0000\",");
    s.show(text);
    check(s.box("r/image").text == "Fetching /w/x.png", "a word: " + s.box("r/image").text);
    check(near(s.gap(1), before + kPitch), "a layout: " + std::to_string(s.gap(1)));
    check(count(s.pixels(), s.part(1), 255, 0, 0) > 100, "a colour");
    // And the settings layer's, over the scripts.
    s.show(text, {.layer = R"({"transcript_style":{"ink":"#00ff00"}})"});
    check(count(s.pixels(), s.part(0), 0, 255, 0) > 10, "the layer's ink");
}

void refusals(Screen& s) {
    s.show("Still here.");
    std::string error;
    const auto refused = [&](const std::string& node, const std::string& why) {
        error.clear();
        const bool taken = s.window.set_tree(R"({"kind":"panel","children":[{"kind":"reply","key":"r",)" + node + "}]}", error);
        check(!taken && error.find(why) != std::string::npos, "refused for " + why + ": " + error);
    };
    refused(R"("text":"x")", "has no look");
    refused(R"("text":"x","look":3)", "is not an object");
    refused(R"("text":"x","look":{"ink":"white"})", "colour");
    refused(R"x("text":"x","look":{"ink":"oklch(0.5 0.1)"})x", "colour");
    refused(R"x("text":"x","look":{"ink":"oklch(2 0.1 40)"})x", "colour");
    refused(R"("text":"x","look":{"paragraph_gap":-1})", "out of its range");
    refused(R"("text":"x","look":{"image":{"refusals":{"svg":4}}})", "is not text");
    refused(R"("text":"x","look":{"message_inks":{"hello":3}})", "colour");
    refused(R"("text":"x","session":"7a","look":{})", "session");
    check(s.window.refresh(s.time += 0.016, error) && s.part(0).text == "Still here.", "the last message is still drawn");
    // An empty look and hostile text draw without harm.
    check(s.window.set_tree(R"({"kind":"panel","children":[{"kind":"reply","key":"r","text":"a\n\n| b |\n|---|\n| c |\n\n> d\n\n- e","look":{}}]})", error) &&
              s.window.refresh(s.time += 0.016, error), "an empty look: " + error);
    std::string nested;
    for (int i = 0; i < 300; ++i) nested += "> ";
    for (int i = 0; i < 200; ++i) nested += std::string(std::size_t(i), ' ') + "- ";
    s.show(nested + "deep [x](https://example.com/x) $\\to$ | | |");
}

}  // namespace

int main(int argc, char** argv) {
    Game game;
    Screen screen(game);
    check(screen.window.ready(), "Prax is ready");
    const auto part = [&](const char* name, void (*checks)(Screen&)) {
        checks(screen);
        if (argc < 2) return;
        const auto p = screen.pixels();
        const auto file = png_of(p.width_px, p.height_px, p.rgba);
        std::ofstream(fs::path(argv[1]) / (std::string(name) + ".png"), std::ios::binary)
            .write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    };
    the_shipped_look_is_v1s(screen);
    part("spacing", spacing);
    part("widths", widths);
    part("orphans", orphans);
    part("tables", tables);
    part("links", links);
    part("images", images);
    pieces();
    part("drawn-in-pieces", drawn_in_pieces);
    part("refusals", refusals);
    part("live", live_edit);   // last: it edits the scripts
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "reply: all checks passed\n";
    return 0;
}
