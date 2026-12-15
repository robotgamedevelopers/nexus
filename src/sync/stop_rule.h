#pragma once

// Stay stopped: the one rule the pip and the waking both read (models/StopGrey.tla OpensByItself, PendingShows;
// re-d8dd5c9e, "One rule for all three").
//
// Glenn, 2026-12-09 evening ET: "When I go /stop I want everything to end. No timers. Don't wake up unless I talk to
// you. Also, I don't want other AIs to wake up that AI on messaging. I want to be able to say -- stop this AI now." /
// "stay stopped." / "this way AIs aren't wasting tokens and time when there is nothing to do." And 2026-12-10: "if an
// AI is waiting on a process or some job actively, they should stay blue for the duration of that wait." (Out of
// credits at rest is red, not grey, since 2026-12-12: sync::withCredits.)
//
// An AI is stopped (Hub::stopped) from the person's stop (Command-Escape, /stop, /stop all, its last session tab
// closed) until the person's own prompt to it. While it is stopped nothing but the person opens a turn of it: its own
// wakes and timers, other AIs' messages and wakes for it, a goal's reminder, a recovery, a limit's wake and its
// harness's own wake are held, never lost, and go once the person has prompted. What runs (a turn, a sub-agent, a
// background program) is shown at work whatever else holds; what is only pending (a wake, a declaration, a prompt that
// waits) is shown at work only while it may open a turn by itself and the account is not out of credits.

// Tabula rasa (Glenn, 2026-12-10, ~05:05 ET: "stop clears queued prompts" / "its a blank slate. tabula rasa." / "It
// means stop everything. The only thing not done is clearing the context."): every stop of the person's (Command-Escape,
// /stop, /stop all, the last session tab closed, `nexus-server stop-turn`) is the one blank slate (Hub::blankSlate):
// what could run, fire, wake or continue later is ended or cancelled; the conversation's context is kept.

namespace nexus::sync {

// The one place that decides what of another AI's survives the person's stop: its messages and its wakes for the AI are
// that AI's, and are held (not dropped) until the person prompts (Glenn's ruling pending; flip here alone).
inline constexpr bool kStopHoldsPeerMail = true;

// Whether a prompt waiting for the AI, or written into its stopped turn and given back, outlives the blank slate: only
// another AI's message (`peerMessage`), and only while kStopHoldsPeerMail. The person's queued prompts and given-back
// steers, a goal's command, the server's own prompt and a driver's wake are dropped.
constexpr bool keptByStop(bool peerMessage) { return peerMessage && kStopHoldsPeerMail; }

// Whether something other than the person may open a turn of the AI: never while it is stopped.
constexpr bool opensByItself(bool stopped) { return !stopped; }

// Whether work only pending shows the AI at work (Busy or Working): only while it may open a turn by itself and the
// account is not out of credits. Work that runs always shows; this is never asked of it.
constexpr bool pendingShowsWork(bool stopped, bool creditsOut) { return opensByItself(stopped) && !creditsOut; }

} // namespace nexus::sync
