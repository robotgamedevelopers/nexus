// The window's own state as the game reads it (scripts/views/window.star frame and event), small JSON: one named section
// for each part of the window, each made by one function in a file of its own (app/engine/window_sections/<name>.cpp).
//
// The game is called again only when this text, the settings layer or a script changed (app/engine/window_host.h), so a
// section holds what decides the picture and nothing that ticks with the frames: no count of them, no animation's time.
// The clock is the one thing that moves by itself, once a second, as v1.0.80 asked its rules (src/window_clock.h). Long data (a
// transcript's text, terminal cells, image bytes, a draft) never goes here: its element reads it through WindowFacts.
//
// While the window is locked only `window`, `lock`, `link` and `text` are made: nothing of the conversation, not even a tab's
// name, reaches the game.
#pragma once

#include "app/sync/sync.h"
#include "app/window/window_shell.h"

#include <ctime>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::engine {

class WindowTerminals;   // app/engine/window_terminals.h

// The person's calendar now, in their own time zone (v1.0.80: src/window_clock.h WindowCalendar).
struct WindowCalendar {
    int weekday = 0;   // from Sunday, 0
    int day = 1, month = 1, year = 1970, hour = 0, minute = 0, second = 0;
};
// nullopt when the system cannot say.
std::optional<WindowCalendar> local_calendar(std::time_t at);

// What of the screen's camera housing lies over the window, logical px from the window's top left (v1.0.80:
// src/platform_mac.mm displayNotch).
struct WindowNotch {
    float left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f;
};

class WindowSecrets;

// The link to a server on another machine, while this window has not had its first state yet or has lost it.
struct WindowLinkElsewhere {
    std::string host;
    bool connected = false;
    std::string problem;    // why the latest attempt failed; empty while one is on its way
};

struct WindowStateInput {
    const window::WindowShell& shell;
    const sync::WindowSync* sync = nullptr;   // null: no server yet
    float width = 0.0f;                       // the window's size, logical px
    float height = 0.0f;
    std::optional<WindowCalendar> calendar{};   // none: the window shows no clock
    std::optional<WindowNotch> notch{};         // none: nothing covers the window
    std::optional<WindowLinkElsewhere> elsewhere{};   // none: core's own server child, on this machine
    const WindowSecrets* secrets = nullptr;   // null: no server, or a test without one
    std::string version{};                      // this nexus's own
    std::vector<std::string> sending = {};    // the shown session's messages on their way, oldest first
    const WindowTerminals* terminals = nullptr;   // null: no server
};

// Each returns one JSON object.
namespace window_sections {
std::string window(const WindowStateInput& in);     // {"width", "height", "platform": "macos"|"linux"|"windows", "version"};
                                                    // with a camera housing over it, "notch": {"left", "top", "right", "bottom"}
std::string clock(const WindowStateInput& in);      // {"weekday" (Sunday 0), "day", "month" (from 1), "year", "hour",
                                                    // "minute", "second"}, {} for none
std::string lock(const WindowStateInput& in);       // {"locked"}, and while it is {"prompting", "reason", "detail"}
std::string link(const WindowStateInput& in);       // {"ready", "holds", "refusal"}: the window holds the server's state, its Disconnected card stands; of a server on
                                                    // another machine also {"host", "phase": "connecting"|"connected"|
                                                    // "failed", "problem"}
std::string tabs(const WindowStateInput& in);       // {"tabs": [{"id", "kind", "ai", "title"}], "selected": id}; a
                                                    // server's dashboard has its "url" and "profile" too, the selected
                                                    // AI's "account": {"label", "auto"}; "layout": [[id, group]] once
                                                    // the person moved a tab into another group
std::string dashboard(const WindowStateInput& in);  // {"home", "reload"}: how often each was asked (app/window/dashboard_page.h)
std::string text(const WindowStateInput& in);       // {"steps"}: the text scale the person chose, {} for none
std::string session(const WindowStateInput& in);    // the selected tab's session: {"id", "ai", "hide", "problem", "goal", "credits":
                                                    // {"account", "email", "label", "resets"} while it is out of them, "compacting": true while its
                                                    // context is compacted, "device_code": what the person types on its sign-in's page}, {} for none
// What the state cursor shows: the selected tab's session, {"session", "look": "none"|"grey"|"pulse"|"red"|"outline",
// "agents", "nudges"}, and "others", every other session of the window's tabs, {"session", "look", "agents"}.
std::string cursor(const WindowStateInput& in);
std::string prompt(const WindowStateInput& in);     // {"empty", "focused", "held", "sending", "queued", "images", "failures"}
std::string menu(const WindowStateInput& in);       // {"open": "" | "session" | "account" | ..., "sessions": [{"id", "name", "look", "shown"}]}: the selected AI tab's live
                                                    // sessions, newest first; look: "grey" | "pulse" | "red" | "outline"
// The open picker (scripts/views/window_pickers.star), {} for none: {"kind", "value": the lit row, "" for the one it opens
// on}, and by its kind "model", "effort", "catalog": {"order", "models": {id: [efforts]}, "contexts": {id: {"family", "context"}}, "resolved",
// "default_efforts"}; or "archived": [{"id", "label"}], "archived_end"; or "account", "accounts" (linked_accounts_json's).
std::string picker(const WindowStateInput& in);
// An AI's archived sessions, newest first, [{"id", "label"}]; [] with no server.
std::string archived_sessions_json(const sync::WindowSync* sync, const std::string& ai);
// The accounts linked to an AI, [{"name", "label", "email", "needs_sign_in"}]; null when the server has not told of it.
std::string linked_accounts_json(const sync::WindowSync* sync, const std::string& ai);
std::string modal(const WindowStateInput& in);      // {"open": "" | "help" | "secret" | "archive" | "logout", "session": the archive
                                                    // question's; "account" and "label": the logout question's}
std::string secrets(const WindowStateInput& in);    // what the server asks for and the sign-ins (window_secrets.h facts_json)
std::string find(const WindowStateInput& in);       // {"open"}, and while it is: "query", "focus", "current", "total", "capped", "loading"
std::string transcript(const WindowStateInput& in); // {"serial", "session", "what", "selected"}: the last thing asked of it
std::string terminal(const WindowStateInput& in);   // {"served", "tabs": {id: {"problem", "ended"}}}
}  // namespace window_sections

// Every section, as {"<name>": <section>, ...}.
std::string window_state_json(const WindowStateInput& in);

}  // namespace nexus::app::engine
