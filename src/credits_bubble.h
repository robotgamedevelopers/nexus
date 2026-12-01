// The "Out of credits" bubble (Glenn, 2026-11-30: "It is important to show a dark red bubble "Out of credits" with bold
// white text when an AI is out of credits.", "This is a regular output bubble, align left.", "but you can outline it
// thin with a nice red outline if you want.", and of the reset line "This part should not be bold."). While the
// server says an AI is out of credits (sync/sessions.h Credits, server/credits.h), its tab shows one such bubble under
// the transcript, in the place and shape of a notice's bubble, on the AI's left edge, whatever hide mode hides; it is
// never a transcript entry, so it never stacks, and it goes when the credits come back (models/OutOfCredits.tla).
// view.cpp draws it. Pure: the time is an argument.

#pragma once

#include "cursor.h"

#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>

namespace nexus {

// Three lines, left-aligned (Glenn, 2026-11-30: "Please make the email address the second line in the middle, not
// bold."): "Out of credits" bold white; then the account that ran out, by its email, else its name, regular white (no
// such line when the server named none: an older server); then "Resets at <date and time>", regular white, when the
// harness gave a reset time. It is a status display, never a transcript entry (Glenn: "that's not output, it's a
// status display").
inline constexpr std::string_view kOutOfCredits = "Out of credits";

// What the bubble shows, as the server says it (sync::Credits while out): when the credits reset (Unix seconds, 0: the
// harness did not say) and the account that ran out (empty: not named).
struct CreditsShown {
    std::uint64_t resetAt = 0;
    std::string account;
    bool operator==(const CreditsShown&) const = default;
};

// Its fill, dark red: white text on it is 9.9:1 (WCAG AAA; sRGB #831a18).
constexpr Oklch kCreditsFill{0.40f, 0.14f, 27};
// Its outline, a brighter red, the down cursor's (sRGB #ea3d38), drawn inside the bubble's own rounded edge.
constexpr Oklch kCreditsOutline{0.62f, 0.21f, 27};
// The outline's width, in points before zoom.
constexpr float kCreditsOutlinePoints = 1.0f;

// The account-switch bubble beside it (Glenn, 2026-11-30: "If you auto switch to another account, show it to me", in
// "light blue, bold white text", whose words are "Switched to <account email>"): a transcript entry, the server's
// switch notice, drawn in this bubble's shape and place, one line in bold white, "Switched to <email>" (its name where
// no email is configured), shown in hide mode too. It is an event, so it stays in the transcript; the red bubble is a
// state at the transcript's foot. Its fill, a light blue: white text on it is 4.8:1 (WCAG AA; sRGB #1479b0).
constexpr Oklch kSwitchFill{0.55f, 0.12f, 240};
// Its outline, a lighter blue of the same hue (sRGB #5cb4ef), as wide as the red one's, inside its rounded edge.
constexpr Oklch kSwitchOutline{0.74f, 0.12f, 240};

// The second line, regular weight, white: "Resets at <date and time>" in the local time `local`, short and readable,
// as "Resets at Mon 1 Dec, 4:00 AM".
std::string resetsAtLine(const std::tm& local);

// The second line for a reset at `resetAt`, Unix seconds, in this machine's time zone; empty when the harness gave no
// reset time (0), so none is ever made up.
std::string resetsAtLine(std::uint64_t resetAt);

} // namespace nexus
