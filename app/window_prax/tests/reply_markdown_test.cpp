// v1.0.80's tests/window/test_chat_links.cpp, its cases as they were (but for a made-up path), over the code carried into v2.
// The links the prompt and the tool lines show (chat_links, chat_markdown.h): found as a bubble finds them, the bytes
// of the text they cover, and where each goes. Pure logic: no window, no fonts, no clock, no network.

#include <cstdio>
#include <string>
#include <vector>

#include "elements/reply_markdown.h"

namespace {

using namespace nexus::app::window_prax;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The covered text of each link, and its destination, as "text -> href" lines.
std::vector<std::string> links(const std::string& text, bool preserveBreaks = true) {
    std::vector<std::string> out;
    for (const auto& link : chat_links(text, preserveBreaks)) {
        if (link.start > link.end || link.end > text.size()) {
            out.push_back("bad range");
            continue;
        }
        out.push_back(text.substr(link.start, link.end - link.start) + " -> " + link.href);
    }
    return out;
}

using List = std::vector<std::string>;

// What the bubble calls a link (its runs with an href), for the same text: the prompt and the bubble agree.
List bubbleLinks(const std::string& text) {
    List out;
    const auto take = [&](const std::vector<ChatRun>& runs) {
        for (const auto& run : runs)
            if (!run.href.empty()) out.push_back(run.text + " -> " + run.href);
    };
    for (const auto& paragraph : parse_chat_markdown(text, true)) {
        take(paragraph.runs);
        for (const auto& row : paragraph.table_rows)
            for (const auto& cell : row) take(cell.runs);
    }
    return out;
}

void prompt() {
    const std::string url = "https://github.com/google-antigravity/antigravity-cli/issues/1890";
    // Pasted alone.
    CHECK(links(url) == List{url + " -> " + url});
    // Mid-sentence, with the byte range exactly the URL's.
    const std::string mid = "see " + url + " for the bug";
    CHECK(links(mid) == List{url + " -> " + url});
    CHECK((chat_links(mid, true) == std::vector<ChatLink>{{4, 4 + url.size(), url}}));
    // At the end with no space after it, as it is while being typed.
    CHECK(links("look at " + url) == List{url + " -> " + url});
    // Sentence punctuation after it is not the link's, as in the bubble (GFM's extended autolink path validation).
    CHECK(links("Is it " + url + "?") == List{url + " -> " + url});
    CHECK(links("It is " + url + ".") == List{url + " -> " + url});
    CHECK(links("(see " + url + ")") == List{url + " -> " + url});
    CHECK(links("Read https://example.com/a, then stop.") == List{"https://example.com/a -> https://example.com/a"});
    // Two of them, and a www link, which goes to http as the bubble's does.
    CHECK(links("https://a.example/x and www.b.example/y\nhttp://c.example") ==
        (List{"https://a.example/x -> https://a.example/x", "www.b.example/y -> http://www.b.example/y",
              "http://c.example -> http://c.example"}));
    // Broken by an edit: a space typed into the host leaves the start a link to what is before it.
    CHECK(links("https://exam ple.com/path") == List{"https://exam -> https://exam"});
    // The scheme broken: no link at all.
    CHECK(links("htps://example.com/path").empty());
    CHECK(links("https//example.com/path").empty());
    // Controls: prose, a scheme a bubble does not open, an address, a URL in code.
    CHECK(links("Note: nothing here is a link").empty());
    CHECK(links("ftp://example.com/file").empty());
    CHECK(links("mail me at someone@example.com").empty());
    CHECK(links("run `curl https://example.com` now").empty());
    CHECK(links("").empty());
    // A written-out link colors its text, as the bubble shows it.
    CHECK(links("the [logs](https://example.test/log) are in") == List{"logs -> https://example.test/log"});
    // The same answer as the bubble's for each of the texts above, and for Markdown around a link.
    for (const std::string& text : {mid, "Is it " + url + "?", std::string("**bold** https://a.example/x _it_"),
            std::string("- item https://a.example/x\n- item two www.b.example"),
            std::string("# Heading https://a.example/x\n> quoted https://b.example/y"),
            std::string("| a | b |\n|---|---|\n| https://a.example/x | www.b.example |\n")}) {
        List covered;
        for (const auto& line : links(text)) covered.push_back(line);
        CHECK(covered == bubbleLinks(text));
    }
    // After Markdown the bubble drops (list markers, a quote's bar, emphasis), the range is still the URL's own bytes.
    const std::string listed = "- item https://a.example/x\n> quoted https://b.example/y";
    const auto found = chat_links(listed, true);
    CHECK(found.size() == 2);
    if (found.size() == 2) {
        CHECK(listed.substr(found[0].start, found[0].end - found[0].start) == "https://a.example/x");
        CHECK(listed.substr(found[1].start, found[1].end - found[1].start) == "https://b.example/y");
    }
    // A long prompt: every link found, each at its place.
    std::string longText;
    for (int i = 0; i < 2000; ++i) longText += "word https://example.com/" + std::to_string(i) + " more\n";
    const auto many = chat_links(longText, true);
    CHECK(many.size() == 2000);
    if (many.size() == 2000)
        CHECK(longText.substr(many[1999].start, many[1999].end - many[1999].start) == "https://example.com/1999");
}

// Tool lines are "<name>: <summary>" (supervisor.cpp), or the summary after a tool prompt such as Bash's "$ ".
void toolLines() {
    const std::string url = "https://github.com/google-antigravity/antigravity-cli/issues/1890";
    CHECK(links("WebFetch: " + url) == List{url + " -> " + url});
    CHECK((chat_links("WebFetch: " + url, true) == std::vector<ChatLink>{{10, 10 + url.size(), url}}));
    CHECK(links("$ curl -s https://a.example/x | diff - https://b.example/y") ==
        (List{"https://a.example/x -> https://a.example/x", "https://b.example/y -> https://b.example/y"}));
    CHECK(links("WebSearch: prax markdown autolinks").empty());
    CHECK(links("Read: /w/nexus/src/view.cpp").empty());
    CHECK(links("$ cmake --build build -j 8 && ctest -L unit").empty());
    CHECK(links("Grep: https?://").empty());
    // Each tool line Claude's driver writes ("<name>: <summary>", drivers/claude/src/driver.ts toolSummary): a link
    // only where the summary holds one.
    for (const std::string line : {"Bash: cd build &&   ctest -L unit", "Read: /w/src/view.cpp", "Edit: /w/a.cpp",
            "MultiEdit: /w/a.cpp", "Write: /w/b.cpp", "NotebookEdit: /w/n.ipynb", "Glob: /w", "Grep: /w/src", "LS: /w",
            "WebSearch: prax markdown autolinks", "Agent: Find the link colour", "Task: Find the link colour",
            "ToolSearch: select:WebFetch", "TodoWrite: {\"todos\":[]}", "mcp__nexus__nexus_cairn: links",
            "Note: something"})
        CHECK(links(line).empty());
    CHECK(links("Bash: curl -s \\ " + url + " | head") == List{url + " -> " + url});
    CHECK(links("WebSearch: see https://a.example/x") == List{"https://a.example/x -> https://a.example/x"});
}

// The source's bytes no run covers, as words: the markup the bubble does not show.
List markup(const std::string& text) {
    std::vector<bool> covered(text.size(), false);
    for (const auto& run : chat_source_runs(text, true)) {
        CHECK(run.start < run.end && run.end <= text.size());
        for (size_t i = run.start; i < run.end && i < text.size(); ++i) covered[i] = true;
    }
    List out;
    for (size_t i = 0; i < text.size();) {
        if (covered[i] || text[i] == ' ' || text[i] == '\n') { ++i; continue; }
        size_t j = i;
        while (j < text.size() && !covered[j] && text[j] != ' ' && text[j] != '\n') ++j;
        out.push_back(text.substr(i, j - i));
        i = j;
    }
    return out;
}

// The source's text in runs of `role`, or of inline code.
List inRole(const std::string& text, PrKitTextRole role, bool code = false) {
    List out;
    for (const auto& run : chat_source_runs(text, true))
        if (code ? run.inline_code : run.role == role && !run.inline_code) out.push_back(text.substr(run.start, run.end - run.start));
    return out;
}

void markdownInTheSource() {
    CHECK(markup("an *italic* word") == (List{"*", "*"}));
    CHECK(inRole("an *italic* word", PrKitTextRole_BodyItalic) == List{"italic"});
    CHECK(markup("an _italic_ word") == (List{"_", "_"}));
    CHECK(markup("a **bold** word") == (List{"**", "**"}));
    CHECK(inRole("a **bold** word", PrKitTextRole_Strong) == List{"bold"});
    CHECK(markup("run `ls -la` now") == (List{"`", "`"}));
    CHECK(inRole("run `ls -la` now", PrKitTextRole_Mono, true) == List{"ls -la"});
    CHECK(markup("# Heading") == List{"#"});
    CHECK(inRole("# Heading", PrKitTextRole_Title) == List{"Heading"});
    CHECK(markup("- one\n- two") == (List{"-", "-"}));
    CHECK(markup("1. one\n2. two") == (List{"1.", "2."}));
    CHECK(markup("> quoted\n> more") == (List{">", ">"}));
    CHECK(markup("```\nlet a = *b*;\n```") == (List{"```", "```"}));
    CHECK(markup("~~strike~~").empty());                      // not one of the bubble's extensions
    CHECK(markup("***both*** and **bold _in_ it**") == (List{"***", "***", "**", "_", "_", "**"}));
    // Strong emphasis is the Strong role, marked emphasized, so a bubble and the prompt draw it bold italic.
    List emphasized;
    for (const auto& run : chat_source_runs("***both*** and **bold _in_ it** and *only*", true))
        if (run.emphasized) emphasized.push_back(std::string("***both*** and **bold _in_ it** and *only*").substr(run.start, run.end - run.start));
    CHECK((emphasized == List{"both", "in"}));
    ChatParagraph table;
    table.table_rows = {{ChatCell{{ChatRun{"both", PrKitTextRole_Strong, {}, false, false, true}}}}};
    CHECK(chat_table_markdown(table) == "| ***both*** |\n| --- |");
    CHECK(markup("a *half").empty());                         // unclosed: text
    CHECK(markup("a **half*").size() <= 2);
    CHECK(markup("a `half").empty());
    CHECK(markup("`a*b*c` and *d*") == (List{"`", "`", "*", "*"}));
    CHECK(inRole("`a*b*c` and *d*", PrKitTextRole_Mono, true) == List{"a*b*c"});
    CHECK(markup("not \\*italic\\*") == (List{"\\", "\\"}));
    CHECK(markup("Note: plain words, 2 * 3 = 6").empty());
    CHECK(markup("[logs](https://example.test/log) here") == (List{"[", "](https://example.test/log)"}));
    // A long quoted prompt: every line placed, and in time (the quote's bar is no text of the source).
    std::string quoted;
    for (int i = 0; i < 5000; ++i) quoted += "> line " + std::to_string(i) + "\n";
    CHECK(markup(quoted).size() == 5000);
}

// An AI's reply as its bubble draws it (parse_chat_markdown, lines of a paragraph joined): a line per paragraph, each
// run's text, a link's text in <angle brackets> with where it goes after "->" when it opens.
List drawn(const std::string& text) {
    List out;
    for (const auto& paragraph : parse_chat_markdown(text, false)) {
        std::string line;
        for (const auto& run : paragraph.runs) {
            if (run.decoration) continue;
            line += run.href.empty() ? run.text : "<" + run.text + " -> " + run.href + ">";
        }
        out.push_back(line);
    }
    return out;
}

// The shapes of a written-out link an AI's reply arrives with (an Antigravity reply drew `[name` and `](file:///...)`
// as two paragraphs of raw text, 2026-11-30). A line feed inside the link's text, before its `](`, keeps it one link
// in one paragraph, as CommonMark has it, with no space drawn at the end of its text where the line feed was. A link to a local file (`file://`) shows its text alone, in the body's ink, and
// opens nothing: only web addresses open. A blank line ends a paragraph, so a `[` before one and a `](` after it are no
// link in Markdown, and the bubble invents none: the window's own break (a message taken into the turn mid-reply)
// is mended where it is made, not here (TranscriptItems, Entry::continues).
void linkShapes() {
    const std::string web = "https://example.test/scratch/board-trial-set.sh";
    const std::string file = "file:///Users/someone/scratch/trial-set-v1/board-trial-set.sh";
    CHECK(drawn("staged in [board-trial-set.sh](" + web + "), all proven") ==
          List{"staged in <board-trial-set.sh -> " + web + ">, all proven"});
    CHECK(drawn("staged in [board-trial-set.sh\n](" + web + "), all proven") ==
          List{"staged in <board-trial-set.sh -> " + web + ">, all proven"});
    CHECK(drawn("staged in [board-trial-\nset.sh](" + web + "), all proven") ==
          List{"staged in <board-trial- set.sh -> " + web + ">, all proven"});
    CHECK(drawn("staged in [board-trial-set.sh](" + file + "), all proven") ==
          List{"staged in board-trial-set.sh, all proven"});
    CHECK(drawn("staged in [board-trial-set.sh\n](" + file + "), all proven") ==
          List{"staged in board-trial-set.sh, all proven"});
    CHECK(links("staged in [board-trial-set.sh](" + file + ")", false).empty());
    CHECK(drawn("staged in [board-trial-set.sh\n\n](" + web + "), all proven") ==
          (List{"staged in [board-trial-set.sh", "](<" + web + " -> " + web + ">), all proven"}));
}

// Inline math of one symbol alone in an AI's reply draws as its character (an AI's "Frontier $\to$
// Heavy" drew its `$\to$`). Prices, other commands, formulas and code stay as written, and the source keeps its bytes.
void latexSymbols() {
    CHECK(drawn("strictly in reverse order: Frontier $\\to$ Heavy $\\to$ Pro $\\to$ Flash.") ==
          List{"strictly in reverse order: Frontier → Heavy → Pro → Flash."});
    CHECK(drawn("$\\rightarrow$ $\\leftarrow$ $\\gets$ $\\leftrightarrow$ $\\Rightarrow$ $\\times$ $\\le$ $\\leq$ $\\ge$ $\\geq$ "
                "$\\ne$ $\\neq$ $\\approx$ $\\pm$ $\\cdot$ $\\infty$") == List{"→ ← ← ↔ ⇒ × ≤ ≤ ≥ ≥ ≠ ≠ ≈ ± · ∞"});
    CHECK(drawn("**fast $\\to$ slow**") == List{"fast → slow"});
    CHECK(drawn("It costs $5 and $10 today.") == List{"It costs $5 and $10 today."});
    CHECK(drawn("Write `$\\to$` for an arrow.") == List{"Write $\\to$ for an arrow."});
    CHECK(drawn("```\na $\\to$ b\n```") == List{"a $\\to$ b\n"});
    CHECK(drawn("Unknown $\\foo$ and $x \\to y$ and $\\to x$.") == List{"Unknown $\\foo$ and $x \\to y$ and $\\to x$."});
    // A person's bubble draws what was typed; the runs placed in the source cover its own bytes, the `$\to$` in them.
    CHECK(parse_chat_markdown("a $\\to$ b", true).front().runs.front().text == "a $\\to$ b");
    const std::string source = "Frontier $\\to$ Heavy";
    const auto runs = chat_source_runs(source, false);
    CHECK(!runs.empty() && runs.front().start == 0 && runs.back().end == source.size());
}

// What of a reply still growing draws (chat_shown_while_growing): all but a link still arriving at its end, from its `[`.
void shownWhileGrowing() {
    const auto shown = [](const std::string& text) { return text.substr(0, chat_shown_while_growing(text)); };
    CHECK(shown("Cards staged off-board in ") == "Cards staged off-board in ");
    CHECK(shown("Cards staged in [board-trial") == "Cards staged in ");
    CHECK(shown("Cards staged in [board-trial-set.sh") == "Cards staged in ");
    CHECK(shown("Cards staged in [board-trial-set.sh\n") == "Cards staged in ");
    CHECK(shown("Cards staged in [board-trial-set.sh]") == "Cards staged in ");
    CHECK(shown("Cards staged in [board-trial-set.sh](") == "Cards staged in ");
    CHECK(shown("Cards staged in [board-trial-set.sh](file:///Users/someone/b.sh") == "Cards staged in ");
    CHECK(shown("Cards staged in [board-trial-set.sh](https://example.test/b.sh)") ==
          "Cards staged in [board-trial-set.sh](https://example.test/b.sh)");
    CHECK(shown("Cards staged in [board-trial-set.sh](https://example.test/b.sh), all") ==
          "Cards staged in [board-trial-set.sh](https://example.test/b.sh), all");
    // A `[` that is no link draws at once.
    CHECK(shown("an array a[i] = 0") == "an array a[i] = 0");
    CHECK(shown("see [1] and") == "see [1] and");
    CHECK(shown("odd [x](not a url") == "odd [x](not a url");
    CHECK(shown("a [stray\n\nparagraph") == "a [stray\n\nparagraph");
    CHECK(shown("a [" + std::string(300, 'x')) == "a [" + std::string(300, 'x'));
    // The last link only: one whole before it draws.
    CHECK(shown("[a](https://example.test/a) and [b") == "[a](https://example.test/a) and ");
}

} // namespace

int main() {
    prompt();
    toolLines();
    markdownInTheSource();
    linkShapes();
    latexSymbols();
    shownWhileGrowing();
    if (failures == 0) std::printf("chat links: all passed\n");
    return failures == 0 ? 0 : 1;
}
