// What an entry of the transcript is and says, read from its own text: an account switch, a /merge marker, a bus
// message's sender, a tool line's short label, whether the entry shows. Pure: no Prax, no clock.
//
// Carried from v1.0.80: switchLine (src/model.h:54), busLine (src/bus_line.cpp), bubbleLabels (src/sync/merge.cpp:476),
// peerShown (src/peer_talk.cpp), asksQuestion (src/sync/attention.cpp:50), hiddenEntry (src/view.cpp:4264),
// hideModeKeeps (src/view.h:314), TranscriptStyle::hidesTool, showsNotice and hideModeHides (src/window_app.h:270-305),
// compactToolLabel, tailFilename and lastPathComponent (src/view.cpp:123-172), workLabel (src/view.cpp:5522).
#pragma once

#include "session_cursor.h"

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window {

using Entry = sync::SyncedTranscriptEntry;
using EntryKind = sync::SyncedTranscriptKind;

// What the game says of which entries show (transcript_style of the settings layer, scripts/views/window_transcript.star).
struct EntryRules {
    bool show_tools = true;
    bool show_notices = true;
    std::vector<std::string> hidden_tool_prefixes;
    std::vector<std::string> hidden_notice_fragments;
    // Hide mode's: the kinds it leaves out, the notices it takes for chatter, and whether it folds peer talk away.
    bool hides_tools = false, hides_bus = false, hides_notices = false;
    std::vector<std::string> hide_mode_fragments;
    bool folds_peer_talk = false;

    bool operator==(const EntryRules& o) const;
    bool operator!=(const EntryRules& o) const { return !(*this == o); }
};

// The line an account switch's bubble shows ("Switched to <email>"); empty for any other entry.
std::string_view switch_line(const Entry& e);

struct BusLine {
    std::string_view sender;   // empty when the text names none
    std::string_view body;
};
BusLine bus_line(std::string_view entry_text);

// The marker a merge leaves in its new session, by its text: "Merging rowan.112, rowan.113." or "Closed all: ...".
enum class MergeMarker { None, Merging, ClosedAll };
MergeMarker merge_marker(std::string_view text);

// Whether the last line of a reply asks something.
bool asks_question(std::string_view reply);

enum class PeerTalk {
    Hidden,      // peer talk: nothing in the transcript
    Ask,         // the AI's text that ends a peer turn with a question: shown as the AI's text
    Undecided,   // the question is the last entry and its turn still runs: not known yet whether it ends it
};
// How folded peer talk shows entry `i` of the first `count`, an entry marked peer. `busy`: the AI's turn still runs;
// `growing_peer`: the AI's text still growing, after the last entry, is peer talk.
PeerTalk peer_talk(const std::vector<Entry>& entries, std::size_t count, std::size_t i, bool busy, bool growing_peer);

// Whether the entry is left out, folded peer talk aside. `hide`: hide mode is on.
bool entry_hidden(const Entry& e, const EntryRules& rules, bool hide);

// A tool line's tool ("Read" of "Read: /a/b"), or the whole line when it names none.
struct ToolLine {
    std::string_view tool;
    std::string_view detail;
    bool named = false;   // the line has a ": "
};
ToolLine tool_line(std::string_view text);

// What a tool line shows, uncut: its tool's preview filled, or its tool's prompt and its text, or the line itself.
//   previews: "Read" -> "Read {filename}"; {filename}, {tail_file} and {selection} are the ones there are
//   prompts:  "Bash" -> "$ "
using ToolWords = std::map<std::string, std::string, std::less<>>;
std::string tool_label(std::string_view text, const ToolWords& previews, const ToolWords& prompts);

// The /usage cost report a harness prints as plain text.
bool is_cost_report(std::string_view source);
// Whether entry `i` comes straight after the person's /usage, tool lines between aside.
bool answers_usage(const std::vector<Entry>& entries, std::size_t i);
std::string_view trimmed_line(std::string_view line);

}  // namespace nexus::app::window
