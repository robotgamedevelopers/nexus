// Unit tests of a dashboard tab's logic without a page (app/window_prax/page/page_rules.h; v1.0.80's tests/window/test_sprint.cpp, carried): the routing of events between the page and the
// window, and the script and style nexus adds to the page. No OS, no clock, no window, no process, no network.

#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "page/page_rules.h"

namespace {

using namespace nexus::app::window_prax;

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
    constexpr PrAppModifierFlags kCmd = kPageCommand;
    for (char digit : std::string("1234567890"))
        CHECK(route_page_event(key(PrAppKey(digit), kCmd), true, false) == PageRoute::Window);
    for (PrAppKey k : {PrAppKey('T'), PrAppKey('W'), PrAppKey('='), PrAppKey('-'), PrAppKey('`')})
        CHECK(route_page_event(key(k, kCmd), true, false) == PageRoute::Window);
    CHECK(route_page_event(key('+', PrAppModifierFlags(kCmd | PrAppModifierFlag_Shift)), true, false) == PageRoute::Window);
    CHECK(route_page_event(key(PrAppKey_Escape, 0), true, false) == PageRoute::Window);
    CHECK(route_page_event(key(PrAppKey_Down, 0), true, false) == PageRoute::Page);
    CHECK(route_page_event(key(PrAppKey(' '), 0), false, false) == PageRoute::Page);
    // The keys that scroll the page go to it; Command-Up and Command-Down too (to its top and its bottom).
    for (PrAppKey k : std::initializer_list<PrAppKey>{PrAppKey_Up, PrAppKey_Down, PrAppKey_PageUp, PrAppKey_PageDown,
             PrAppKey_Home, PrAppKey_End})
        CHECK(route_page_event(key(k, 0), false, false) == PageRoute::Page);
    CHECK(route_page_event(key(PrAppKey(' '), PrAppModifierFlag_Shift), false, false) == PageRoute::Page);
    CHECK(route_page_event(key(PrAppKey_Up, kCmd), false, false) == PageRoute::Page);
    CHECK(route_page_event(key(PrAppKey_Down, kCmd), false, false) == PageRoute::Page);
    PrAppEvent text = pointer(PrAppEventKind_Text);
    CHECK(route_page_event(text, false, false) == PageRoute::Page);
    text.modifiers = kCmd;
    CHECK(route_page_event(text, false, false) == PageRoute::Window);
    CHECK(route_page_event(pointer(PrAppEventKind_Paste), false, false) == PageRoute::Page);
    CHECK(route_page_event(pointer(PrAppEventKind_PointerMove), false, false) == PageRoute::Both);
    CHECK(route_page_event(pointer(PrAppEventKind_PointerDown), true, false) == PageRoute::Page);
    CHECK(route_page_event(pointer(PrAppEventKind_PointerDown), false, false) == PageRoute::Window);
    CHECK(route_page_event(pointer(PrAppEventKind_Scroll), true, false) == PageRoute::Page);
    CHECK(route_page_event(pointer(PrAppEventKind_Scroll), false, false) == PageRoute::Window);
    CHECK(route_page_event(pointer(PrAppEventKind_PointerUp), false, true) == PageRoute::Page);
    CHECK(route_page_event(pointer(PrAppEventKind_PointerUp), true, false) == PageRoute::Window);
}

void preludeCarriesTheZonesAndEscapesThem() {
    std::string p = page_prelude("EST", "EDT");
    CHECK(has(p, "STANDARD = \"EST\", DAYLIGHT = \"EDT\""));
    CHECK(!has(p, "@STD@") && !has(p, "@DST@"));
    CHECK(has(p, "DateTimeFormat") && has(p, "formatToParts") && has(p, "toLocaleTimeString"));
    std::string odd = page_prelude("a\"b</script>", "c\\d\n");
    CHECK(has(odd, "\"a\\\"b\\u003c/script>\"") && has(odd, "\"c\\\\d\\n\""));
}

PageLook fitted(const char* selector) {
    PageLook look;
    look.fit_selector = selector;
    return look;
}

// A page with no profile gets no sheet; a profile's own sheet is all of it until its panel is measured.
void aProfileIsOnlyWhatItSays() {
    CHECK(page_style({}, PanelFit{10, 1, 1}).empty());
    PageLook own = fitted("#report");
    own.style = "body { color:red }";
    CHECK(page_style(own, PanelFit{}) == own.style);
    const auto custom = page_style(own, PanelFit{10, 1, 1});
    CHECK(has(custom, "body { color:red }") && has(custom, "#report {") && has(custom, "100vh - 11.00px"));
    CHECK(!has(custom, "spend") && !has(custom, "sprint") && !has(custom, "folded"));
}

// Measured: the open panel reaches one gap above the viewport's bottom from its top, and the margin below it is at
// least the gap, so the next block starts at or below the bottom; the profile's rules for it go with it.
void styleStretchesTheOpenPanel() {
    PageLook look = fitted(".panel.spend");
    look.fit_open = ".panel.spend:not(.folded)";
    look.fit_style = ".panel.spend > .spend-body { flex: 1 1 auto; }";
    std::string s = page_style(look, PanelFit{547.5, 32, 64});
    CHECK(has(s, ".panel.spend:not(.folded) { display: flex; flex-direction: column; box-sizing: border-box; "
        "min-height: calc(100vh - 579.50px); margin-bottom: 64.00px; }"));
    CHECK(has(s, look.fit_style.c_str()));
    // A page whose gap below is smaller than its gap between blocks: the margin grows to the gap.
    CHECK(has(page_style(look, PanelFit{100, 32, 8}), "calc(100vh - 132.00px); margin-bottom: 32.00px;"));
    CHECK(has(page_style(look, PanelFit{0, 0, 0}), "calc(100vh - 0.00px); margin-bottom: 0.00px;"));
}

// A link leaves the board for another document, or with target _blank; a place on the board, no URL, or a javascript:
// link stays.
void linksLeaveForAnotherDocument() {
    const std::string_view board = "http://studio.local:7300/";
    CHECK(link_leaves_page("https://github.com/mas-bandwidth/nova-sprint", board, ""));
    CHECK(link_leaves_page("http://studio.local:7300/cards/12", board, ""));
    CHECK(link_leaves_page("http://studio.local:7301/", board, ""));
    CHECK(link_leaves_page("mailto:someone@example.test", board, ""));
    CHECK(link_leaves_page("http://studio.local:7300/#later", board, "_blank"));
    CHECK(link_leaves_page("http://studio.local:7300/#later", board, "_BLANK"));
    CHECK(!link_leaves_page("http://studio.local:7300/#later", board, ""));
    CHECK(!link_leaves_page("http://studio.local:7300/#later", board, "_self"));
    CHECK(!link_leaves_page("http://studio.local:7300/", board, ""));
    CHECK(!link_leaves_page("http://studio.local:7300/#", "http://studio.local:7300/#earlier", ""));
    CHECK(!link_leaves_page("", board, "_blank"));
    CHECK(!link_leaves_page("javascript:void(0)", board, ""));
    CHECK(!link_leaves_page("JavaScript:go()", board, "_blank"));
    CHECK(!link_leaves_page("http://studio.local:7300/#a", "http://studio.local:7300/#b", "_top"));
}

// Only a web address is ever handed to the system (url_opener.h web_link): http:// or https://, the scheme in any case,
// with something after it; every other scheme is not. Plant: let web_link take any scheme.
void onlyWebLinksOpen() {
    CHECK(web_link("https://github.com/mas-bandwidth/nova-sprint"));
    CHECK(web_link("http://studio.local:7300/cards/12"));
    CHECK(web_link("HTTPS://Example.test/"));
    CHECK(!web_link("https://"));
    CHECK(!web_link("file:///tmp/notes.txt"));
    CHECK(!web_link("mailto:someone@example.test"));
    CHECK(!web_link("nexus-test:open"));
    CHECK(!web_link("javascript:void(0)"));
    CHECK(!web_link("//example.test/"));
    CHECK(!web_link(" https://example.test/"));
    CHECK(!web_link("https://example.test/a b"));
    CHECK(!web_link("https://example.test/a\"--gpu-launcher=calc"));
    CHECK(!web_link("https://example.test/a\\b"));
    CHECK(!web_link("https://example.test/<x>"));
    CHECK(!web_link("https://example.test/\t"));
    CHECK(!web_link("https://example.test/\x7f"));
    CHECK(web_link("https://ja.wikipedia.org/wiki/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"));
    CHECK(!web_link(""));
}

// What a page may ask of the network at all: every other scheme the fetcher knows, and any it learns, is refused.
void onlyTheWebIsAsked() {
    for (const char* url : {"https://board.test/x", "HTTP://board.test/", "data:text/plain,x", "blob:https://board.test/1", "about:blank"})
        CHECK(page_may_ask(url));
    for (const char* url : {"file:///tmp/notes.txt", "FILE:///tmp/notes.txt", "ftp://board.test/", "nexus:state", "javascript:1",
             " file:///tmp/x", "httpsx://a/", "//board.test/", "board.test/x", "", ":"})
        CHECK(!page_may_ask(url));
}

} // namespace

int main() {
    eventsAreRouted();
    preludeCarriesTheZonesAndEscapesThem();
    aProfileIsOnlyWhatItSays();
    styleStretchesTheOpenPanel();
    linksLeaveForAnotherDocument();
    onlyWebLinksOpen();
    onlyTheWebIsAsked();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("page rules passed\n");
    return 0;
}
