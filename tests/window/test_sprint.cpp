// Unit tests of a dashboard tab's logic without a page (src/sprint.h): the routing of events between the page and the
// window, and the script and style nexus adds to the page. No OS, no clock, no window, no process, no network.

#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "sprint.h"
#include "style.h"
#include "sync/dashboards.h"
#include "url_opener.h"

namespace {

using namespace nexus;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

bool has(const std::string& s, const char* part) {
    return s.find(part) != std::string::npos;
}

PrAppEvent key(PrAppKey k, PrAppModifierFlags modifiers) {
    PrAppEvent e{};
    e.kind = PrAppEventKind_KeyDown;
    e.keyboard.key = k;
    e.modifiers = modifiers;
    return e;
}

PrAppEvent pointer(PrAppEventKind kind) {
    PrAppEvent e{};
    e.kind = kind;
    return e;
}

// Every Command chord and Escape stay with the window; other keys and text go to the page; the pointer's presses and
// the wheel go where the pointer is, a release where its press went, and a move to both.
void eventsAreRouted() {
    constexpr PrAppModifierFlags kCmd = style::kCommand;
    for (char digit : std::string("1234567890"))
        CHECK(routeBoardEvent(key(PrAppKey(digit), kCmd), true, false) == BoardRoute::Window);
    for (PrAppKey k : {PrAppKey('T'), PrAppKey('W'), PrAppKey('='), PrAppKey('-'), PrAppKey('`')})
        CHECK(routeBoardEvent(key(k, kCmd), true, false) == BoardRoute::Window);
    CHECK(routeBoardEvent(key('+', PrAppModifierFlags(kCmd | PrAppModifierFlag_Shift)), true, false) == BoardRoute::Window);
    CHECK(routeBoardEvent(key(PrAppKey_Escape, 0), true, false) == BoardRoute::Window);
    CHECK(routeBoardEvent(key(PrAppKey_Down, 0), true, false) == BoardRoute::Page);
    CHECK(routeBoardEvent(key(PrAppKey(' '), 0), false, false) == BoardRoute::Page);
    // The keys that scroll the page go to it; Command-Up and Command-Down too (to its top and its bottom).
    for (PrAppKey k : std::initializer_list<PrAppKey>{PrAppKey_Up, PrAppKey_Down, PrAppKey_PageUp, PrAppKey_PageDown,
             PrAppKey_Home, PrAppKey_End})
        CHECK(routeBoardEvent(key(k, 0), false, false) == BoardRoute::Page);
    CHECK(routeBoardEvent(key(PrAppKey(' '), PrAppModifierFlag_Shift), false, false) == BoardRoute::Page);
    CHECK(routeBoardEvent(key(PrAppKey_Up, kCmd), false, false) == BoardRoute::Page);
    CHECK(routeBoardEvent(key(PrAppKey_Down, kCmd), false, false) == BoardRoute::Page);
    PrAppEvent text = pointer(PrAppEventKind_Text);
    CHECK(routeBoardEvent(text, false, false) == BoardRoute::Page);
    text.modifiers = kCmd;
    CHECK(routeBoardEvent(text, false, false) == BoardRoute::Window);
    CHECK(routeBoardEvent(pointer(PrAppEventKind_PointerMove), false, false) == BoardRoute::Both);
    CHECK(routeBoardEvent(pointer(PrAppEventKind_PointerDown), true, false) == BoardRoute::Page);
    CHECK(routeBoardEvent(pointer(PrAppEventKind_PointerDown), false, false) == BoardRoute::Window);
    CHECK(routeBoardEvent(pointer(PrAppEventKind_Scroll), true, false) == BoardRoute::Page);
    CHECK(routeBoardEvent(pointer(PrAppEventKind_Scroll), false, false) == BoardRoute::Window);
    CHECK(routeBoardEvent(pointer(PrAppEventKind_PointerUp), false, true) == BoardRoute::Page);
    CHECK(routeBoardEvent(pointer(PrAppEventKind_PointerUp), true, false) == BoardRoute::Window);
}

void preludeCarriesTheZonesAndEscapesThem() {
    std::string p = sprintPrelude("EST", "EDT");
    CHECK(has(p, "STANDARD = \"EST\", DAYLIGHT = \"EDT\""));
    CHECK(!has(p, "@STD@") && !has(p, "@DST@"));
    CHECK(has(p, "DateTimeFormat") && has(p, "formatToParts") && has(p, "toLocaleTimeString"));
    std::string odd = sprintPrelude("a\"b</script>", "c\\d\n");
    CHECK(has(odd, "\"a\\\"b\\u003c/script>\"") && has(odd, "\"c\\\\d\\n\""));
}

// The transfer animation may paint a card. The page retains its theme and its unmeasured layout.
void styleLeavesThePageBackgroundAlone() {
    CHECK(dashboardPageStyle({}, SpendFit{10, 1, 1}).empty());
    const auto custom = dashboardPageStyle({"body { color:red }", "", "#report"}, SpendFit{10, 1, 1});
    CHECK(has(custom, "body { color:red }") && has(custom, "#report {") && has(custom, "100vh - 11.00px"));
    CHECK(!has(custom, "spend") && !has(custom, "sprint") && !has(custom, "folded"));
    const auto base = dashboardPageStyle({"@sprint", "", ".panel.spend"}, SpendFit{});
    CHECK(base.starts_with(kSprintRepoLinkStyle));
    CHECK(has(base, ".cell.flash { animation-name:nexus-transfer; }"));
    CHECK(!has(base, "min-height: calc("));
    const auto paint = base.find("background-color:");
    CHECK(paint != std::string::npos && has(base, "@keyframes nexus-transfer { from {background-color:"));
    CHECK(base.find("background", paint + 1) == std::string::npos);
    CHECK(!has(base, "--bg") && !has(base, "transparent"));
}

// Measured: the open Cost breakdown reaches one gap above the viewport's bottom from its top, its body takes the
// height, and the margin below it is at least the gap, so the next block starts at or below the bottom; folded, it is
// left alone.
void styleStretchesTheOpenCostBreakdown() {
    std::string s = dashboardPageStyle({"@sprint", "", ".panel.spend"}, SpendFit{547.5, 32, 64});
    CHECK(has(s, ".panel.spend:not(.folded) { display: flex; flex-direction: column; box-sizing: border-box; "
        "min-height: calc(100vh - 579.50px); margin-bottom: 64.00px; }"));
    CHECK(has(s, ".panel.spend:not(.folded) > .spend-body { flex: 1 1 auto; }"));
    // A page whose gap below is smaller than its gap between blocks: the margin grows to the gap.
    CHECK(has(dashboardPageStyle({"@sprint", "", ".panel.spend"}, SpendFit{100, 32, 8}), "calc(100vh - 132.00px); margin-bottom: 32.00px;"));
    CHECK(has(dashboardPageStyle({"@sprint", "", ".panel.spend"}, SpendFit{0, 0, 0}), "calc(100vh - 0.00px); margin-bottom: 0.00px;"));
}

// A link leaves the board for another document, or with target _blank; a place on the board, no URL, or a javascript:
// link stays.
void linksLeaveForAnotherDocument() {
    const std::string_view board = "http://studio.local:7300/";
    CHECK(linkLeavesBoard("https://github.com/mas-bandwidth/nova-sprint", board, ""));
    CHECK(linkLeavesBoard("http://studio.local:7300/cards/12", board, ""));
    CHECK(linkLeavesBoard("http://studio.local:7301/", board, ""));
    CHECK(linkLeavesBoard("mailto:someone@example.test", board, ""));
    CHECK(linkLeavesBoard("http://studio.local:7300/#later", board, "_blank"));
    CHECK(linkLeavesBoard("http://studio.local:7300/#later", board, "_BLANK"));
    CHECK(!linkLeavesBoard("http://studio.local:7300/#later", board, ""));
    CHECK(!linkLeavesBoard("http://studio.local:7300/#later", board, "_self"));
    CHECK(!linkLeavesBoard("http://studio.local:7300/", board, ""));
    CHECK(!linkLeavesBoard("http://studio.local:7300/#", "http://studio.local:7300/#earlier", ""));
    CHECK(!linkLeavesBoard("", board, "_blank"));
    CHECK(!linkLeavesBoard("javascript:void(0)", board, ""));
    CHECK(!linkLeavesBoard("JavaScript:go()", board, "_blank"));
    CHECK(!linkLeavesBoard("http://studio.local:7300/#a", "http://studio.local:7300/#b", "_top"));
}

// Only a web address is ever handed to the system (url_opener.h webLink): http:// or https://, the scheme in any case,
// with something after it; every other scheme is not. Plant: let webLink take any scheme.
void onlyWebLinksOpen() {
    CHECK(webLink("https://github.com/mas-bandwidth/nova-sprint"));
    CHECK(webLink("http://studio.local:7300/cards/12"));
    CHECK(webLink("HTTPS://Example.test/"));
    CHECK(!webLink("https://"));
    CHECK(!webLink("file:///tmp/notes.txt"));
    CHECK(!webLink("mailto:someone@example.test"));
    CHECK(!webLink("nexus-test:open"));
    CHECK(!webLink("javascript:void(0)"));
    CHECK(!webLink("//example.test/"));
    CHECK(!webLink(" https://example.test/"));
    CHECK(!webLink("https://example.test/a b"));
    CHECK(!webLink("https://example.test/a\"--gpu-launcher=calc"));
    CHECK(!webLink("https://example.test/a\\b"));
    CHECK(!webLink("https://example.test/<x>"));
    CHECK(!webLink("https://example.test/\t"));
    CHECK(!webLink("https://example.test/\x7f"));
    CHECK(webLink("https://ja.wikipedia.org/wiki/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"));
    CHECK(!webLink(""));
}

// A page asks for web addresses, and those that hold what they name; every other scheme is refused, and what has none.
void aPageAsksOnlyTheWeb() {
    for (const char* url : {"http://studio.local:7300/", "https://board.test/x?file:///y", "data:text/plain,x",
             "about:blank", "about:srcdoc"})
        CHECK(pageMayAsk(url));
    for (const char* url : {"file:///tmp/notes.txt", "file://localhost/tmp/notes.txt", "FILE:///tmp/notes.txt",
             "ftp://board.test/", "nexus-test:open", "javascript:1", "view-source:http://board.test/", "httpsx://a/",
             " http://board.test/", "//board.test/", "/tmp/notes.txt", "http", "", ":"})
        CHECK(!pageMayAsk(url));
}

// The page starts at the first dashboard a tab would take (sync::boardAddress, dashboardProblem), never at one a tab
// refuses. Plant: take the list's first address unchecked (frame_host.cpp pollLink before).
void theBoardStartsAtAShownDashboard() {
    using sync::Dashboard;
    std::string name;
    CHECK(sync::boardAddress({{"Skipped", ""}, {"Build", "https://ci.test/"}}, &name) == "https://ci.test/");
    CHECK(name == "Build");
    CHECK(sync::boardAddress({{"Dashboard", "https://ci.test/", "sprint"}}, &name) == "https://ci.test/");
    CHECK(name == "sprint");
    CHECK(sync::boardAddress({}, &name).empty() && name.empty());
    CHECK(sync::boardAddress({Dashboard{"Sprint", "http://100.64.0.10:8080/"}}) == "http://100.64.0.10:8080/");
    CHECK(sync::boardAddress({Dashboard{"Odd", "file:///tmp/board.html"}, Dashboard{"Sprint", "https://board.test/"}}) ==
          "https://board.test/");
    CHECK(sync::boardAddress({Dashboard{"Odd", "nexus-test:open"}}).empty());
    CHECK(sync::boardAddress({Dashboard{"", "https://board.test/"}}).empty());
}

} // namespace

int main() {
    eventsAreRouted();
    preludeCarriesTheZonesAndEscapesThem();
    styleLeavesThePageBackgroundAlone();
    styleStretchesTheOpenCostBreakdown();
    linksLeaveForAnotherDocument();
    onlyWebLinksOpen();
    aPageAsksOnlyTheWeb();
    theBoardStartsAtAShownDashboard();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("sprint unit tests passed\n");
    return 0;
}
