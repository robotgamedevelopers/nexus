// The window's "Disconnected" card: when it shows, apart from the link and the view so that it runs in unit tests and
// in the walk TLC checks against models/Disconnected.tla. Time is an argument: milliseconds of any one clock that never
// goes back. No OS, no time of its own.
//
// The link decides when the server is lost (sync/redial.h: ended by its server, or not heard for kQuietMs; the window
// reads it as sync::linkLost). Once a window that has heard its server finds it lost, every dashboard tab and every AI
// tab shows one centred card that says so (ui_text.disconnected_label), still, with nothing moving; terminal tabs show
// nothing and keep working, since they run on this machine. The card waits kDisconnectedGraceMs after the loss is
// first seen, so that a handover, whose new server is reached at once, shows nothing; once up it stays up for as long
// as the link is lost (it never blinks), and it goes the frame the link is heard again. The link reconnects by itself
// meanwhile (link/client.h); nothing is asked of the person.

#pragma once

#include <cstdint>

#include "model.h"

namespace nexus::sync {

// The wait from the first frame that finds the link lost to the card. Chosen, not measured: a handover's new server is
// heard well within it on one machine, and it adds one second to a loss the link found by silence (kQuietMs).
constexpr std::uint64_t kDisconnectedGraceMs = 1000;

enum class NoticeState { Live, Grace, Shown };

class DisconnectNotice {
public:
    // One frame's reading of the link at `now`: lost, or heard. A heard link clears the card at once; a lost one shows
    // it once it has been lost for kDisconnectedGraceMs.
    void observe(bool lost, std::uint64_t now);

    NoticeState state() const { return state_; }
    bool shown() const { return state_ == NoticeState::Shown; }
    // Lost and waiting, and the grace is over: the next observe of a lost link shows the card.
    bool graceOver(std::uint64_t now) const;

private:
    NoticeState state_ = NoticeState::Live;
    std::uint64_t since_ = 0;   // with Grace: when the loss was first seen
};

// The tabs that show the card: a dashboard's and an AI's, which show the server's state. Never a terminal's
// (models/Disconnected.tla Covered).
constexpr bool disconnectCovers(TabKind kind) {
    return kind == TabKind::Dashboard || kind == TabKind::AI;
}

} // namespace nexus::sync
