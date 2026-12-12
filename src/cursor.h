// The state cursor of an AI's tab: its own line under the last text of the transcript, showing what the AI of
// the session is doing, from the server's state only (AGENTS.md "The state cursor"; sync/client.h cursorOf). The
// broken cursor uses ui_style cursor_down_*; the other states use the scanner, prompt fill or outline.

#pragma once

#include <cstdint>

namespace nexus {

enum class CursorState : std::uint8_t {
    None,   // no cursor: the window shows no server (no --server), or the tab is not an AI's
    Busy,   // a turn is open, starting or stopping: pulsing light blue
    Working, // the harness is waiting for one or more tools
    Idle,   // waiting for the person: steady prompt grey
    Down,   // the AI is down (its driver crashed, keeps failing to start, or has no login): steady red
    Lost,   // the window has lost the server: a hollow outline, never blue and never the idle square (stale)
};

// How the window draws each state (view.cpp; docs/policy.md "The state cursor"; models/GreyCursor.tla LookOf). Grey,
// the solid prompt-grey cell, is drawn for Idle alone, so it always means "stopped and waiting for input" (Glenn,
// 2026-11-30); the pulse is the AI at work; red is broken; the outline is "nexus does not know right now".
enum class CursorLook : std::uint8_t {
    None,       // nothing drawn
    Grey,       // a solid cell in the prompt's grey, steady: stopped, waiting for input
    Pulse,      // the pulsing strip, one cell per active agent: working
    Red,        // a solid red cell, steady: broken
    Outline,    // a hollow cell, a kLostOutlinePoints stroke in the prompt's grey, steady, where Grey stands: unknown
};

// The look of `state`.
CursorLook cursorLook(CursorState state);

// The stroke of the Lost outline, in points before zoom (Glenn, 2026-11-30: "a 1.5 pt stroke, no fill").
constexpr float kLostOutlinePoints = 1.5f;

// An OKLCH colour: lightness in [0, 1], chroma, hue in degrees.
struct Oklch {
    float l = 0;
    float c = 0;
    float h = 0;
};

} // namespace nexus
