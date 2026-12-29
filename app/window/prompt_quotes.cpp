#include "prompt_quotes.h"

#include "prompt_notes.h"

#include <algorithm>

namespace nexus::app::window {

namespace {

// A quote at line start `i`: `>` lines, each ended by a line feed, then a blank line. The byte after that blank line,
// or npos if there is no quote at `i`.
std::size_t quoteEnd(std::string_view draft, std::size_t i) {
    std::size_t j = i;
    while (j < draft.size() && draft[j] == '>') {
        const auto end = draft.find('\n', j);
        if (end == draft.npos) return draft.npos;
        j = end + 1;
    }
    if (j == i || j >= draft.size() || draft[j] != '\n') return draft.npos;
    return j + 1;
}

std::size_t commonPrefix(std::string_view a, std::string_view b) {
    std::size_t n = 0;
    while (n < a.size() && n < b.size() && a[n] == b[n]) ++n;
    return n;
}

}  // namespace

PromptShown showPrompt(std::string_view draft) {
    PromptShown shown;
    std::size_t piece = 0, i = 0;
    const auto addText = [&](std::size_t from, std::size_t to) {
        shown.texts.push_back({from, to, shown.text.size()});
        shown.text.append(draft.substr(from, to - from));
    };
    while (i < draft.size()) {
        const auto end = draft[i] == '>' ? quoteEnd(draft, i) : draft.npos;
        if (end == draft.npos) {
            const auto line = draft.find('\n', i);
            if (line == draft.npos) break;
            i = line + 1;
            continue;
        }
        // The blank line quoteForPrompt put between text and the quote: up to two line feeds that end the text.
        std::size_t cut = i;
        while (cut > piece && i - cut < 2 && draft[cut - 1] == '\n') --cut;
        addText(piece, cut);
        PromptQuote quote;
        quote.cut = cut;
        quote.from = i;
        quote.to = end;
        quote.shownFrom = shown.text.size();
        if (!shown.text.empty() && shown.text.back() != '\n') shown.text += '\n';
        quote.lineFrom = shown.text.size();
        for (std::size_t at = i; at < end - 1;) {
            const auto line = draft.find('\n', at);
            std::size_t start = at + 1;
            if (start < line && draft[start] == ' ') ++start;
            shown.text.append(draft.substr(start, line - start));
            shown.text += '\n';
            at = line + 1;
        }
        quote.lineTo = shown.text.size() - 1;
        quote.shownTo = shown.text.size();
        shown.quotes.push_back(quote);
        piece = i = end;
    }
    addText(piece, draft.size());
    return shown;
}

std::size_t PromptShown::toDraft(std::size_t shown) const {
    for (std::size_t k = 0; k < texts.size(); ++k) {
        const auto& piece = texts[k];
        if (shown >= piece.shownFrom && shown <= piece.shownFrom + (piece.draftTo - piece.draftFrom))
            return piece.draftFrom + (shown - piece.shownFrom);
        if (k < quotes.size() && shown > quotes[k].shownFrom && shown <= quotes[k].shownTo) return quotes[k].to;
    }
    return texts.empty() ? 0 : texts.back().draftTo;
}

std::size_t PromptShown::toShown(std::size_t draft) const {
    for (std::size_t k = 0; k < texts.size(); ++k) {
        const auto& piece = texts[k];
        if (draft >= piece.draftFrom && draft <= piece.draftTo) return piece.shownFrom + (draft - piece.draftFrom);
        if (k < quotes.size() && draft > quotes[k].cut && draft < quotes[k].to)
            return draft - quotes[k].cut <= quotes[k].to - draft ? quotes[k].shownFrom : quotes[k].shownTo;
    }
    return text.size();
}

std::string PromptShown::draftText(std::string_view draft, std::size_t from, std::size_t to) const {
    if (from >= to) return {};
    std::size_t start = toDraft(from);
    for (const auto& quote : quotes)
        if (quote.shownFrom == from) start = quote.from;   // the quote's own Markdown, not the blank line before it
    const std::size_t end = std::max(start, toDraft(to));
    return std::string(draft.substr(start, end - start));
}

bool PromptShown::holdsQuote(std::size_t from, std::size_t to) const {
    return std::any_of(quotes.begin(), quotes.end(), [&](const PromptQuote& q) {
        return from < to && from < q.shownTo && to > q.shownFrom;
    });
}

PromptEdit editPrompt(std::string_view draft, const PromptShown& shown, std::string_view edited, std::size_t caret,
                      std::size_t limit, PromptRange selected) {
    const std::string_view before = shown.text;
    caret = std::min(caret, edited.size());
    // The replaced range [x, y) of what showed, and what went in: the caret ends what went in, and what follows the
    // caret is what followed the range.
    std::size_t x = 0, y = 0;
    std::string_view put;
    const std::size_t prefix = commonPrefix(before, edited);
    if (before.size() + caret >= edited.size() && before.size() + caret - edited.size() <= before.size() &&
            before.substr(before.size() + caret - edited.size()) == edited.substr(caret)) {
        y = before.size() + caret - edited.size();
        x = std::min({prefix, caret, y});
        put = edited.substr(x, caret - x);
    } else {
        std::size_t suffix = 0;
        while (suffix < before.size() - prefix && suffix < edited.size() - prefix &&
               before[before.size() - 1 - suffix] == edited[edited.size() - 1 - suffix])
            ++suffix;
        x = prefix;
        y = before.size() - suffix;
        put = edited.substr(prefix, edited.size() - suffix - prefix);
    }
    const auto touched = [&](const PromptQuote& quote) {
        return x < y ? (x < quote.shownTo && y > quote.shownFrom) : (quote.shownFrom < x && x < quote.shownTo);
    };
    if (selected.from < selected.to && selected.to <= before.size() &&
        std::any_of(shown.quotes.begin(), shown.quotes.end(), touched)) {
        const std::size_t after = before.size() - selected.to;
        if (edited.size() >= selected.from + after && before.substr(0, selected.from) == edited.substr(0, selected.from) &&
            before.substr(selected.to) == edited.substr(edited.size() - after)) {
            x = selected.from;
            y = selected.to;
            put = edited.substr(x, edited.size() - after - x);
        }
    }
    // A quote the edit touches goes whole.
    for (const auto& quote : shown.quotes) {
        if (touched(quote)) {
            x = std::min(x, quote.shownFrom);
            y = std::max(y, quote.shownTo);
        }
    }
    const std::size_t dx = shown.toDraft(x);
    const std::size_t dy = std::max(dx, shown.toDraft(y));
    // Text put in right before a quote that starts the draft or follows another keeps it on a line of its own.
    const bool before_quote = std::any_of(shown.quotes.begin(), shown.quotes.end(),
                                          [&](const PromptQuote& q) { return q.from == dy && q.cut == dy; });
    PromptEdit result;
    std::string_view text = put;
    std::string out;
    for (;;) {
        out.assign(draft.substr(0, dx));
        out += text;
        if (!text.empty() && before_quote) {
            const auto n = out.size();
            out += n >= 2 && out.compare(n - 2, 2, "\n\n") == 0 ? "" : n >= 1 && out.back() == '\n' ? "\n" : "\n\n";
        }
        out.append(draft.substr(dy));
        if (out.size() <= limit || text.empty()) break;
        text = cut_to_room(text, text.size() - std::min(text.size(), out.size() - limit));
    }
    result.caret = dx + text.size();
    result.omitted = put.size() - text.size();
    // A text left empty before a quote takes the blank line before the quote with it.
    const auto again = showPrompt(out);
    for (std::size_t k = again.quotes.size(); k-- > 0;) {
        const auto& quote = again.quotes[k];
        if (again.texts[k].draftFrom != quote.cut || quote.cut == quote.from) continue;
        const std::size_t gone = quote.from - quote.cut;
        out.erase(quote.cut, gone);
        if (result.caret > quote.cut) result.caret -= std::min(result.caret - quote.cut, gone);
    }
    result.draft = std::move(out);
    return result;
}

std::size_t snapPromptOffset(const PromptShown& shown, std::size_t before, std::size_t now) {
    for (const auto& quote : shown.quotes) {
        if (now <= quote.shownFrom || now >= quote.shownTo) continue;
        if (before <= quote.shownFrom) return quote.shownTo;
        if (before >= quote.shownTo) return quote.shownFrom;
        return now - quote.shownFrom <= quote.shownTo - now ? quote.shownFrom : quote.shownTo;
    }
    return now;
}

}  // namespace nexus::app::window
