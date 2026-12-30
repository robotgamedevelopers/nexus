// Unit tests of the prompt's rendered quotes (app/window/prompt_quotes.h), v1.0.80's own: logic only, no layout, no clock. The draft keeps the
// Markdown quoteForPrompt writes; what shows has each quote as its lines, one unit.

#include "prompt_quotes.h"

#include <cstdio>
#include <string>

namespace {

using namespace nexus::app::window;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// An edit as the area makes it: `shown` with [from, to) replaced by `put`, the caret after what was put.
PromptEdit edit(const std::string& draft, std::size_t from, std::size_t to, const std::string& put) {
    const auto shown = showPrompt(draft);
    std::string edited = shown.text;
    edited.replace(from, to - from, put);
    return editPrompt(draft, shown, edited, from + put.size());
}

// A quote shows as its lines without the marks; text around it shows as it is; the blank line before a quote that
// follows text is hidden.
void showsQuotesAsTheirLines() {
    const auto one = showPrompt("> First line\n> second\n\nreply");
    CHECK(one.text == "First line\nsecond\nreply");
    CHECK(one.quotes.size() == 1 && one.quotes[0].shownFrom == 0 && one.quotes[0].shownTo == 18);
    CHECK(one.quotes[0].lineFrom == 0 && one.quotes[0].lineTo == 17);
    const auto after = showPrompt("Thanks.\n\n> int a = 1;\n>\n> b\n\n");
    CHECK(after.text == "Thanks.\nint a = 1;\n\nb\n");
    CHECK(after.quotes.size() == 1 && after.quotes[0].cut == 7 && after.quotes[0].from == 9);
    CHECK(after.quotes[0].shownFrom == 7 && after.quotes[0].lineFrom == 8);
    // Not a quote: no blank line after it yet (being typed), or not at a line's start.
    CHECK(showPrompt("> typing").text == "> typing" && showPrompt("> typing").quotes.empty());
    CHECK(showPrompt("> a\nb").quotes.empty());
    CHECK(showPrompt("a > b\n\n").quotes.empty());
    // No quote: what shows is the draft, and every offset maps to itself.
    const auto plain = showPrompt("plain\n\ntext");
    CHECK(plain.text == "plain\n\ntext" && plain.toDraft(5) == 5 && plain.toShown(9) == 9);
}

// Backspace after a quote or Delete before it removes all of it, and the blank line before it.
void anEditTouchingAQuoteRemovesItWhole() {
    // Backspace at the end of "q\n": the area took the line feed.
    CHECK(edit("> q\n\n", 1, 2, "").draft.empty());
    // Delete at the start of the shown quote.
    CHECK(edit("> q\n\nabc", 0, 1, "").draft == "abc");
    // Backspace at the start of the text under a quote takes the quote, not the text.
    {
        const auto e = edit("> q\n\nabc", 1, 2, "");
        CHECK(e.draft == "abc" && e.caret == 0);
    }
    // Delete at the end of text before a quote takes the quote and the blank line before it.
    {
        const auto e = edit("ok\n\n> q\n\n", 2, 3, "");
        CHECK(e.draft == "ok" && e.caret == 2);
    }
    // A selection over a quote and some text takes both.
    CHECK(edit("ab\n\n> q\n\ncd", 1, 6, "").draft == "ad");
    // Typing over a selection that holds a quote replaces it whole.
    CHECK(edit("> q\n\ncd", 0, 3, "X").draft == "Xd");
    // What is typed can begin as the quote does, or be some of it.
    const auto over = [](const std::string& draft, std::size_t from, std::size_t to, const std::string& put) {
        const auto shown = showPrompt(draft);
        std::string edited = shown.text;
        edited.replace(from, to - from, put);
        return editPrompt(draft, shown, edited, from + put.size(), std::string_view::npos, {from, to});
    };
    CHECK(over("> hello\n\n", 0, 6, "h").draft == "h" && over("> hello\n\n", 0, 6, "h").caret == 1);
    CHECK(over("ab\n\n> hello\n\ncd", 1, 10, "bold").draft == "aboldd");
    CHECK(over("ab\n\n> hello\n\ncd", 2, 9, "\nhe").draft == "ab\nhecd");
    // A selection that did not make the edit says nothing: the caret places it.
    CHECK(editPrompt("> q\n\n", showPrompt("> q\n\n"), "q", 1, std::string_view::npos, {0, 1}).draft.empty());
}

// A deletion beside a quote is placed by the caret: Delete after a quote takes the text after it, not the quote.
void theCaretPlacesADeletion() {
    const std::string draft = "> q\n\n\nnext";
    const auto shown = showPrompt(draft);
    CHECK(shown.text == "q\n\nnext");
    std::string edited = shown.text;
    edited.erase(2, 1);   // Delete at 2: the line feed after the quote, which is text
    const auto e = editPrompt(draft, shown, edited, 2);
    CHECK(e.draft == "> q\n\nnext" && e.caret == 5);
}

// Text typed after, before and between quotes keeps each quote a quote, and the bytes are quoteForPrompt's.
void typingKeepsTheQuotes() {
    {
        const auto e = edit("> q\n\n", 2, 2, "Why?");
        CHECK(e.draft == "> q\n\nWhy?" && e.caret == 9);
    }
    {
        // Before a quote at the start: the text gets the blank line under it.
        const auto e = edit("> q\n\n", 0, 0, "x");
        CHECK(e.draft == "x\n\n> q\n\n" && e.caret == 1);
        CHECK(showPrompt(e.draft).text == "x\nq\n" && showPrompt(e.draft).toShown(e.caret) == 1);
    }
    {
        // Between two quotes.
        const auto e = edit("> a\n\n> b\n\n", 2, 2, "x");
        CHECK(e.draft == "> a\n\nx\n\n> b\n\n");
        CHECK(showPrompt(e.draft).quotes.size() == 2);
    }
    {
        // At the end of text before a quote: before the hidden blank line.
        const auto e = edit("ab\n\n> q\n\n", 2, 2, "c");
        CHECK(e.draft == "abc\n\n> q\n\n" && e.caret == 3);
    }
    {
        // Text before a quote erased: its blank line goes too, and the draft is the quote as quoteForPrompt wrote it.
        const auto e = edit("ab\n\n> q\n\n", 0, 2, "");
        CHECK(e.draft == "> q\n\n" && e.caret == 0);
    }
    // A paste of a quote's Markdown is a quote.
    CHECK(showPrompt(edit("", 0, 0, "> pasted\n\n").draft).quotes.size() == 1);
}

// A full draft takes only what fits: what is after the caret stays, and so does a quote.
void whatWasThereIsNeverCut() {
    const auto put = [](const std::string& draft, std::size_t at, const std::string& text, std::size_t limit) {
        const auto shown = showPrompt(draft);
        std::string edited = shown.text;
        edited.insert(at, text);
        return editPrompt(draft, shown, edited, at + text.size(), limit);
    };
    const auto full = put("abcZ", 3, "\n", 4);
    CHECK(full.draft == "abcZ" && full.caret == 3 && full.omitted == 1);
    const auto some = put("abZ", 2, "x\xC3\xA9", 5);
    CHECK(some.draft == "abxZ" && some.caret == 3 && some.omitted == 2);
    // The blank line that keeps a quote a quote is counted too.
    CHECK(put("> q\n\n", 0, "x", 7).draft == "> q\n\n");
    CHECK(put("> q\n\n", 0, "xy", 8).draft == "x\n\n> q\n\n");
    CHECK(put("abcZ", 3, "\n", 5).draft == "abc\nZ");
}

// The caret and a selection's ends step over a quote: to its far side in the way they moved.
void arrowsStepOverAQuote() {
    const auto shown = showPrompt("> q\n\nab");    // "q\nab", the quote [0, 2)
    CHECK(snapPromptOffset(shown, 2, 1) == 0);       // Left from after it
    CHECK(snapPromptOffset(shown, 0, 1) == 2);       // Right from before it
    CHECK(snapPromptOffset(shown, 3, 3) == 3);       // outside: stays
    CHECK(snapPromptOffset(shown, 2, 0) == 0);
    const auto two = showPrompt("> a\n\n> b\n\n");   // "a\nb\n": [0, 2) and [2, 4)
    CHECK(snapPromptOffset(two, 4, 3) == 2 && snapPromptOffset(two, 2, 1) == 0);
    CHECK(snapPromptOffset(two, 0, 1) == 2 && snapPromptOffset(two, 2, 3) == 4);
}

// Several quotes keep the order they were added in, each its own unit.
void quotesKeepTheirOrder() {
    const auto shown = showPrompt("> one\n\n> two\n\n> three\n\n");
    CHECK(shown.text == "one\ntwo\nthree\n");
    CHECK(shown.quotes.size() == 3);
    CHECK(shown.quotes.size() == 3 && shown.quotes[0].lineFrom == 0 && shown.quotes[1].lineFrom == 4 &&
          shown.quotes[2].lineFrom == 8);
    // Removing the middle one leaves the others in order.
    CHECK(edit("> one\n\n> two\n\n> three\n\n", 4, 5, "").draft == "> one\n\n> three\n\n");
}

// A copy of a selection holding a quote is the Markdown, the quote whole.
void copyIsTheMarkdown() {
    const std::string draft = "ab\n\n> q\n\ncd";
    const auto shown = showPrompt(draft);     // "ab\nq\ncd", the quote [2, 5)
    CHECK(shown.text == "ab\nq\ncd");
    CHECK(shown.holdsQuote(2, 5) && !shown.holdsQuote(0, 2) && !shown.holdsQuote(5, 7));
    CHECK(shown.draftText(draft, 2, 5) == "> q\n\n");
    CHECK(shown.draftText(draft, 0, 7) == "ab\n\n> q\n\ncd");
    CHECK(shown.draftText(draft, 2, 6) == "> q\n\nc");
}

}  // namespace

int main() {
    showsQuotesAsTheirLines();
    anEditTouchingAQuoteRemovesItWhole();
    theCaretPlacesADeletion();
    typingKeepsTheQuotes();
    whatWasThereIsNeverCut();
    arrowsStepOverAQuote();
    quotesKeepTheirOrder();
    copyIsTheMarkdown();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("prompt quotes: all checks passed\n");
    return 0;
}
