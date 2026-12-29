// The contract every element of the Prax window is written against (docs/ui-customization.md; roadmap row 4.3).
//
// The game (scripts/views/window.star frame) returns a tree of nodes, JSON objects with a "kind". Each kind is one class
// here, an Element: one file pair elements/<kind>.{h,cpp}, and one line in elements/registry.cpp. No other shared C++
// file is edited to add a kind. An element holds no word, colour, size, key or choice of its own: those are fields of
// its node, which the game fills. A field the game leaves out is Prax's own default, never one of ours.
//
// The life of a tree:
//   1. A new tree: every node's element is found by (kind, key), or made, and its read() fills a PENDING spec. If any
//      node is refused, the whole tree is, with the reason: the elements it made are dropped, and what is drawn stays.
//   2. The whole tree was good: commit() is called on every element. Those no longer in the tree are destroyed once a
//      frame was laid out without them.
//   3. Each frame, and each input: declare() is called on the root in every one of Prax's rounds (up to four), and the
//      containers call it on their children. After the rounds, laid_out() on every element, parents first.
//   4. Each input, before Prax's kit sees it: event(), the last declared (the topmost) first, until one takes it. An
//      element that takes a press of the primary button has captured the pointer: its moves, its release and its
//      cancelling go to that element alone, until the release. One that did not take the press sees them like any other.
//      Whether a point is on an element is for it to ask (Frame::over): events are not sorted by place.
//   5. A key or text no event() took, and the game does not bind: the element whose keyboard() says it is for it gets it
//      through Prax's kit.
//
// Two promises every element keeps: a refused node leaves the last good window on screen; and no tree, however broken or
// hostile, crashes it or makes it allocate without bound.
#pragma once

#include "app/engine/key_order.h"
#include "app/engine/window_element_facts.h"
#include "app/window/scanner_strip.h"

#include "json_lite.h"

#include "pr/app_event.h"
#include "pr/color.h"
#include "pr/font_set.h"
#include "pr/hash.h"
#include "pr/image.h"
#include "pr/kit.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#include "pr/text_layout.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace nexus::app::window_prax {

namespace jl = nexus::starlark::detail;
using jl::JsonValue;

class Element;
class ElementTree;
struct PageHost;   // page/page_view.h
class Frame;

// The ranges a value must be in to be drawn: validity, not taste. A length is logical px.
inline constexpr double kMaxLength = 100000.0;
inline constexpr double kMaxTextSize = 1000.0;

// "#rrggbb" or "#rrggbbaa", sRGB, straight alpha; or "oklch(L C H)", as v1's settings write some.
std::optional<PrColor> parse_color(std::string_view hex);

// The kit's key for a name of the game's.
inline PrUiKey key_of(std::string_view key) { return prHashString(PrStringView(key.data(), key.size()), 0); }

inline PrStringView view_of(std::string_view s) { return PrStringView(s.data(), s.size()); }

// Reads the game's values into typed ones, keeping the first error. Each call returns false once something was refused.
// A field that is not there leaves `out` as it was; one of the wrong type, not finite or out of its range is refused.
class Reader {
public:
    explicit Reader(ElementTree& tree) : tree_(tree) {}

    std::string error;

    bool fail(std::string why) {
        if (error.empty()) error = std::move(why);
        return false;
    }

    // The node's field, or null.
    static const JsonValue* field(const JsonValue& node, const char* name);

    bool number(const JsonValue& node, const char* name, double lo, double hi, std::optional<double>& out,
                const std::string& where);
    bool number(const JsonValue& node, const char* name, double lo, double hi, std::optional<float>& out,
                const std::string& where);
    // A length in logical px, 0 to kMaxLength unless `lo` says less.
    bool length(const JsonValue& node, const char* name, std::optional<float>& out, const std::string& where,
                double lo = 0.0);
    bool flag(const JsonValue& node, const char* name, std::optional<bool>& out, const std::string& where);
    bool color(const JsonValue& node, const char* name, std::optional<PrColor>& out, const std::string& where);
    bool text(const JsonValue& node, const char* name, std::string& out, const std::string& where);

    // An optional name from `table`; an unknown one is refused.
    template <typename T, std::size_t N>
    bool choice(const JsonValue& node, const char* name, const std::pair<std::string_view, T> (&table)[N],
                std::optional<T>& out, const std::string& where) {
        const auto* value = field(node, name);
        if (value == nullptr) return true;
        const auto* s = value->as_string();
        if (s != nullptr) {
            for (const auto& [n, v] : table) {
                if (n == *s) {
                    out = v;
                    return true;
                }
            }
        }
        return fail(where + "." + name + " '" + (s != nullptr ? *s : std::string("?")) + "' is not one the kit has");
    }

    // The element of a nested node, read; null once something was refused.
    Element* child(const JsonValue& node, const std::string& where);
    // The elements of the node's "children", in order; none when it has no such field.
    bool children(const JsonValue& node, std::vector<Element*>& out, const std::string& where);

private:
    ElementTree& tree_;
};

// What an element draws with, and the helpers it shares with the others. One a window; its public fields are set before
// each round.
class Frame {
public:
    PrKit* kit = nullptr;
    PrUi* ui = nullptr;
    PrLayoutTree* tree = nullptr;
    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrTextureCache* textures = nullptr;           // the kit's, on the device that draws the window
    const PrImageCodecSet* images = nullptr;      // decodes an image's bytes
    double time_s = 0.0;                          // the window's clock, in real seconds: the same in every round
    float scale = 1.0f;                           // device px per logical px
    float width = 0.0f, height = 0.0f;            // the window, logical px
    bool saving_power = false;                    // on battery, or in low power mode
    double last_input_s = 0.0;                    // when the person last typed or pressed
    bool settling = false;                        // laid out for an input, at the last frame's time: the next frame draws it
    bool keys_last = false;                       // the last input was a key: the pointer has not moved or pressed since
    std::uint64_t serial = 0;                     // one more each frame and each input, the same in all its rounds
    std::uint64_t theme = 0;                      // one more each time the theme changes, and the kit's fonts with it
    engine::LegacyPicture legacy;                 // the hand-drawn window's picture (elements/legacy.cpp)
    window::ScannerStrips scanner_strips;         // the knight rider bars' time: it goes on while no bar is in the tree
    std::string chord;                            // the key event's, as the game spells one (app/engine/window_keys.h)
    bool command_held = false;                    // whether Command is, with a key event
    bool press_to_kit = false;                    // set by event(): the press this element took is the kit's from here on
    const PageHost* page_host = nullptr;          // a test's network and clocks for a page, null in production
    std::vector<PrLayoutNode> legacy_nodes;       // where it shows, the last round's: its input is not the window's

    // The synced data. Never null: a window with none has facts that answer nothing.
    const engine::WindowFacts& facts() const { return *facts_; }

    // What the element writes itself (a draft, the clipboard). Never null.
    engine::WindowEdits& edits() const { return *edits_; }

    // Whether something may move with nobody touching the window (v1.0.80 src/view.cpp idleAnimation): not under Reduce
    // Motion, nor, while the machine saves power, `battery_seconds` after the last key or press, or after `since`, when
    // the thing itself last changed. 0: it goes on.
    bool idle_animation(double battery_seconds, double since = -100.0) const {
        return !prUiUserPreferences(ui).reducedMotion &&
               (!saving_power || battery_seconds == 0 || time_s - std::max(since, last_input_s) < battery_seconds);
    }

    // Tells the game something happened: a JSON object with a "kind", which goes to window.star event(). From declare(),
    // laid_out() or event(). Said again in a later round of the same frame, it is one event.
    void emit(std::string event_json);

    // Declares a child under `parent`, as a container does with each of its own.
    void declare(Element& child, PrLayoutNode parent);

    // What an element keeps for as long as the window lives, by name, past a tree that leaves its node out: made the
    // first time it is asked for, always as the same type. Nothing of the conversation goes in it: it outlives the lock.
    template <typename T>
    std::shared_ptr<T> kept(const std::string& name) {
        auto& held = kept_[name];
        if (!held) held = std::make_shared<T>();
        return std::static_pointer_cast<T>(held);
    }

    // Names a node the round made, so that its box, and the text it shows, can be asked for by key.
    void remember(const std::string& key, PrLayoutNode node, std::string shown = {});

    // The node named by `key` in this round, or in the last one from event() and laid_out(); none for no such name.
    PrLayoutNode find(const std::string& key) const;

    // After laid_out: runs the rounds once more before the frame is drawn, for what depends on where a node came to be.
    // Once a frame: a layout that never settles is drawn as it is.
    void again() { again_ = true; }

    // A node's whole style record, read, changed by `edit` and set again, as v1's view changes what the kit made
    // (src/view.cpp strip). For one group, `restyle_box` and the others below.
    template <typename Edit>
    void restyle(PrLayoutNode node, Edit&& edit) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        edit(record);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }
    template <typename Edit>
    void restyle_box(PrLayoutNode node, Edit&& edit) {
        restyle(node, [&](PrLayoutStyle& record) {
            auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            edit(box);
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        });
    }
    template <typename Edit>
    void restyle_decoration(PrLayoutNode node, Edit&& edit) {
        restyle(node, [&](PrLayoutStyle& record) {
            auto decoration = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
            edit(decoration);
            record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
        });
    }
    template <typename Edit>
    void restyle_flex(PrLayoutNode node, Edit&& edit) {
        restyle(node, [&](PrLayoutStyle& record) {
            auto flex = prLayoutFlexStyleRecord(tree, record.groups[PrLayoutGroup_Flex]);
            edit(flex);
            record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, &flex);
        });
    }
    template <typename Edit>
    void restyle_color(PrLayoutNode node, Edit&& edit) {
        restyle(node, [&](PrLayoutStyle& record) {
            auto colors = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
            edit(colors);
            record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &colors);
        });
    }

    void set_ink(PrLayoutNode node, PrColor ink);
    // The left and right padding and border of a node, in px (v1: src/view.cpp strip, `sides`).
    float sides(PrLayoutNode node);
    // The advance of `text` in the kit's font of `role`, whole px (v1: src/view.cpp tabAdvance).
    float advance(std::string_view text, PrKitTextRole role) { return advance(text, kit->fonts[role]); }
    float advance(std::string_view text, PrTextFont* font);
    std::uint64_t advances() const { return advances_; }   // texts measured by advance() so far

    // Whether the topmost thing at a point that takes the pointer is `node` or inside it, as last laid out: false
    // where a layer or a later node covers it.
    bool over(PrLayoutNode node, PrVec2 point) const { return inside(topmost(point), node); }
    // That topmost node, kPrLayoutNodeNone for none.
    PrLayoutNode topmost(PrVec2 point) const;
    // Whether `node` is `ancestor` or under it.
    bool inside(PrLayoutNode node, PrLayoutNode ancestor) const;
    // Whether `node`, or one inside it, has the keyboard.
    bool has_keyboard(PrLayoutNode node) const { return inside(prUiFocus(ui), node); }

    // The box of a node as last laid out, logical px from the window's top left.
    PrRect bounds(PrLayoutNode node) const;

    ~Frame();
    Frame() = default;
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

private:
    friend class PraxWindow;
    struct Keyed {
        std::string key;
        PrLayoutNode node;
        std::string shown;
    };
    const engine::WindowFacts* facts_ = nullptr;
    engine::WindowEdits* edits_ = nullptr;
    PrTextLayout* measure_ = nullptr;
    std::uint64_t advances_ = 0;
    std::map<std::string, std::shared_ptr<void>> kept_;
    std::vector<Keyed> keyed_;            // the last round's
    std::vector<std::string> events_;     // this frame's
    bool again_ = false;
};

// The state of ONE keyed node, kept across frames by (kind, key).
class Element {
public:
    virtual ~Element() = default;

    // Reads the game's node into a pending spec, replacing what an earlier refused tree left pending. False with
    // r.error set: the whole tree is refused, and the last stays.
    virtual bool read(Reader& r, const JsonValue& node, const std::string& where) = 0;
    // The whole tree was good: the pending spec is now the one drawn.
    virtual void commit() = 0;
    // Each Prax round: creates this node, and its children, under `parent`.
    virtual void declare(Frame& f, PrLayoutNode parent) = 0;
    // After the rounds: measure, reveal, scroll.
    virtual void laid_out(Frame& f) { (void)f; }
    // An input, before Prax's kit has it. True: taken, and nothing else sees it; a press taken captures the pointer.
    virtual bool event(Frame& f, const PrAppEvent& e) {
        (void)f;
        (void)e;
        return false;
    }
    // The window lost the keyboard: what an element holds down by a key is let go, for its release never comes.
    virtual void let_go(Frame& f) { (void)f; }
    // A key press, or text, that no element's event() and none of the game's bindings took (the topmost first): for an
    // element that is typed into without Prax's own focus. True: taken.
    virtual bool typed(Frame& f, const PrAppEvent& e) {
        (void)f;
        (void)e;
        return false;
    }
    // Which part of the window this is, for who gets the keys (app/engine/key_order.h). event(), typed() and keyboard()
    // are asked about a key, text or paste only while that part hears them: no element looks at what else is open.
    virtual engine::KeyHolder key_part() const { return engine::KeyHolder::Window; }
    // Whether that part is open: a menu that shows, a page in sight, a field with the keyboard.
    virtual bool keys_open(const Frame& f) const {
        (void)f;
        return false;
    }
    // Whether this key or text is for a node of this element's that has the keyboard (Frame::has_keyboard): the kit
    // then gets it. Asked only once no event() took it and the game has no binding for it.
    virtual bool keyboard(const Frame& f, const PrAppEvent& e) const {
        (void)f;
        (void)e;
        return false;
    }
    // Whether a key that keyboard() took types nothing: its text goes nowhere, even once the key took this element away.
    virtual bool keeps_text() const { return false; }
    // Whether the window's facts have moved on from what this element last laid out in a way the next input depends on (a
    // draft changed by another hand): true has the window laid out again before the input.
    virtual bool behind(const Frame& f) const {
        (void)f;
        return false;
    }
    // Whether an animation of this element is running.
    virtual bool wants_frame(double now_s) const {
        (void)now_s;
        return false;
    }

    // The text layouts it has made of its own, to measure and to set text (v1: View::typesetLayouts): a round that draws
    // what the last one did makes none.
    virtual std::uint64_t shapings() const { return 0; }

    // The node's key, or, for a node with none, its place in the tree.
    const std::string& key() const noexcept { return key_; }
    // Its key for the kit, of its kind and key together: 0 for a node the game gave none, which Prax then knows by its
    // place.
    PrUiKey ui_key() const noexcept { return ui_key_; }
    // The key the game gave, empty for none: what Frame::remember takes.
    const std::string& given_key() const noexcept { return given_key_; }

private:
    friend class ElementTree;
    std::string key_, given_key_;
    PrUiKey ui_key_ = 0;
};

using MakeElement = std::unique_ptr<Element> (*)();

// The maker of a kind, or null for one the engine does not draw (elements/registry.cpp).
MakeElement find_element_kind(std::string_view kind);

// The elements of the tree in force, and those of the tree being read.
class ElementTree {
public:
    // Reads a tree; false with the reason, and the one in force stays. Its root is a panel.
    bool read(std::string_view view_json, std::string& error);
    // What read() last accepted is now the tree in force.
    void commit();
    // Forgets what read() last accepted.
    void discard();
    // Destroys the elements the last commits left out. After the rounds that drew without them: until then Prax's last
    // tree still holds what they gave it (a strip's kit tabs).
    void release() { left_.clear(); }

    Element* root() const noexcept { return live_.empty() ? nullptr : live_.front(); }
    // The tree in force, parents before their children.
    const std::vector<Element*>& elements() const noexcept { return live_; }
    // How many elements of a kind are held.
    std::size_t count(std::string_view kind) const;

private:
    friend class Reader;
    using Id = std::pair<std::string, std::string>;   // kind, key

    Element* obtain(const std::string& kind, const std::string& key, const std::string& given, std::string& why);

    std::map<Id, std::unique_ptr<Element>> held_;     // the tree in force's
    std::map<Id, std::unique_ptr<Element>> made_;     // made for the tree being read
    std::vector<std::unique_ptr<Element>> left_;      // no longer in the tree, until release()
    std::vector<Element*> live_, next_;
    std::map<Id, bool> seen_;                         // in the tree being read
    bool ready_ = false;
};

}  // namespace nexus::app::window_prax
