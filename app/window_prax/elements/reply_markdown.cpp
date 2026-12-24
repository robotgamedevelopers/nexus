#include "reply_markdown.h"

#include "pr/markdown.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace nexus::app::window_prax {
namespace {

// Inline math that is one symbol alone (an AI's "Frontier $\to$ Heavy") in `text` from `from`, as that symbol's character.
void latex_symbols(std::string& text, size_t from) {
    static constexpr std::pair<std::string_view, std::string_view> symbols[] = {
        {"\\to", "→"}, {"\\rightarrow", "→"}, {"\\leftarrow", "←"}, {"\\gets", "←"}, {"\\leftrightarrow", "↔"},
        {"\\Rightarrow", "⇒"}, {"\\times", "×"}, {"\\le", "≤"}, {"\\leq", "≤"}, {"\\ge", "≥"}, {"\\geq", "≥"},
        {"\\ne", "≠"}, {"\\neq", "≠"}, {"\\approx", "≈"}, {"\\pm", "±"}, {"\\cdot", "·"}, {"\\infty", "∞"}};
    for (size_t open = text.find('$', from), close; open != text.npos; open = close) {
        if ((close = text.find('$', open + 1)) == text.npos) return;
        const std::string_view math = std::string_view(text).substr(open + 1, close - open - 1);
        for (const auto& [name, symbol] : symbols)
            if (math == name) {
                text.replace(open, close + 1 - open, symbol);
                close = text.find('$', open + symbol.size());
                break;
            }
    }
}

struct Writer {
    ChatMarkdown paragraphs;
    struct List { bool ordered; uint64_t next; size_t firstParagraph, columns; };
    std::vector<List> lists;
    std::string marker, href;
    int strong = 0, emphasis = 0, code = 0, code_block = 0, quote = 0;
    unsigned heading = 0;
    bool preserve_breaks = false;
    bool merge = true;          // a run of the same look takes the next text; off, each text is a run of its own
    bool newParagraph = true;
    bool inTable = false;
    // Inside a written-out link: a line break in its text waits for the text after it, so that one just before its
    // `](` (an AI's `[name\n](url)`) draws no space at the end of the link.
    int link = 0;
    std::string_view heldBreak;

    bool inImage = false;       // inside a path image: its description goes to its alt, not the text
    std::string alt;

    void put(std::string_view text) {
        if (text.empty()) return;
        if (!heldBreak.empty()) put(std::exchange(heldBreak, {}));
        if (inImage) {
            alt.append(text);
            return;
        }
        if (newParagraph && !inTable) {
            paragraphs.emplace_back();
            newParagraph = false;
            auto& paragraph = paragraphs.back();
            paragraph.depth = lists.size();
            paragraph.marker.swap(marker);
            paragraph.code_block = code_block > 0;
            if (quote) paragraph.runs.push_back({"│ ", PrKitTextRole_Body, {}, false, true});

        }
        const auto role = code || code_block ? PrKitTextRole_Mono : heading == 1 ? PrKitTextRole_Title :
            heading ? PrKitTextRole_Heading : strong ? PrKitTextRole_Strong :
            emphasis ? PrKitTextRole_BodyItalic : PrKitTextRole_Body;
        const bool emphasized = role == PrKitTextRole_Strong && emphasis > 0;
        auto& runs = inTable ? paragraphs.back().table_rows.back().back().runs : paragraphs.back().runs;
        size_t from = 0;    // where a `$` of this text's may open: the run's last before it
        if (merge && !runs.empty() && !runs.back().decoration && runs.back().role == role && runs.back().href == href &&
                runs.back().inline_code == (code > 0) && runs.back().emphasized == emphasized) {
            from = std::min(runs.back().text.rfind('$'), runs.back().text.size());
            runs.back().text.append(text);
        } else runs.push_back({std::string(text), static_cast<PrKitTextRole>(role), href, code > 0, false, emphasized});
        // Only in an AI's drawn runs: never code, and never the runs placed back in the source (chat_source_runs, unmerged).
        if (merge && !preserve_breaks && role != PrKitTextRole_Mono) latex_symbols(runs.back().text, from);
    }

    void visit(const PrMarkdownStep& s) {
        if (s.kind == PrMarkdownStepKind_Text) {
            put({s.text.data, s.text.size});
            return;
        }
        const bool enter = s.kind == PrMarkdownStepKind_Enter;
        const int delta = enter ? 1 : -1;
        switch (s.node) {
        case PrMarkdownNodeKind_CodeBlock: newParagraph = true; code_block += delta; break;
        case PrMarkdownNodeKind_Code: code += delta; break;
        case PrMarkdownNodeKind_Heading: heading = enter ? s.level : 0; newParagraph = true; break;
        case PrMarkdownNodeKind_BlockQuote: quote += delta; newParagraph = true; break;
        case PrMarkdownNodeKind_Strong: strong += delta; break;
        case PrMarkdownNodeKind_Emphasis: emphasis += delta; break;
        case PrMarkdownNodeKind_Paragraph:
        case PrMarkdownNodeKind_HtmlBlock: newParagraph = true; break;
        case PrMarkdownNodeKind_ThematicBreak:
            newParagraph = true;
            if (enter) put("────");
            break;
        case PrMarkdownNodeKind_List:
            if (enter) lists.push_back({s.list == PrMarkdownListKind_Ordered, s.start, paragraphs.size(), 1});
            else {
                const auto list = lists.back();
                for (size_t i = list.firstParagraph; i < paragraphs.size(); ++i) {
                    auto& p = paragraphs[i];
                    if (p.depth == lists.size()) p.marker_columns = list.columns;
                    else p.ancestor_columns += list.columns;
                }
                lists.pop_back();
            }
            break;
        case PrMarkdownNodeKind_Item:
            newParagraph = true;
            if (enter && !lists.empty()) {
                auto& list = lists.back();
                marker = list.ordered ? std::to_string(list.next++) + "." : "•";
                size_t columns = list.ordered ? marker.size() : 1;
                if (s.task != PrMarkdownTask_None) {
                    marker += s.task == PrMarkdownTask_Checked ? " ☑" : " ☐";
                    columns += 2;
                }
                marker += " ";
                list.columns = std::max(list.columns, columns);
            } else marker.clear();
            break;
        case PrMarkdownNodeKind_Table:
            if (enter) paragraphs.emplace_back();
            inTable = enter;
            newParagraph = true;
            break;
        case PrMarkdownNodeKind_TableRow:
            if (enter) paragraphs.back().table_rows.emplace_back();
            break;
        case PrMarkdownNodeKind_TableCell:
            if (enter) {
                auto& cell = paragraphs.back().table_rows.back().emplace_back();
                cell.align = static_cast<PrKitTextAlign>(s.alignment == PrMarkdownAlignment_Right ? PrKitTextAlign_End :
                    s.alignment == PrMarkdownAlignment_Center ? PrKitTextAlign_Center : PrKitTextAlign_Start);
                cell.marked_start = s.alignment == PrMarkdownAlignment_Left;
            }
            // A header cell keeps its runs' own looks (an italic name stays italic); the bubble draws the row heavier.
            if (!enter) {
                // A cell written whole between `==` is highlighted (ChatCell::highlight), its markers taken off.
                auto& runs = paragraphs.back().table_rows.back().back().runs;
                const bool marked = !runs.empty() && !runs.front().inline_code && !runs.back().inline_code &&
                    runs.front().text.starts_with("==") && runs.back().text.ends_with("==") &&
                    (runs.size() > 1 || runs.front().text.size() > 4);
                if (marked) {
                    runs.front().text.erase(0, 2);
                    runs.back().text.erase(runs.back().text.size() - 2);
                    std::erase_if(runs, [](const ChatRun& run) { return run.text.empty(); });
                    paragraphs.back().table_rows.back().back().highlight = !runs.empty();
                }
            }
            break;
        case PrMarkdownNodeKind_SoftBreak:
            if (enter && link) heldBreak = preserve_breaks ? "\n" : " ";
            else if (enter) put(preserve_breaks ? "\n" : " ");
            break;
        case PrMarkdownNodeKind_HardBreak: if (enter) put("\n"); break;
        case PrMarkdownNodeKind_Link: {
            link += delta;
            heldBreak = {};     // a break the link's text ended with is dropped; one still in it was put by its text
            href.clear();
            if (enter && s.destination.size) {
                const std::string_view url{s.destination.data, s.destination.size};
                if (url.starts_with("https://") || url.starts_with("http://")) href = url;
            }
            break;
        }
        case PrMarkdownNodeKind_Image:
            // A local file by its absolute path: its own paragraph, the image itself (the server reads it). Not in a
            // table's cell, which holds runs only: there it is its text and " (path)", as any other image.
            if (!inTable && s.destination.size && s.destination.data[0] == '/' && (enter || inImage)) {
                if (enter) {
                    inImage = true;
                    alt.clear();
                } else {
                    inImage = false;
                    paragraphs.emplace_back();
                    auto& p = paragraphs.back();
                    p.image.assign(s.destination.data, s.destination.size);
                    p.alt.swap(alt);
                    newParagraph = true;
                }
            } else if (!enter && s.destination.size) {
                put(" ("); put({s.destination.data, s.destination.size}); put(")");
            }
            break;
        default: break;
        }
    }
};

} // namespace

ChatMarkdown parse_chat_markdown(std::string_view source, bool preserve_breaks, bool merge) {
    PrMarkdownOptions options{};
    options.extensions = PrMarkdownExtensionFlag_TaskLists | PrMarkdownExtensionFlag_Tables | PrMarkdownExtensionFlag_Autolinks;
    options.rawHtml = PrMarkdownRawHtml_Escape;
    options.destinations = PrMarkdownDestinations_Safe;
    std::unique_ptr<PrMarkdown, decltype(&prMarkdownDestroy)> doc(prMarkdownCreate(&options), prMarkdownDestroy);
    prMarkdownParse(doc.get(), {source.data(), source.size()});
    Writer writer;
    writer.preserve_breaks = preserve_breaks;
    writer.merge = merge;
    prMarkdownWalk(doc.get(), 0, prMarkdownBlockCount(doc.get()),
        [](void* out, const PrMarkdownStep* step) { static_cast<Writer*>(out)->visit(*step); }, &writer);
    return std::move(writer.paragraphs);
}

std::optional<ChatMarkdown> chat_as_prompt(const ChatMarkdown& paragraphs) {
    const auto heading = [](const ChatRun& run) {
        return run.role == PrKitTextRole_Title || run.role == PrKitTextRole_Heading;
    };
    const auto any = [&](const std::vector<ChatRun>& runs) { return std::any_of(runs.begin(), runs.end(), heading); };
    if (std::none_of(paragraphs.begin(), paragraphs.end(), [&](const ChatParagraph& p) { return any(p.runs); }))
        return std::nullopt;
    ChatMarkdown out = paragraphs;
    for (auto& p : out) {
        std::vector<ChatRun> runs;
        for (auto& run : p.runs) {
            if (heading(run)) run.role = PrKitTextRole_Body;
            // A heading's text joins the body text beside it, as one run of one look.
            if (!runs.empty() && !runs.back().decoration && !run.decoration && runs.back().role == run.role &&
                    runs.back().href == run.href && runs.back().inline_code == run.inline_code &&
                    runs.back().emphasized == run.emphasized)
                runs.back().text += run.text;
            else runs.push_back(std::move(run));
        }
        p.runs = std::move(runs);
    }
    return out;
}

std::vector<ChatSourceRun> chat_source_runs(const ChatMarkdown& paragraphs, std::string_view source) {
    std::vector<ChatSourceRun> out;
    size_t at = 0;
    const auto add = [&](size_t start, size_t end, const ChatRun& run) {
        if (start < end) out.push_back({start, end, run.role, run.inline_code, run.href, run.emphasized});
    };
    const auto place = [&](const std::vector<ChatRun>& runs) {
        for (const auto& run : runs) {
            if (run.text.empty() || run.decoration) continue;
            const auto found = source.find(run.text, at);
            if (found != source.npos) {
                at = found + run.text.size();
                add(found, at, run);
                continue;
            }
            // A text the parse changed (an escape's backslash gone, an entity decoded, a code span's edge space
            // trimmed): its characters in order, the source's others between them markup. Given up past a bound, so
            // that a text the source does not hold at all (a quote's bar) costs little and moves nothing.
            const size_t bound = 16 + 8 * run.text.size();
            std::vector<std::pair<size_t, size_t>> pieces;
            size_t i = at, skipped = 0, from = std::string_view::npos;
            bool whole = true;
            for (const char c : run.text) {
                while (i < source.size() && source[i] != c && skipped <= bound) {
                    if (from != std::string_view::npos) { pieces.push_back({from, i}); from = std::string_view::npos; }
                    ++i;
                    ++skipped;
                }
                if (i >= source.size() || skipped > bound) { whole = false; break; }
                if (from == std::string_view::npos) from = i;
                ++i;
            }
            if (!whole) continue;
            if (from != std::string_view::npos) pieces.push_back({from, i});
            for (const auto& [start, end] : pieces) add(start, end, run);
            at = i;
        }
    };
    for (const auto& paragraph : paragraphs) {
        place(paragraph.runs);
        for (const auto& row : paragraph.table_rows)
            for (const auto& cell : row) place(cell.runs);
    }
    return out;
}

std::vector<ChatSourceRun> chat_source_runs(std::string_view source, bool preserve_breaks) {
    return chat_source_runs(parse_chat_markdown(source, preserve_breaks, false), source);
}

std::vector<ChatLink> chat_links(const ChatMarkdown& paragraphs, std::string_view source) {
    std::vector<ChatLink> links;
    for (auto& run : chat_source_runs(paragraphs, source))
        if (!run.href.empty()) links.push_back({run.start, run.end, std::move(run.href)});
    return links;
}

std::vector<ChatLink> chat_links(std::string_view source, bool preserve_breaks) {
    // A link the bubbles show is an http or https destination (Writer::visit): written out, from a www autolink, or
    // through an entity. Text with none of those has none, and is not parsed.
    if (source.find("http") == source.npos && source.find("www.") == source.npos && source.find('&') == source.npos)
        return {};
    return chat_links(parse_chat_markdown(source, preserve_breaks, false), source);
}

std::vector<ChatInlineSpan> chat_inline_spans(const std::vector<ChatSourceRun>& runs, std::string_view source) {
    const auto styled = [](const ChatSourceRun& run) {
        return run.inline_code || run.role == PrKitTextRole_BodyItalic || run.role == PrKitTextRole_Strong;
    };
    const auto marker = [](char c) { return c == '*' || c == '_' || c == '`'; };
    // The styled runs and the markers beside them, as intervals in source order: a gap between runs is markup only
    // (chat_source_runs), so the marker characters at its edge next to a styled run are that run's markers.
    struct Piece { size_t from, to; bool mark; };
    std::vector<Piece> pieces;
    size_t at = 0;
    for (size_t i = 0; i <= runs.size(); ++i) {
        const size_t gapEnd = i < runs.size() ? std::max(at, std::min(runs[i].start, source.size())) : source.size();
        if (i > 0 && styled(runs[i - 1])) {
            size_t end = at;
            while (end < gapEnd && marker(source[end])) ++end;
            if (end > at) pieces.push_back({at, end, true});
        }
        if (i < runs.size() && styled(runs[i])) {
            size_t start = gapEnd;
            while (start > at && marker(source[start - 1])) --start;
            if (start < gapEnd) pieces.push_back({start, gapEnd, true});
            pieces.push_back({runs[i].start, runs[i].end, false});
        }
        if (i < runs.size()) at = std::max(at, std::min(runs[i].end, source.size()));
    }
    std::sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return a.from < b.from; });
    std::vector<ChatInlineSpan> spans;
    bool open = false;
    for (const auto& piece : pieces) {
        if (!open || piece.from > spans.back().to) {
            spans.push_back({piece.from, piece.to, {}});
            open = true;
        }
        auto& span = spans.back();
        span.to = std::max(span.to, piece.to);
        if (piece.mark) {
            if (!span.markers.empty() && span.markers.back().second >= piece.from)
                span.markers.back().second = std::max(span.markers.back().second, piece.to);
            else
                span.markers.push_back({piece.from, piece.to});
        }
    }
    std::erase_if(spans, [](const ChatInlineSpan& span) { return span.markers.empty(); });
    return spans;
}

namespace {

bool quoted_paragraph(const ChatParagraph& p) {
    return !p.runs.empty() && p.runs.front().decoration;
}

bool plain_block(const ChatParagraph& p) {
    return p.image.empty() && p.table_rows.empty() && !p.code_block && !quoted_paragraph(p);
}

} // namespace

bool chat_heading(const ChatParagraph& paragraph) {
    if (paragraph.depth || !plain_block(paragraph)) return false;
    bool any = false, heading = true, strong = true;
    for (const auto& run : paragraph.runs) {
        if (run.decoration || run.text.find_first_not_of(" \t\n") == std::string::npos) continue;
        any = true;
        heading = heading && (run.role == PrKitTextRole_Heading || run.role == PrKitTextRole_Title);
        strong = strong && run.role == PrKitTextRole_Strong && !run.inline_code && run.href.empty();
    }
    return any && (heading || strong);
}

ChatGap chat_gap_above(const ChatMarkdown& paragraphs, size_t i) {
    if (i == 0 || i >= paragraphs.size()) return ChatGap::Paragraph;
    const auto& above = paragraphs[i - 1];
    const auto& block = paragraphs[i];
    if (quoted_paragraph(block) || quoted_paragraph(above) || !block.image.empty()) return ChatGap::Paragraph;
    if (chat_heading(above)) return ChatGap::AfterHeading;
    if (block.depth && !above.depth && plain_block(above)) return ChatGap::LeadIn;
    return ChatGap::Paragraph;
}

std::vector<ChatInfoSection> chat_session_info(std::string_view source) {
    std::vector<ChatInfoSection> sections;
    const auto bold = [](std::string_view line) {
        return line.size() > 4 && line.starts_with("**") && line.ends_with("**") &&
            line.substr(2, line.size() - 4).find('*') == std::string_view::npos ? line.substr(2, line.size() - 4) :
            std::string_view{};
    };
    while (!source.empty()) {
        const auto end = source.find('\n');
        auto line = source.substr(0, end);
        source = end == std::string_view::npos ? std::string_view{} : source.substr(end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty()) continue;
        if (const auto title = bold(line); !title.empty()) {
            sections.push_back({std::string(title), {}});
            continue;
        }
        if (sections.empty()) return {};
        if (!line.starts_with("- ")) {
            sections.back().rows.push_back({{}, std::string(line)});
            continue;
        }
        line.remove_prefix(2);
        const auto close = line.starts_with("**") ? line.find(":** ") : std::string_view::npos;
        if (close == std::string_view::npos) sections.back().rows.push_back({{}, std::string(line)});
        else sections.back().rows.push_back({std::string(line.substr(2, close - 2)), std::string(line.substr(close + 4))});
    }
    if (sections.empty() || sections.front().title != "Session info" || sections.front().rows.empty()) return {};
    return sections;
}

std::string chat_table_markdown(const ChatParagraph& table) {
    std::string out;
    const auto cellText = [](const ChatCell& cell) {
        std::string text;
        for (const auto& run : cell.runs) {
            std::string words;
            for (const char c : run.text) {
                if (c == '|') words += '\\';
                words += c == '\n' ? ' ' : c;
            }
            if (run.inline_code) words = "`" + words + "`";
            else if (run.role == PrKitTextRole_Strong) words = (run.emphasized ? "***" : "**") + words + (run.emphasized ? "***" : "**");
            else if (run.role == PrKitTextRole_BodyItalic) words = "*" + words + "*";
            if (!run.href.empty() && run.href != run.text) words = "[" + words + "](" + run.href + ")";
            text += words;
        }
        return cell.highlight ? "==" + text + "==" : text;
    };
    for (size_t r = 0; r < table.table_rows.size(); ++r) {
        if (r) out += "\n";
        out += "|";
        for (const auto& cell : table.table_rows[r]) out += " " + cellText(cell) + " |";
        if (r == 0) {
            out += "\n|";
            for (const auto& cell : table.table_rows.front())
                out += cell.align == PrKitTextAlign_End ? " ---: |" : cell.align == PrKitTextAlign_Center ? " :---: |" :
                    cell.marked_start ? " :--- |" : " --- |";
        }
    }
    return out;
}

std::size_t chat_shown_while_growing(std::string_view text) {
    // A link's text longer than this is taken for prose after a stray `[`, and draws.
    constexpr std::size_t kLinkTextBound = 200;
    const std::size_t open = text.rfind('[');
    if (open == text.npos) return text.size();
    const std::string_view tail = text.substr(open);
    if (tail.find("\n\n") != tail.npos) return text.size();     // a blank line: no link spans it
    const std::size_t close = tail.find(']');
    if (close == tail.npos) return tail.size() <= kLinkTextBound ? open : text.size();
    if (close + 1 == tail.size()) return open;                   // `[name]`: a `(` may come next
    if (tail[close + 1] != '(') return text.size();              // `[name] ...`: no link
    const std::string_view destination = tail.substr(close + 2);
    if (destination.find_first_of(") \t\n") != destination.npos) return text.size();   // whole, or none
    return open;
}

const ChatMarkdown& ChatMarkdownCache::get(std::string_view source, bool preserve_breaks) {
    const auto found = std::find_if(messages_.begin(), messages_.end(),
        [&](const Message& message) { return message.source == source && message.preserve_breaks == preserve_breaks; });
    if (found != messages_.end()) {
        messages_.splice(messages_.begin(), messages_, found);
        return messages_.front().paragraphs;
    }
    ++parses_;
    messages_.push_front({std::string(source), parse_chat_markdown(source, preserve_breaks), preserve_breaks});
    if (messages_.size() > 32) messages_.pop_back();
    return messages_.front().paragraphs;
}

}  // namespace nexus::app::window_prax
