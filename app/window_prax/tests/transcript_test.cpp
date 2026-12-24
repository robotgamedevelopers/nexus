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
std::vector<PrRect> pictures;   // the images drawn, top to bottom
Box bar, goal;           // the state's lights, and the outline round the goal

class Probe final : public Element {
public:
    bool read(Reader&, const JsonValue&, const std::string&) override { return true; }
    void commit() override {}
    void declare(Frame&, PrLayoutNode) override {}
    void laid_out(Frame& f) override {
        drawn.clear();
        pictures.clear();
        nodes = 0;
        walk(f, prLayoutTreeRoot(f.tree));
        for (const auto& [name, out] : {std::pair{"scanner", &bar}, {"active-goal", &goal}}) {
            const auto node = f.find(name);
            *out = node == kPrLayoutNodeNone ? Box{} : Box{true, f.bounds(node)};
        }
    }

private:
    static void walk(Frame& f, PrLayoutNode node) {
        ++nodes;
        if (prLayoutNodeKind(f.tree, node) == PrLayoutNodeKind_Replaced &&
            prLayoutNodeContent(f.tree, node).kind == PrLayoutContentKind_Image) {
            pictures.push_back(f.bounds(node));
        }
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
    if (kind == "transcript") return make_transcript;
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
    std::map<std::string, engine::SentPictureHeld, std::less<>> sent;   // session 7's
    std::map<std::string, std::string> words;
    engine::SentPictureHeld sent_picture(std::uint64_t id, std::string_view line) const override {
        const auto found = sent.find(line);
        return id == 7 && found != sent.end() ? found->second : engine::SentPictureHeld{};
    }
    std::string sent_words(std::uint64_t, const std::string& text) const override {
        const auto found = words.find(text);
        return found == words.end() ? text : found->second;
    }
    std::optional<engine::TranscriptFacts> transcript(std::uint64_t id) const override {
        const auto found = sessions.find(id);
        if (found == sessions.end()) return std::nullopt;
        return engine::TranscriptFacts{revision, open_turn, &found->second};
    }
};

struct Rig {
    starlark::CapabilityHost capabilities;
    starlark::StarlarkHost game{capabilities};
    PraxWindow window{1.0f};
    Facts facts;
    std::string session = "7", extra, layer = "{}";
    std::string cursor;    // the state's lights; none for no such section
    std::string under;     // the nodes of what the person said that is no entry yet
    bool hide = true;
    double time = 1000.0;
    float width = 1000, height = 780;
    std::string refused;   // why the last tree was

    Rig() {
        std::string error;
        const auto loaded = game.load_game_tree(NEXUS_REPO_ROOT);
        check(loaded.ok, "the scripts load: " + loaded.error);
        window.set_facts(&facts);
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
                                  (cursor.empty() ? "" : ",\"cursor\":" + cursor) + "}";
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

// v1.0.80's sentPictures (src/view.cpp :3673): the images above the message, one under the other on its edge, their lines
// out of its words, and what is no image a line still.
void the_images_sent_stand_above_the_message() {
    static const std::string pixel("\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\0\1\0\0\0\1\b\2\0\0\0\x90wS\xde\0\0\0\fIDAT\b\xd7"
                                   "c\xf8\xcf\xc0\0\0\3\1\1\0\x18\xdd\x8d\xb0\0\0\0\0IEND\xae\x42`\x82", 69);
    Rig r;
    const auto loaded = [&](std::size_t most) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (pictures.size() < most && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            r.frames(1);
        }
        r.frames();
        check(pictures.size() == most, std::to_string(pictures.size()) + " images, not " + std::to_string(most));
        return pictures.size() == most;
    };
    r.facts.sent["incoming/1/A.png"] = {std::make_shared<const std::string>(pixel), 300, 100};
    r.facts.sent["incoming/3/B.png"] = {std::make_shared<const std::string>(pixel), 120, 60};
    const std::string text = "incoming/1/A.png\nincoming/2/notes.txt\nincoming/3/B.png\nCompare these.";
    r.facts.words[text] = "[A.png (69 bytes) #1]\n[notes.txt (12 bytes) #2]\n[B.png (69 bytes) #3]\nCompare these.";
    r.add(Kind::Person, text);
    r.look();
    if (!loaded(2)) return;
    const auto edge = need("[notes.txt (12 bytes) #2]\nCompare these.").bubble;
    check(shows("Compare these.") && !shows("A.png") && !shows("B.png") && !shows("incoming/"), "the images' lines are not words");
    check(near(pictures[0].right, kRight) && near(pictures[1].right, kRight) && near(edge.right, kRight), "on the message's edge");
    check(near(pictures[0].right - pictures[0].left, 300) && near(pictures[1].right - pictures[1].left, 120), "at their own sizes");
    const float gap = pictures[1].top - pictures[0].bottom;
    check(gap > 4 && near(edge.top - pictures[1].bottom, gap), "one room apart, and from the bubble");

    // Images alone have no bubble; the wider is held to half the column, as a message is.
    r.facts.sent["incoming/4/wide.png"] = {std::make_shared<const std::string>(pixel), 4000, 400};
    r.add(Kind::Person, "incoming/4/wide.png");
    r.look();
    if (!loaded(3)) return;
    check(!shows("wide.png"), "no words for an image alone");
    check(near((pictures[2].right - pictures[2].left) / (pictures[2].bottom - pictures[2].top), 10, 0.1f) &&
              pictures[2].right - pictures[2].left < 480 && near(pictures[2].right, kRight),
          "as wide as a message may be, its shape kept");

    // Let go by the window, a picture's bytes go too.
    std::weak_ptr<const std::string> wide = r.facts.sent["incoming/4/wide.png"].bytes;
    r.facts.sent["incoming/4/wide.png"].bytes = std::make_shared<const std::string>(pixel);
    check(!wide.expired(), "what is drawn holds its bytes");
    r.facts.sent.erase("incoming/4/wide.png");
    r.look();
    check(wide.expired() && shows("incoming/4/wide.png"), "and lets them go");
    // One that did not decode, and one the window does not hold: their lines stay.
    r.facts.sent["incoming/5/bad.png"] = {std::make_shared<const std::string>("not an image"), 10, 10};
    r.add(Kind::Person, "incoming/5/bad.png\nincoming/6/gone.png\nand these?");
    r.look();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!shows("incoming/5/bad.png") && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        r.frames(1);
    }
    check(shows("incoming/5/bad.png") && shows("incoming/6/gone.png"), "a line without its picture stays words");

    // A message on its way there has its images too.
    r.facts.sent["[C.png (69 bytes) #4]"] = {std::make_shared<const std::string>(pixel), 50, 40};
    const auto look = r.game.call("scripts/views/window_transcript.star", "entry_look", R"(["person"])");
    r.under = R"({"kind":"bubble","key":"sending.0","session":"7","text":"[C.png (69 bytes) #4]\nSent now","look":)" +
              look.result_json + "}";
    check(look.ok, "the look: " + look.error);
    r.look();
    check(r.refused.empty(), "a bubble with a session: " + r.refused);
    if (loaded(3)) {
        check(shows("Sent now") && !shows("C.png"), "a message on its way has its image");
    }
}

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

void run(void (*test)(), const char* name) {
    const int before = failures;
    test();
    if (failures != before) dump(name);
}

}  // namespace

}  // namespace nexus::app::window_prax

int main() {
    using namespace nexus::app::window_prax;
    run(each_kind_has_its_bubble, "each_kind_has_its_bubble");
    run(the_shipped_looks_are_v1s, "the_shipped_looks_are_v1s");
    run(a_switch_and_a_compaction_are_blue, "a_switch_and_a_compaction_are_blue");
    run(compacting_is_one_bubble, "compacting_is_one_bubble");
    run(out_of_credits_and_the_foot, "out_of_credits_and_the_foot");
    run(hide_mode_hides_chatter, "hide_mode_hides_chatter");
    run(hide_mode_keeps_the_place, "hide_mode_keeps_the_place");
    run(entries_that_come_between_move_nothing, "entries_that_come_between_move_nothing");
    run(a_quoted_code_block_keeps_its_tabs, "a_quoted_code_block_keeps_its_tabs");
    run(history_as_a_scroll_leaves_the_end_moves_nothing, "history_as_a_scroll_leaves_the_end_moves_nothing");
    run(tool_lines, "tool_lines");
    run(details_open_and_close, "details_open_and_close");
    run(data_cards, "data_cards");
    run(a_sent_message_is_balanced, "a_sent_message_is_balanced");
    run(the_images_sent_stand_above_the_message, "the_images_sent_stand_above_the_message");
    run(a_growing_reply_joins_what_it_goes_on_from, "a_growing_reply_joins_what_it_goes_on_from");
    run(each_session_keeps_its_place, "each_session_keeps_its_place");
    run(a_live_edit_is_on_the_next_frame, "a_live_edit_is_on_the_next_frame");
    run(the_lights_stand_on_the_last_line, "the_lights_stand_on_the_last_line");
    run(a_goal_stands_over_the_conversation, "a_goal_stands_over_the_conversation");
    run(a_long_conversation_costs_what_is_in_sight, "a_long_conversation_costs_what_is_in_sight");
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "transcript: all passed\n";
    return 0;
}
