// A session's status in the vocabulary every driver speaks (driver/status.h, sessions.h ProgramStatus), as the server
// resolves it: the driver's typed report where it has one, and otherwise what the server works out itself, as it did
// before drivers reported (its activity, its credits, why it is down). "The program that knows its state reports it"
// (Rex's Program Status Protocol); where a harness gives no typed state its driver says the harness's own words, and
// the server never invents a cause either: a down it cannot name is blocked on an error, with the reason it holds.
//
// Pure: no OS, no time. tests/sync/program_status_test.cpp drives it, and the hub (Hub::setStatus) through it.

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "sync/sessions.h"

namespace nexus::sync {

// What the server knows of a session beside its activity and credits (server/supervisor.h): the driver's last typed
// report, if it holds one (cleared when a turn opens, when a working report's turn ends, and when the driver ends);
// whether a down is for a sign-in; why it is down, in the words nexus_bus_status who uses; and how many of its turns
// have finished well, so the hub sees each one end.
struct StatusFacts {
    std::optional<ProgramStatus> reported{};
    bool signedOut = false;
    std::string downWhy{};
    std::uint64_t finished = 0;
    bool operator==(const StatusFacts&) const = default;
};

// The status shown, from the server's facts and `unseenDone` (a turn finished well and no window has viewed the
// session since). In order: out of credits is blocked on credits, named as the window's bubble names it ("Out of
// credits on <account>") with its reset time; a blocked report is the driver's; down is blocked on auth (a sign-in) or
// an error, with why; running work, or a working report, is working (a report's msg kept); an unseen finish is done;
// else idle. A done report is no done by itself: done lasts only until the person sees it (Hub::setStatus).
ProgramStatus resolveStatus(Activity activity, const Credits& credits, const StatusFacts& facts, bool unseenDone);

// The status in one line, as nexus_bus_status who shows it: "working", "done", "idle", or "blocked (auth): <msg>".
std::string statusLine(const ProgramStatus& status);

} // namespace nexus::sync
