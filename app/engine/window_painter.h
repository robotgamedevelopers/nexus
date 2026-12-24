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

#include "app/engine/key_order.h"
#include "app/engine/window_element_facts.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nexus::core::interface {
struct Input;   // core/interface/interface.h
}

namespace nexus::app::engine {

// A surface core shows, for the GPU to draw the frame into (app/application/surface_bridge.h GpuSlot; macOS).
struct FrameSurface {
    std::uint32_t slot = 0;
    void* io_surface = nullptr;
    std::uint64_t generation = 0;
    bool half_float = false;              // half floats, extended sRGB; else 8 bits a channel
};

// The person's system settings a window draws by (core/interface/interface.h FrameTick).
struct WindowSystem {
    bool reduced_motion = false;       // nothing moves by itself
    bool saving_power = false;         // on battery, or in low power mode
    bool overlay_scrollbars = false;   // scroll bars lie over the content and show while it scrolls
    bool operator==(const WindowSystem& o) const noexcept {
        return reduced_motion == o.reduced_motion && saving_power == o.saving_power && overlay_scrollbars == o.overlay_scrollbars;
    }
};

struct WindowPaint {
    const WindowFacts* facts = nullptr;   // null: no facts. Both outlive the painter's use of them, until the next paint
    WindowEdits* edits = nullptr;         // null: nothing can be written
    LegacyPicture legacy;
    double time_s = 0.0;                  // the window's clock, in real seconds
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
    float scale = 1.0f;                   // device px per logical px
    std::vector<std::uint8_t>* rgba = nullptr;   // the frame out: RGBA8, width_px * 4 bytes a row, height_px rows
    const FrameSurface* surface = nullptr;       // the frame out is this instead, and `rgba` is left alone
    WindowSystem system;
    double last_input_s = 0.0;            // when the person last pressed a key or a button, or typed, on time_s's clock
    float headroom = 1.0f, potential_headroom = 1.0f;   // how much brighter than white the display shows now, and could
};

// What the window asks of the platform after a frame or an input.
struct WindowOutput {
    bool has_caret = false;               // text is being edited, and its caret is here, logical px: an input method's place
    float caret_x = 0.0f, caret_y = 0.0f, caret_w = 0.0f, caret_h = 0.0f;
    bool secret = false;                  // and what is typed there is a secret: the platform's secure keyboard entry
    std::uint8_t cursor = 0;              // Prax's cursor over the window (pr/app_input.h PrAppCursor), 0 the arrow
};

class WindowPainter {
public:
    // JSON objects, each with a "kind", in the order they happened.
    using Events = std::vector<std::string>;

    virtual ~WindowPainter() = default;

    // The game's new theme and tree, drawn from the next round on. False with the reason: the engine refuses one of
    // them, and the theme and tree in force stay.
    virtual bool show(const std::string& theme_json, const std::string& view_json, std::string& error) = 0;

    // Draws the whole window into `frame.rgba`; false with the reason when nothing was drawn (nothing shown yet, or
    // Prax failed), and the frame out is left as it was. What the elements said meanwhile is added to `events`.
    virtual bool paint(const WindowPaint& frame, Events& events, std::string& error) = 0;

    // Whether paint can draw into a surface. One that could and no longer can (its device was lost) is asked for pixels.
    virtual bool draws_on_gpu() { return false; }

    // An input, offered to the elements, the last drawn (the topmost) first, and then, for a pointer or a scroll, to
    // Prax's kit. Whether the window took it. A press over the `legacy` node is not taken unless an element takes it,
    // nor are its moves and release wherever they go; every other press is, with its moves and release. A key or text
    // that no element took is not taken here: the game's bindings come next, and then focused_input.
    virtual bool input(const core::interface::Input& input, double time_s, Events& events) = 0;

    // A key or text that neither an element nor the game's bindings took, for the element whose node has the keyboard
    // and that says it is for it (Element::keyboard); false when there is none, and it is the hand-drawn window's.
    virtual bool focused_input(const core::interface::Input& input, double time_s, Events& events) = 0;

    // Which of the window's own parts are open now and would have the keys: its session menu, its image menu, a page, a
    // field with the keyboard. The host puts them in the one order (key_order.h).
    virtual KeysOpen keys_open() const { return {}; }
    // Who has the keys from here on: a key, text or paste given to input() or focused_input() is told to the parts
    // hears_keys() names and to no other. A part that lost them lets go of what it holds down by a key, and a field
    // that had them has them again when they come back.
    virtual void keys_go_to(KeyHolder holder) { (void)holder; }

    // Whether the key focused_input took last types nothing: the text that follows it is dropped, whatever has the
    // keyboard by then (Space on a button whose press puts the keyboard back in the prompt).
    virtual bool keeps_text() const { return false; }

    // Whether the window holds a press (not one that began on the hand-drawn page).
    virtual bool holds_press() const = 0;

    // The window takes no input for now (it lost the focus, Escape during a drag, something hand-drawn opened over it):
    // a press it held is cancelled (a drag goes back) and its hover leaves. `covered`: what opened over it takes the
    // release of a press the page held too, so that one is forgotten as well. `blur`: nothing keeps the keyboard. What the elements say meanwhile comes with the next paint's or input's events.
    virtual void cancel(double time_s, bool covered, bool blur) = 0;

    // Forgets the tree and every element, with all they hold: the window is locked, and the game has no lock screen.
    virtual void forget() = 0;

    // As of the last frame or input.
    virtual WindowOutput output() const = 0;

    // Whether the tree in force draws the menus that drop from the header, and has their input; otherwise the hand-drawn
    // window does.
    virtual bool draws_menus() const { return false; }

    // Whether an animation is running, so another frame is wanted though nothing changed.
    virtual bool wants_frame(double time_s) const = 0;
};

}  // namespace nexus::app::engine

// The window module's one export (application_window): a new painter, owned by the caller.
extern "C" {
using NexusWindowPainterCreate = nexus::app::engine::WindowPainter* (*)();
}
#define NEXUS_WINDOW_PAINTER_CREATE "nexus_window_painter_create"
