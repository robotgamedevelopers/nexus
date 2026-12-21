// /merge for nexus v2 (docs/merge.md): every session of one AI made one. Ported from v1's pure part
// (src/sync/merge.h, v1 #1209, #1242, #1293, #1302): the interleave by time, the trim from the stream's oldest end,
// the choice of the highest model and effort (a per-harness ranking kept as data), the words of the summary pass's
// prompt and of the opening, and the merge's state machine Run (which also carries /close all).
//
// What v2 changes, and why (app/merge/models/AppMerge.tla is the specification):
// - A busy source is stopped and archived in the very step that starts the merge, never waited for (Glenn,
//   2026-12-10: "Yes it should stop."; "when the user says do it, we do it"). Run has no waiting on a busy session.
// - Archiving is one way in v2 (app/bus/bus.h, AppBus ArchivedStaysArchived; roadmap v2-merge-keeps-archived): no
//   outcome of a merge, failure, /clear, a closed pass or a restart included, un-archives a source. Where v1 loaded
//   the sources back on a real failure, v2 leaves them archived and says so in the new session, which stays open as an
//   ordinary session, naming the work it stopped and giving back, word for word, the prompts its stop dropped.
//
// No store, process or clock here: time is an argument. app/merge/coordinator.h carries out what Run decides.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::merge {

using SessionId = std::uint64_t;

// A session's name in the merged transcript and the opening, "<ai>.<id>" ("rowan.112").
std::string label(std::string_view ai, SessionId id);
// The session a label names, for this AI; 0 when it names none.
SessionId labelled(std::string_view ai, std::string_view label);

// Who wrote a transcript entry.
enum class EntryKind { Person, AI, Tool, Bus, Notice };

struct Entry {
    EntryKind kind = EntryKind::Notice;
    std::string text;
    bool closed = true;     // false: still growing, left out of the merge
};

// One session's transcript as the interleave takes it: its label, its entries oldest first, when each was stored (ms
// of the server's wall clock, parallel to `entries`; 0, or missing at the end, for an entry with no time), and the
// prompts still queued in it, never sent.
struct Stream {
    std::string label;
    std::vector<Entry> entries;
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
// their own. Open entries and empty ones are left out; each session's queued prompts follow its last entry.
std::vector<Line> interleave(const std::vector<Stream>& streams);

// Every break a model may read as a new line (CR, LF, CRLF, VT, FF, NEL, U+2028, U+2029) made "\n  ", so nothing an
// entry holds can stand at a line's start and read as a line of its own (v1 sync::summaryLines, audit BUS-1).
std::string summaryLines(std::string_view text);

// A line as the summary pass reads it: "[rowan.112 20:41Z] person: ..." (its later lines indented by two spaces).
// A line with no time reads "[rowan.112 --:--Z]".
std::string render(const Line& line);
// The start of a rendered line: "[rowan.112 20:41Z] person: ".
std::string prefixOf(const Line& line);

// The merged transcript as one text of at most `budget` bytes, exactly (its lines rendered, with a line naming each new
// UTC day). Too big, it is cut from the OLDEST end of the one stream, never per session: first the oldest tool lines
// (all but those in the newest quarter), then the oldest lines of any kind; a line alone past the budget keeps its
// newest part. `left` gets how many lines were left out, and the text then opens with a line saying so.
std::string within(const std::vector<Line>& lines, std::size_t budget, std::size_t* left = nullptr);

// The bytes `text` takes as a JSON string's contents, at most. The summary pass's prompt is kept to kPromptLine of the
// driver's line (kDriverLine), room left for the rest of the line.
std::size_t escapedSize(std::string_view text);
inline constexpr std::size_t kDriverLine = 1u << 20;
inline constexpr std::size_t kPromptLine = kDriverLine - 64 * 1024;

// The per-harness ranking of models and efforts, kept as data (policy config "merge" "ranking"; docs/merge.md 4).
// `models`: family patterns lowest to highest (`*` any run, case ignored; the most specific pattern wins, on a tie the
// higher index; no catch-all, so an unranked model refuses). Within a family the higher version wins, then the higher
// `variants` entry. `efforts`: lowest to highest. `defaultModel`/`defaultEffort`: what a session with none runs, when
// the harness's catalog does not say.
struct Ranking {
    std::vector<std::string> models;
    std::vector<std::string> efforts;
    std::vector<std::string> variants{};
    std::string defaultModel{};
    std::string defaultEffort{};
};
// What the harness's own catalog says: its default model, every model it lists, each alias's full id, what an alias
// runs as, each model's default effort and the efforts each takes. Empty: it says nothing.
struct Catalog {
    std::string defaultModel;
    std::vector<std::string> order;
    std::map<std::string, std::string> resolved;
    std::map<std::string, std::string> values;
    std::map<std::string, std::string> defaultEfforts;
    std::map<std::string, std::vector<std::string>> efforts;
};
int family(const Ranking& ranking, std::string_view model);
std::vector<unsigned long> version(std::string_view model);
int effortRank(const Ranking& ranking, std::string_view effort);
bool matches(std::string_view pattern, std::string_view text);

struct Setting {
    std::string label;
    std::string model;
    std::string effort;
};
struct Choice {
    bool ok = false;
    std::string model;          // empty: the harness's default, which stays the AI's own
    std::string effort;
    std::string why;            // refused: why, in words that say how to fix it
    std::string note;           // taken: a setting left at the harness's default, and why (for the server log)
};
// The highest model and the highest effort among `settings`, each on its own; never a downgrade (docs/merge.md 4).
Choice highest(std::string_view harness, const std::optional<Ranking>& ranking, const std::vector<Setting>& settings,
               const Catalog& catalog = {});

// The new session's name to begin with (Glenn, 2026-12-08: "merged" "(or whatever the AI wants to call it.
// lowercase)").
inline constexpr char kMergedName[] = "merged";
// The summary pass's session, archived once the pass is done.
inline constexpr char kSummaryName[] = "merge summary";
// A merged session's name as nexus keeps it: lowercased (ASCII letters; anything else as it is).
std::string lowered(std::string_view name);

// The bubble's text: "Merging rowan.112, rowan.113." or, for /close all, "Closed all: rowan.112, rowan.113.".
inline constexpr char kBubblePrefix[] = "Merging ";
inline constexpr char kClosedPrefix[] = "Closed all: ";
std::string bubbleText(const std::vector<std::string>& labels, bool closeAll = false);
std::vector<std::string> bubbleLabels(std::string_view text, bool* closeAll = nullptr);

// The one summary pass's prompt: what to write, organised by piece of work and not by session, then the merged
// transcript (`transcript`, already within the budget; `left` lines left out of its oldest end).
std::string summaryPrompt(std::string_view ai, const std::vector<std::string>& labels, const std::string& transcript,
                          std::size_t left);
// The new session's opening, exactly as specified: "You are <ai>.<new id>. You have now merged into one session, from
// <ai>.<id>, <ai>.<id>, ..." then the summary; then how the session is named.
std::string opening(std::string_view ai, SessionId made, const std::vector<std::string>& labels,
                    const std::string& summary);

// ---- The state machine (app/merge/models/AppMerge.tla) ----

// Archiving: the merge has started and not every source is archived yet (only ever seen across a crash or a refused
// step: a start archives every source in its own step). Compacting: the one summary pass runs. Done, Failed: ended.
enum class Phase { Archiving, Compacting, Done, Failed };
const char* phaseName(Phase phase);
bool phaseFrom(std::string_view name, Phase& out);

// What the coordinator carries out after a step of Run, in this order: for each of `archive`, stop the session's work
// (its turn, child agents, background work, queue) and then archive it, never waiting; start the one summary pass
// (`summarize`); open the new session with the summary (`open`); say the merge failed (`failed`).
struct Effects {
    std::vector<SessionId> archive;
    bool summarize = false;
    bool open = false;
    bool failed = false;
};

class Run {
public:
    // A merge of `sources` (every live session of the AI, in id order) into the new session; `fresh` (/close all): no
    // summary pass, the new session is done once every session is archived.
    explicit Run(std::vector<SessionId> sources, bool fresh = false);

    // Every source not yet archived is stopped and archived now, busy or not (never waited for); once every one is,
    // the one summary pass starts (or, fresh, the merge is done). Compacting with no pass in this server life (after
    // restarted()): the pass starts again, once. Nothing in Done or Failed.
    Effects tick();
    // The coordinator archived `id` (its stop and archive went through).
    void archived(SessionId id);
    // A source was archived or closed by someone else (the person's Command-W): it counts as archived.
    void gone(SessionId id);
    // The summary pass ended: with text, the new session opens with it (Done); without, the merge fails.
    Effects summarized(bool ok);
    // A real error (a step refused, the pass could not run): Failed. Archived sources stay archived (one way).
    Effects fail();
    // /clear in the new session, or the pass's session closed by the person: the merge ends as /close all, with no
    // summary (a pass running is dropped) and nothing un-archived. Done.
    void makeFresh();
    // The server started again mid-merge: a pass started is started again from the transcripts as they stand (never
    // two passes in one server life); what was archived stays archived.
    void restarted();
    // Rebuild from a durable record (the coordinator's resume): `archived` as kept, `phase` as kept.
    void restore(Phase phase, bool fresh, const std::set<SessionId>& archived);

    Phase phase() const { return phase_; }
    const std::vector<SessionId>& sources() const { return sources_; }
    const std::set<SessionId>& archivedSet() const { return archived_; }
    bool fresh() const { return fresh_; }
    bool isArchived(SessionId id) const { return archived_.count(id) != 0; }
    bool ended() const { return phase_ == Phase::Done || phase_ == Phase::Failed; }
    unsigned passes() const { return passes_; }     // summary passes started in this server life

private:
    void settle();

    std::vector<SessionId> sources_;
    bool fresh_ = false;
    std::set<SessionId> archived_;
    Phase phase_ = Phase::Archiving;
    unsigned passes_ = 0;
};

} // namespace nexus::app::merge
