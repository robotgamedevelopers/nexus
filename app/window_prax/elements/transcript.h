// `transcript`: a session's conversation, one column of items, newest at the bottom, in its panel. It reads the entries
// itself (WindowFacts::transcript), lays out only those in sight, and draws each as the game's look for its kind says.
// No node of the game's is made for an entry, and no Starlark runs for one.
//
// Carried from v1.0.80 src/view.cpp: transcript() (:5575-5777), declareItem and the work group (:5338-5560), detailNotice
// (:2114), joinedReply (:189), the records of Part::Transcript, PanelColumn, Column, Conversation and Tools. The items are
// app/window/transcript_items.h's, the text reply.h's, the scrolling and selecting transcript_motion.h's.
//
//   {"kind": "transcript", "key", "session": "7", "hide": true, "compacting": false,
//    "column": {...}, "looks": {"ai", "person", "notice", "bus", "tool", "switch", "compaction"}, "rules": {...},
//    "cards": {...}, "motion": {...}, "children": [...]}
//
//   children   nodes under the entries and the reply still growing, in order (bubble.h, ...), on the AI's side
//   waiting    what the person said that is no entry yet, in order, on the person's side
//   bar        the state's lights (scanner.h) on the line of the last text: {"node", "margin_top" (under what stands
//              above), "margin_first" (with nothing above), "margin_broken" (a red one), "margin_bottom", "beside":
//              {"left", "right", "bottom", "glow"}}. It has a line of its own under the AI's text; when the last thing is
//              the person's, it shares that line, as long as it is not too wide for it
//   goal       goal.h, over the conversation
//   flash      {"peak", "seconds", "sending": [text, ...]}: a message just sent is brighter for a moment, where it
//              stands as an entry, on a display with room above SDR white. `sending` is what is on its way now
//   compacting the harness compacts the AI's context now: one bubble at the foot, never beside another compaction's
//   column     panel, width_percent, fill, radius, outline_width, outline_ink, margin_top, padding_top, padding_right,
//              padding_bottom, padding_left, inset_top (the panel at rest), flush_top (what the panel leaves above its
//              entries when it is taller than the window: its top is then square, on the strip's line), gap,
//              reply_gap (between a reply and the one that goes on from it), item_gap (between a list's items); and
//              what an entry's height is guessed from until it is laid out: line_pitch, body_size, tool_pitch
//   looks      a bubble's look (bubble.h), and besides:
//                person: inks (a message that is just this text has its own ink)
//                notice: show_details, hide_details (the button's words), mark_ink (a notice that names an account)
//                bus: label ("message from {sender}"), label_role
//                compaction: words {"running", "done", "merging", "closed_all"}
//                tool: gap, lines (the most shown), prompts, previews, inks (by tool), prompt_ink (a tool with a prompt
//                      and no ink of its own), link_ink, links, chevron {"size", "gap", "ink"}
//   rules      which entries show: show_tools, show_notices, hidden_tool_prefixes, hidden_notice_fragments, and for hide
//              mode kinds, notice_fragments, folds_peer_talk
//   cards      data_cards.h
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_transcript();

}  // namespace nexus::app::window_prax
