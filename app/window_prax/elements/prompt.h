// `prompt`: the box the person types in. Its text is the session's draft (WindowFacts::draft, WindowEdits::set_draft),
// which no key sends through the game: the rounded box and its area, the caret's lamp, the draft's Markdown in its faces as
// it is typed, and its quotes rendered, each one unit to the caret and to Backspace.
//
// Carried from v1.0.80 src/view.cpp: prompt() (:7248-7580), promptRows and quoteAreaHeight, promptCaret, promptStyleRuns,
// promptStyledBuffer, promptRestyleRound, promptQuoteBars, promptMarkdown, routePromptPointer, commandCopyAsSuper; the
// records of Part::Prompt; and #2378 (446990afe): a text leaf that starts past the end of an edited text takes no style.
//
//   {"kind": "prompt", "key", "session": "7", "active": true, "focus": true, "animate": true, "limit": 32768,
//    "width_percent", "height", "padding_x", "line_pitch", "max_lines", "fill", "border", "border_width", "radius",
//    "bold", "bold_weight", "strong_weight", "normal_weight", "spans", "markup_opacity", "text_peak",
//    "text": <reply_look>,  "copy": ["Command+C"], "cut": ["Command+X"],  "select_start": [...],  "select_end": [...],
//    "caret": {...}, "selection": {...}}
//
//   active      false while a menu, a card or a dialog has the keys: no caret and no selection show, and both come back
//   focus       it takes the keyboard whenever nothing else has it (not on a phone, nor while find or a selected
//               message has it)
//   paste       {"file_bytes", "quote", "link"}: a paste of file_bytes or more is handed over for a file ({"kind":
//               "prompt_pasted", "clip", "bytes"}), 0 for never; `quote`: a shorter one goes in at the caret as a quote,
//               but for text that is one already and for a link alone; `link`: a link alone loses the space around it
//   limit       the most bytes a draft holds; more is cut before a character, and said ({"kind": "prompt_cut", "given",
//               "kept"})
//   spans       how many of the draft's Markdown spans take their faces; later ones show as typed, markers dimmed
//   text        the look of the message it will be (window_reply.star): its quotes, code and links
//   caret       ink, off, height, width, radius, offset_y, gap (after the text's end), thin and thin_min (inside the
//               text); dim, core, peak, glow_radius, glow_strength (the lamp, as the scanner's); seconds, curve, motion,
//               floor (its pulse, half a cycle from the scanner's one lamp); since (the scanner's clock's start)
//   selection   opacity, floor, amplitude, peak, seconds, curve, motion
//
// Lengths are logical px at the text's scale. Its keys: every key and text the game binds nothing to, but Tab and Escape.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_prompt();

}  // namespace nexus::app::window_prax
