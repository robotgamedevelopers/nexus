// What the window engine asks of the window's painter (roadmap row 4.3): the Prax window (app/window_prax) is one.
//
// The engine and the application module stay free of Prax: the window engine holds a painter through this interface,
// and only the window role's entry (engine/engine_entry.cpp nexus_app_run_window) loads the Prax window's own module,
// application_window, whose one export makes the painter. The server role never loads it. Checked on the binaries:
// app_window_prax_module_checks in app/CMakeLists.txt.
//
// The painter draws the whole window from the tree the game made (scripts/views/window.star frame). It calls no
// Starlark itself: the window host (app/engine/window_host.h) calls the game when something changed, and hands the
// painter the theme and the tree. What the person does comes back as events, JSON objects with a "kind", which the host
// gives to the game (window.star event). Every word, colour, size and choice is the game's.
#pragma once

#include "app/engine/window_element_facts.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nexus::core::interface {
struct Input;   // core/interface/interface.h
}

namespace nexus::app::engine {

struct WindowPaint {
    const WindowFacts* facts = nullptr;   // null: no facts. Both outlive the painter's use of them, until the next paint
    WindowEdits* edits = nullptr;         // null: nothing can be written
    LegacyPicture legacy;
    double time_s = 0.0;                  // the window's clock, in real seconds
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
    float scale = 1.0f;                   // device px per logical px
    std::vector<std::uint8_t>* rgba = nullptr;   // the frame out: RGBA8, width_px * 4 bytes a row, height_px rows
};

<<<<<<< HEAD
// A pointer event in logical px from the window's top left.
struct WindowPointer {
    enum class Kind : std::uint8_t { Move, Down, Up, Cancel };
    Kind kind = Kind::Move;
    float x = 0.0f;
    float y = 0.0f;
};

// What the person did with a pointer event the painter took: a tab chosen; a click (press and release on it, no drag)
// on the tab the state selects; or a tab moved to another place in its strip, counted in that strip's order without
// it, with the strip's tabs in the state's order. Ids as the state named them.
struct WindowPointerResult {
    std::optional<std::string> chosen_tab;
    std::optional<std::string> clicked_selected;
    std::optional<std::pair<std::string, std::size_t>> moved_tab;
    std::vector<std::string> moved_strip;
};

// A key pressed while the window has the keyboard: one of the keys a strip's tabs move with, unmodified, or any other
// key or text (Other), which goes to the hand-drawn window. The strip keeps the keyboard through it, as v1's does.
struct WindowKey {
    enum class Kind : std::uint8_t { Left, Right, Other };
    Kind kind = Kind::Other;
    bool repeated = false;
=======
// What the window asks of the platform after a frame or an input.
struct WindowOutput {
    bool has_caret = false;               // text is being edited, and its caret is here, logical px: an input method's place
    float caret_x = 0.0f, caret_y = 0.0f, caret_w = 0.0f, caret_h = 0.0f;
    std::uint8_t cursor = 0;              // Prax's cursor over the window (pr/app_input.h PrAppCursor), 0 the arrow
>>>>>>> 2a1f3f3e0632cbff1bd640c89f00bbfdd81c6fd9
};

class WindowPainter {
public:
    // JSON objects, each with a "kind", in the order they happened.
    using Events = std::vector<std::string>;

    virtual ~WindowPainter() = default;

<<<<<<< HEAD
    // Draws its band (the box of the game's band node) over the frame. True with a reason in `error` when the game's
    // script failed and the last good band was drawn in its place; false with the reason when nothing was drawn (the frame is left as
    // it was, and the painter takes no input until it draws again).
    virtual bool paint(const WindowPaint& frame, std::string& error) = 0;
=======
    // The game's new theme and tree, drawn from the next round on. False with the reason: the engine refuses one of
    // them, and the theme and tree in force stay.
    virtual bool show(const std::string& theme_json, const std::string& view_json, std::string& error) = 0;
>>>>>>> 2a1f3f3e0632cbff1bd640c89f00bbfdd81c6fd9

    // Draws the whole window into `frame.rgba`; false with the reason when nothing was drawn (nothing shown yet, or
    // Prax failed), and the frame out is left as it was. What the elements said meanwhile is added to `events`.
    virtual bool paint(const WindowPaint& frame, Events& events, std::string& error) = 0;

<<<<<<< HEAD
    // The band stays drawn but takes no input for now (the window lost the focus, Escape during a drag, a menu
    // opened over it): any press it held is cancelled (a drag goes back) and its hover leaves. Whether a press was held.
    // `covered`: something opened over the band, and takes the release of any press that began outside it too, so that
    // press is forgotten as well.
    virtual bool cancel(double time_s, bool covered) = 0;
=======
    // An input, offered to the elements, the last drawn (the topmost) first, and then, for a pointer or a scroll, to
    // Prax's kit. Whether the window took it. A press over the `legacy` node is not taken unless an element takes it,
    // nor are its moves and release wherever they go; every other press is, with its moves and release. A key or text
    // that no element took is not taken here: the game's bindings come next, and then focused_input.
    virtual bool input(const core::interface::Input& input, double time_s, Events& events) = 0;
>>>>>>> 2a1f3f3e0632cbff1bd640c89f00bbfdd81c6fd9

    // A key or text that neither an element nor the game's bindings took, for the element whose node has the keyboard
    // and that says it is for it (Element::keyboard); false when there is none, and it is the hand-drawn window's.
    virtual bool focused_input(const core::interface::Input& input, double time_s, Events& events) = 0;

<<<<<<< HEAD
    // Whether the painter takes this key: a strip's own key while one of its tabs has the keyboard (a click gave it).
    // A held key's repeats are taken and do nothing (v1: a tab changes on the press only). Left on the first tab and
    // Right on the last step round as the game says (window.star strip_key). Any other key is not taken.
    virtual bool key(const WindowKey& event, double time_s, WindowPointerResult& result) = 0;

    // Takes the keyboard from the strip, if one of its tabs has it: something else in the window holds it now.
    virtual void blur() = 0;
=======
    // Whether the window holds a press (not one that began on the hand-drawn page).
    virtual bool holds_press() const = 0;

    // The window takes no input for now (it lost the focus, Escape during a drag, something hand-drawn covers it): a
    // press it held is cancelled (a drag goes back), one the page held is forgotten, its hover leaves, and nothing
    // keeps the keyboard when `blur`. What the elements say meanwhile comes with the next paint's or input's events.
    virtual void cancel(double time_s, bool blur) = 0;

    // Forgets the tree and every element, with all they hold: the window is locked, and the game has no lock screen.
    virtual void forget() = 0;

    // As of the last frame or input.
    virtual WindowOutput output() const = 0;

    // Whether an animation is running, so another frame is wanted though nothing changed.
    virtual bool wants_frame(double time_s) const = 0;
>>>>>>> 2a1f3f3e0632cbff1bd640c89f00bbfdd81c6fd9
};

}  // namespace nexus::app::engine

// The window module's one export (application_window): a new painter, owned by the caller.
extern "C" {
using NexusWindowPainterCreate = nexus::app::engine::WindowPainter* (*)();
}
#define NEXUS_WINDOW_PAINTER_CREATE "nexus_window_painter_create"
