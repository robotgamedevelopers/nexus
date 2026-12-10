#pragma once

// Stay stopped: the one rule the pip and the waking both read (models/StopGrey.tla OpensByItself, PendingShows;
// re-d8dd5c9e, "One rule for all three").
//
// Glenn, 2026-12-09 evening ET: "When I go /stop I want everything to end. No timers. Don't wake up unless I talk to
// you. Also, I don't want other AIs to wake up that AI on messaging. I want to be able to say -- stop this AI now." /
// "stay stopped." / "this way AIs aren't wasting tokens and time when there is nothing to do." And 2026-12-10: "I
// always want to see the grey pip, even if out of credits."; "if an AI is waiting on a process or some job actively,
// they should stay blue for the duration of that wait."
//
// An AI is stopped (Hub::stopped) from the person's stop (Command-Escape, /stop, /stop all, its last session tab
// closed) until the person's own prompt to it. While it is stopped nothing but the person opens a turn of it: its own
// wakes and timers, other AIs' messages and wakes for it, a goal's reminder, a recovery, a limit's wake and its
// harness's own wake are held, never lost, and go once the person has prompted. What runs (a turn, a sub-agent, a
// background program) is shown at work whatever else holds; what is only pending (a wake, a declaration, a prompt that
// waits) is shown at work only while it may open a turn by itself and the account is not out of credits.

namespace nexus::sync {

// Whether something other than the person may open a turn of the AI: never while it is stopped.
constexpr bool opensByItself(bool stopped) { return !stopped; }

// Whether work only pending shows the AI at work (Busy or Working): only while it may open a turn by itself and the
// account is not out of credits. Work that runs always shows; this is never asked of it.
constexpr bool pendingShowsWork(bool stopped, bool creditsOut) { return opensByItself(stopped) && !creditsOut; }

} // namespace nexus::sync
