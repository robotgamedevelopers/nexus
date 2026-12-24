// What the window engine asks of the window's painter (roadmap row 4.3): the Prax window (app/window_prax) is one.
//
// The engine and the application module stay free of Prax: the window engine holds a painter through this interface,
// and only the window role's entry (engine/engine_entry.cpp nexus_app_run_window) loads the Prax window's own module,
// application_window, whose one export makes the painter. The server role never loads it. Checked on the binaries:
// app_window_prax_module_checks in app/CMakeLists.txt.
//
// The painter draws what the game describes: it calls the game's entry module (window.star frame and with_error) through
// `call_view` and draws the tree it returns. The engine gives it the window's own state (its tabs, which is selected) and
// the settings layer; every word, colour, size and choice is the game's, including which node is the band it draws.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

// Calls `fn` of the game's `module` with `args_json`; the result's JSON in `out`, or false with the reason in `out`.
using ViewCall = std::function<bool(const std::string& module, const std::string& fn, const std::string& args_json,
                                    std::string& out)>;

struct WindowPaint {
    ViewCall call_view;
    std::string view_module;    // the game's entry module, whose frame and with_error the painter calls
    std::string state_json;     // the window's own state: {"tabs": [{"id", "kind", "ai", "title", ...}], "selected"}
    std::string layer_json;     // the settings layer's settings, {} for none
    std::string script_error;   // the game's last compile error, empty for none
    double time_s = 0.0;        // the window's clock, in real seconds
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
    float scale = 1.0f;         // device px per logical px
    std::uint8_t* rgba = nullptr;  // the frame, RGBA8, width_px * 4 bytes a row, height_px rows
};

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
};

class WindowPainter {
public:
    virtual ~WindowPainter() = default;

    // Draws its band (the box of the game's band node) over the frame. True with a reason in `error` when the game's
    // script failed and the last good band was drawn in its place; false with the reason when nothing was drawn (the frame is left as
    // it was, and the painter takes no input until it draws again).
    virtual bool paint(const WindowPaint& frame, std::string& error) = 0;

    // The band is not drawn this frame (the window is locked, or a dialog covers the header): the painter takes no
    // input, lets go of any press it held, and its hover leaves.
    virtual void drop(double time_s) = 0;

    // The band stays drawn but takes no input for now (the window lost the focus, Escape during a drag, a menu
    // opened over it): any press it held is cancelled (a drag goes back) and its hover leaves. Whether a press was held.
    // `covered`: something opened over the band, and takes the release of any press that began outside it too, so that
    // press is forgotten as well.
    virtual bool cancel(double time_s, bool covered) = 0;

    // Whether the painter takes this pointer event: a press that begins in its band, and the moves and release of that
    // press wherever they go; a move over its band with no press held anywhere (its hover). A press that began outside
    // the band is never the painter's, nor are its moves and release.
    virtual bool pointer(const WindowPointer& event, double time_s, WindowPointerResult& result) = 0;

    // Whether the painter takes this key: a strip's own key while one of its tabs has the keyboard (a click gave it).
    // A held key's repeats are taken and do nothing (v1: a tab changes on the press only). Left on the first tab and
    // Right on the last step round as the game says (window.star strip_key). Any other key is not taken.
    virtual bool key(const WindowKey& event, double time_s, WindowPointerResult& result) = 0;

    // Takes the keyboard from the strip, if one of its tabs has it: something else in the window holds it now.
    virtual void blur() = 0;
};

}  // namespace nexus::app::engine

// The window module's one export (application_window): a new painter, owned by the caller.
extern "C" {
using NexusWindowPainterCreate = nexus::app::engine::WindowPainter* (*)();
}
#define NEXUS_WINDOW_PAINTER_CREATE "nexus_window_painter_create"
