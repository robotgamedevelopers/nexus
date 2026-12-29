// The transcript (elements/transcript.*, bubble.*, data_cards.*) as scripts/views/window_transcript.star describes it, in
// the real Prax window over made-up entries. The cases are v1.0.80's (tests/window/test_input.cpp switchNoticeBubble,
// switchRunIsOneBubble, compactionIsOneBubble, creditsBubble, peerTalkStockShowsProseAndHidesBusAndTools, the work
// group's, the notice's details, hideModeKeepsThePlace, balancedSentBubble; tests/window/test_window.cpp's /usage and
// /info cards), the owner's goal (a word, a colour and a layout changed in the settings layer and seen on the next
// frame), a refused look, and what a frame of 10,000 entries costs, counted and not timed.
//
// A node of the test's own, `probe`, reads every text the window laid out, with its ink and the box it stands on.
//
// Unit test: no clock, no socket, no network, no files but the game's scripts, read.
#include "elements/box.h"
#include "elements/bubble.h"
#include "elements/controls.h"
#include "elements/element.h"
#include "elements/label.h"
#include "elements/scanner.h"
#include "elements/text_field.h"
#include "elements/transcript.h"
#include "app/engine/window_clip.h"
#include "json_lite.h"
#include "prax_window.h"
#include "session_cursor.h"
#include "starlark.h"

#include "core/interface/interface.h"

#include "pr/layout_query.h"
#include "pr/layout_value.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace nexus::app::window_prax {

namespace {

int failures = 0;
void check(bool passed, const std::string& what) {
    if (passed) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

// ---- What the window drew ----

struct Drawn {
    std::string text;
    PrRect at{};        // its label's box
    PrRect bubble{};    // the nearest box behind it with a fill
    PrColor ink{}, fill{};
    PrColor outline{};
    float weight = 0;
};
std::vector<Drawn> drawn;
std::size_t nodes = 0;   // every node of the tree
struct Box {
    bool drawn = false;
    PrRect at{};
};
Box bar, goal, sent;     // the state's lights, the outline round the goal, and the first picture of a sent message

// The adapter supplies only mouse events. Exercise both device types at the transcript element boundary.
Element* transcript_element = nullptr;
Frame* drawn_frame = nullptr;
std::unique_ptr<Element> observed_transcript() {
    auto element = make_transcript();
    transcript_element = element.get();
    return element;
}

class Probe final : public Element {
public:
    bool read(Reader&, const JsonValue&, const std::string&) override { return true; }
    void commit() override {}
    void declare(Frame&, PrLayoutNode) override {}
    void laid_out(Frame& f) override {
        drawn_frame = &f;
        drawn.clear();
        nodes = 0;
        walk(f, prLayoutTreeRoot(f.tree));
        for (const auto& [name, out] : {std::pair{"scanner", &bar}, {"active-goal", &goal}, {"sent_picture", &sent}}) {
            const auto node = f.find(name);
            *out = node == kPrLayoutNodeNone ? Box{} : Box{true, f.bounds(node)};
        }
    }

private:
    static void walk(Frame& f, PrLayoutNode node) {
        ++nodes;
        if (prLayoutNodeKind(f.tree, node) == PrLayoutNodeKind_Text) {
            Drawn d;
            const auto text = prLayoutNodeText(f.tree, node);
            d.text.assign(text.data, text.size);
            const auto label = prLayoutNodeParent(f.tree, node);
            d.at = f.bounds(label);
            const auto record = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, label));
            d.ink = prColorFromColor16(prLayoutColorStyleRecord(f.tree, record.groups[PrLayoutGroup_Color]).color);
            d.weight = prTextFontStyle(prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]).font).weight;
            for (auto n = label; n != kPrLayoutNodeNone; n = prLayoutNodeParent(f.tree, n)) {
                const auto style = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, n));
                const auto look = prLayoutDecorationStyleRecord(f.tree, style.groups[PrLayoutGroup_Decoration]);
                d.fill = prColorFromColor16(look.background);
                if (d.fill.a <= 0) continue;
                d.bubble = f.bounds(n);
                d.outline = prColorFromColor16(look.outlineColor);
                break;
            }
            drawn.push_back(std::move(d));
            return;
        }
        for (auto c = prLayoutNodeFirstChild(f.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(f.tree, c)) {
            walk(f, c);
        }
    }
};
std::unique_ptr<Element> make_probe() { return std::make_unique<Probe>(); }

}  // namespace

// In place of elements/registry.cpp.
MakeElement find_element_kind(std::string_view kind) {
    if (kind == "panel") return make_panel;
    if (kind == "row") return make_row;
    if (kind == "label") return make_label;
    if (kind == "button") return make_button;
    if (kind == "text_field") return make_text_field;
    if (kind == "bubble") return make_bubble;
    if (kind == "transcript") return observed_transcript;
    if (kind == "scanner") return make_scanner;
    if (kind == "probe") return make_probe;
    return nullptr;
}

namespace {

namespace jl = nexus::starlark::detail;
using Entry = sync::SyncedTranscriptEntry;
using Kind = sync::SyncedTranscriptKind;

struct Facts final : engine::WindowFacts {
    std::map<std::uint64_t, std::vector<Entry>> sessions;
    std::uint64_t revision = 1, open_turn = 0;
    std::optional<engine::TranscriptFacts> transcript(std::uint64_t id) const override {
        const auto found = sessions.find(id);
        if (found == sessions.end()) return std::nullopt;
        return engine::TranscriptFacts{revision, open_turn, &found->second};
    }
    window::SentPictures pictures;
    const window::SentPicture* sent_picture(std::uint64_t id, std::string_view line) const override { return pictures.find(id, line); }
    std::string_view sent_message(std::uint64_t id, const std::string& text) const override { return pictures.shown(id, text); }
};

struct Edits final : engine::WindowEdits {
    std::string copied;
    bool copy_text(std::string_view text) override { return copied = std::string(text), true; }
    bool copy(const engine::WindowClip& clip) override { return copied = clip.text, true; }
};

struct Rig {
    Edits edits;
    starlark::CapabilityHost capabilities;
    starlark::StarlarkHost game{capabilities};
    PraxWindow window{1.0f};
    Facts facts;
    std::string session = "7", extra, layer = "{}";
    std::string cursor;    // the state's lights; none for no such section
    std::string prompt;    // the state's prompt section; none for no such section
    std::string asked;     // the state's transcript section; none for no such section
    std::string under;     // the nodes of what the person said that is no entry yet
    bool hide = true;
    double time = 1000.0;
    float width = 1000, height = 780;
    std::string refused;   // why the last tree was

    Rig() {
        transcript_element = nullptr;
        drawn_frame = nullptr;
        std::string error;
        const auto loaded = game.load_game_tree(NEXUS_REPO_ROOT);
        check(loaded.ok, "the scripts load: " + loaded.error);
        window.set_facts(&facts);
        window.set_edits(&edits);
        facts.sessions[7];
        look();
    }

    Entry& add(Kind kind, std::string text, std::uint64_t to = 7) {
        auto& entries = facts.sessions[to];
        Entry e;
        e.entry_seq = entries.empty() ? 1 : entries.back().entry_seq + 1;
        e.kind = kind;
        e.text = std::move(text);
        entries.push_back(std::move(e));
        ++facts.revision;
        return entries.back();
    }
    void switched(const std::string& email) {
        add(Kind::CommandNotice, "Switched to " + email + " (work)").account_email_end =
            static_cast<std::uint32_t>(12 + email.size());
    }
    // Asks the game for the tree again, as a change of the state or the layer does.
    void look() {
        std::string error;
        const std::string state = "{\"window\":{\"width\":1000,\"height\":780,\"platform\":\"linux\"},\"lock\":{\"locked\":false},"
                                  "\"link\":{\"ready\":true},\"modal\":{\"open\":\"\",\"covers\":false},\"tabs\":{\"tabs\":[],"
                                  "\"selected\":\"\"},\"session\":{\"id\":\"" + session + "\",\"hide\":" +
                                  (hide ? "true" : "false") + extra + "}" +
                                  (cursor.empty() ? "" : ",\"cursor\":" + cursor) + (prompt.empty() ? "" : ",\"prompt\":" + prompt) +
                                  (asked.empty() ? "" : ",\"transcript\":" + asked) + "}";
        const auto frame = game.call("scripts/views/window.star", "frame", "[" + state + "," + layer + "]");
        const auto view = game.call("scripts/views/window_transcript.star", "view", "[" + state + "," + layer + ",[" + under + "]]");
        check(frame.ok && view.ok, "the game answers: " + frame.error + view.error);
        jl::JsonValue theme;
        if (!frame.ok || !view.ok || !jl::parse_json(frame.result_json, theme, error)) return;
        check(window.set_theme(jl::json_dump(theme.as_object()->at("theme")), error), "the theme: " + error);
        std::string children = view.result_json;
        children.pop_back();
        refused.clear();
        // In the game's own root, which has the window's size and cuts what is past it.
        const auto root = game.call("scripts/views/window_tabs.star", "window_panel", "[" + children + ",{\"kind\":\"probe\"}]]");
        check(root.ok, "the root: " + root.error);
        if (!window.set_tree(root.result_json, refused)) return;
        frames();
    }
    void frames(int n = 3) {
        std::string error;
        for (int i = 0; i < n; ++i) {
            time += 1.0 / 60;
            check(window.run(time, width, height, error), "a frame: " + error);
        }
    }
    // Turns the wheel over the conversation, up for more than 0.
    void scroll(float dy, int times) {
        core::interface::Input wheel;
        wheel.kind = core::interface::InputKind::scroll;
        wheel.x = 500;
        wheel.y = 300;
        wheel.dy = dy;
        for (int i = 0; i < times; ++i) {
            if (!window.offer(wheel)) window.push(wheel);
            frames(30);
        }
    }
    // A tree with no conversation in it, as a menu drawn by hand or another tab's page makes.
    void without() {
        std::string error;
        const auto root = game.call("scripts/views/window_tabs.star", "window_panel", R"([[{"kind":"probe"}]])");
        check(root.ok && window.set_tree(root.result_json, error), "a tree without it: " + root.error + error);
        frames();
    }
    void set_layer(std::string json) {
        layer = std::move(json);
        look();
    }
    void set_hide(bool on) {
        hide = on;
        look();
    }
};

const Drawn* find(const std::string& text) {
    for (const auto& d : drawn) {
        if (d.text == text) return &d;
    }
    return nullptr;
}
bool shows(const std::string& part) {
    return std::any_of(drawn.begin(), drawn.end(), [&](const Drawn& d) { return d.text.find(part) != std::string::npos; });
}
const Drawn& need(const std::string& text) {
    static const Drawn kNone;
    const auto* d = find(text);
    check(d != nullptr, "drawn: " + text);
    return d != nullptr ? *d : kNone;
}
bool near(float a, float b, float by = 0.5f) { return std::fabs(a - b) <= by; }
bool is(const PrColor& c, const char* hex) {
    const auto want = *parse_color(hex);
    return near(c.r, want.r, 0.004f) && near(c.g, want.g, 0.004f) && near(c.b, want.b, 0.004f);
}

// What was drawn, for a failure's sake.
void dump(const std::string& when) {
    std::cerr << when << ": " << drawn.size() << " texts, " << nodes << " nodes\n";
    for (std::size_t i = 0; i < drawn.size() && i < 40; ++i) {
        const auto& d = drawn[i];
        std::cerr << "  [" << d.text.substr(0, 60) << "] " << d.at.left << "," << d.at.top << " " << d.at.right << ","
                  << d.at.bottom << '\n';
    }
}

// ---- Bubbles ----

// The panel is prompt_style.width of the window, centred: 980 of 1000 px.
constexpr float kLeft = 10 + 23.4f, kRight = 990 - 24.6f;

void each_kind_has_its_bubble() {
    Rig r;
    r.hide = false;
    r.add(Kind::Person, "hello");
    r.add(Kind::Ai, "Hi there.");
    r.add(Kind::CommandNotice, "Usage limit reached.");
    r.add(Kind::Bus, "emma\nThe ring test passes.");
    r.look();
    const auto &person = need("hello"), &ai = need("Hi there."), &notice = need("Usage limit reached."),
               &label = need("message from emma"), &bus = need("The ring test passes.");
    check(near(person.bubble.right, kRight) && is(person.fill, "#252525") && is(person.ink, "#ffffff"),
          "a person's message stands on the right, its edge the caret's");
    check(near(person.at.left - person.bubble.left, 29.96f) && near(person.at.top - person.bubble.top, 21),
          "with a message's padding");
    check(near(ai.at.left, kLeft) && is(ai.fill, "#15171b"), "the AI's words have no bubble, and start on the panel's edge");
    check(near(notice.bubble.left, kLeft) && near(notice.at.left - notice.bubble.left, 14.98f) &&
              near(notice.at.top - notice.bubble.top, 8.4f),
          "a notice is a caption on the left");
    check(is(label.ink, "#86c5ff") && is(bus.ink, "#86c5ff") && near(bus.at.left - bus.bubble.left, 29.96f) &&
              label.at.bottom <= bus.at.top + 0.5f,
          "another AI's message, its sender above it, in one ink");
}

// v1.0.80's values as the game gives them, which its own tests leave alone so that a shipped value can be edited live.
void the_shipped_looks_are_v1s() {
    Rig r;
    const auto field = [&](const char* fn, const char* args, const char* path) {
        const auto out = r.game.call("scripts/views/window_transcript.star", fn, args);
        jl::JsonValue value;
        std::string error;
        check(out.ok && jl::parse_json(out.result_json, value, error), std::string(fn) + ": " + out.error + error);
        for (std::string_view rest = path; !rest.empty();) {
            const auto dot = rest.find('.');
            const auto* object = value.as_object();
            const auto at = object != nullptr ? object->find(std::string(rest.substr(0, dot))) : jl::JsonObject::const_iterator{};
            if (object == nullptr || at == object->end()) return std::string("none");
            value = jl::JsonValue(at->second);
            rest = dot == rest.npos ? std::string_view{} : rest.substr(dot + 1);
        }
        return jl::json_dump(value);
    };
    const auto look = [&](const char* kind, const char* path) {
        return field("entry_look", ("[\"" + std::string(kind) + "\"]").c_str(), path);
    };
    const auto is_text = [&](const std::string& got, const std::string& want) {
        check(got == "\"" + want + "\"", want + ", not " + got);
    };
    check(look("person", "max_width_percent") == "50" && look("tool", "lines") == "3", "half the column; three lines");
    check(look("tool", "chevron") == "none", "no chevron");
    is_text(look("tool", "previews.Read"), "Read {filename}");
    is_text(look("tool", "prompts.Bash"), "$ ");
    is_text(look("bus", "label"), "message from {sender}");
    is_text(look("compaction", "words.running"), "Compacting…");
    is_text(look("compaction", "words.closed_all"), "Closed all");
    const char* node = R"([{"window":{"width":1000,"platform":"linux"},"session":{"id":"7"}}])";
    check(field("transcript_node", node, "column.width_percent") == "98", "the panel is the prompt's width");
    check(field("transcript_node", node, "rules.kinds") == R"(["tool","bus"])", "hide mode's kinds");
}

void a_switch_and_a_compaction_are_blue() {
    Rig r;
    r.add(Kind::CommandNotice, "Usage limit reached.");
    r.switched("ada@example.test");
    r.add(Kind::Person, "carry on");
    r.add(Kind::CommandNotice, "Compacted.").compaction = true;
    for (const bool hide : {true, false}) {
        r.set_hide(hide);
        const auto &line = need("Switched to ada@example.test"), &done = need("Compacted");
        check(is(line.fill, "#1479b0") && is(line.outline, "#5cb4ef") && is(line.ink, "#ffffff") && line.weight >= 600,
              "a switch: light blue, one bold white line");
        check(near(line.bubble.left, need("Usage limit reached.").bubble.left), "where a notice stands");
        check(is(done.fill, "#1479b0") && done.weight >= 600, "a compaction: the same");
    }
    // The next replaces it; nothing stacks.
    r.switched("bo@example.test");
    r.switched("cy@example.test");
    r.look();
    check(!shows("bo@example.test") && shows("cy@example.test") && shows("ada@example.test"), "a run is one bubble");
}

void compacting_is_one_bubble() {
    Rig r;
    r.add(Kind::Ai, "working");
    r.extra = ",\"compacting\":true";
    r.look();
    check(near(need("Compacting…").bubble.left, kLeft) && !shows("Compacted"), "a compaction running stands at the foot");
    r.add(Kind::CommandNotice, "Compacted.").compaction = true;
    r.look();
    check(shows("Compacting…") && !shows("Compacted"), "again after one: the same bubble's words change");
    r.extra.clear();
    r.look();
    check(!shows("Compacting…") && shows("Compacted"), "and change back");
    r.add(Kind::CommandNotice, "Merging ada.112, ada.113.").compaction = true;
    r.extra = ",\"compacting\":true";
    r.look();
    check(shows("Merging") && !shows("ada.112"), "a merge's marker reads the same for good");
}

void out_of_credits_and_the_foot() {
    Rig r;
    r.add(Kind::Person, "go on");
    r.extra = ",\"problem\":\"Not sent.\",\"credits\":{\"account\":\"ada@example.test\",\"resets\":{\"weekday\":1,\"day\":1,"
              "\"month\":11,\"year\":2025,\"hour\":4,\"minute\":0}}";
    r.look();
    const auto &out = need("Out of credits"), &who = need("ada@example.test"), &when = need("Resets at Mon 1 Dec, 4:00 AM");
    check(is(out.fill, "#831a18") && is(out.outline, "#ea3d38") && out.weight >= 600 && who.weight < 600 && when.weight < 600,
          "dark red, the first line bold and the rest not");
    check(out.at.bottom <= who.at.top + 0.5f && who.at.bottom <= when.at.top + 0.5f, "three lines");
    check(need("Not sent.").at.bottom < out.at.top && need("go on").at.bottom < need("Not sent.").at.top, "under the entries");
}

// ---- Hide mode ----

void hide_mode_hides_chatter() {
    Rig r;
    const auto peer = [&](Kind kind, const char* text) { r.add(kind, text).peer = true; };
    r.add(Kind::Person, "hello");
    r.add(Kind::Ai, "Hi there.");
    peer(Kind::Bus, "stella\nCan you check the ring test?");
    peer(Kind::Ai, "Noted, checking.");
    peer(Kind::Tool, "Bash: ctest -R ring");
    peer(Kind::Ai, "Done with it.");
    peer(Kind::Ai, "Streaming to you");
    r.facts.sessions[7].back().sealed = false;
    r.look();
    check(shows("hello") && shows("Noted, checking.") && shows("Done with it.") && shows("Streaming to you"),
          "the AI's own words show, growing ones too");
    check(!shows("ring test") && !shows("message from") && !shows("ctest"), "another AI's message and tool lines do not");
    r.set_hide(false);
    check(shows("Can you check the ring test?") && shows("$ ctest -R ring"), "with hide mode off everything shows");
    r.hide = true;
    r.set_layer(R"({"transcript_style":{"hide_mode":{"peer_talk":"fold"}}})");
    check(shows("Hi there.") && !shows("Noted") && !shows("Done with it.") && !shows("Streaming"), "folded, none of it does");
}

// A view scrolled up stands on the same entry, as far into it, whichever mode it goes to.
void hide_mode_keeps_the_place_from(bool first) {
    Rig r;   // laid out with hide mode on; with `first` off, both modes are before the view is scrolled
    r.hide = first;
    for (int i = 0; i < 40; ++i) {
        r.add(Kind::Person, "ask " + std::to_string(i));
        r.add(Kind::Ai, "answer " + std::to_string(i));
        r.add(Kind::Bus, "emma\nnote " + std::to_string(i));
    }
    r.look();
    r.scroll(900, 3);
    // The reply across the view's top edge: the entry the view is held by, whatever hides under it.
    const auto top_reply = [&] {
        const Drawn* best = nullptr;
        for (const auto& d : drawn) {
            if (d.text.rfind("answer ", 0) == 0 && d.at.top <= 0 && (best == nullptr || d.at.top > best->at.top)) best = &d;
        }
        return best != nullptr ? *best : Drawn{};
    };
    const Drawn before = top_reply();
    check(!before.text.empty() && before.text != "answer 39", "scrolled up: " + before.text);
    r.set_hide(!first);
    check(shows("note ") == first, "the notes go with hide mode");
    const float other = need(before.text).at.top;
    check(near(other, before.at.top, 1.5f), "the reply stands where it was in the other mode: " +
                                                 std::to_string(before.at.top) + " then " + std::to_string(other));
    r.set_hide(first);
    check(near(need(before.text).at.top, before.at.top, 1.5f),
          "there and back, the reply stands where it was: " + std::to_string(before.at.top) + " then " +
              std::to_string(need(before.text).at.top));
}

// Inside a long reply, whose pieces the other mode never laid out, and in a joined one's: the text at the view's top stays.
void hide_mode_keeps_the_text_of_a_long_reply() {
    Rig r;
    for (int i = 0; i < 20; ++i) {
        r.add(Kind::Ai, "answer " + std::to_string(i));
        r.add(Kind::Bus, "emma\nnote " + std::to_string(i));
    }
    std::string text;
    for (int i = 0; i < 60; ++i) {
        text += (i != 0 ? "\n\n" : "") + std::string("part ") + std::to_string(i) + (i % 2 != 0 ? std::string(300, 'w') : "");
    }
    r.add(Kind::Ai, text);
    r.look();
    r.scroll(700, 3);   // only as far as this has the reply been laid out
    const auto at_top = [&] {
        const Drawn* best = nullptr;
        for (const auto& d : drawn) {
            if (d.text.rfind("part ", 0) == 0 && d.at.top <= 0 && (best == nullptr || d.at.top > best->at.top)) best = &d;
        }
        return best != nullptr ? *best : Drawn{};
    };
    const Drawn before = at_top();
    check(!before.text.empty(), "inside the reply");
    r.set_hide(false);
    check(near(need(before.text).at.top, before.at.top, 1.5f), "the same line in the other mode: " +
          std::to_string(before.at.top) + " then " + std::to_string(need(before.text).at.top));
    r.set_hide(true);
    check(near(need(before.text).at.top, before.at.top, 1.5f), "and back");
}

// A wheel's turn goes as far over replies never laid out, whose heights were guessed wrong, as over any.
void a_glide_over_guesses_goes_all_the_way() {
    Rig r;
    for (int i = 0; i < 60; ++i) r.add(Kind::Ai, "answer " + std::to_string(i));
    r.look();
    const float from = need("answer 52").at.top;
    core::interface::Input up;
    up.kind = core::interface::InputKind::scroll;
    up.x = 500;
    up.y = 300;
    up.dy = 3 * core::interface::kScrollLinePoints;
    up.scroll_lines = true;
    r.window.push(up);
    float last = from;
    for (int i = 0; i < 60; ++i) {
        r.frames(1);
        const float now = need("answer 52").at.top;
        check(now > last - 0.5f, "and never back: " + std::to_string(last) + " then " + std::to_string(now));
        last = now;
    }
    check(near(last - from, 120, 1.5f), "it goes its three lines: " + std::to_string(last - from));
}

void hide_mode_keeps_the_place() {
    hide_mode_keeps_the_place_from(false);
    hide_mode_keeps_the_place_from(true);   // the other mode was never laid out: its heights are guesses
}

// What the server sends of other AIs' messages goes with hide mode, so entries come and go in the middle.
void entries_that_come_between_move_nothing() {
    Rig r;
    for (int i = 0; i < 60; ++i) r.add(Kind::Ai, "answer " + std::to_string(i));
    for (auto& e : r.facts.sessions[7]) e.entry_seq *= 10;   // the window's view leaves gaps where it left entries out
    r.look();
    r.scroll(1200, 1);
    std::string text;
    float top = 1e9f;
    for (const auto& d : drawn) {
        if (d.text.rfind("answer ", 0) == 0 && d.at.top >= 100 && d.at.top < top) {
            top = d.at.top;
            text = d.text;
        }
    }
    auto& entries = r.facts.sessions[7];
    Entry older;
    older.entry_seq = 25;
    older.text = "one more, long before";
    entries.insert(entries.begin() + 2, older);
    ++r.facts.revision;
    r.frames();
    check(near(need(text).at.top, top, 1.5f), "the view stands on the same reply: " + text);
}

// A page of history that comes in the frame a scroll leaves the end: only the scroll moves the view, though the page's
// heights are guesses, and whatever stands at the view's top: short replies, a long one cut into pieces, one still growing.
void history_as_a_scroll_leaves_the_end_moves_nothing() {
    enum class Last { Short, Long, Growing, Closing };
    const auto top_after = [&](bool wheel, Last last, bool with_history) {
        Rig r;
        for (int i = 0; i < 60; ++i) r.add(i == 59 ? Kind::Person : Kind::Ai, "answer " + std::to_string(i));
        if (last != Last::Short) {
            std::string text;
            for (int i = 0; i < 60; ++i) {
                text += (i != 0 ? "\n\n" : "") + std::string("part ") + std::to_string(i) + (i % 2 != 0 ? std::string(300, 'w') : "");
            }
            r.add(Kind::Ai, text).sealed = last == Last::Long;
        }
        for (auto& e : r.facts.sessions[7]) e.entry_seq += 1000;
        r.look();
        r.scroll(700, 12);     // every reply is laid out once: a guess put right under the glide is not what is asked here
        r.scroll(-700, 14);
        const std::string mark = last == Last::Short ? "answer 52" : "part 54";
        const float from = need(mark).at.top;
        core::interface::Input up;
        up.kind = core::interface::InputKind::scroll;
        up.x = 500;
        up.y = 300;
        up.dy = wheel ? 3 * core::interface::kScrollLinePoints : 90;
        up.scroll_lines = wheel;
        r.window.push(up);
        if (last == Last::Closing) {
            r.facts.sessions[7].back().sealed = true;
            ++r.facts.revision;
        }
        if (with_history) {
            std::vector<Entry> page(40);
            for (std::size_t i = 0; i < page.size(); ++i) {
                page[i].entry_seq = 900 + i;
                page[i].text = "older " + std::to_string(i) + (i % 3 == 0 ? std::string(900, 'w') + " and\n\nmore" : "");
            }
            auto& entries = r.facts.sessions[7];
            entries.insert(entries.begin(), page.begin(), page.end());
            ++r.facts.revision;
        }
        if (!wheel) {   // a trackpad's next movement comes a frame later, and adds to the first
            r.frames(1);
            r.window.push(up);
        }
        r.frames(60);
        return need(mark).at.top - from;
    };
    for (const bool wheel : {false, true}) {
        for (const Last last : {Last::Short, Last::Long, Last::Growing, Last::Closing}) {
            const float alone = top_after(wheel, last, false), with = top_after(wheel, last, true);
            check(near(alone, with, 1.5f) && alone > (wheel ? 50 : 170),
                  std::string(wheel ? "a wheel" : "a trackpad") + " over " +
                      (last == Last::Short ? "short replies" : last == Last::Long ? "a long reply"
                                                                        : last == Last::Growing ? "a growing reply" : "a closing reply") +
                      " moves the view " + std::to_string(with) + ", without history " + std::to_string(alone));
        }
    }
}

// A quoted code block is its source: a Makefile's tab stays one, and no line feed ends it.
void a_quoted_code_block_keeps_its_tabs() {
    struct Edits final : engine::WindowEdits {
        std::string quoted;
        bool hand_over(const std::string&, engine::WindowClip clip) override {
            quoted = std::move(clip.text);
            return true;
        }
    } edits;
    Rig r;
    r.window.set_edits(&edits);
    r.add(Kind::Ai, "```make\nall:\n\techo hi\n```");
    r.look();
    const Drawn* line = nullptr;
    for (const auto& d : drawn) {
        if (d.text.find("echo hi") != std::string::npos) line = &d;
    }
    check(line != nullptr, "the code is drawn");
    if (line == nullptr) return;
    core::interface::Input press;
    press.kind = core::interface::InputKind::pointer_down;
    press.x = line->at.left + 5;
    press.y = (line->at.top + line->at.bottom) / 2;
    press.clicks = 2;
    if (!r.window.offer(press)) r.window.push(press);
    r.frames();
    check(edits.quoted == "all:\n\techo hi", "a double-click quotes it: " + edits.quoted);
}

// v1.0.80 src/view.cpp: the notice's bubble and ink, in the game's words.
void what_was_cut_and_not_copied_stands_under_the_entries() {
    Rig r;
    r.add(Kind::Ai, "hello");
    r.extra = R"(,"cut":{"omitted":8232,"given":1048576},"image_not_copied":"/ai/ada/chart.png")";
    r.look();
    const auto cut = need("8,232 of 1,048,576 bytes were left out: the prompt holds 32 KB.");
    const auto image = need("Could not copy the image /ai/ada/chart.png: the system refused the clipboard.");
    check(need("hello").at.bottom < image.at.top && image.at.bottom < cut.at.top, "under the entries, the cut last");
    r.set_layer(R"({"ui_text":{"cut_prompt":"{omitted} gone"}})");
    check(shows("8,232 gone"), "a word, live");
}

// ---- Tool lines ----

void tool_lines() {
    Rig r;
    r.hide = false;
    r.add(Kind::Tool, "Bash: ls");
    r.add(Kind::Tool, "Read: /src/view.cpp");
    r.add(Kind::Tool, "Bash: curl https://example.com/a");
    r.add(Kind::Tool, "Edit: /src/window_app.h");
    r.look();
    check(!shows("$ ls") && shows("Read view.cpp") && shows("Edit window_app.h"), "the latest three lines, by their labels");
    const auto& link = need("https://example.com/a");
    check(is(link.ink, "#86c5ff"), "a link in a line is one");
    check(near(need("Read view.cpp").bubble.left, need("Edit window_app.h").bubble.left) &&
              near(need("Edit window_app.h").at.top - need("Read view.cpp").at.top, 2 * (28.392f + 8.4f), 1.0f),
          "one group, tool_gap apart");
    r.add(Kind::Tool, "Bash: " + std::string(400, 'x'));
    r.look();
    const auto cut = std::find_if(drawn.begin(), drawn.end(), [](const Drawn& d) { return d.text.rfind("$ xxx", 0) == 0; });
    check(cut != drawn.end() && cut->text.size() < 200 && cut->text.back() == 'x' && cut->at.right <= cut->bubble.right,
          "a line too long is cut at the group's edge, with no mark");
}

// ---- Notices with more to them ----

void details_open_and_close() {
    Rig r;
    const std::string plain = "The harness stopped.";
    r.add(Kind::CommandNotice, plain + "\nexit status 7").detail_start = static_cast<std::uint32_t>(plain.size() + 1);
    r.look();
    check(shows(plain) && !shows("exit status 7") && shows("Details"), "the plain words, and a button");
    const auto press = [&](const char* text) {
        const PrRect at = need(text).at;
        for (const auto kind : {core::interface::InputKind::pointer_move, core::interface::InputKind::pointer_down,
                                core::interface::InputKind::pointer_up}) {
            core::interface::Input in;
            in.kind = kind;
            in.x = (at.left + at.right) / 2;
            in.y = (at.top + at.bottom) / 2;
            if (!r.window.offer(in)) r.window.push(in);
            r.frames(1);
        }
        r.frames();
    };
    press("Details");
    check(shows("exit status 7") && shows("Hide details"), "pressed, the detail");
    press("Hide details");
    check(!shows("exit status 7") && shows("Details"), "and away again");
}

void data_cards() {
    Rig r;
    r.add(Kind::CommandNotice, "**Usage**\nUsage 12% used\nFable 7% used");
    r.look();
    check(!shows("**") && find("Usage") != nullptr && near(need("12% used").at.right, need("7% used").at.right) &&
              near(need("Usage").at.left, need("Fable").at.left),
          "/usage: names on one edge, balances on the other, and no title over them");
    check(near(need("Usage").at.left - need("Usage").bubble.left, 29.96f), "in the card's box");

    Rig cost;
    cost.add(Kind::CommandNotice, "Total cost:            $1.20\nTotal duration (API):  3s\nTotal code changes:    4 lines\n"
                                  "Usage by model:\n    opus:  10 input, 20 output ($1.20)");
    cost.look();
    check(shows("Session usage") && shows("API time") && shows("Code changes") && shows("$1.20") && !shows("duration (API)"),
          "a cost report, in the card's words");

    // An answer to the person's own /usage is a card from its first words, and with what goes on from it.
    Rig asked;
    asked.add(Kind::Person, "/usage");
    asked.add(Kind::Ai, "You have used").sealed = false;
    asked.look();
    const auto& growing = need("You have used");
    check(is(growing.fill, "#252525") && near(growing.at.left - growing.bubble.left, 29.96f), "in the card's box as it grows");
    asked.facts.sessions[7].back().sealed = true;
    Entry& more = asked.add(Kind::Ai, " 12% of it.");
    more.continues = true;
    asked.look();
    check(is(need("You have used 12% of it.").fill, "#252525"), "and once more was joined to it");

    Rig info;
    info.add(Kind::CommandNotice, "**Session info**\n- **AI:** ada\n- **Session:** 7\n\n**Working directories**\n- `/work/ada`");
    info.look();
    const auto &ai = need("AI"), &session = need("Session"), &ada = need("ada");
    check(near(ai.at.left, session.at.left) && near(ada.at.left, need("7").at.left) && ada.at.left > session.at.right,
          "/info: labels in one column, values in the next");
    check(ai.ink.a < 0.6f && shows("/work/ada") && need("Session info").weight >= 600, "the labels muted, the titles strong");
}

// ---- A person's message ----

void a_sent_message_is_balanced() {
    Rig r;
    const std::string text = "Please look at the ring test on the second machine and tell me what you find there today";
    r.add(Kind::Person, text);
    r.look();
    const auto& message = need(text);
    const float widest = (980 - 23.4f - 24.6f) / 2;
    check(message.bubble.right - message.bubble.left < widest - 1 && message.at.bottom - message.at.top > 60,
          "its lines are even, so it is narrower than its widest: " + std::to_string(message.bubble.right - message.bubble.left));
    check(near(message.bubble.right, kRight), "and still stands on the caret's edge");
}

// ---- The growing reply ----

void a_growing_reply_joins_what_it_goes_on_from() {
    Rig r;
    r.add(Kind::Ai, "The first half ");
    Entry& tail = r.add(Kind::Ai, "and the sec");
    tail.continues = true;
    tail.sealed = false;
    r.look();
    check(shows("The first half and the sec"), "one text with the block it goes on from");
    const float top = need("The first half and the sec").at.top;
    r.facts.sessions[7].back().text += "ond.";
    r.facts.sessions[7].back().sealed = true;
    ++r.facts.revision;
    r.frames();
    check(near(need("The first half and the second.").at.top, top), "and nothing moves when it closes");
    r.add(Kind::Ai, "See [the no").sealed = false;
    r.frames();
    check(shows("See") && !shows("[the no"), "a link still arriving waits until it is whole");
}

// ---- Sessions, live edits, refusals, cost ----

void each_session_keeps_its_place() {
    Rig r;
    for (int i = 0; i < 60; ++i) r.add(Kind::Ai, "seven " + std::to_string(i));
    for (int i = 0; i < 60; ++i) r.add(Kind::Ai, "eight " + std::to_string(i), 8);
    for (auto& e : r.facts.sessions[7]) e.entry_seq *= 10;   // room for entries that come between
    r.look();
    check(shows("seven 59"), "shown first, a session is at its newest entry");
    r.session = "8";
    r.look();
    check(shows("eight 59") && !shows("seven"), "and so is the other, with nothing of the first");
    r.session = "7";
    r.look();
    check(shows("seven 59"), "and back");
    // Scrolled up, it comes back over the same entry: after another session, and after a page without a conversation.
    r.scroll(900, 2);
    std::string text;
    float top = -1e9f;
    for (const auto& d : drawn) {
        if (d.text.rfind("seven ", 0) == 0 && d.at.top <= 300 && d.at.top > top) {
            top = d.at.top;
            text = d.text;
        }
    }
    check(!text.empty() && !shows("seven 59"), "scrolled up: " + text);
    r.session = "8";
    r.look();
    check(shows("eight 59"), "the other is at its end still");
    r.session = "7";
    r.look();
    check(near(need(text).at.top, top, 1.5f), text + " stands where it was after another session");
    r.without();
    check(!shows("seven"), "nothing of it without its node");
    r.look();
    check(near(need(text).at.top, top, 1.5f), text + " stands where it was after a menu");
    // Hide mode is changed on every tab: a view scrolled up is held by its entry though its tab was not the one in front.
    r.add(Kind::Ai, "the last");
    auto& entries = r.facts.sessions[7];
    for (std::size_t i = 0; i < 60; ++i) {
        Entry bus;
        bus.entry_seq = entries[2 * i].entry_seq + 5;
        bus.kind = Kind::Bus;
        bus.text = "emma\nnote";
        entries.insert(entries.begin() + static_cast<std::ptrdiff_t>(2 * i + 1), bus);
    }
    ++r.facts.revision;
    r.hide = true;
    r.look();
    r.scroll(300, 1);
    top = -1e9f;
    for (const auto& d : drawn) {
        if (d.text.rfind("seven ", 0) == 0 && d.at.top <= 0 && d.at.top > top) {
            top = d.at.top;
            text = d.text;
        }
    }
    r.without();
    r.hide = false;
    r.look();
    check(shows("note"), "the messages show now");
    check(near(need(text).at.top, top, 1.5f), text + " stands where it was, hide mode changed while another tab showed: " +
                                                  std::to_string(top) + " then " + std::to_string(need(text).at.top));
}

void a_live_edit_is_on_the_next_frame() {
    Rig r;
    r.hide = false;
    r.add(Kind::Bus, "emma\nhello");
    r.add(Kind::Person, "hi");
    r.look();
    const float left = need("hello").at.left;
    r.set_layer(R"({"ui_text":{"bus_label":"{sender} writes"},"transcript_style":{"fill":"#336699"},)"
                R"("ui_style":{"bubble_padding_x":60}})");
    check(shows("emma writes") && !shows("message from"), "a word");
    check(is(need("hi").fill, "#336699"), "a colour");
    check(near(need("hello").at.left - left, 60 - 29.96f), "a layout");
    // A look the engine refuses leaves the window as it was, with the reason.
    r.set_layer(R"({"transcript_style":{"fill":"bright"}})");
    check(r.refused.find("fill") != std::string::npos, "a refused look says which value: " + r.refused);
    r.frames();
    check(shows("emma writes"), "and the last good window stays");
}

std::string lights(const std::string& look, int agents = 1) {
    return "{\"session\":\"7\",\"look\":\"" + look + "\",\"agents\":" + std::to_string(agents) + ",\"nudges\":0,\"others\":[]}";
}

void the_lights_stand_on_the_last_line() {
    Rig r;
    r.hide = false;
    r.add(Kind::Person, "hi");
    r.look();
    check(!bar.drawn, "no state, no lights");
    // The person's message is the last thing: the lights share its line, on the AI's side.
    r.cursor = lights("grey");
    r.look();
    const PrRect mine = need("hi").bubble;
    check(bar.drawn && bar.at.top < mine.bottom && bar.at.bottom > mine.top, "beside the person's message");
    check(bar.at.right <= kRight + 0.5f, "inside the panel");
    const float alone = need("hi").at.top;
    r.cursor = "";
    r.look();
    check(near(need("hi").at.top, alone), "beside it, the lights take no room");
    // Too many of them for that: they go under it, on a line of their own.
    r.cursor = lights("pulse", 90);
    r.look();
    check(bar.at.top >= need("hi").bubble.bottom, "a strip too wide goes under the message");
    check(shows("+"), "and says how many more there are");
    // Under the AI's text they always have their own line.
    r.add(Kind::Ai, "hello").sealed = true;
    r.cursor = lights("pulse");
    r.look();
    r.frames(60);   // a new count shows once it has held
    check(bar.at.top >= need("hello").at.bottom && near(bar.at.left, kLeft), "under a reply, on its left edge");
    // What the person said that is no entry yet is on the lights' line, and over it when a notice stands between.
    const std::string sending = R"({"kind":"bubble","key":"sending","look":{"side":"end","fill":"#333333"},"text":"more"})";
    r.under = sending;
    r.look();
    check(bar.at.top < need("more").bubble.bottom && bar.at.bottom > need("more").bubble.top, "beside a message being sent: the lights " + std::to_string(bar.at.top) + " to " +
              std::to_string(bar.at.bottom) + ", it " + std::to_string(need("more").bubble.top) + " to " +
              std::to_string(need("more").bubble.bottom));
    r.extra = R"(,"problem":"Not sent.")";
    r.look();
    check(bar.at.top >= need("more").bubble.bottom, "under it when the AI's side has its own line above");
    // What the window says itself has a caption of its own, under the server's word.
    r.extra = R"(,"problem":"Not sent.","said":"An attachment is uploading.\nWait.")";
    r.look();
    check(need("An attachment is uploading.\nWait.").bubble.top >= need("Not sent.").bubble.bottom &&
              near(need("An attachment is uploading.\nWait.").bubble.left, kLeft), "the window's own line");
    r.under.clear();
    r.extra.clear();
    r.cursor = lights("red");
    r.look();
    check(bar.drawn && bar.at.top >= need("hello").at.bottom, "a broken session's one red cell");
    r.cursor = lights("none");
    r.look();
    check(!bar.drawn, "nothing for no state");
}

void a_goal_stands_over_the_conversation() {
    Rig r;
    r.hide = false;
    r.add(Kind::Ai, "hello");
    r.cursor = lights("grey");
    r.look();
    const float before = need("hello").at.top;
    r.extra = R"(,"goal":"Keep the build green")";
    r.look();
    const auto text = need("Keep the build green");
    check(goal.drawn && is(text.ink, "#ffffff") && text.weight == 700, "bold, in goal_ink");
    check(near((goal.at.left + goal.at.right) / 2, 500, 1.0f), "centred over the conversation");
    check(near(goal.at.right - goal.at.left, text.at.right - text.at.left + 24, 1.0f), "its outline hugs the text");
    check(near(need("hello").at.top, before), "it takes no room");
    const float top = goal.at.top;
    for (int i = 0; i < 60; ++i) r.add(Kind::Person, "entry " + std::to_string(i));
    r.frames(10);
    check(near(goal.at.top, top, 1.0f), "it stands where it did over a conversation taller than its page: " +
                                            std::to_string(top) + " then " + std::to_string(goal.at.top));
    // It takes no pointer: a wheel turned over it scrolls the conversation under it.
    const auto turned = [&](float x, float y, float dy) {
        core::interface::Input wheel;
        wheel.kind = core::interface::InputKind::scroll;
        wheel.x = x;
        wheel.y = y;
        wheel.dy = dy;
        const float was = need("entry 57").at.top;
        if (!r.window.offer(wheel)) r.window.push(wheel);
        r.frames(60);
        return need("entry 57").at.top - was;
    };
    const float middle = (goal.at.top + goal.at.bottom) / 2, beside = turned(200, 400, 60), over = turned(500, middle, 60),
                edge = turned(goal.at.left + 6, middle, 60);
    check(beside > 30 && near(over, beside, 1.0f) && near(edge, beside, 1.0f),
          "a wheel over the goal scrolls the conversation as one beside it: " + std::to_string(beside) + ", on its words " +
              std::to_string(over) + ", on its edge " + std::to_string(edge));
    // Its light moves while the AI rests, and stands still where the settings hold it.
    // Prax's compositor asks for a frame until its last tree has been drawn.
    const auto asks = [&] {
        Pixels pixels;
        std::string error;
        r.frames(120);
        check(r.window.render(pixels, error), "drawn: " + error);
        return r.window.wants_frame(r.time);
    };
    check(asks(), "the outline breathes");
    r.set_layer(R"({"transcript_style":{"idle_animations":false}})");
    check(!asks(), "and asks for no frame when nothing may move");
    // As bold as ui_style says, whatever a card's strong words are.
    r.set_layer(R"({"ui_style":{"bold_weight":500},"message_card":{"email_weight":400}})");
    check(need("Keep the build green").weight == 500, "its weight is ui_style.bold_weight");
    r.set_layer("{}");
    // Longer than a third of the area is high: its last line ends with the mark.
    std::string words = "read";
    for (int i = 0; i < 200; ++i) words += " and then read";
    r.extra = ",\"goal\":\"" + words + "\"";
    r.look();
    check(shows("\xE2\x80\xA6") && goal.at.bottom - goal.at.top <= 780.0f / 3, "a long one is cut");
    check(goal.at.right - goal.at.left <= 980.0f / 3 + 1, "and wraps in a third of the width");
    // A word of the settings' and a layout, live; and one the engine refuses.
    r.extra = R"(,"goal":"Go")";
    r.set_layer(R"({"transcript_style":{"goal_ink":"#336699","goal_padding":40}})");
    check(is(need("Go").ink, "#336699"), "a colour");
    check(near(goal.at.bottom - goal.at.top, need("Go").at.bottom - need("Go").at.top + 88, 1.0f), "a layout");
    r.set_layer(R"({"transcript_style":{"goal_max_width_fraction":7}})");
    check(!r.refused.empty(), "a share past the whole is refused");
    r.layer = "{}";
    r.extra.clear();
    r.look();
    check(!goal.drawn, "no goal, no outline");
}

// A PNG of w by h pixels, one colour, its data stored and not deflated.
std::shared_ptr<const std::string> png(std::uint32_t w, std::uint32_t h) {
    const auto be = [](std::uint32_t v) {
        return std::string{static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)};
    };
    const auto chunk = [&](const std::string& type, const std::string& data) {
        std::uint32_t crc = 0xffffffffu;
        for (const unsigned char c : type + data) {
            crc ^= c;
            for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
        return be(static_cast<std::uint32_t>(data.size())) + type + data + be(crc ^ 0xffffffffu);
    };
    std::string rows;
    for (std::uint32_t y = 0; y < h; ++y) rows += std::string(1, '\0') + std::string(w, static_cast<char>(0xc0));
    std::string z = "\x78\x01";
    for (std::size_t at = 0; at < rows.size(); at += 65535) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(65535, rows.size() - at));
        z += static_cast<char>(at + n >= rows.size() ? 1 : 0);
        for (const std::uint32_t v : {n, ~n}) z += {static_cast<char>(v), static_cast<char>(v >> 8)};
        z += rows.substr(at, n);
    }
    std::uint32_t a = 1, b = 0;
    for (const unsigned char c : rows) b = (b + (a = (a + c) % 65521)) % 65521;
    z += be((b << 16) | a);
    return std::make_shared<const std::string>("\x89PNG\r\n\x1a\n" + chunk("IHDR", be(w) + be(h) + std::string("\x08\0\0\0\0", 5)) +
                                               chunk("IDAT", z) + chunk("IEND", ""));
}

void sent_pictures_stand_above_their_message() {
    Rig r;
    r.hide = false;
    const std::string marker = "[plot.png (9 bytes) #1]", path = "incoming/abc/plot.png";
    r.facts.pictures.keep(7, marker, png(300, 200), 300, 200);
    const auto until_drawn = [&] {
        for (int i = 0; i < 200 && !sent.drawn; ++i) {
            r.frames(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));   // the decode is on a thread of its own
        }
        r.frames(3);
    };
    // On its way: the image above the words, and its line is not in them.
    r.under = R"({"kind":"bubble","key":"sending.0","session":"7","look":{"side":"end","fill":"#333333","image_gap":28,)"
              R"("max_width_percent":50,"text":{"image":{"max_height":480,"radius":25,"corner_share":0.25}}},"text":")" + marker + R"(\nwhat is this?"})";
    r.look();
    until_drawn();
    check(sent.drawn && near(sent.at.right - sent.at.left, 300) && near(sent.at.bottom - sent.at.top, 200), "at its own size");
    check(find("what is this?") != nullptr && !shows("plot.png"), "its line is taken out of the words");
    const float above = need("what is this?").bubble.top - sent.at.bottom;
    check(near(above, 28), "one spacing above them: " + std::to_string(above));
    const PrRect on_its_way = sent.at;
    // An entry now: named by its path, and it stands where it did.
    r.facts.pictures.keep(7, path, png(300, 200), 300, 200);
    r.facts.pictures.label(7, path + "\nwhat is this?", marker + "\nwhat is this?");
    r.under.clear();
    r.add(Kind::Person, path + "\nwhat is this?");
    r.look();
    until_drawn();
    check(sent.drawn && near(sent.at.right - sent.at.left, 300) && !shows("plot.png"), "the entry shows it too");
    check(near(sent.at.bottom - sent.at.top, on_its_way.bottom - on_its_way.top), "at the same size");
    // A large one is no wider than a message; an image alone has no bubble.
    r.facts.pictures.keep(7, "incoming/big.png", png(2000, 500), 2000, 500);
    r.facts.sessions[7].clear();
    r.add(Kind::Person, "incoming/big.png");
    sent = {};
    r.look();
    until_drawn();
    check(sent.drawn && sent.at.right - sent.at.left < 500 && sent.at.right <= kRight + 30, "no wider than a message at its widest");
    check(drawn.empty(), "an image alone has no words");
    // One this window no longer holds is named as it was sent; one it never held, by its path.
    r.facts.sessions[7].clear();
    r.facts.pictures = {};
    r.facts.pictures.label(7, path, marker);
    r.add(Kind::Person, path);
    r.add(Kind::Person, "incoming/other.png");
    r.look();
    check(shows("[plot.png (9 bytes) #1]") && shows("incoming/other.png"), "a picture not held is named");
}

void a_message_just_sent_lights_up() {
    Rig r;
    r.hide = false;
    const auto sending = [&](const std::string& texts) { r.prompt = "{\"sending\":[" + texts + "]}"; };
    r.layer = R"({"transcript_style":{"person_flash_peak":2,"person_flash_seconds":0.5}})";
    r.add(Kind::Person, "before");
    sending("\"old\"");
    r.look();
    r.frames(120);
    Pixels pixels;
    std::string error;
    check(r.window.render(pixels, error) && !r.window.wants_frame(r.time), "what was on its way as the session came to show is old");
    sending("\"old\",\"now\"");
    r.look();
    check(r.window.wants_frame(r.time), "a message just sent has a light that fades");
    // It is an entry at once: brighter than the one before it, on a display that can, and less so with time.
    r.window.set_display(4, 4);
    r.add(Kind::Person, "now");
    r.frames(1);
    const float bright = need("now").ink.r, plain = need("before").ink.r;
    check(bright > plain * 1.05f, "its words are lit: " + std::to_string(bright) + " beside " + std::to_string(plain));
    r.frames(12);
    check(need("now").ink.r < bright && need("now").ink.r > plain, "and fade: " + std::to_string(need("now").ink.r));
    r.frames(60);
    check(near(need("now").ink.r, plain, 0.001f), "to the ink of every other");
    r.window.set_display(1, 1);
    r.frames(60);
    check(r.window.render(pixels, error) && !r.window.wants_frame(r.time), "and is over in its time");
    r.set_layer("{}");
    sending("\"old\",\"now\",\"next\"");
    r.look();
    r.frames(120);
    check(r.window.render(pixels, error) && !r.window.wants_frame(r.time), "as shipped, it has none");
}

// v1's own case (sentBalanceMeasuresOnce) and the reply's: what is drawn again is not set again.
void a_still_frame_sets_no_text() {
    Rig r;
    r.hide = false;
    std::string words;
    for (int i = 0; i < 4; ++i) words += "alpha bravo charlie delta ";
    for (int i = 0; i < 6; ++i) {
        r.add(Kind::Person, words + std::to_string(i));
        r.add(Kind::Ai, "First " + words + "\n\n- one\n- two\n\n| a | b |\n|---|---|\n| 1 | " + words + " |").sealed = true;
    }
    r.cursor = R"({"session":"7","look":"pulse","agents":90,"nudges":0,"others":[]})";
    r.extra = R"(,"goal":"Keep the build green")";
    r.look();
    r.frames(30);
    const auto settled = r.window.shapings();
    check(settled > 0, "text is set and measured");
    r.extra.clear();
    r.cursor.clear();
    r.look();
    r.frames(30);
    const auto still = r.window.shapings();
    r.frames(60);
    check(r.window.shapings() == still, "sixty still frames set none: " + std::to_string(r.window.shapings() - still));
    // A reply that grows sets what grew, however much stands above it: a word on a short paragraph costs the same at the
    // end of a long reply as at the end of a short one.
    const auto cost = [&](int paragraphs) {
        Rig g;
        g.hide = false;
        std::string text;
        for (int i = 0; i < paragraphs; ++i) text += words + std::to_string(i) + "\n\n";
        auto& entry = g.add(Kind::Ai, text + "The end");
        entry.sealed = false;
        g.facts.open_turn = 1;
        g.look();
        g.frames(30);
        const auto before = g.window.shapings();
        for (int i = 0; i < 20; ++i) {
            g.facts.sessions[7].back().text += " word";
            ++g.facts.revision;
            g.frames(2);
        }
        return g.window.shapings() - before;
    };
    const auto few = cost(2), many = cost(40);
    check(few >= 20, "each word is set: " + std::to_string(few));
    check(many <= few + 20, "twenty words more cost " + std::to_string(many) + " settings under forty paragraphs, " +
                                std::to_string(few) + " under two");
}

void a_long_conversation_costs_what_is_in_sight() {
    Rig r;
    for (int i = 0; i < 40; ++i) r.add(i % 2 != 0 ? Kind::Ai : Kind::Person, "entry " + std::to_string(i));
    r.look();
    r.frames(10);
    const std::size_t few = nodes;
    for (int i = 40; i < 10000; ++i) r.add(i % 2 != 0 ? Kind::Ai : Kind::Person, "entry " + std::to_string(i));
    r.frames(10);
    check(shows("entry 9999") && !shows("entry 5000"), "at its end, only the newest are laid out");
    check(nodes <= few + 4, "10,000 entries lay out as many nodes as 40: " + std::to_string(nodes) + " and " + std::to_string(few));
}

// v1.0.80 src/chat_selection.cpp: a finger drag is for scrolling. Within link_slop (3 px) a finger lift
// opens the pressed link, while a mouse lift that selects even one character does not.
struct Gesture {
    bool selected = false;
    int opened = 0;
};

Gesture drag(bool touch, bool link, bool move) {
    Rig r;
    r.add(Kind::Ai, link ? "[alpha](https://example.invalid/)" : "alpha");
    if (!link) r.add(Kind::Person, "bravo");
    r.look();
    const auto first = need("alpha").at;
    const auto last = link ? first : need("bravo").at;
    Gesture result;
    check(transcript_element && drawn_frame, "a transcript and its frame");
    if (!transcript_element || !drawn_frame) return result;

    if (!find("alpha") || (!link && !find("bravo"))) return result;
    PrVec2 from{first.left + 1, (first.top + first.bottom) / 2};
    PrVec2 to{last.left + 24, (last.top + last.bottom) / 2};
    if (link) {
        // Straddle a caret boundary without assuming a font width.
        const auto hit = [&](float x) {
            PrLayoutTextPosition pos{};
            auto& f = *drawn_frame;
            const auto parent = prLayoutNodeParent(f.tree, f.topmost({x, from.y}));
            prLayoutTextPositionFromPoint(f.tree, parent, {prLayoutUnitFromPx(x), prLayoutUnitFromPx(from.y)}, &pos);
            return pos.offset;
        };
        const auto start = hit(from.x);
        while (from.x + 3 < first.right && hit(from.x + 3) == start) ++from.x;
        check(from.x + 3 < first.right, "a caret boundary on the link");
        if (from.x + 3 >= first.right) return result;
        to = {from.x + 3, from.y};
    }
    r.window.take_events();
    PrAppEvent e{};
    e.pointer.type = static_cast<PrAppPointerType>(touch ? PrAppPointerType_Touch : PrAppPointerType_Mouse);
    e.pointer.primary = true;
    const auto send = [&](PrAppEventKind kind, PrVec2 point) {
        e.kind = kind;
        e.pointer.clicks = kind == PrAppEventKind_PointerDown ? 1u : 0u;
        e.pointer.position = point;
        check(transcript_element->event(*drawn_frame, e), "gesture reaches the transcript");
        for (const auto& event : r.window.take_events()) {
            if (event == R"({"kind":"transcript_selection","selected":true})") result.selected = true;
            if (event == R"({"kind":"link","url":"https://example.invalid/"})") ++result.opened;
        }
    };
    send(PrAppEventKind_PointerDown, from);
    if (move) send(PrAppEventKind_PointerMove, to);
    send(PrAppEventKind_PointerUp, to);
    return result;
}

void cross_message_drag() {
    check(drag(false, false, true).selected, "a mouse drag across messages selects");
    check(!drag(true, false, true).selected, "a finger drag across messages never selects");
}

// A usage card that gets its new figures leaves what the person selected in other entries, in its place or not as long.
void a_selection_outlives_a_card_written_again() {
    Rig r;
    r.add(Kind::CommandNotice, "**Usage**\nWeekly 9% used");
    r.add(Kind::Ai, "alpha");
    r.add(Kind::Person, "bravo");
    r.look();
    const auto first = need("alpha").at, last = need("bravo").at;
    PrAppEvent e{};
    e.pointer.type = static_cast<PrAppPointerType>(PrAppPointerType_Mouse);
    e.pointer.primary = true;
    e.pointer.clicks = 1;
    const auto send = [&](PrAppEventKind kind, PrVec2 point) {
        e.kind = kind;
        e.pointer.position = point;
        check(transcript_element->event(*drawn_frame, e), "the drag reaches the transcript");
        e.pointer.clicks = 0;
    };
    send(PrAppEventKind_PointerDown, {first.left + 1, (first.top + first.bottom) / 2});
    send(PrAppEventKind_PointerMove, {last.left + 24, (last.top + last.bottom) / 2});
    send(PrAppEventKind_PointerUp, {last.left + 24, (last.top + last.bottom) / 2});
    r.frames();
    r.window.take_events();
    const auto dropped = [&] {
        r.frames();
        for (const auto& event : r.window.take_events()) {
            if (event == R"({"kind":"transcript_selection","selected":false})") return true;
        }
        return false;
    };
    for (const char* now : {"**Usage**\nWeekly 10% used", "**Usage**\nWeekly 75% used", "**Usage**\nWeekly 75% used\nFable 5% used"}) {
        r.facts.sessions[7][0].text = now;
        ++r.facts.revision;
        check(!dropped(), std::string("the selection stays: ") + now);
        check(shows(std::string(now).substr(std::string(now).find("Weekly") + 7, 3)), std::string("the card says it: ") + now);
    }
    r.facts.sessions[7].erase(r.facts.sessions[7].begin());
    ++r.facts.revision;
    check(dropped(), "an entry that goes takes it along");
}

// What a drag from one point to another copies.
std::string dragged(Rig& r, PrVec2 from, PrVec2 to) {
    PrAppEvent e{};
    e.pointer.type = static_cast<PrAppPointerType>(PrAppPointerType_Mouse);
    e.pointer.primary = true;
    for (const auto& [kind, point] : {std::pair{PrAppEventKind_PointerDown, from}, {PrAppEventKind_PointerMove, to}, {PrAppEventKind_PointerUp, to}}) {
        e.kind = kind;
        e.pointer.clicks = kind == PrAppEventKind_PointerDown ? 1u : 0u;
        e.pointer.position = point;
        check(transcript_element->event(*drawn_frame, e), "the drag reaches the transcript");
    }
    r.asked = R"({"serial":1,"session":"7","what":"copy_selection"})";
    r.look();
    return r.edits.copied;
}
const Drawn& need_with(const std::string& part) {
    static const Drawn kNone;
    const auto at = std::find_if(drawn.begin(), drawn.end(), [&](const Drawn& d) { return d.text.find(part) != std::string::npos; });
    check(at != drawn.end(), "drawn: " + part);
    return at != drawn.end() ? *at : kNone;
}

// A long reply is laid out in pieces: a copy across a cut is what the reply says there.
void a_copy_across_pieces_is_the_text() {
    const auto across = [](const std::string& text, const std::string& last, const std::string& cut) {
        Rig r;
        r.add(Kind::Ai, text);
        r.look();
        r.frames(30);
        const auto end = need_with(last).at;
        const std::string copied = dragged(r, {end.left + 1, end.top - 60}, {end.right - 1, end.bottom - 3});
        check(copied.size() > 60, "it goes across the cut");
        check(copied.find(cut) != std::string::npos && text.find(copied) != std::string::npos,
              "copied: [" + copied.substr(0, 600) + "]");
    };
    // 10 bytes a line, 205 lines a piece: the last has 10 of them.
    // The prose, under a line of its own (a reply of one plain run is not cut), is cut after 228 words: the last has 30.
    std::string code, prose = "Words:\n\n";
    for (int i = 1000; i < 1625; ++i) code += "line " + std::to_string(i) + "\n";
    across("```\n" + code + "```", "line 1624", "line 1614\nline 1615");
    for (int i = 1000; i < 1714; ++i) prose += (i != 1000 ? " word" : "word") + std::to_string(i);
    across(prose, "word1713", "word1683 word1684");
}

// The part of a long table has rows nobody sees, which size its columns as the whole table's are.
void a_copy_of_a_table_is_its_rows() {
    Rig r;
    // 48 bytes a row: the last piece begins with row 1126.
    std::string text = "| name | what |\n|---|---|\n| the widest name of them all | short |\n";
    for (int i = 1002; i < 1129; ++i) text += "| row " + std::to_string(i) + " | " + std::string(40, 'x') + " |\n";
    r.add(Kind::Ai, text);
    r.look();
    r.frames(30);
    const auto start = need("row 1124").at, end = need("row 1128").at;
    const std::string copied = dragged(r, {start.left + 1, start.top + 3}, {end.right - 1, end.bottom - 3});
    check(copied.find("row 1125") != std::string::npos && copied.find("row 1128") != std::string::npos &&
              copied.find("widest") == std::string::npos,
          "copied: [" + copied + "]");
}

void short_link_drag() {
    const auto mouse = drag(false, true, false);  // the first changed position arrives with the lift
    check(mouse.selected, "the mouse release selects a character");
    check(mouse.opened == 0, "a mouse selection made on release does not open the link");
    const auto finger = drag(true, true, true);
    check(!finger.selected, "moving a finger within link slop never selects");
    check(finger.opened == 1, "lifting a finger within link slop opens the link once");
}

void run(void (*test)(), const char* name) {
    const int before = failures;
    test();
    if (failures != before) dump(name);
}

}  // namespace

}  // namespace nexus::app::window_prax

int main() {
    using namespace nexus::app::window_prax;
    run(cross_message_drag, "cross_message_drag");
    run(a_selection_outlives_a_card_written_again, "a_selection_outlives_a_card_written_again");
    run(a_copy_across_pieces_is_the_text, "a_copy_across_pieces_is_the_text");
    run(a_copy_of_a_table_is_its_rows, "a_copy_of_a_table_is_its_rows");
    run(short_link_drag, "short_link_drag");
    run(each_kind_has_its_bubble, "each_kind_has_its_bubble");
    run(the_shipped_looks_are_v1s, "the_shipped_looks_are_v1s");
    run(a_switch_and_a_compaction_are_blue, "a_switch_and_a_compaction_are_blue");
    run(compacting_is_one_bubble, "compacting_is_one_bubble");
    run(out_of_credits_and_the_foot, "out_of_credits_and_the_foot");
    run(hide_mode_hides_chatter, "hide_mode_hides_chatter");
    run(hide_mode_keeps_the_place, "hide_mode_keeps_the_place");
    run(entries_that_come_between_move_nothing, "entries_that_come_between_move_nothing");
    run(hide_mode_keeps_the_text_of_a_long_reply, "hide_mode_keeps_the_text_of_a_long_reply");
    run(a_glide_over_guesses_goes_all_the_way, "a_glide_over_guesses_goes_all_the_way");
    run(what_was_cut_and_not_copied_stands_under_the_entries, "what_was_cut_and_not_copied_stands_under_the_entries");
    run(a_quoted_code_block_keeps_its_tabs, "a_quoted_code_block_keeps_its_tabs");
    run(history_as_a_scroll_leaves_the_end_moves_nothing, "history_as_a_scroll_leaves_the_end_moves_nothing");
    run(tool_lines, "tool_lines");
    run(details_open_and_close, "details_open_and_close");
    run(data_cards, "data_cards");
    run(a_sent_message_is_balanced, "a_sent_message_is_balanced");
    run(a_growing_reply_joins_what_it_goes_on_from, "a_growing_reply_joins_what_it_goes_on_from");
    run(each_session_keeps_its_place, "each_session_keeps_its_place");
    run(a_live_edit_is_on_the_next_frame, "a_live_edit_is_on_the_next_frame");
    run(the_lights_stand_on_the_last_line, "the_lights_stand_on_the_last_line");
    run(a_goal_stands_over_the_conversation, "a_goal_stands_over_the_conversation");
    run(sent_pictures_stand_above_their_message, "sent_pictures_stand_above_their_message");
    run(a_message_just_sent_lights_up, "a_message_just_sent_lights_up");
    run(a_still_frame_sets_no_text, "a_still_frame_sets_no_text");
    run(a_long_conversation_costs_what_is_in_sight, "a_long_conversation_costs_what_is_in_sight");
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "transcript: all passed\n";
    return 0;
}
