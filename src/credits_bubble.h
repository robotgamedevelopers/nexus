// The "Out of credits" bubble (Glenn, 2026-11-30: "It is important to show a dark red bubble "Out of credits" with bold
// white text when an AI is out of credits.", "This is a regular output bubble, align left.", "but you can outline it
// thin with a nice red outline if you want.", and of the reset line "This part should not be bold."). While the
// server says an AI is out of credits (sync/sessions.h Credits, server/credits.h), its tab shows one such bubble under
// the transcript, in the place and shape of a notice's bubble, on the AI's left edge, whatever hide mode hides; it is
// never a transcript entry, so it never stacks, and it goes when the credits come back (models/OutOfCredits.tla).
// view.cpp draws it. Pure: the time is an argument.

#pragma once

#include "ui_settings.h"

#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>

namespace nexus {

// Three lines, left-aligned (Glenn, 2026-11-30: "Please make the email address the second line in the middle, not
// bold."): "Out of credits" (ui_text credits_out) bold, then the account that ran out, by its email, else its name,
// regular (no such line when the server named none: an older server); then the reset (ui_text credits_resets_at),
// regular, when the harness gave a reset time. The ink is ui_colors credits_ink, white. It is a status display, never a
// transcript entry (Glenn: "that's not output, it's a status display").
//
// Its fill (ui_colors credits_fill, #831a18) is dark red: white text on it is 9.9:1 (WCAG AAA; oklch(0.40 0.14 27)).
// Its outline (credits_outline, #ea3d38), a brighter red, the down cursor's (oklch(0.62 0.21 27)), is drawn inside the
// bubble's own rounded edge, ui_style credits_outline_width points wide before zoom (1).
//
// The account-switch bubble beside it (Glenn, 2026-11-30: "If you auto switch to another account, show it to me", in
// "light blue, bold white text", whose words are "Switched to <account email>"): a transcript entry, the server's
// switch notice, drawn in this bubble's shape and place, one line in bold switch_ink (white), "Switched to <email>"
// (its name where no email is configured), shown in hide mode too. It is an event, so it stays in the transcript; the
// red bubble is a state at the transcript's foot. Its fill (switch_fill, #1479b0) is a light blue: white text on it is
// 4.8:1 (WCAG AA; oklch(0.55 0.12 240)); its outline (switch_outline, #5cb4ef, oklch(0.74 0.12 240)) a lighter blue
// of the same hue, as wide as the red one's.

// What the bubble shows, as the server says it (sync::Credits while out): when the credits reset (Unix seconds, 0: the
// harness did not say) and the account that ran out (empty: not named).
struct CreditsShown {
    std::uint64_t resetAt = 0;
    std::string account;
    bool operator==(const CreditsShown&) const = default;
};

// The reset line in the local time `local`: `pattern` (ui_text credits_resets_at, "Resets at {weekday} {day} {month},
// {hour12}:{minute} {ampm}") with the clock's names (config.json clock), as "Resets at Mon 1 Dec, 4:00 AM". It also
// fills {year} and {hour24}.
std::string resetsAtLine(const std::tm& local, std::string_view pattern, const UiClockNames& names);

// The same for a reset at `resetAt`, Unix seconds, in this machine's time zone; empty when the harness gave no reset
// time (0), so none is ever made up.
std::string resetsAtLine(std::uint64_t resetAt, std::string_view pattern, const UiClockNames& names);

} // namespace nexus
