// What the window engine asks of the window's painter (roadmap row 4.3): the Prax window (app/window_prax) is one.
//
// The engine stays free of Prax: it holds a painter through this interface, and the application module's window side
// (engine/engine_entry.cpp) gives it the Prax painter when the build has one. So nexus-engine, the server's child and
// Nexus.app's own process link no Prax, and only the window child's application module does, through app/window_prax.
//
// The painter draws what the game describes: it calls the game's Starlark through `call_view` and draws the tree it
// returns. The engine gives it the window's own state (its tabs, which is selected) and the settings layer; every word,
// colour, size and choice is the game's.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace nexus::app::engine {

// Calls `fn` of the game's `module` with `args_json`; the result's JSON in `out`, or false with the reason in `out`.
using ViewCall = std::function<bool(const std::string& module, const std::string& fn, const std::string& args_json,
                                    std::string& out)>;

struct WindowPaint {
    ViewCall call_view;
    std::string state_json;     // the window's own state: {"tabs": [{"id", "kind", "ai", "title"}], "selected": id}
    std::string layer_json;     // the settings layer's settings, {} for none
    std::string script_error;   // the game's last compile error, empty for none
    double time_s = 0.0;        // the window's clock
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
    std::uint32_t band_px = 0;  // the rows from the top that the painter draws (the window's header)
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

class WindowPainter {
public:
    virtual ~WindowPainter() = default;

    // Draws the band over the frame; false with the reason when nothing was drawn (the frame is left as it was).
    virtual bool paint(const WindowPaint& frame, std::string& error) = 0;

    // Whether the painter takes this pointer event (it falls in what it drew, or a press it took is held). If it does,
    // and the person chose a tab with it, `chosen_tab` is that tab's id as the state named it.
    virtual bool pointer(const WindowPointer& event, double time_s, std::optional<std::string>& chosen_tab) = 0;
};

}  // namespace nexus::app::engine
