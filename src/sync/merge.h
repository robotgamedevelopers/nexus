// /merge (docs/merge.md): every tab of one AI made one session. Typed in any of the AI's tabs, it archives all of the
// AI's sessions (never deletes them: a load undoes it), opens one new session marked by a light blue "Merging" bubble,
// waits for each session's live turn to end (never stopping one, never asking), interleaves every session's
// transcript by time into one stream with each line attributed as <ai>.<session id>, and runs one summary pass over
// that whole stream on the AI's own harness and account. The new session starts at the highest model and effort
// found among the sessions merged (a per-harness ranking kept as data: policy config "merge"), opens with the summary,
// and goes on in that tab. A merge that fails says so in the new session and loads the archived sessions back.
//
// This file is the pure part, with no store, process or clock (time is an argument): the interleave, the trim from the
// stream's oldest end, the choice of model and effort, the words of the prompts, and the merge's state machine
// (Run, which also carries /close all: every session archived and one fresh one left, with no summary), which
// models/Merge.tla specifies and tests/sync/merge_walk.cpp binds to it. The hub carries out what Run
// decides (Hub::startMerge, Hub::serveMerges).

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "model.h"
#include "sync/sessions.h"

namespace nexus::sync::merge {

// A session's name in the merged transcript and the opening, "<ai>.<id>" ("rowan.112").
std::string label(std::string_view ai, SessionId id);
// The session a label names, for this AI; 0 when it names none.
SessionId labelled(std::string_view ai, std::string_view label);

// One session's transcript as the interleave takes it: its label, its entries oldest first, when each was stored (ms
// of the server's wall clock, parallel to `entries`; 0, or missing at the end, for an entry from before entries had a
// time), and the prompts still queued in it, never sent.
struct Stream {
    std::string label;
    std::vector<EntryRef> entries;
    std::vector<std::uint64_t> ms;
    std::vector<std::string> queued;
};

// One line of the merged transcript.
struct Line {
    std::string label;
    std::uint64_t ms = 0;       // when, as the interleave ordered it (0: not known)
    EntryKind kind = EntryKind::Notice;
    std::string text;
    bool queued = false;        // a prompt left queued, never sent
};

// Every stream's entries in one order by time. An entry with no time takes the time of the entry before it in its own
// session, so a session's own order always stands; entries at the same time keep the order of the streams given, then
// their own. Open entries (still growing) and empty ones are left out; each session's queued prompts follow its last
// entry.
std::vector<Line> interleave(const std::vector<Stream>& streams);

// A line as the summary pass reads it: "[rowan.112 20:41Z] person: ..." (its later lines indented by two spaces).
// A line with no time reads "[rowan.112 --:--Z]".
std::string render(const Line& line);

// The merged transcript as one text within `budget` bytes (its lines rendered, with a line naming each new UTC day).
// Too big, it is cut from the OLDEST end of the one stream, never per session: first the oldest tool lines (all but
// those in the newest quarter of the stream), then the oldest lines of any kind, until it fits; a line alone past
// the budget keeps its newest part. `left` gets how many lines were left out (0: none), and the text then opens with
// a line saying so.
std::string within(const std::vector<Line>& lines, std::size_t budget, std::size_t* left = nullptr);

// The per-harness ranking of models and efforts, kept as data (policy/rules/config.json "merge" "ranking"; docs/merge.md):
// `models` are patterns ordered lowest to highest, where `*` stands for any run of characters and case is ignored. A
// model's rank is the index of the most specific pattern it matches (the most characters that are not `*`; on a tie,
// the higher index). `efforts` are effort levels, lowest to highest. A session with no model of its own (empty or
// "default") runs the harness's default: it ranks below every model named, and so does an empty effort.
struct Ranking {
    std::vector<std::string> models;
    std::vector<std::string> efforts;
};
// The rank of `model`: -1 for the harness's default (empty or "default"), -2 for a model no pattern matches.
int modelRank(const Ranking& ranking, std::string_view model);
// The rank of `effort`: -1 for none (empty), -2 for a level the ranking does not name.
int effortRank(const Ranking& ranking, std::string_view effort);
// Whether `text` matches `pattern` (`*` any run, case ignored).
bool matches(std::string_view pattern, std::string_view text);

// A session's model and effort, with the label of the session it came from.
struct Setting {
    std::string label;
    std::string model;
    std::string effort;
};
struct Choice {
    bool ok = false;
    std::string model;
    std::string effort;
    std::string why;            // refused: why, in words that say how to fix it
};
// The highest model and the highest effort among `settings`, each on its own (Glenn, 2026-12-08: the new session starts
// on "the HIGHEST model and effort found among the merged tabs"), for harness `harness` with `ranking` (none: the
// harness has no ranking, and the merge is refused). A model or effort the ranking does not name refuses it too, naming
// the session, so a merge never quietly starts lower than a session it took in. With `efforts` given (the levels the
// harness lists for the chosen model), an effort the model does not take falls to the highest it does that is no
// higher. None of the sessions with a model of their own: the harness's default (empty).
Choice highest(std::string_view harness, const std::optional<Ranking>& ranking, const std::vector<Setting>& settings,
               const std::function<std::vector<std::string>(const std::string& model)>& efforts = {});

// The new session's name to begin with (Glenn, 2026-12-08: "merged" "(or whatever the AI wants to call it.
// lowercase)").
inline constexpr char kMergedName[] = "merged";
// The summary pass's session, archived once the pass is done.
inline constexpr char kSummaryName[] = "merge summary";
// A merged session's name as nexus keeps it: lowercased (ASCII letters; anything else as it is).
std::string lowered(std::string_view name);

// The text of the "Merging" bubble's entry: a notice marked compaction whose text starts with kBubblePrefix and names
// the sessions merged ("Merging rowan.112, rowan.113."), from which a server that restarts mid-merge takes it up again.
// The window draws it as its words, transcript_style.compaction.merging (a window from before draws "Compacted").
inline constexpr char kBubblePrefix[] = "Merging ";
// /close all (docs/merge.md, "/close all"; Glenn, 2026-12-08: "clears all sessions for the current AI", then "/close
// all"): every session of the AI archived, and one fresh session left, its bubble "Closed all: rowan.112, rowan.113."
// (drawn as transcript_style.compaction.closed_all). The same machine (Run with `fresh`), with no summary pass.
inline constexpr char kClosedPrefix[] = "Closed all: ";
std::string bubbleText(const std::vector<std::string>& labels, bool closeAll = false);
// The labels a bubble's text names; empty for text that is no merge or close-all bubble's. `closeAll`, when given,
// says which it is.
std::vector<std::string> bubbleLabels(std::string_view text, bool* closeAll = nullptr);
bool isBubble(const SessionEntry& entry);

// The one summary pass's prompt: what to write, organised by piece of work and not by session, then the merged
// transcript (`transcript`, already within the budget; `left` lines left out of its oldest end).
std::string summaryPrompt(std::string_view ai, const std::vector<std::string>& labels, const std::string& transcript,
                          std::size_t left);
// The new session's opening, exactly as specified: "You are <ai>.<new id>. You have now merged into one session, from
// <ai>.<id>, <ai>.<id>, ..." then the summary; then, after it, background work carried over (`carried`, one line each,
// already in the AI's ledger) and how the session is named.
std::string opening(std::string_view ai, SessionId made, const std::vector<std::string>& labels,
                    const std::string& summary, const std::vector<std::string>& carried = {});

// ---- The state machine (models/Merge.tla) ----

enum class Phase { Waiting, Compacting, Done, Failed };
const char* phaseName(Phase phase);

// What the hub carries out after a step of Run, in this order: archive each of `archive` (a session whose live turn
// has ended), load each of `load` (a failed merge's sessions back), start the one summary pass (`summarize`), open the
// new session with the summary (`open`), and tell the new session the merge failed (`failed`).
struct Effects {
    std::vector<SessionId> archive;
    std::vector<SessionId> load;
    bool summarize = false;
    bool open = false;
    bool failed = false;
};

class Run {
public:
    // A merge of `sources` (every live session of the AI, in id order) into the new session; `fresh` (/close all): no
    // summary pass, the new session is done once every session is archived.
    explicit Run(std::vector<SessionId> sources, bool fresh = false);
    // Each session not yet archived whose live turn has ended (`busy` false) is archived; once every one is, the one
    // summary pass starts. Nothing in Done or Failed.
    Effects tick(const std::function<bool(SessionId)>& busy);
    // A session of the merge was archived or closed by someone else (the person's Command-W): it counts as archived.
    void gone(SessionId id);
    // The summary pass ended: with text, the new session opens with it (Done); without, the merge fails.
    Effects summarized(bool ok);
    // The merge failed (the store refused a step, the new session was closed, the summary's session went down, ...):
    // every session it archived is loaded back. Nothing once Done or Failed.
    Effects fail();
    // The server started again mid-merge: nothing in memory survived, so a pass started is started again from the
    // transcripts as they stand (never two passes in one server life); what was archived stays archived.
    void restarted();

    Phase phase() const { return phase_; }
    const std::vector<SessionId>& sources() const { return sources_; }
    const std::set<SessionId>& archived() const { return archived_; }
    bool fresh() const { return fresh_; }
    bool isArchived(SessionId id) const { return archived_.contains(id); }
    unsigned passes() const { return passes_; }     // summary passes started in this server life

private:
    std::vector<SessionId> sources_;
    bool fresh_ = false;
    std::set<SessionId> archived_;
    Phase phase_ = Phase::Waiting;
    unsigned passes_ = 0;
};

} // namespace nexus::sync::merge
