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

// A line as the summary pass reads it: "[rowan.112 20:41Z] person: ..." (its later lines indented by two spaces, at
// every break a model may read as one: sync::summaryLines).
// A line with no time reads "[rowan.112 --:--Z]".
std::string render(const Line& line);
// The start of a rendered line: "[rowan.112 20:41Z] person: ".
std::string prefixOf(const Line& line);

// The merged transcript as one text of at most `budget` bytes, exactly (its lines rendered, with a line naming each new
// UTC day).
// Too big, it is cut from the OLDEST end of the one stream, never per session: first the oldest tool lines (all but
// those in the newest quarter of the stream), then the oldest lines of any kind, until it fits; a line alone past
// the budget keeps its newest part. `left` gets how many lines were left out (0: none), and the text then opens with
// a line saying so.
std::string within(const std::vector<Line>& lines, std::size_t budget, std::size_t* left = nullptr);

// The bytes `text` takes as a JSON string's contents, at most (every control character, quote, backslash, U+2028 and
// U+2029 escaped): what a prompt adds to the driver's line, which may be at most kDriverLine bytes (docs/driver-protocol.md,
// driver::kMaxLineBytes). The summary pass's prompt is kept to kPromptLine of it, room left for the rest of the line.
std::size_t escapedSize(std::string_view text);
inline constexpr std::size_t kDriverLine = 1u << 20;
inline constexpr std::size_t kPromptLine = kDriverLine - 64 * 1024;

// The per-harness ranking of models and efforts, kept as data (policy/rules/config.json "merge" "ranking"; docs/merge.md).
// `models` are family patterns ordered lowest to highest, where `*` stands for any run of characters and case is
// ignored; a model belongs to the most specific pattern it matches (the most characters that are not `*`; on a tie, the
// higher index), and no pattern catches every model, so a model nobody ranked refuses the merge rather than ranking
// lowest. Within a family the higher version wins (the numbers in the model's full id, a date of eight digits or more
// left out: claude-opus-5-5 above claude-opus-4-1, gpt-5.4 above gpt-5.1), then the higher `variants` entry it holds
// (a substring such as "[1m]", lowest first). Two different models still level after all that cannot be ordered, and
// refuse the merge. `efforts` are effort levels, lowest to highest. `defaultModel` and `defaultEffort`, when the
// harness's catalog does not say, name what a session with none of its own (empty or "default") runs.
struct Ranking {
    std::vector<std::string> models;
    std::vector<std::string> efforts;
    std::vector<std::string> variants{};
    std::string defaultModel{};
    std::string defaultEffort{};
};
// What the harness's own catalog says (Responder::catalog): its default model, each alias's full id ("opus" ->
// "claude-opus-5-5"), each model's default effort and the efforts each takes. Empty: it says nothing.
struct Catalog {
    std::string defaultModel;                       // its "default" (none: the harness picks it, not known)
    std::vector<std::string> order;                 // every model it lists
    std::map<std::string, std::string> resolved;
    std::map<std::string, std::string> values;      // what an alias runs as ("fable" -> "claude-fable-5-2[1m]")
    std::map<std::string, std::string> defaultEfforts;
    std::map<std::string, std::vector<std::string>> efforts;
};
// The family of `model` (the index of its pattern), -1 for a model no pattern matches.
int family(const Ranking& ranking, std::string_view model);
// The version of a model's full id: its runs of digits before any "[", runs of eight digits or more (dates) left out.
std::vector<unsigned long> version(std::string_view model);
// The rank of `effort`, -1 for a level the ranking does not name.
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
    std::string model;          // empty: every session runs the harness's default, which stays the AI's own
    std::string effort;
    std::string why;            // refused: why, in words that say how to fix it
    std::string note;           // taken: a setting left at the harness's default, and why (for the server log)
};
// The highest model and the highest effort among `settings`, each on its own (Glenn, 2026-12-08: the new session starts
// on "the HIGHEST model and effort found among the merged tabs"), for harness `harness` with `ranking` (none: the
// harness has no ranking, and the merge is refused). A session's default is resolved first (the catalog's, else the
// ranking's). One that cannot be (the harness picks it) is never downgraded: a named model or effort is taken over it
// only when provably at or above every one the catalog lists, else the setting stays the harness's default (empty),
// and Choice::note says so.
// A model or effort the ranking does not name, or two models it cannot order, refuses too, naming the sessions, so a
// merge never quietly starts lower than a session it took in. An effort the chosen model does not take (the catalog's
// list for it) falls to the highest it does that is no higher.
Choice highest(std::string_view harness, const std::optional<Ranking>& ranking, const std::vector<Setting>& settings,
               const Catalog& catalog = {});

// What a harness's model catalog (Responder::catalog, its JSON) says: empty for none, or one that says nothing.
Catalog catalogOf(const std::string& json);

// A session's model and effort as another AI reads them (nexus_bus_status show sessions and who <name>): the session's
// own, or "default" for the harness's default; each followed, in brackets, by what it runs as when `catalog` says so
// ("opus (claude-opus-5-5)", "default (high)": the default effort of the model it runs). A default the catalog does not
// name (the harness picks it) is "default" alone, never a guess. Words only: no tab, newline or carriage return.
struct SettingWords {
    std::string model;
    std::string effort;
};
SettingWords settingWords(const Catalog& catalog, std::string_view model, std::string_view effort);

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
// A message held for session `source` (Hub::heldKey) that a merge moved to its new session: the source holds it no
// more while the counter is odd (moved), and holds it again once it is even (a failed merge gave it back).
inline std::string movedKey(SessionId source, const std::string& id) {
    return "nexus:merge-moved:" + std::to_string(source) + ":" + id;
}
// The new session's copy of a moved message, given back to its source by a failed merge: the new session holds it no
// more.
inline std::string mailBackKey(SessionId made, const std::string& id) {
    return "nexus:merge-mail-back:" + std::to_string(made) + ":" + id;
}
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
    // A session the merge archived was loaded back (Command-L): it stays open, out of the merge, never archived again,
    // and a failure has nothing to bring back for it.
    void loadedBack(SessionId id);
    const std::set<SessionId>& back() const { return back_; }
    // The summary pass ended: with text, the new session opens with it (Done); without, the merge fails.
    Effects summarized(bool ok);
    // The merge failed (the store refused a step, the new session was closed, the summary's session went down, ...):
    // every session it archived is loaded back. Nothing once Done or Failed.
    Effects fail();
    // /clear in the new session (docs/merge.md): the merge goes on as /close all, with no summary: a pass running is
    // dropped and, every session archived, it is done.
    void makeFresh();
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
    std::set<SessionId> back_;
    Phase phase_ = Phase::Waiting;
    unsigned passes_ = 0;
};

} // namespace nexus::sync::merge
