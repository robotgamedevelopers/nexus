// Every size and colour the window draws with, in one place. Sizes are in points (logical px), at a text scale of 1.
//
// Measured from the owner's reference capture (the Claude desktop app, fullscreen on a 2560x1440-point display,
// captured at 2000x1125, so 1 capture px = 1.28 pt): cap heights of 15.5 capture px for body text, 13.5 for the model
// label and 14.5 for the title row, against SF Pro's cap height of 0.705 em. Spacing is written as a multiple of the
// body size so that changing kBodySize keeps the proportions. Colours are sampled from the same capture.

#pragma once

#include "pr/app_input.h"
#include "pr/color.h"

#include "build_parts.h"

namespace nexus::style {

// Type sizes.
constexpr float kBodySize = 28;        // transcript, bubbles, prompt, dim notices
constexpr float kTabSize = 26;         // tab labels (the reference's title row)
constexpr float kLabelSize = 24;       // the notice when there are no AIs
constexpr float kMetaSize = 21;        // "queued" (not in the reference; one step below the label)
constexpr float kTerminalSize = 21;    // a terminal tab's monospaced cells (not in the reference; a guess, at 0.75 of
                                       // the body size, where Prax's terminal app sets 13 px in a smaller window)

// Spacing, as multiples of the body size.
constexpr float kU = kBodySize;
constexpr float kLinePitch = 1.42f * kU;      // 31 capture px between body lines
constexpr float kGap = 1.6f * kU;             // between transcript entries
constexpr float kStripHeight = 3.1f * kU - 6;  // the tab row, where the reference has its title bar; six points
                                               // shorter than 3.1 u (t-compact-header), the tabs' own height unchanged
constexpr float kBubblePadX = 1.07f * kU;
constexpr float kBubblePadY = 0.75f * kU;
constexpr float kBubbleRadius = 0.9f * kU;
constexpr float kBubbleMaxPercent = 83;       // of the column
constexpr float kPromptHeight = 2.9f * kU;    // the prompt box with one line of text
constexpr float kPromptRadius = 0.72f * kU;
constexpr float kPromptPadX = 0.8f * kU;      // the box's sides to the text and to its end
constexpr float kPromptGap = 0.72f * kU;      // between the prompt's items
constexpr float kPromptMaxLines = 8;          // the prompt grows to this many lines, then scrolls
constexpr float kColumnInset = 0.6f * kU;     // above the first transcript entry
// A tool line: one compact line, monospaced and dim, cut at the column's edge; tool lines in a row stand close
// together.
// Not in the reference; chosen by eye.
constexpr float kToolSize = 0.78f * kBodySize;
constexpr float kToolPitch = 1.3f * kToolSize;
constexpr float kToolGap = 0.3f * kU;
// The state cursor: a block the height of a line of body text and about a character wide, on its own line just under
// the last text (kCursorGap below it in place of kGap). Not in the reference; chosen by eye.
constexpr float kCursorHeight = 1.0f * kU;
constexpr float kCursorRadius = 0.12f * kU;
constexpr float kCursorGap = 0.5f * kU;

// The person's text scale, set from the keyboard (view.cpp kTextKeys) for every tab at once. It multiplies every size
// above, so all text, spacing and radii scale together, as changing kBodySize would. It moves in steps of
// kTextScaleStep between kTextScaleMin and kTextScaleMax.
constexpr float kTextScaleStep = 0.1f;
constexpr float kTextScaleMin = 0.5f;
constexpr float kTextScaleMax = 2.0f;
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
#if NEXUS_PROCESSES
constexpr int kDefaultTextSteps = 0;
#else
constexpr int kDefaultTextSteps = -2;
#endif
static_assert(kDefaultTextSteps >= -kTextStepsDown && kDefaultTextSteps <= kTextStepsUp);

// On a regular-width screen without a desktop's window (an iPad), the prompt box and the transcript's column stand at
// this share of the policy's prompt width (prompt_style.width), centred where they stood, so that their edges still
// line up: 10% narrower, at the owner's ask. View::columnScale carries it; main_ios.cpp sets it from the size class.
constexpr float kRegularWidthColumn = 0.9f;

// Widths, as percentages of the window width.
constexpr float kColumnPercent = 80;          // transcript (the reference's 54.1% widened at the owner's ask)
constexpr float kPromptPercent = 82;          // prompt box, a little wider than the column, as in the reference

// Colours.
constexpr PrColor rgb(unsigned hex) {
    return PrColor{float((hex >> 16) & 0xFF) / 255.0f, float((hex >> 8) & 0xFF) / 255.0f, float(hex & 0xFF) / 255.0f,
        1};
}
constexpr PrColor kBackground = rgb(0x181818);
constexpr PrColor kStrip = rgb(0x1b1b1b);
constexpr PrColor kStripLine = rgb(0x373737);
constexpr PrColor kInk = rgb(0xf3f3f3);
constexpr PrColor kNotice = rgb(0x9e9e9e);
constexpr PrColor kFaint = rgb(0x8c8c8c);
constexpr PrColor kMeta = rgb(0x707070);
constexpr PrColor kPromptFill = rgb(0x303030);
constexpr PrColor kPromptBorder = rgb(0x3a3a3a);
constexpr PrColor kSelection = rgb(0x3d5a80);  // selected prompt text (not in the reference)

// The overlay window (macOS, the default; --windowed gives a normal opaque window instead): borderless, over the whole
// screen that has the pointer (menu bar included), above other apps and their fullscreen Spaces, shown and hidden by a
// global hotkey, in the manner of iTerm2's hotkey window.
constexpr float kOverlayOpacity = 0.60f;    // alpha of the window background; what is behind shows through, dimmed
constexpr float kOverlayStripFill = 1.0f;     // alpha of the tab strip's fill over that background
constexpr bool kOverlayBlur = false;          // true blurs what is behind (Prax's Blur backdrop); off: plain alpha
constexpr bool kOverlayAccessory = true;      // no Dock icon or app switcher entry while the overlay runs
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

// The hotkey, by key position: Command-backtick (the key left of 1, which also types the tilde; macOS's virtual key
// 0x32), Alt-backtick on a PC keyboard. Command-backtick is macOS's "move focus to next window" key, which this
// registration takes over while nexus runs.
constexpr PrAppHotkey kOverlayHotkey{.code = PrAppKeyCode_Backquote, .modifiers = kCommand};

} // namespace nexus::style
