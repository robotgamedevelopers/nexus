// What the game asks the engine to do (scripts/views/window.star event returns a list of these): one table by name,
// app/engine/window_actions.cpp, and nowhere else. An action is a JSON object with a "do", its name, and that action's
// own fields: {"do": "select_tab", "id": "3"}.
//
// An action the table does not have, or one whose fields are wrong, is refused with a line saying why; the ones after it
// are still carried out, and the frame goes on. The names are the engine's; which input leads to which action is the
// game's alone.
#pragma once

#include "app/sync/sync.h"
#include "app/window/window_shell.h"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class UnifiedWindowEngine;
class WindowEditsWriter;

// Gives a web address to the system's browser; false when it could not.
using OpenUrl = std::function<bool(const std::string& url)>;
class WindowTerminals;

// What an action may act on.
struct WindowActionContext {
    window::WindowShell& shell;
    double now_s = 0.0;                       // the window's clock
    sync::WindowSync* sync = nullptr;         // null: no server
    UnifiedWindowEngine* engine = nullptr;    // null in a test without one
    const WindowEditsWriter* clips = nullptr;                    // what the elements handed over with this event
    const OpenUrl* open_url = nullptr;        // null, or empty: this window opens none
    WindowTerminals* terminals = nullptr;     // null: no server
};

struct WindowActionResult {
    std::size_t asked = 0;                 // the actions in the list: 0 means the game did not take the event
    std::size_t done = 0;                  // those carried out
    std::vector<std::string> refused;      // why each of the others was not
};

// Carries out the JSON list `actions_json` (null is an empty list), in order. While the window is locked, read from the
// shell's lock before the first, only an action marked for it is.
WindowActionResult run_window_actions(const WindowActionContext& context, std::string_view actions_json);

// Whether the table has an action of this name.
bool window_action_known(std::string_view name);

}  // namespace nexus::app::engine
