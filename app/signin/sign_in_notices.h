// The window's sign-in notices, one per session (models/SignInNotice.tla): what a sign-in or an account switch is doing,
// or why it did not happen, shown at the end of that session's transcript. Every notice has an end (the owner, 2026-12-01:
// "the notice about sign-in is stuck on my screen. DO NOT DO THIS"):
//   - the person's next action in the session's tab (a key, typed text, a paste, an account switch) ends it, whatever
//     its kind; a notice written in answer to that action is written after, and shows;
//   - a progress notice ("Signing in to ...", "Switching accounts ...", "Waiting for the server ...") also ends when
//     the sign-in or switch it describes is no longer running, with or without an action;
//   - a lost link ends them all.
// No OS, no time, no Prax: src/frame_host.cpp keeps one, writes a notice where a sign-in step answers, and sweeps the
// progress notices each frame.

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace nexus::app::signin {

enum class SignInNoticeKind : std::uint8_t {
    Progress,   // a sign-in or a switch is running; ends with it, or on the person's next action
    Outcome,    // what happened, or why nothing did; ends on the person's next action
};

struct SignInNotice {
    std::string text;
    SignInNoticeKind kind = SignInNoticeKind::Outcome;
};

struct SignInNotices {
    // By session id; none empty.
    std::map<std::uint64_t, SignInNotice> shown;

    // A notice for `session`; an empty text ends the one it has.
    void progress(std::uint64_t session, std::string text) { put(session, std::move(text), SignInNoticeKind::Progress); }
    void outcome(std::uint64_t session, std::string text) { put(session, std::move(text), SignInNoticeKind::Outcome); }
    void end(std::uint64_t session) { shown.erase(session); }
    // The person acted in the tab that shows `session`: its notice ends.
    void personActed(std::uint64_t session) { shown.erase(session); }
    // The progress notices of the sessions whose sign-in or switch `running` no longer holds end.
    void sweep(const std::function<bool(std::uint64_t)>& running);
    void clear() { shown.clear(); }
    std::string_view text(std::uint64_t session) const;
    const SignInNotice* find(std::uint64_t session) const;

private:
    void put(std::uint64_t session, std::string text, SignInNoticeKind kind);
};

} // namespace nexus::app::signin
