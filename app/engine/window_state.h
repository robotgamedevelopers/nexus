// The window's own state as the game reads it (scripts/views/window.star frame and event), small JSON: one named section
// for each part of the window, each made by one function in a file of its own (app/engine/window_sections/<name>.cpp).
//
// The game is called again only when this text, the settings layer or a script changed (app/engine/window_host.h), so a
// section holds what decides the picture and nothing that ticks: no clock, no count of frames. Long data (a
// transcript's text, terminal cells, image bytes, a draft) never goes here: its element reads it through WindowFacts.
//
// While the window is locked only `window`, `lock` and `link` are made: nothing of the conversation, not even a tab's
// name, reaches the game.
#pragma once

#include "app/sync/sync.h"
#include "app/window/window_shell.h"

#include <string>

namespace nexus::app::engine {

class WindowSecrets;

struct WindowStateInput {
    const window::WindowShell& shell;
    const sync::WindowSync* sync = nullptr;   // null: no server yet
    float width = 0.0f;                       // the window's size, logical px
    float height = 0.0f;
    const WindowSecrets* secrets = nullptr;   // null: no server, or a test without one
};

// Each returns one JSON object.
namespace window_sections {
std::string window(const WindowStateInput& in);     // {"width", "height", "platform": "macos"|"linux"|"windows", "version"}
std::string lock(const WindowStateInput& in);       // {"locked"}, and while it is {"prompting", "reason", "detail"}
std::string link(const WindowStateInput& in);       // {"ready"}: the window holds the server's state
std::string tabs(const WindowStateInput& in);       // {"tabs": [{"id", "kind", "ai", "title"}], "selected": id}
std::string session(const WindowStateInput& in);    // the selected tab's session: {"id", "ai"}, {} for none
std::string prompt(const WindowStateInput& in);     // {"empty", "focused"}
std::string menu(const WindowStateInput& in);       // {"open": "" | "session" | "account" | ..., "sessions": [{"id", "name", "look", "shown"}]}: the selected AI tab's live
                                                    // sessions, newest first; look: "grey" | "pulse" | "red" | "outline"
std::string modal(const WindowStateInput& in);      // {"open": "" | "help" | "secret" | "archive", "session": the archive question's}
std::string secrets(const WindowStateInput& in);    // what the server asks for and the sign-ins (window_secrets.h facts_json)
std::string find(const WindowStateInput& in);       // {"open"}
std::string terminal(const WindowStateInput& in);   // {}
}  // namespace window_sections

// Every section, as {"<name>": <section>, ...}.
std::string window_state_json(const WindowStateInput& in);

}  // namespace nexus::app::engine
