// Where an AI tab's scanner (the state cursor's strip, the "knight rider" under the transcript, view.cpp) stands among
// the last bubbles: it marks where the AI's attention is (Glenn, 2026-12-01: "Can I get a visible thing going now, when
// AI has not yet processed my stuff (because it's ahead and I need to press naked enter), can we try a visualization
// where the AI cursor (knight rider) is above the text bubbles I just posted?").
//
// The tail of an AI's tab, after its transcript, holds three kinds of bubble the AI has not read:
//   queued   prompts the server holds for the AI's next turn (Tab::queue, the server's state): the AI is ahead of them,
//            and an empty Enter (the nudge, take_queue) gives them to it now;
//   sending  prompts sent but not yet answered by the server (View::outgoing): in a moment they are queued or in the
//            transcript, as the server decides, so they never move the scanner on their own (the client shows the
//            server's state; a guess here would move the scanner twice for one send);
//   held     the person's own messages, kept by a plain Enter in the keyboard profile and not yet given to the AI at all
//            (Tab::held): the empty Enter releases them rather than nudging, so they never move the scanner either.
// With transcript_style.scanner_marks_unread on and prompts queued, the scanner stands above the queued bubbles, between
// what the AI has read and what it has not; the sending and held bubbles stay where they were, after the queued ones,
// so they stand below it too. Off, or with nothing queued, it stands at the end, as before the setting.
//
// A move between the two spots glides: the lamps go from where they were last drawn to where the layout puts them, over
// transcript_style.scanner_move_seconds, eased, so they never jump and no frame is without them. A move that starts
// while one is under way starts from where the lamps are. Reduced motion: no glide, the lamps stand at the new spot in
// the frame the spot changes. Pure: time and the measured places are arguments (models/ScannerPlace.tla, bound by
// scanner_place_walk).

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace nexus {

enum class ScannerSpot : std::uint8_t {
    End,            // after every bubble, as it always stood
    AboveUnread,    // between the transcript and the first queued prompt
};

// The spot for a tab whose server queue holds `queued` prompts, with transcript_style.scanner_marks_unread `marks`.
inline ScannerSpot scannerSpot(bool marks, std::size_t queued) {
    return marks && queued > 0 ? ScannerSpot::AboveUnread : ScannerSpot::End;
}

// What the tail shows, top to bottom (view.cpp draws in this order): the scanner and each bubble after the transcript.
enum class TailItem : std::uint8_t { Scanner, Queued, Sending, Held };

inline std::vector<TailItem> tailOrder(ScannerSpot spot, std::size_t queued, std::size_t sending, bool held) {
    std::vector<TailItem> out;
    if (spot == ScannerSpot::AboveUnread) out.push_back(TailItem::Scanner);
    out.insert(out.end(), queued, TailItem::Queued);
    out.insert(out.end(), sending, TailItem::Sending);
    if (held) out.push_back(TailItem::Held);
    if (spot == ScannerSpot::End) out.push_back(TailItem::Scanner);
    return out;
}

// The glide between spots. Places are px above the bottom edge of the transcript's column, as the last layout put them.
struct ScannerGlide {
    ScannerSpot spot = ScannerSpot::End;
    bool placed = false;    // a spot has been drawn; the first takes its spot with no glide
    double moved = -1e9;    // when the glide under way began; long ago when none
    float from = 0;         // where the lamps stood when it began

    // The frame at `now` stands the scanner at `to`. `drawn` is where its lamps were last drawn (none: not known, as on
    // a tab just shown or at a new text scale; then it takes its spot at once). Returns whether a glide began.
    bool aim(ScannerSpot to, double now, std::optional<float> drawn, bool reduced) {
        // Reduced motion ends any glide under way too: it never resumes when motion comes back.
        if (reduced) {
            settle(to);
            return false;
        }
        if (placed && to == spot) return false;
        const bool glide = placed && drawn.has_value();
        spot = to;
        placed = true;
        moved = glide ? now : -1e9;
        from = drawn.value_or(0);
        return glide;
    }

    // The scanner takes its spot at once, with no glide (a tab just shown, the strip gone, reduced motion).
    void settle(ScannerSpot to) {
        spot = to;
        placed = true;
        moved = -1e9;
    }

    // How far along the glide is at `now`, 0 to 1; 1 when there is none.
    double progress(double now, double seconds, bool reduced) const {
        if (reduced || !(seconds > 0) || now - moved >= seconds) return 1;
        return std::clamp((now - moved) / seconds, 0.0, 1.0);
    }

    bool gliding(double now, double seconds, bool reduced) const { return progress(now, seconds, reduced) < 1; }

    // The ease: smoothstep, starting and ending at rest, so a glide begun or ended reads as a move, never a jump.
    static double ease(double t) { return t * t * (3 - 2 * t); }

    // Where the lamps stand at `now`: `to` is where the layout put the spot at the last layout (none on the glide's
    // first frame, before it is laid out; the lamps stand at `from` then, where they were).
    float at(double now, double seconds, bool reduced, std::optional<float> to) const {
        const double t = progress(now, seconds, reduced);
        if (!to) return from;
        if (t >= 1) return *to;
        return float(from + (*to - from) * ease(t));
    }
};

} // namespace nexus
