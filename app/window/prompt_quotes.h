#pragma once

// The prompt's quotes, shown as quotes (v1.0.80 src/prompt_quotes.{h,cpp}, carried): one unit that Backspace and Delete
// take whole and the caret steps over. Logic only: no layout, no clock.
//
// The draft stays the one truth and keeps its bytes: a quote in it is the Markdown quoteForPrompt (quote_text.h)
// writes, its `> ` lines and the blank line after them, so what is sent is what was sent before. The prompt shows the
// draft as `PromptShown::text`: each quote as its lines without the `> ` marks, on lines of their own, and the blank
// line quoteForPrompt put before a quote that follows text hidden. Everything else shows byte for byte.
//
// A quote is one unit in what shows: an edit that touches any of its bytes removes all of it (and the blank line before
// it), the caret and either end of a selection never stop inside one (snapPromptSelection), and a copy of a selection
// that holds one is the draft's Markdown (PromptShown::draftText).

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window {

struct PromptQuote {
    std::size_t cut = 0;        // draft byte where removing the quote starts: the blank line before it, if any
    std::size_t from = 0;       // draft bytes of the quote: its first `>` ...
    std::size_t to = 0;         // ... to the byte after the blank line that ends it
    std::size_t shownFrom = 0;  // shown bytes of the quote: a line feed ending the text before it, if that text did
    std::size_t shownTo = 0;    // not end its line, then its lines, each ended by a line feed
    std::size_t lineFrom = 0;   // the quoted lines alone in what shows, without the line feeds around them
    std::size_t lineTo = 0;
};

struct PromptShown {
    std::string text;                   // what the prompt shows
    std::vector<PromptQuote> quotes;    // in draft order

    // A shown offset as a draft offset. A quote's start is the draft's `cut` (before the blank line before it), its end
    // the draft's `to`; an offset inside a quote is its end.
    std::size_t toDraft(std::size_t shown) const;
    // A draft offset as a shown offset: an offset inside a quote or the blank line before it is the quote's end or
    // start, whichever its end is nearer the draft's offset.
    std::size_t toShown(std::size_t draft) const;
    // The draft's bytes under the shown range [from, to): a quote in it whole, as its Markdown.
    std::string draftText(std::string_view draft, std::size_t from, std::size_t to) const;
    // Whether the shown range [from, to) holds any byte of a quote.
    bool holdsQuote(std::size_t from, std::size_t to) const;

    // The text before each quote: draft[0, quotes[0].cut) and so on, to make the mapping.
    struct Piece { std::size_t draftFrom, draftTo, shownFrom; };
    std::vector<Piece> texts;
};

// The draft as the prompt shows it.
PromptShown showPrompt(std::string_view draft);

// An edit the prompt's text area made to what shows, as an edit of the draft. `shown` is what showed before the edit,
// `edited` what the area holds after it, `caret` the area's caret after it. The bytes the edit replaced are found
// from the caret (an edit leaves the caret after what it put in): a deletion beside a quote removes the quote, not the
// text past it. The replaced range is widened to every quote it touches, which goes whole with the blank line before
// it. Text put in right before a quote that starts its line keeps the quote on a line of its own, a blank line under
// the text, as quoteForPrompt would put it; a text left empty before a quote takes its blank line with it.
struct PromptEdit {
    std::string draft;
    std::size_t caret = 0;     // in the new draft
    std::size_t omitted = 0;   // the bytes put in that did not fit
};
// A draft past `limit` bytes takes only so much of what was put in as fits, cut before a character: what was there stays.
// `selected`: what was selected before the edit. Where the bytes found begin or end inside a quote they are the selection's
// instead, if it can have made this edit: what replaces a quote can begin or end as the quote does.
struct PromptRange {
    std::size_t from = 0, to = 0;   // in what showed
};
PromptEdit editPrompt(std::string_view draft, const PromptShown& shown, std::string_view edited, std::size_t caret,
                      std::size_t limit = std::string_view::npos, PromptRange selected = {});

// The caret or an end of a selection that a move left inside a quote goes to the quote's far side in the direction it
// moved (from `before`, where that end was), so the arrows step over a quote as over one character and a selection
// holds a quote whole or not at all. An end outside every quote stays.
std::size_t snapPromptOffset(const PromptShown& shown, std::size_t before, std::size_t now);

}  // namespace nexus::app::window
