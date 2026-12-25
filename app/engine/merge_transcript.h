#pragma once
// /merge's pure transcript work (v1.0.80 src/sync/merge.{h,cpp}): interleave every source session's entries by time,
// render them so no entry can pass for another session's line, trim the one stream from its oldest end, and frame the
// summary pass's prompt and the merged session's opening. No store, process or clock (time is an argument).
//
// Deviations, all from v2's transcript shape: entries carry their kind and stored time with them (at_ms), so a stream
// takes entries directly instead of a parallel time array, and every transcript item is sealed (no open entries to
// leave out); v2 has no tool entry kind, so the trim's tool-output-first rule is kept in shape but rarely fires; peer
// AI text renders as a Bus "message", as v1 marks another AI's words.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "app/drivers/sessions.h"

namespace nexus::app::engine::merge {

using TranscriptItem = drivers::SessionSnapshot::TranscriptItem;
using Kind = TranscriptItem::Kind;

// A session's name in the merged transcript and the opening, "<ai>.<id>" ("rowan.112").
std::string label(std::string_view ai, std::uint64_t id);
// The session a label names, for this AI; 0 when it names none.
std::uint64_t labelled(std::string_view ai, std::string_view label);

// One session's transcript as the interleave takes it: its label, its entries oldest first, and the prompts still
// queued in it, never sent.
struct Stream {
    std::string label;
    std::vector<const TranscriptItem*> entries;  // oldest first
    std::vector<std::string> queued;             // prompts left queued, never sent
};

// One line of the merged transcript.
struct Line {
    std::string label;
    std::uint64_t ms = 0;  // when, as the interleave ordered it (0: not known)
    Kind kind = Kind::Notice;
    std::string text;
    bool queued = false;  // a prompt left queued, never sent
    bool peer = false;    // another AI's words: rendered as a Bus "message"
};

// Every stream's entries in one order by time. An entry with no time takes the time of the entry before it in its own
// session, so a session's own order always stands; entries at the same time keep the order of the streams given, then
// their own. Empty ones are left out; each session's queued prompts follow its last entry.
std::vector<Line> interleave(const std::vector<Stream>& streams);

// A line as the summary pass reads it: "[rowan.112 20:41Z] person: ..." (its later lines indented by two spaces, at
// every break a model may read as one). A line with no time reads "[rowan.112 --:--Z]".
std::string render(const Line& line);
// The start of a rendered line: "[rowan.112 20:41Z] person: ".
std::string prefixOf(const Line& line);

// The merged transcript as one text of at most `budget` bytes, exactly (its lines rendered, with a line naming each new
// UTC day). Too big, it is cut from the OLDEST end of the one stream, never per session: first the oldest tool lines
// (all but those in the newest quarter of the stream), then the oldest lines of any kind, until it fits; a line alone
// past the budget keeps its newest part. `left` gets how many lines were left out (0: none), and the text then opens
// with a line saying so.
std::string within(const std::vector<Line>& lines, std::size_t budget, std::size_t* left = nullptr);

// The bytes `text` takes as a JSON string's contents, at most (every control character, quote, backslash, U+2028 and
// U+2029 escaped): what a prompt adds to the driver's line, which may be at most kDriverLine bytes. The summary
// pass's prompt is kept to kPromptLine of it, room left for the rest of the line.
std::size_t escapedSize(std::string_view text);
inline constexpr std::size_t kDriverLine = 1u << 20;
inline constexpr std::size_t kPromptLine = kDriverLine - 64 * 1024;

// The one summary pass's prompt: what to write, organised by piece of work and not by session, then the merged
// transcript (`transcript`, already within the budget; `left` lines left out of its oldest end).
std::string summaryPrompt(std::string_view ai, const std::vector<std::string>& labels, const std::string& transcript,
                          std::size_t left);

// The new session's opening, exactly as specified: "You are <ai>.<new id>. You have now merged into one session, from
// <ai>.<id>, <ai>.<id>, ..." then the summary; then how the session is named.
std::string opening(std::string_view ai, std::uint64_t made, const std::vector<std::string>& labels,
                    const std::string& summary);

// The new session's name to begin with ("merged" "(or whatever the AI wants to call it. lowercase)").
inline constexpr char kMergedName[] = "merged";
// The summary pass's session, archived once the pass is done.
inline constexpr char kSummaryName[] = "merge summary";
// A merged session's name as nexus keeps it: lowercased (ASCII letters; anything else as it is).
std::string lowered(std::string_view name);

// The text of the "Merging" bubble's entry ("Merging rowan.112, rowan.113."), from which a server that restarts
// mid-merge takes it up again. /close all's is "Closed all: rowan.112, rowan.113.".
inline constexpr char kBubblePrefix[] = "Merging ";
inline constexpr char kClosedPrefix[] = "Closed all: ";
std::string bubbleText(const std::vector<std::string>& labels, bool closeAll = false);

}  // namespace nexus::app::engine::merge
