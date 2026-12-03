// Mail from the sprint for an AI of this server: the one sender in no roster whose mail is admitted
// (models/BusSprintMail.tla, docs/accounts.md "Mail from the sprint"). The sprint is nova-sprint's run, on the message
// bus as `sprint`: it sends each AI it deals to its deals, its nags and the results of its work, and an AI that never
// sees them is never woken by a deal. By the subject nova-sprint gives each message (modules/run/notices.go, push.go and
// edges.go), and the line each of its notices starts with:
// - NUDGE, the repeating nag (a dealt card not taken yet, or cards merging too long: the MERGING line rides as a NUDGE):
//   counted and logged, never a turn: never shown, never written to the store and never kept. A SPRINT message (one
//   tick's notices of several subjects) carries its nags as NUDGE and MERGING lines: they are dropped from it the same
//   way, and one that held nothing else is quiet too;
// - DEAL, and a SPRINT message with a DEAL line: taken first by the sprint helper's wake (tools/sprint; nova-sprint's
//   wake takes each deal the message makes this AI and puts take's receipt, TAKEN with the brief, or its refusal, in
//   that line's place), then a turn. A deal that was not taken is shown as the sprint wrote it, and why, never dropped;
// - any other subject (WITHDRAWN, STOP, RETURNED, STREAM LANDED, STREAM DONE WITH FAILURES, NEEDS YOU, EXPIRED,
//   ANSWERED, TAKEN OVER, and any nova-sprint adds later): a turn, as it came.
#pragma once

#include "command.h"
#include "server/bus_listener.h"

#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::server {

// The sprint's name on the message bus: nova-sprint's run hooks and sends as it.
inline constexpr std::string_view kSprintBusName = "sprint";

// Who a message for an AI of this server is from, as its admission goes (BusInbox::receive): a sender whose name holds
// '/', or a message filtered before (`retained`), is filtered; the sprint's is admitted, whatever any roster says; any
// other sender's is the roster's to decide (BusGrants::sender): an AI's is a turn, anyone else's is filtered.
enum class BusAdmit { Filter, Sprint, Roster };
BusAdmit busAdmit(std::string_view from, bool retained);

enum class SprintMail { Quiet, Take, Turn };
struct SprintSorted {
    SprintMail kind = SprintMail::Turn;
    std::string body;       // what the AI may be shown: the message's body without its nag lines
    std::uint64_t nags = 0; // the nag lines it held
};
// A message from the sprint, by its subject and its lines, as the comment above says.
SprintSorted sortSprintMail(std::string_view subject, std::string_view body);

// The deal a line of a deal's body makes `ai`, as nova-sprint's wake reads it (modules/verbs/hook.go takeLine): the
// card's reference in "nova-sprint take <ref> --epoch <epoch> --as <ai>", the two flags in either order; "" for any other
// line, and for a reference that is not <card>@<generation> in nova's name characters (Nexus's note repeats it).
std::string sprintTakeRef(std::string_view line, std::string_view ai);

// What the sprint helper reads to take a message's deals: wake, with the message on its standard input as nova-bus hook
// gives one to its --exec (the id, the sender, the reply id or -, the subject and the body, tab-separated and escaped).
std::string sprintWakeRequest(const BusMessage& message);

// What `ai` is shown of a message from the sprint: the sprint's text, and Nexus's own words about it, which the AI is
// shown after the sprint's text and apart from it (sync/bus_envelope.h), never as the sprint's.
struct SprintShown {
    std::string text;
    std::string note;
    bool operator==(const SprintShown&) const = default;
};

// The message as `ai` is shown it, from how the helper's wake ended: wake's line, each deal it took with take's receipt
// in its place. A deal it did not take is shown as the sprint wrote it, and why (the note): when the helper could not
// run or its answer does not read, the whole message as it came; a deal nova-sprint refused, its refusal in its place
// and the deal at the end of the text; a deal with no time left in wake, its line as it was. `seconds` is the helper's
// deadline.
SprintShown sprintTaken(std::string_view ai, const BusMessage& message, const CommandResult& wake, int seconds);

class SprintDesk {
public:
    using Runner = std::function<nexus::CommandResult(const nexus::Command&, int, std::string_view)>;
    using Spawn = std::function<std::future<nexus::CommandResult>(std::function<nexus::CommandResult()>)>;
    // Under nova-bus's 8 s for one delivery (BusListeners), so that a deal is shown in the delivery that took it; over
    // wake's own 5 s for its takes.
    static constexpr int kTakeSeconds = 6;

    // helper: nexus-sprint's absolute path; services: the services.json it runs nova-sprint as (its `nova-sprint run`
    // service's command and environment). The helper runs with no environment, as a driver runs it for nexus_sprint.
    // With no helper or runner, a deal is shown as it came, saying it was not taken. spawn: a walk's or a test's, so
    // that a take ends when it says; empty, std::async. report: where the nags' count is logged.
    SprintDesk(std::string helper, std::string services, Runner run, Spawn spawn = {},
               std::function<void(const std::string&)> report = {});

    enum class Step { Quiet, Wait, Show };
    // A message from the sprint to `ai`, whose directory is `dir`: Quiet (acknowledge it, and show and keep nothing),
    // Wait (its take runs: ask again on a later pass), or Show (what the AI is shown, in *shown). Its nag lines are
    // counted once, and logged as the count reaches 1, 2, 4, 8... for that AI. A message asked about again gets the same
    // answer, and its take runs once, until a message of another id comes for that AI; one of another id waits for a
    // take still running, so that two never run for one AI.
    Step receive(const std::string& ai, const std::string& dir, const BusMessage& message, SprintShown* shown);
    // The nag lines counted for `ai`.
    std::uint64_t nags(const std::string& ai) const;
    // The message of `ai` whose take has started, or "".
    std::string taking(const std::string& ai) const;
    // Seconds the rehook may run: show, then a hook that reads every stream's origin (tools/sprint rehook.go, 90 s).
    static constexpr int kRehookSeconds = 100;
    // The AI's own sprint hook, kept across a new bus hook (models/SprintHook.tla Rehook, HookSurvivesRestart): called
    // when the server's bus hook for `ai` claims its name (BusListeners::setClaimed), it runs `nexus-sprint rehook <ai>
    // <services.json>` off the poll loop. The helper hooks the AI in again, in the role its row holds, only when the AI
    // hooked and has not unhooked since: never a row the AI unhooked or never hooked. Its line is logged (report, from
    // the job's thread). With no helper or runner, nothing is run.
    void rehook(const std::string& ai);

private:
    struct Take {
        std::string id;
        std::future<CommandResult> wake;
        std::optional<SprintShown> shown;
    };
    void count(const std::string& ai, const BusMessage& message, std::uint64_t nags);
    std::string helper_, services_;
    Runner run_;
    Spawn spawn_;
    std::function<void(const std::string&)> report_;
    std::map<std::string, Take> takes_;
    std::vector<std::future<CommandResult>> rehooks_; // each rehook still running, or done and not yet let go
    std::map<std::string, std::uint64_t> nags_;
    std::map<std::string, std::string> counted_; // each AI's last message whose nags are counted
};

} // namespace nexus::server
