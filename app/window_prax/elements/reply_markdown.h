// The Markdown of a message as its bubble shows it, and what else reads that parse: the links of a text, a table as it
// is copied, the /info answer's rows. v1.0.80's src/chat_markdown.{h,cpp}, carried whole under v2's names.
#pragma once

#include "pr/kit_text.h"

#include <cstdint>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window_prax {

struct ChatRun {
    std::string text;
    PrKitTextRole role;
    std::string href;
    bool inline_code = false;
    bool decoration = false;    // drawn for the source's markup (a quote's bar), not text of the source
    bool emphasized = false;    // strong and emphasis at once (`***both***`): the Strong role, drawn italic as well
};

// A table cell: its runs in their own looks (a header cell's too: the bubble draws the header heavier), and its column's
// alignment, with whether its marker named the start (`:---`) rather than none (`---`), so that a copy writes it back.
// A cell written whole between `==` (`==**7**==`) is highlighted: drawn on a rounded chip in the working blue, its
// markers gone (/agents' total). Only a whole cell: `==`
// inside a cell's words is text ("a == b").
struct ChatCell {
    std::vector<ChatRun> runs;
    PrKitTextAlign align = PrKitTextAlign_Start;
    bool marked_start = false;
    bool highlight = false;
};

struct ChatParagraph {
    std::vector<ChatRun> runs;
    std::string marker;
    size_t depth = 0, ancestor_columns = 0, marker_columns = 0;
    // An image the AI named by its absolute path (`![alt](/dir/file.png)`): a paragraph of its own, drawn as the image
    // the server sends for it (reply_images.h), or as a line saying why not. Empty for text.
    std::string image;
    std::string alt;
    std::vector<std::vector<ChatCell>> table_rows;
    bool code_block = false;     // a fenced or indented code block's lines (Command-C copies its lines, no fence)
};
using ChatMarkdown = std::vector<ChatParagraph>;

// The Markdown of a message as its bubble shows it: the parse every bubble uses. `preserve_breaks` keeps each line feed
// (a person's, a notice's and a bus message's text) instead of joining the lines of a paragraph.
// `merge` joins the texts of one look into one run, as the bubbles draw them; off, each text the parse gives is a run of
// its own, which places each in the source (chat_source_runs).
ChatMarkdown parse_chat_markdown(std::string_view source, bool preserve_breaks, bool merge = true);

// The paragraphs as the prompt draws them: each heading's text (a `#` line, or a line over a line of `=` or `-`) at the
// body's size and weight, as the prompt shows a heading's text, its markers out of sight as before. nullopt when
// `paragraphs` holds no heading, and nothing changes.
std::optional<ChatMarkdown> chat_as_prompt(const ChatMarkdown& paragraphs);

// A table paragraph as Markdown, as Command-C copies it: a row per line, each cell's bold, italic, code and links
// written back, a `|` in a cell escaped, and the alignment row after the header with each column's marker.
std::string chat_table_markdown(const ChatParagraph& table);

// How far a block of a message stands below the block above it. A heading belongs to what is under it: the
// block after one stands closer to it (AfterHeading) than the paragraph's blank line above it (Paragraph). A paragraph
// followed at once by a list leads into it (LeadIn). A list's next item is the list's own gap, not a block's.
enum class ChatGap { Paragraph, AfterHeading, LeadIn };

// A heading: a `#` line, or a paragraph bold throughout ("**Session info**"), outside a list, a quote, a table and code.
bool chat_heading(const ChatParagraph& paragraph);

// The gap above block `i` of `paragraphs` (Paragraph for the first).
ChatGap chat_gap_above(const ChatMarkdown& paragraphs, size_t i);

// The /info answer (policy/rules/server/conversation.star) as its card lays it out: its sections, each a title ("Session info", "Working directories") and rows, a row a label
// ("AI") and its value as Markdown inline text (`- **AI:** ada`), or a value alone (`- `/a/path``, `Unreported`).
// Empty when `source` is not that shape, and the bubble draws it as Markdown.
struct ChatInfoRow {
    std::string label, value;
    bool operator==(const ChatInfoRow&) const = default;
};
struct ChatInfoSection {
    std::string title;
    std::vector<ChatInfoRow> rows;
};
std::vector<ChatInfoSection> chat_session_info(std::string_view source);

// A link as a bubble shows it: the bytes [start, end) of the source that show in the link ink, and where it goes.
struct ChatLink {
    size_t start, end;
    std::string href;
    bool operator==(const ChatLink&) const = default;
};

// The links in `source`, found as its bubble finds them (parse_chat_markdown: GFM autolinks, written-out links and
// links to http or https only), placed back in the source by their runs' text (chat_source_runs). The prompt (its text as typed) and the
// tool lines show these, so the prompt, a tool line and the bubble agree on what is a link and where it is.
std::vector<ChatLink> chat_links(std::string_view source, bool preserve_breaks);

// Each run of the bubble's Markdown (ChatRun) placed back in its source: the bytes [start, end) that show its text.
// The bytes no run covers are the markup the bubble does not show (the `*` of emphasis, a code span's backticks, a
// heading's `#`, a list's marker, a quote's `>`, a fence) and the line feeds between blocks. A marker that does not
// pair, as `*` does while it is being typed, is text, in a run.
struct ChatSourceRun {
    size_t start, end;
    PrKitTextRole role;
    bool inline_code;
    std::string href;
    bool emphasized = false;    // ChatRun::emphasized
};
std::vector<ChatSourceRun> chat_source_runs(const ChatMarkdown& paragraphs, std::string_view source);
std::vector<ChatSourceRun> chat_source_runs(std::string_view source, bool preserve_breaks);
std::vector<ChatLink> chat_links(const ChatMarkdown& paragraphs, std::string_view source);

// A span of emphasis, strong or inline code as the bubble's parse makes it (chat_source_runs), in its source: [from, to)
// from its opening marker to its closing one, and its markers, the bytes in it the bubble does not show (`*`, `_`,
// backticks), in order. Only the parse makes a span, by its own flanking rules, so `*.cpp and *.h` and
// `snake_case_name` hold none and `2*3*4` holds one, as the bubble draws them. Spans that touch are one (nesting:
// `**bold _in_ it**`). A link's brackets and destination, a heading's `#`, a list's marker and an escape's backslash are
// no span's markers.
struct ChatInlineSpan {
    size_t from, to;
    std::vector<std::pair<size_t, size_t>> markers;
};
std::vector<ChatInlineSpan> chat_inline_spans(const std::vector<ChatSourceRun>& runs, std::string_view source);

// How much of an AI's text still growing the window draws: all of it but a written-out link still arriving at its
// end, from its `[` (a `[` with no `]` yet within a short bound, or a `](` whose destination has no `)` yet), which
// draws once its `)` is in or the text closes. So a link draws whole when it is whole, and nothing on screen moves
// as it completes: no raw `[name](url` that wraps a line and then goes. A `[` that turns out not to start a link
// (`]` with no `(` after it, a space in the destination, a blank line) draws at once. Pure.
std::size_t chat_shown_while_growing(std::string_view text);

// Cache only recently displayed source. Queued messages and growing replies can change between frames.
class ChatMarkdownCache {
public:
    const ChatMarkdown& get(std::string_view source, bool preserve_breaks = false);
    // How many texts were parsed so far.
    std::uint64_t parses() const { return parses_; }
private:
    std::uint64_t parses_ = 0;
    struct Message { std::string source; ChatMarkdown paragraphs; bool preserve_breaks; };
    std::list<Message> messages_;
};

}  // namespace nexus::app::window_prax
