// Reference geometry for the native window, in points at text scale 1. Keep
// the historic names for callers. The shipped profile supplies their values.
#pragma once

#include "pr/app_input.h"
#include "pr/color.h"

#include "build_parts.h"
#include "ui_settings.h"

namespace nexus::style {

// Type sizes.
constexpr float kBodySize = UiMetrics{}.body_size;        // transcript, bubbles, prompt, dim notices
constexpr float kTabSize = ui_default::geometry::tab_size;         // tab labels (the reference's title row)
constexpr float kTerminalSize = UiMetrics{}.terminal_size;    // a terminal tab's monospaced cells (not in the reference; a guess, at 0.75 of
                                       // the body size, where Prax's terminal app sets 13 px in a smaller window)

// Spacing at the reference body size.
constexpr float kU = kBodySize;
constexpr float kLinePitch = UiMetrics{}.line_pitch;      // 31 capture px between body lines
constexpr float kStripHeight = ui_default::tab_style::height;  // the tab row, where the reference has its title bar; six points
                                               // shorter than 3.1 u (t-compact-header), the tabs' own height unchanged
constexpr float kBubblePadX = ui_default::geometry::bubble_padding_x;
constexpr float kBubblePadY = UiMetrics{}.bubble_padding_y;
constexpr float kBubbleRadius = ui_default::transcript_style::radius;
constexpr float kPromptHeight = ui_default::prompt_style::height;    // the prompt box with one line of text
constexpr float kPromptRadius = ui_default::prompt_style::radius;
constexpr float kPromptPadX = ui_default::prompt_style::padding_x;      // the box's sides to the text and to its end
constexpr float kPromptGap = ui_default::prompt_style::gap;      // between the prompt's items
constexpr float kPromptMaxLines = ui_default::prompt_style::max_lines;          // the prompt grows to this many lines, then scrolls
// A tool line: one compact line, monospaced and dim, cut at the column's edge; tool lines in a row stand close
// together.
// Not in the reference; chosen by eye.
constexpr float kToolSize = UiMetrics{}.tool_size;
constexpr float kToolPitch = ui_default::geometry::tool_pitch;
constexpr float kToolGap = ui_default::transcript_style::tool_gap;
// The state cursor: a block the height of a line of body text and about a character wide, on its own line just under
// the last text (ui_style cursor_gap below it). Not in the reference; chosen by eye.
constexpr float kCursorHeight = ui_default::prompt_style::caret_height;
constexpr float kCursorRadius = ui_default::prompt_style::caret_radius;

// The person's text scale, set from the keyboard (view.cpp kTextKeys) for every tab at once. It multiplies every size
// above, so all text, spacing and radii scale together, as changing kBodySize would. It moves in steps of
// kTextScaleStep between kTextScaleMin and kTextScaleMax.
constexpr float kTextScaleStep = UiMetrics{}.zoom_step;
constexpr float kTextScaleMin = UiMetrics{}.zoom_min;
constexpr float kTextScaleMax = UiMetrics{}.zoom_max;
constexpr int kTextStepsDown = int((1 - kTextScaleMin) / kTextScaleStep + 0.5f);   // steps from 1 down to the minimum
constexpr int kTextStepsUp = int((kTextScaleMax - 1) / kTextScaleStep + 0.5f);     // steps from 1 up to the maximum

// The text scale after `steps` steps from 1 (negative is smaller).
constexpr float textScale(int steps) {
    return 1 + float(steps) * kTextScaleStep;
}

// The steps a window starts at until the person sets a scale (tab_order.h loadTextScale). 0 on a desktop. On iOS and
// iPadOS -2 (0.8): text there is set in points as on the Mac, but a 13-inch iPad has 132 points to the inch at about
// 45 cm against a Mac display's 109 at about 70 cm, so the same size looks about 1.25 times as large; 0.8 matches the
// Mac's. A phone, at 153 points to the inch and closer still, is nearer -3; its own form (docs/ios.md) will say.
constexpr float kZoomSteps =
    ((NEXUS_PROCESSES ? UiMetrics{}.default_zoom_desktop : UiMetrics{}.default_zoom_mobile) - 1) / kTextScaleStep;
constexpr int kDefaultTextSteps = int(kZoomSteps + (kZoomSteps < 0 ? -0.5f : 0.5f));
static_assert(kDefaultTextSteps >= -kTextStepsDown && kDefaultTextSteps <= kTextStepsUp);


// Widths, as percentages of the window width.
constexpr float kPromptPercent = ui_default::prompt_style::width;          // prompt box, a little wider than the column, as in the reference

// Colours.
constexpr PrColor rgb(unsigned hex) {
    return PrColor{float((hex >> 16) & 0xFF) / 255.0f, float((hex >> 8) & 0xFF) / 255.0f, float(hex & 0xFF) / 255.0f,
        1};
}

// The overlay window (macOS, the default; --windowed gives a normal opaque window instead): borderless, over the whole
// screen that has the pointer (menu bar included), above other apps and their fullscreen Spaces, shown and hidden by a
// global hotkey, in the manner of iTerm2's hotkey window.
constexpr float kOverlayOpacity = ui_default::overlay_opacity;     // alpha of the window background: fully opaque (Glenn, 2026-12-04: "100% opacity the end. go.")
constexpr float kOverlayStripFill = ui_default::geometry::overlay_strip_fill;     // alpha of the tab strip's fill over that background
// Command and Option, by key position, so that the overlay's keys are the same on every keyboard (AGENTS.md): Command
// is the key directly left of the space bar, which is Command on a Mac and Alt on a PC keyboard (never Control, which
// terminals need); Option is the key left of that, Option on a Mac and the Windows key on a PC.
#if defined(__APPLE__)
constexpr PrAppModifierFlags kCommand = PrAppModifierFlag_Super;
constexpr PrAppModifierFlags kOption = PrAppModifierFlag_Alt;
constexpr const char* kCommandName = "Command";
// How the policy names keys for this keyboard (window.star _help_config): "macos" draws the Mac's symbols (also on iPad),
// "linux" and "windows" the words a PC keyboard prints ("Alt+Shift+/").
constexpr const char* kKeyboardPlatform = "macos";
#elif defined(_WIN32) || defined(__linux__)
// Windows and Linux: Alt is Command, the Windows (Super) key is Option.
constexpr PrAppModifierFlags kCommand = PrAppModifierFlag_Alt;
constexpr PrAppModifierFlags kOption = PrAppModifierFlag_Super;
constexpr const char* kCommandName = "Alt";
#if defined(_WIN32)
constexpr const char* kKeyboardPlatform = "windows";
#else
constexpr const char* kKeyboardPlatform = "linux";
#endif
#else
#error "nexus: no Command and Option mapping for this platform in src/style.h; add one by key position (AGENTS.md)"
#endif
// The modifier a modifier key holds, as Prax pairs them (Shift, Control, Alt, and Meta for the Super flag); none for
// another key. So the key that is Command here is the one whose flag is kCommand: Meta (Command) on a Mac, Alt on a PC
// keyboard. Letting go of it ends what lasts while Command is held (view.cpp routeSessionMenu).
constexpr PrAppModifierFlags modifierOfKey(PrAppKey key) {
    switch (key) {
        case PrAppKey_Shift: return PrAppModifierFlag_Shift;
        case PrAppKey_Control: return PrAppModifierFlag_Control;
        case PrAppKey_Alt: return PrAppModifierFlag_Alt;
        case PrAppKey_Meta: return PrAppModifierFlag_Super;
        default: return 0;
    }
}
constexpr bool isCommandKey(PrAppKey key) { return modifierOfKey(key) == kCommand; }

// The hotkey, by key position: Command-backtick (the key left of 1, which also types the tilde; macOS's virtual key
// 0x32), Alt-backtick on a PC keyboard. Command-backtick is macOS's "move focus to next window" key, which this
// registration takes over while nexus runs.
constexpr PrAppHotkey kOverlayHotkey{.code = PrAppKeyCode_Backquote, .modifiers = kCommand};

} // namespace nexus::style
