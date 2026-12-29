// The transcript's moving part (elements/transcript_motion.*) and the find bar (scripts/views/window_find.star), in the
// real Prax window over a made-up column: each entry one label, a "\f" in an entry's text cutting it into pieces, an
// entry that `continues` joined to the one before it, and "image:<path>" a picture's box. The cases are v1.0.80's
// (tests/window/test_input.cpp draftAndScrollStayWithTheirAI, findInTranscript, outputParagraphSelection,
// aDoubleClickQuotesEveryKindOfBlock, imageDoubleClickQuotesTheImage, selectionAcrossTheImageCopiesEveryFlavour,
// appendsFollowAtTheBottomAndHoldAViewScrolledUp), and that nothing takes the person's scrolling from them.
//
// Unit test: no clock, no socket, no network, no files but the game's scripts, read.
#include "elements/box.h"
#include "elements/clip_pixels.h"
#include "elements/controls.h"
#include "elements/element.h"
#include "elements/label.h"
#include "elements/text_field.h"
#include "elements/transcript_motion.h"
#include "prax_window.h"
#include "session_cursor.h"
#include "starlark.h"

#include "core/interface/interface.h"

#include "pr/kit_box.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::window_prax {

namespace {

int failures = 0;
void check(bool passed, const std::string& what) {
    if (passed) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

std::uint32_t press_clicks = 1;   // what the platform says of a press

// ---- The column ----

class TestTranscript final : public Element, public TranscriptColumn {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        std::string id;
        if (!r.text(node, "session", id, where)) return false;
        next_session_ = std::stoull(id);
        return motion_->read(r, Reader::field(node, "motion"), where + ".motion");
    }
    void commit() override {
        session_ = next_session_;
        motion_->commit();
    }
    void declare(Frame& f, PrLayoutNode parent) override {
        f_ = &f;
        motion_->take_up(f);
        entries_ = f.facts().transcript(session_)->entries;
        heights();
        group();
        // Entries that came before the ones there were: the view stands on the same one, as the transcript has it.
        const std::uint64_t first = entries_->empty() ? 0 : entries_->front().entry_seq;
        if (first_ > first && anchor_ && motion_->scrolled(session_)) {
            motion_->stand(session_, *anchor_ + static_cast<float>(first_ - first) * heights_.at(0));
        }
        first_ = first;
        PrKitBoxStyle style{};
        style.overflow = PrKitOverflow_ScrollY;
        style.place.flex = PrKitFlex_Fill;
        style.place.minHeight = prKitPx(0);
        const PrLayoutNode scroller = prKitBox(f.kit, parent, PrKitBox{.key = key_of("scroller"), .disabled = false}, style);
        f.remember("scroller", scroller);
        (void)motion_->place(f, *this, scroller, 300.0f);
        const PrLayoutNode column = prKitBox(f.kit, scroller, PrKitBox{.key = key_of("column"), .disabled = false}, PrKitBoxStyle{});
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const std::string name = "item-" + std::to_string(i);
            const std::string& text = items_[i].text;
            if (text.rfind("image:", 0) == 0) {
                PrKitBoxStyle box{};
                box.place.width = box.place.height = prKitPx(60);
                items_[i].node = prKitBox(f.kit, column, PrKitBox{.key = key_of(name), .disabled = false}, box);
                motion_->image(items_[i].node, ReplyImageDrawn{text.substr(6), "a chart",
                    std::make_shared<const std::string>(std::string("\x89PNG\r\n\x1a\n", 8) + "bytes"), 60, 60});
            } else {
                PrKitTextStyle look{};
                look.wrap = PrKitWrap_Wrap;
                items_[i].node =
                    prKitLabel(f.kit, column, PrKitLabel{.key = key_of(name), .text = view_of(text)}, look);
                motion_->paragraph(items_[i].node, TextBlock{items_[i].place.entry, items_[i].place.piece});
            }
            f.remember(name, items_[i].node, text);
        }
        motion_->declared(f, *this);
    }
    void laid_out(Frame& f) override {
        motion_->laid_out(f, *this);
        anchor_ = motion_->laid_at();
    }
    bool event(Frame& f, const PrAppEvent& e) override {
        return motion_->event(f, *this, e);
    }
    bool wants_frame(double now) const override { return motion_->wants_frame(now); }

    std::size_t item_count() const override { return items_.size(); }
    float height_of(std::size_t i) const override { return i < heights_.size() ? heights_[i] : 20.0f; }
    PrLayoutNode node_of(std::size_t i) const override { return items_[i].node; }
    std::string text_of(std::size_t i) const override { return items_[i].text; }
    float inset() const override { return 0; }
    ItemPlace place_of(std::size_t i) const override { return items_[i].place; }
    std::uint64_t session() const override { return session_; }
    std::uint64_t generation() const override { return 1; }
    std::uint64_t places() const override { return 1; }
    std::size_t entry_count() const override { return entries_->size(); }
    const sync::SyncedTranscriptEntry& entry(std::size_t i) const override { return (*entries_)[i]; }
    bool is_ai(std::size_t i) const override { return entry(i).kind == sync::SyncedTranscriptKind::Ai; }
    bool entry_shown(std::size_t) const override { return true; }
    std::vector<std::string> find_units(std::size_t i) const override { return {entry(i).text}; }
    std::vector<std::string> item_find_units(std::size_t i) const override { return {items_[i].text}; }
    std::string block_text(const TextBlock& b) const override { return "source of " + std::to_string(b.entry); }

private:
    struct Item {
        std::string text;
        ItemPlace place;
        PrLayoutNode node = kPrLayoutNodeNone;
    };
    void heights() {
        heights_.clear();
        for (const auto& item : items_) {
            const PrRect r = f_->bounds(item.node);
            heights_.push_back(r.bottom - r.top);
        }
    }
    void group() {
        items_.clear();
        for (std::size_t e = 0; e < entries_->size(); ++e) {
            const auto& from = (*entries_)[e];
            if (from.continues && !items_.empty()) {
                items_.back().text += from.text;
                ++items_.back().place.entries;
                continue;
            }
            const std::size_t first = items_.size();
            for (std::size_t at = 0; at != std::string::npos;) {
                const auto cut = from.text.find('\f', at);
                Item item;
                item.text = from.text.substr(at, cut == std::string::npos ? cut : cut - at);
                item.place.entry = e;
                item.place.piece = static_cast<std::uint32_t>(items_.size() - first);
                items_.push_back(std::move(item));
                at = cut == std::string::npos ? cut : cut + 1;
            }
            for (std::size_t i = first; i < items_.size(); ++i) {
                items_[i].place.pieces = static_cast<std::uint32_t>(items_.size() - first);
            }
        }
    }

    std::unique_ptr<TranscriptMotion> motion_ = make_transcript_motion();
    std::uint64_t session_ = 0, next_session_ = 0;
    const std::vector<sync::SyncedTranscriptEntry>* entries_ = nullptr;
    std::vector<Item> items_;
    std::vector<float> heights_;
    Frame* f_ = nullptr;
    std::uint64_t first_ = 0;
    std::optional<float> anchor_;
};

std::unique_ptr<Element> make_test_transcript() { return std::make_unique<TestTranscript>(); }

}  // namespace

// In place of elements/registry.cpp.
MakeElement find_element_kind(std::string_view kind) {
    if (kind == "panel") return make_panel;
    if (kind == "row") return make_row;
    if (kind == "label") return make_label;
    if (kind == "button") return make_button;
    if (kind == "text_field") return make_text_field;
    if (kind == "test_transcript") return make_test_transcript;
    return nullptr;
}

namespace {

// ---- The window ----

struct Facts final : engine::WindowFacts {
    std::map<std::uint64_t, std::vector<sync::SyncedTranscriptEntry>> sessions;
    std::optional<engine::TranscriptFacts> transcript(std::uint64_t id) const override {
        const auto found = sessions.find(id);
        if (found == sessions.end()) return std::nullopt;
        return engine::TranscriptFacts{1, 0, &found->second};
    }
    void add(std::uint64_t id, std::string text, bool continues = false) {
        sync::SyncedTranscriptEntry e;
        e.entry_seq = sessions[id].empty() ? 1000 : sessions[id].back().entry_seq + 1;
        e.text = std::move(text);
        e.continues = continues;
        sessions[id].push_back(std::move(e));
    }
};

// Older entries of a session, before the ones it has.
void history(Facts& facts, std::uint64_t session, int count) {
    auto& entries = facts.sessions[session];
    for (int i = 0; i < count; ++i) {
        sync::SyncedTranscriptEntry e;
        e.entry_seq = entries.front().entry_seq - 1;
        e.text = "older " + std::to_string(i);
        entries.insert(entries.begin(), std::move(e));
    }
}

struct Edits final : engine::WindowEdits {
    std::map<std::string, engine::WindowClip> clips;
    engine::WindowClip copied;
    bool refuse = false;
    bool copy_text(std::string_view text) override { return copy({std::string(text), {}, nullptr, {}, {}, {}, nullptr}); }
    bool copy(const engine::WindowClip& clip) override {
        if (!refuse) copied = clip;
        return !refuse;
    }
    bool hand_over(const std::string& id, engine::WindowClip clip) override {
        clips[id] = std::move(clip);
        return true;
    }
};

struct Rig {
    starlark::CapabilityHost capabilities;
    starlark::StarlarkHost game{capabilities};
    PraxWindow window{1.0f};
    Facts facts;
    Edits edits;
    std::uint64_t session = 1, serial = 0, focus = 0;
    std::string what, query, layer = "{}";
    bool find = false, transcript = true, selected = false, loading = false;
    double time = 1.0;
    std::vector<std::string> events;

    Rig() {
        std::string error;
        const auto loaded = game.load_game_tree(NEXUS_REPO_ROOT);
        check(loaded.ok, "the scripts load: " + loaded.error);
        const auto theme = game.call("scripts/views/window_tabs.star", "kit_theme", "[{}]");
        check(theme.ok && window.set_theme(theme.result_json, error), "the theme: " + theme.error + error);
        window.set_facts(&facts);
        window.set_edits(&edits);
    }

    std::string call(const char* fn, const std::string& state) {
        const auto out = game.call("scripts/views/window_find.star", fn, "[" + state + "," + layer + "]");
        check(out.ok, std::string(fn) + ": " + out.error);
        return out.ok ? out.result_json : "[]";
    }
    std::string modal;   // the card that is open, "" for none
    void tree() {
        const std::string state =
            "{\"window\":{\"platform\":\"linux\"},\"session\":{\"id\":\"1\"},\"modal\":{\"open\":\"" + modal + "\"},\"find\":{\"open\":" +
            std::string(find ? "true" : "false") + ",\"query\":\"" + query + "\",\"focus\":" + std::to_string(focus) +
            ",\"current\":0,\"total\":0,\"capped\":false,\"loading\":" + (loading ? "true" : "false") + "},\"transcript\":{\"serial\":" + std::to_string(serial) +
            ",\"session\":\"" + std::to_string(session) + "\",\"what\":\"" + what + "\",\"selected\":" + (selected ? "true" : "false") + "}}";
        std::string children = call("find_bar", state);
        children.pop_back();
        if (transcript) {
            children += std::string(children.size() > 1 ? "," : "") +
                        "{\"kind\":\"test_transcript\",\"key\":\"transcript\",\"session\":\"" + std::to_string(session) +
                        "\",\"motion\":" + call("motion", state) + "}";
        }
        std::string error;
        const auto root = game.call("scripts/views/window_tabs.star", "window_panel", "[" + children + "]]");
        check(root.ok && window.set_tree(root.result_json, error), "the tree: " + root.error + error);
    }
    void frame() {
        std::string error;
        time += 0.016;
        check(window.run(time, 400, 300, error), "a frame: " + error);
        for (auto& e : window.take_events()) events.push_back(std::move(e));
    }
    void ask(const std::string& request) {
        ++serial;
        what = request;
        tree();
        frame();
    }
    bool input(core::interface::InputKind kind, float x, float y, float dy = 0, std::uint32_t button = 0) {
        core::interface::Input in;
        in.kind = kind;
        in.x = x;
        in.y = y;
        in.dy = dy;
        in.button = button;
        in.clicks = kind == core::interface::InputKind::pointer_down ? press_clicks : 0;
        const bool taken = window.offer(in);
        if (!taken) window.push(in);
        frame();
        return taken;
    }
    void type(const std::string& text) {
        core::interface::Input in;
        in.kind = core::interface::InputKind::text;
        in.text = text;
        check(!window.offer(in) && window.keyboard(in), "text goes to the field that has the keyboard");
        window.push(in);
        frame();
    }
    // Whether an item's box is in sight, and where its top is.
    float top(std::size_t item) { return window.box("item-" + std::to_string(item))->y; }
    bool seen(std::size_t item) {
        const auto box = *window.box("item-" + std::to_string(item)), view = *window.box("scroller");
        return box.y >= view.y - 0.5f && box.y + box.h <= view.y + view.h + 0.5f;
    }
    // Where everything is, for a failure's sake.
    void show(const char* when) {
        std::cerr << when << ":";
        for (const auto& b : window.boxes()) {
            if (b.key == "scroller" || b.key.size() > 6) std::cerr << ' ' << b.key << '@' << b.y << '+' << b.h;
        }
        std::cerr << '\n';
    }
    // The last event of a kind, "" for none; and forgets them all.
    std::string said(const std::string& kind) {
        std::string found;
        for (const auto& e : events) {
            if (e.find("\"kind\":\"" + kind + "\"") != std::string::npos) found = e;
        }
        events.clear();
        return found;
    }
    engine::WindowClip clip(const std::string& event) {
        const auto at = event.find("\"clip\":\"");
        if (at == std::string::npos) return {};
        return edits.clips[event.substr(at + 8, event.find('"', at + 8) - at - 8)];
    }
};

using core::interface::InputKind;

void lines(Facts& facts, std::uint64_t session, int count) {
    for (int i = 0; i < count; ++i) facts.add(session, "line " + std::to_string(i));
}

void the_view_follows_the_end_and_the_person() {
    Rig r;
    lines(r.facts, 1, 60);
    r.tree();
    r.frame();
    check(r.seen(59), "a transcript shown first is at its newest entry");
    r.facts.add(1, "one more");
    r.frame();
    r.frame();
    check(r.seen(60), "at its end it follows what arrives");

    check(!r.input(InputKind::scroll, 200, 150, 400), "a scroll is never taken from Prax");
    r.frame();
    check(!r.seen(60), "the wheel scrolls it up");
    const float held = r.top(30);
    for (int i = 0; i < 50; ++i) {
        r.facts.add(1, "arriving " + std::to_string(i));
        r.frame();
    }
    check(std::fabs(r.top(30) - held) < 0.5f, "scrolled up, it holds still while entries arrive");
    for (int i = 0; i < 40; ++i) (void)r.input(InputKind::scroll, 200, 150, -400);
    r.facts.add(1, "the last");
    r.frame();
    r.frame();
    check(r.seen(111), "scrolled back to its end, it follows again");
}

// The smallest trackpad movement leaves the end, though an entry arrives in every frame of it.
void a_small_scroll_leaves_the_end() {
    Rig r;
    lines(r.facts, 1, 60);
    r.tree();
    r.frame();
    const float before = r.top(30);
    for (int i = 0; i < 20; ++i) {
        r.facts.add(1, "arriving " + std::to_string(i));
        (void)r.input(InputKind::scroll, 200, 150, 3);
    }
    r.frame();
    check(std::fabs(r.top(30) - before - 60.0f) < 1.5f,
          "each of its pixels counts: " + std::to_string(r.top(30) - before) + " of 60");
}

// A wheel's notch is smoothed, and neither the entries arriving meanwhile nor the end it leaves take any of it.
void a_wheels_notch_glides_all_the_way() {
    Rig r;
    lines(r.facts, 1, 60);
    r.tree();
    r.frame();
    const float before = r.top(30);
    core::interface::Input notch;
    notch.kind = InputKind::scroll;
    notch.x = 200;
    notch.y = 150;
    notch.dy = 3 * core::interface::kScrollLinePoints;
    notch.scroll_lines = true;
    check(!r.window.offer(notch), "a wheel is never taken from Prax");
    r.window.push(notch);
    r.frame();
    r.frame();
    const float soon = r.top(30) - before;
    for (int i = 0; i < 60; ++i) {
        r.facts.add(1, "arriving " + std::to_string(i));
        r.frame();
    }
    const float went = r.top(30) - before;
    check(soon < went && went > 40, "it glides: " + std::to_string(soon) + " then " + std::to_string(went));
    const float there = r.top(30);
    for (int i = 0; i < 10; ++i) r.frame();
    check(std::fabs(r.top(30) - there) < 0.5f, "and rests");
}

// History that arrives above takes nothing from a scroll of the same frame, nor from a wheel's glide under way.
void history_above_takes_no_scroll() {
    Rig r;
    lines(r.facts, 1, 80);
    r.tree();
    r.frame();
    (void)r.input(InputKind::scroll, 200, 150, 600);
    r.frame();
    const float before = r.top(40);
    history(r.facts, 1, 10);
    (void)r.input(InputKind::scroll, 200, 150, 30);
    check(std::fabs(r.top(50) - before - 30) < 1.0f, "the scroll of its frame counts: " + std::to_string(r.top(50) - before));

    const auto glide = [&](bool with_history) {
        const std::size_t at = r.facts.sessions[1].size() - 40;
        const float from = r.top(at);
        core::interface::Input notch;
        notch.kind = InputKind::scroll;
        notch.x = 200;
        notch.y = 150;
        notch.dy = 3 * core::interface::kScrollLinePoints;
        notch.scroll_lines = true;
        r.window.push(notch);
        r.frame();
        r.frame();
        if (with_history) history(r.facts, 1, 10);
        for (int i = 0; i < 60; ++i) r.frame();
        return r.top(r.facts.sessions[1].size() - 40) - from;
    };
    const float alone = glide(false), with = glide(true);
    check(alone > 40 && std::fabs(with - alone) < 1.5f,
          "a glide goes as far with history arriving: " + std::to_string(with) + ", not " + std::to_string(alone));
}

// The same for the scroll that leaves the end: the page comes in its very frame, or while a wheel's turn has moved nothing.
void history_takes_nothing_from_leaving_the_end() {
    const auto leave = [](bool wheel, int before, bool with_history) {
        Rig r;
        lines(r.facts, 1, 80);
        r.tree();
        r.frame();
        const float from = r.top(60);
        core::interface::Input up;
        up.kind = InputKind::scroll;
        up.x = 200;
        up.y = 150;
        up.dy = wheel ? 3 * core::interface::kScrollLinePoints : 45;
        up.scroll_lines = wheel;
        r.window.push(up);
        for (int i = 0; i < before; ++i) r.frame();
        if (with_history) history(r.facts, 1, 10);
        for (int i = 0; i < 60; ++i) r.frame();
        return r.top(with_history ? 70 : 60) - from;
    };
    for (const bool wheel : {false, true}) {
        for (int before = 0; before < 4; ++before) {
            const float alone = leave(wheel, before, false), with = leave(wheel, before, true);
            check(alone > 40 && std::fabs(with - alone) < 1.5f,
                  std::string(wheel ? "a wheel" : "a trackpad") + " leaves the end, history " + std::to_string(before) +
                      " frames later: " + std::to_string(with) + ", not " + std::to_string(alone));
        }
    }
    // A view nobody moves stays at its end.
    Rig r;
    lines(r.facts, 1, 80);
    r.tree();
    r.frame();
    history(r.facts, 1, 10);
    r.frame();
    r.facts.add(1, "after");
    r.frame();
    r.frame();
    check(r.seen(90), "at its end, history moves nothing and it follows");
}

void the_keys_scroll() {
    Rig r;
    lines(r.facts, 1, 80);
    r.serial = 7;
    r.what = "top";
    r.tree();
    r.frame();
    check(r.seen(79), "a request older than the element is not carried out again");
    r.ask("page_up");
    r.frame();
    const float view = r.window.box("scroller")->h;
    const float bottom = r.window.box("item-79")->y + r.window.box("item-79")->h - r.window.box("scroller")->y;
    check(std::fabs(bottom - view * 1.9f) < 1.5f, "a page is scroll_page_fraction of the view");
    r.ask("top");
    r.frame();
    check(r.seen(0), "to the oldest");
    r.facts.add(1, "in the same frame as the key");
    r.ask("bottom");
    r.facts.add(1, "after");
    r.frame();
    r.frame();
    check(r.seen(81), "to the newest, whatever came with the key, and following");
}

// A page key pressed as history arrives goes a page from what the person sees.
void history_leaves_the_page_keys_right() {
    const auto after = [](bool at_end, const char* key, bool with_history) {
        Rig r;
        lines(r.facts, 1, 80);
        r.tree();
        r.frame();
        if (!at_end) {
            (void)r.input(InputKind::scroll, 200, 150, 900);
            r.frame();
        }
        const float from = r.top(40);
        if (with_history) history(r.facts, 1, 60);
        r.ask(key);
        r.frame();
        return r.top(with_history ? 100 : 40) - from;
    };
    for (const bool at_end : {true, false}) {
        for (const char* key : {"page_up", "page_down"}) {
            const float alone = after(at_end, key, false), with = after(at_end, key, true);
            check(std::fabs(with - alone) < 1.0f && (at_end && key[5] == 'd' ? alone == 0 : std::fabs(alone) > 100),
                  std::string(key) + (at_end ? " at the end" : " scrolled up") + " moves " + std::to_string(with) + ", not " +
                      std::to_string(alone));
        }
    }
}

void each_session_keeps_its_place() {
    Rig r;
    lines(r.facts, 1, 80);
    lines(r.facts, 2, 90);
    r.tree();
    r.frame();
    (void)r.input(InputKind::scroll, 200, 150, 500);
    r.frame();
    const float held = r.top(40);
    r.session = 2;
    r.tree();
    r.frame();
    check(r.seen(89), "a session never shown comes at its end");
    r.session = 1;
    r.tree();
    r.frame();
    check(std::fabs(r.top(40) - held) < 1.0f, "one scrolled up comes back where it was");
    // A dashboard in front takes the transcript out of the tree, and its element with it.
    r.transcript = false;
    r.tree();
    r.frame();
    check(r.window.count("test_transcript") == 0, "no transcript in the tree, no element");
    r.transcript = true;
    r.tree();
    r.frame();
    check(std::fabs(r.top(40) - held) < 1.0f, "and still where it was");
}

void find_shows_each_match() {
    Rig r;
    for (int i = 0; i < 80; ++i) r.facts.add(1, i == 10 ? "an Apple" : i == 40 ? "apple, apple" : "line");
    r.facts.add(1, "whole \fpiece \fapple in a piece \fend");   // items 80 to 83
    r.facts.add(1, "joined ");                                    // item 84
    r.facts.add(1, "apple", true);
    for (int i = 0; i < 40; ++i) r.facts.add(1, "after");
    r.tree();
    r.frame();
    r.find = true;
    ++r.focus;
    r.ask("find_open");
    r.type("apple");
    const std::string typed = r.said("text_changed");
    check(typed.find("\"text\":\"apple\"") != std::string::npos, "the bar's field takes what is typed: " + typed);
    r.query = "apple";
    r.tree();
    r.frame();
    std::string count = r.said("find_count");
    check(count.find("\"current\":5,\"total\":5") != std::string::npos, "it starts on the newest match: " + count);
    check(r.seen(84), "a match in a later entry of a joined reply is brought into view");

    // Nothing pulls the view back once the person scrolls.
    (void)r.input(InputKind::scroll, 200, 150, -300);
    r.frame();
    const float away = r.top(84);
    for (int i = 0; i < 10; ++i) r.frame();
    check(std::fabs(r.top(84) - away) < 0.5f, "a match does not hold the view against the person's scroll");

    r.ask("find_previous");
    r.frame();
    check(r.seen(82), "a match in a piece of a long reply is brought into view");
    r.ask("find_previous");
    r.ask("find_previous");
    check(r.seen(40), "both matches of one entry");
    r.ask("find_previous");
    r.frame();
    check(r.seen(10), "without case");
    r.said("");
    r.ask("find_previous");
    count = r.said("find_count");
    check(count.find("\"current\":5") != std::string::npos && r.seen(84), "past the oldest is the newest: " + count);
}

void a_find_with_no_match_pulls_nothing_later() {
    Rig r;
    lines(r.facts, 1, 80);
    r.tree();
    r.frame();
    (void)r.input(InputKind::scroll, 200, 150, 900);
    r.find = true;
    r.query = "rare";
    r.ask("find_open");
    r.frame();
    const float held = r.top(30);
    r.facts.add(1, "a rare word");
    for (int i = 0; i < 5; ++i) r.frame();
    check(std::fabs(r.top(30) - held) < 0.5f, "a match that arrives later moves nothing");
}

// While older entries are coming, the match may be among them: it is brought into view as it arrives, and nothing else is.
void a_match_in_history_is_waited_for() {
    const auto search = [](Rig& r) {
        lines(r.facts, 1, 80);
        r.tree();
        r.frame();
        r.loading = true;
        r.find = true;
        r.query = "rare";
        r.ask("find_open");
        for (int i = 0; i < 5; ++i) r.frame();
    };
    const auto arrives = [](Rig& r) {
        history(r.facts, 1, 40);
        r.facts.sessions[1][10].text = "a rare word";
        for (int i = 0; i < 5; ++i) r.frame();
    };
    {
        Rig r;
        search(r);
        check(r.seen(79), "nothing found yet, nothing moves");
        arrives(r);
        check(r.seen(10), "the match that history brings is shown");
    }
    {
        Rig r;
        search(r);
        (void)r.input(InputKind::scroll, 200, 150, 300);
        r.frame();
        const float held = r.top(40);
        arrives(r);
        check(std::fabs(r.top(80) - held) < 1.0f, "not once the person scrolled");
    }
    {
        Rig r;
        lines(r.facts, 1, 80);
        r.tree();
        r.frame();
        (void)r.input(InputKind::scroll, 200, 150, 900);
        r.loading = r.find = true;
        r.query = "rare";
        r.ask("find_open");
        r.frame();
        const float held = r.top(30);
        r.said("");
        r.facts.add(1, "a rare word, said now");
        for (int i = 0; i < 5; ++i) r.frame();
        check(r.said("find_count").find("\"total\":1") != std::string::npos, "what is said now is counted");
        check(std::fabs(r.top(30) - held) < 1.0f, "nor for what is said since the search began");
        ++r.focus;
        r.ask("find_open");
        r.frame();
        check(r.seen(80), "opened again, the bar goes to it");
    }
    {
        Rig r;
        search(r);
        (void)r.input(InputKind::scroll, 200, 150, 900);
        r.frame();
        r.ask("find_next");
        r.frame();
        const float held = r.top(30);
        r.facts.add(1, "a rare word, said now");
        for (int i = 0; i < 5; ++i) r.frame();
        check(std::fabs(r.top(30) - held) < 1.0f, "nor after a step with nothing to step to");
        r.ask("find_next");
        r.frame();
        check(r.seen(80), "the next step goes to it");
    }
}

void the_field_keeps_to_itself() {
    Rig r;
    r.facts.add(1, "words");
    r.find = true;
    r.focus = 1;
    r.query = "some words";
    r.tree();
    r.frame();
    const auto key = [&](std::uint32_t sym, std::uint32_t modifiers = 0) {
        core::interface::Input in;
        in.kind = InputKind::key_down;
        in.key_sym = sym;
        in.modifiers = modifiers;
        return in;
    };
    namespace mod = core::interface::mod;
    check(r.window.keyboard(key('q')) && r.window.keyboard(key('v', mod::super)), "the field has the keys that edit it");
    check(!r.window.keyboard(key('w', mod::super)) && !r.window.keyboard(key('n', mod::alt)) &&
              !r.window.keyboard(key(0xFF52, mod::super)) && !r.window.keyboard(key(0xFF0D)),
          "and none of the window's");
    for (const std::uint32_t more : {mod::shift, mod::alt}) {
        check(!r.window.offer(key('x', mod::super | more)) && !r.window.keyboard(key('x', mod::super | more)) &&
                  !r.window.keyboard(key('c', mod::control | more)),
              "a cut or a copy with another key held is not one of them: the kit's would delete and copy nothing");
    }
    check(!r.window.keyboard(key('y', mod::super)), "nor one that edits nothing");
    check(r.window.keyboard(key('x', mod::shift)) && r.window.keyboard(key('y')), "a capital is typed");
    // All of it is selected, as the bar opens.
    r.edits.refuse = true;
    check(r.window.offer(key('x', mod::super)), "a cut is taken");
    r.frame();
    check(r.said("text_changed").empty(), "and deletes nothing the clipboard did not take");
    r.edits.refuse = false;
    r.selected = true;
    r.tree();
    r.frame();
    check(!r.window.offer(key('c', mod::super)) && r.edits.copied.text.empty(),
          "while something is selected in the transcript, a copy is that one's");
    r.selected = false;
    r.tree();
    r.frame();
    r.window.push(key('a', mod::super));
    r.frame();
    check(r.window.offer(key('c', mod::super)) && r.edits.copied.text == "some words", "select all is the field's text alone");
    check(r.window.offer(key('x', mod::super)), "a cut");
    r.frame();
    check(r.said("text_changed").find("\"text\":\"\"") != std::string::npos, "deletes what it copied");
    check(!r.window.offer(key('c', mod::super)), "with nothing selected the key is not the field's");

    // The bar goes and comes back with its session: its field takes no keyboard then.
    r.window.blur();
    r.find = false;
    r.tree();
    r.frame();
    r.find = true;
    r.tree();
    r.frame();
    check(!r.window.keyboard(key('q')), "a bar that comes back leaves the keyboard where it is");
    ++r.focus;
    r.tree();
    r.frame();
    check(r.window.keyboard(key('q')), "one that is asked for takes it");

    // A new element says that nothing is selected, whatever the one before it said.
    r.transcript = false;
    r.tree();
    r.frame();
    r.said("");
    r.transcript = true;
    r.tree();
    r.frame();
    check(r.said("transcript_selection").find("false") != std::string::npos, "a new transcript has nothing selected");
}

void a_drag_selects_and_copies() {
    Rig r;
    r.facts.add(1, "First paragraph.");
    r.facts.add(1, "image:/ai/ada/chart.png");
    r.facts.add(1, "Second paragraph.");
    r.tree();
    r.frame();
    const auto first = *r.window.box("item-0"), last = *r.window.box("item-2"), image = *r.window.box("item-1");
    check(r.input(InputKind::pointer_down, first.x + 1, first.y + 5), "a press on text is the selection's");
    (void)r.input(InputKind::pointer_move, last.x + 390, last.y + last.h - 2);
    check(r.input(InputKind::pointer_up, last.x + 390, last.y + last.h - 2), "and its lift");
    check(r.said("transcript_selection").find("true") != std::string::npos, "the game hears something is selected");
    r.edits.refuse = true;
    r.ask("copy_selection");
    check(r.said("copied").empty(), "a copy the system refused is not one");
    r.edits.refuse = false;
    r.ask("copy_selection");
    check(!r.said("copied").empty(), "it stays selected, and copies when asked again");
    const auto mixed = r.edits.copied;
    check(mixed.text == "First paragraph.\n\n[Image: a chart (/ai/ada/chart.png)]\n\nSecond paragraph.",
          "text, with the image's words in place: " + mixed.text);
    check(mixed.html.find("<img src=\"data:image/png;base64,") != std::string::npos, "and HTML with the image itself");
    r.ask("copy_selection");
    check(r.said("copied").empty(), "a copy lets the selection go");

    r.ask("copy_message");
    check(!r.said("copied").empty() && r.edits.copied.text == "Second paragraph.", "the newest message, as its source");

    press_clicks = 2;
    (void)r.input(InputKind::pointer_down, first.x + 5, first.y + 5);
    check(r.clip(r.said("quoted")).text == "source of 0", "a double-click quotes the block's source");
    (void)r.input(InputKind::pointer_down, image.x + 5, image.y + 5);
    check(r.clip(r.said("image_quoted")).image != nullptr, "and an image as itself");
    press_clicks = 1;
    (void)r.input(InputKind::pointer_up, image.x + 5, image.y + 5);

    // The image menu: a right press opens it, a click on its row copies the image's own bytes.
    check(r.input(InputKind::pointer_down, image.x + 5, image.y + 5, 0, 1), "a right press on an image opens its menu");
    (void)r.input(InputKind::pointer_up, image.x + 5, image.y + 5, 0, 1);
    const auto menu = r.window.box("image-menu");
    check(menu && menu->text == "Copy Image" && menu->h >= 44, "with one row, in the game's words");
    if (menu) {
        (void)r.input(InputKind::pointer_move, menu->x + 10, menu->y + 20);
        check(!r.said("image_menu_moved").empty(), "lit under the pointer");
        (void)r.input(InputKind::pointer_down, menu->x + 10, menu->y + 20);
        (void)r.input(InputKind::pointer_up, menu->x + 10, menu->y + 20);
    }
    const auto copied = r.edits.copied;
    check(!r.said("image_copied").empty() && copied.image != nullptr && copied.image_type == "image/png", "the row copies the image");
    check(!r.window.box("image-menu"), "and closes the menu");
    r.edits.refuse = true;
    (void)r.input(InputKind::pointer_down, image.x + 5, image.y + 5, 0, 1);
    (void)r.input(InputKind::pointer_up, image.x + 5, image.y + 5, 0, 1);
    if (const auto again = r.window.box("image-menu")) {
        (void)r.input(InputKind::pointer_down, again->x + 10, again->y + 20);
        (void)r.input(InputKind::pointer_up, again->x + 10, again->y + 20);
    }
    check(r.said("image_not_copied").find("\"image\":\"/ai/ada/chart.png\"") != std::string::npos, "a refused copy says which image");
    r.edits.refuse = false;
    (void)r.input(InputKind::pointer_down, image.x + 5, image.y + 5, 0, 1);
    check(!r.input(InputKind::scroll, 200, 150, 40) && !r.window.box("image-menu"), "a scroll closes it, and scrolls");

    // A secret's card opens over an open image menu: what is typed there is the card's, and the menu is gone for good.
    (void)r.input(InputKind::pointer_down, image.x + 5, image.y + 5, 0, 1);
    (void)r.input(InputKind::pointer_up, image.x + 5, image.y + 5, 0, 1);
    check(r.window.box("image-menu").has_value(), "a menu again");
    r.edits.copied = {};
    r.modal = "secret";
    r.tree();
    r.frame();
    core::interface::Input typed;
    typed.kind = InputKind::text;
    typed.text = "fake-value";
    core::interface::Input enter;
    enter.kind = InputKind::key_down;
    enter.key_sym = enter.key_code = 0xFF0Du;
    check(!r.window.box("image-menu") && !r.window.offer(typed) && !r.window.offer(enter), "the menu takes nothing meant for the card");
    check(r.edits.copied.image == nullptr && r.said("image_copied").empty(), "and copies nothing over the clipboard");
    r.modal.clear();
    r.tree();
    r.frame();
    check(!r.window.box("image-menu"), "nor does it come back after the card");
}

// What a selection is to a copy, to the newest message's copy and to find (v1.0.80 tests/window/test_input.cpp).
void a_selection_is_its_own() {
    Rig r;
    r.facts.add(1, "red blue");
    r.facts.add(1, "green amber");
    for (int i = 0; i < 40; ++i) r.facts.add(1, i == 20 ? "an orchid" : "line");
    r.tree();
    r.frame();
    r.ask("top");
    const auto first = *r.window.box("item-0"), second = *r.window.box("item-1");
    const auto select = [&] {
        (void)r.input(InputKind::pointer_down, first.x + 1, first.y + 5);
        (void)r.input(InputKind::pointer_move, second.x + 390, second.y + 5);
        (void)r.input(InputKind::pointer_up, second.x + 390, second.y + 5);
        return r.said("transcript_selection").find("true") != std::string::npos;
    };
    check(select(), "two messages are selected");
    r.ask("copy_message");
    check(r.edits.copied.text == "line", "the newest message is copied, not the selected ones: " + r.edits.copied.text);
    r.ask("copy_selection");
    check(r.edits.copied.text == "red blue\n\ngreen amber", "messages are a blank line apart: " + r.edits.copied.text);
    check(select(), "selected again");
    r.find = true;
    ++r.focus;
    r.query = "orchid";
    r.ask("find_open");
    r.frame();
    check(r.said("transcript_selection").find("false") != std::string::npos, "find lets the selection go");
    check(r.seen(22), "the one match is in sight");
    (void)r.input(InputKind::scroll, 200, 150, 5000);
    r.frame();
    check(!r.seen(22), "scrolled away from");
    r.ask("find_next");
    r.frame();
    check(r.seen(22), "the next match, the same one, is brought back into sight");
}

// 16 by 8, red left and blue right, with the orientation a phone held upright writes (EXIF 6: turned a quarter right).
constexpr const char* kTurnedJpeg =
    "ffd8ffe100224578696600004d4d002a00000008000101120003000000010006000000000000ffc0001108000800100301220002110103"
    "1101ffc4001f0000010501010101010100000000000000000102030405060708090a0bffc400b510000201030302040305050404000001"
    "7d01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25262728292a34353637"
    "38393a434445464748494a535455565758595a636465666768696a737475767778797a838485868788898a92939495969798999aa2a3a4"
    "a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffc4"
    "001f0100030101010101010101010000000000000102030405060708090a0bffc400b51100020102040403040705040400010277000102"
    "031104052131061241510761711322328108144291a1b1c109233352f0156272d10a162434e125f11718191a262728292a35363738393a"
    "434445464748494a535455565758595a636465666768696a737475767778797a82838485868788898a92939495969798999aa2a3a4a5a6"
    "a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae2e3e4e5e6e7e8e9eaf2f3f4f5f6f7f8f9faffdb00430004"
    "04040404040604040609060606090c090909090c0f0c0c0c0c0c0f120f0f0f0f0f0f121212121212121215151515151519191919191c1c"
    "1c1c1c1c1c1c1c1cffdb0043010405050707070c07070c1d1410141d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d"
    "1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1dffdd00040001ffda000c03010002110311003f00f17af21af5eaf21afd53c04ff9"
    "997fdc2ffdc87ed5e35ffccbff00ee27fee33fffd9";
// 9000 by 1: past the 8192 a side an image in a reply may be.
constexpr const char* kWidePng =
    "89504e470d0a1a0a0000000d49484452000023280000000108020000003c419212000000314944415478daedc1010d000000c2a0f74f6d"
    "0e37a000000000000000000000000000000000000000000000000000004e0c69790001ad71de040000000049454e44ae426082";

std::string unhex(std::string_view hex) {
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    std::string out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) out += static_cast<char>(digit(hex[i]) * 16 + digit(hex[i + 1]));
    return out;
}

void a_copied_image_is_decoded_as_displayed() {
    engine::ClipPixels out;
    check(decode_for_clip(unhex(kTurnedJpeg), out) && out.width == 8 && out.height == 16, "at its full size, turned");
    if (out.rgba.size() == 8u * 16u * 4u) {
        const auto* top = &out.rgba[(2 * 8 + 4) * 4];
        const auto* bottom = &out.rgba[(13 * 8 + 4) * 4];
        check(top[0] > 200 && top[2] < 60 && bottom[2] > 200 && bottom[0] < 60, "its left is its top");
    }
    check(!decode_for_clip(unhex(kWidePng), out), "an image past the limits is not decoded");
    check(!decode_for_clip("not an image", out), "nor what is none");
}

void the_layer_is_live() {
    Rig r;
    r.facts.add(1, "a word");
    r.find = true;
    r.query = "word";
    r.tree();
    r.frame();
    Pixels before, after;
    std::string error;
    check(r.window.render(before, error), error);
    r.layer = "{\"ui_colors\":{\"find_current\":\"#00ff00\"}}";
    r.tree();
    r.frame();
    check(r.window.render(after, error), error);
    check(before.rgba != after.rgba, "a colour of the layer is drawn on the next frame");
    r.layer = "{\"ui_text\":{\"find_next\":\"later\"}}";
    r.tree();
    r.frame();
    check(r.window.box("find-next")->text == "later", "and a word");
}

}  // namespace

}  // namespace nexus::app::window_prax

int main() {
    using namespace nexus::app::window_prax;
    the_view_follows_the_end_and_the_person();
    a_small_scroll_leaves_the_end();
    a_wheels_notch_glides_all_the_way();
    history_above_takes_no_scroll();
    history_takes_nothing_from_leaving_the_end();
    the_keys_scroll();
    history_leaves_the_page_keys_right();
    each_session_keeps_its_place();
    find_shows_each_match();
    a_find_with_no_match_pulls_nothing_later();
    a_match_in_history_is_waited_for();
    the_field_keeps_to_itself();
    a_drag_selects_and_copies();
    a_selection_is_its_own();
    a_copied_image_is_decoded_as_displayed();
    the_layer_is_live();
    if (failures == 0) std::cout << "app_window_prax_motion_test: all passed\n";
    return failures == 0 ? 0 : 1;
}
