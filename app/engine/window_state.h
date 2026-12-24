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
#include <vector>

namespace nexus::app::engine {

struct WindowStateInput {
    const window::WindowShell& shell;
    const sync::WindowSync* sync = nullptr;   // null: no server yet
    float width = 0.0f;                       // the window's size, logical px
    float height = 0.0f;
    std::string cut = {};                     // how much was cut from the shown draft, in the game's words
    std::vector<std::string> sending = {};    // the shown session's messages on their way, oldest first
};

// Each returns one JSON object.
namespace window_sections {
std::string window(const WindowStateInput& in);     // {"width", "height", "platform": "macos"|"linux"|"windows"}
std::string lock(const WindowStateInput& in);       // {"locked"}
std::string link(const WindowStateInput& in);       // {"ready"}: the window holds the server's state
std::string tabs(const WindowStateInput& in);       // {"tabs": [{"id", "kind", "ai", "title"}], "selected": id}
std::string session(const WindowStateInput& in);    // the selected tab's session: {"id", "ai", "hide", "problem", "credits":
                                                    // {"account", "resets"} while it is out of them}, {} for none
// What the state cursor shows: the selected tab's session, {"session", "look": "none"|"grey"|"pulse"|"red"|"outline",
// "agents", "nudges"}, and "others", every other session of the window's tabs, {"session", "look", "agents"}.
std::string cursor(const WindowStateInput& in);
std::string prompt(const WindowStateInput& in);     // {"empty", "focused", "held", "sending", "queued", "images"}
std::string menu(const WindowStateInput& in);       // {"open": "" | "session" | "account" | ...}
std::string modal(const WindowStateInput& in);      // {"open": "" | "secret" | "archive", "covers": it is hand-drawn and covers all}
std::string find(const WindowStateInput& in);       // {"open"}, and while it is: "query", "focus", "current", "total", "capped", "loading"
std::string transcript(const WindowStateInput& in); // {"serial", "session", "what", "selected"}: the last thing asked of it
std::string terminal(const WindowStateInput& in);   // {}
}  // namespace window_sections

// Every section, as {"<name>": <section>, ...}.
std::string window_state_json(const WindowStateInput& in);

}  // namespace nexus::app::engine
