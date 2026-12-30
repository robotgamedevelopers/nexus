// A dashboard tab's rules that need no page (v1.0.80: src/sprint.h, src/dashboard_style.h): which events go to the page,
// and the script and style nexus adds to it, only where the dashboard's profile says so. The page itself is
// page_view.h's, over Prax's HTML view; its address is the server's (app/sync/dashboards.h).

#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "pr/app.h"

namespace nexus::app::window_prax {

// The keys Command and Option are, by position (v1: src/style.h): Super and Alt on a Mac, Alt and Super on a PC.
#if defined(__APPLE__)
inline constexpr PrAppModifierFlags kPageCommand = PrAppModifierFlag_Super;
inline constexpr PrAppModifierFlags kPageOption = PrAppModifierFlag_Alt;
#else
inline constexpr PrAppModifierFlags kPageCommand = PrAppModifierFlag_Alt;
inline constexpr PrAppModifierFlags kPageOption = PrAppModifierFlag_Super;
#endif

// What nexus adds to a dashboard's page, by the dashboard's own id: the game's (scripts/views/window_dashboard.star),
// from the person's `dashboards` profile. Nothing for one with no profile: a plain web page. (v1: src/dashboard_style.h,
// whose "@sprint" words were in this program; the game has them now.)
struct PageLook {
    // One text of the page changed: the element `selector` finds, to `text`; with `from`, only once the page has loaded
    // and only while it says exactly that.
    struct Label {
        std::string selector, text, from;
        bool operator==(const Label&) const = default;
    };
    std::string style;          // CSS
    std::string script;         // JavaScript, run before the page's own
    bool prelude = false;       // the part of Intl the script engine lacks (page_prelude), before it
    std::string fit_selector;   // one panel to stretch to the first screen, if any
    std::string fit_open;       // the same panel only while it is open, for the rule; empty: fit_selector
    std::string fit_style;      // rules that go with it once it is measured
    std::string wait_child;     // the page is not shown as settled until this element has a child,
    std::string wait_if;        // where this one is on the page
    std::vector<Label> labels;
    std::string origin;         // the exact serialized web origin it is for, without a trailing slash; empty: any
    bool operator==(const PageLook&) const = default;
};

// Where an event goes while the sprint tab shows.
enum class PageRoute {
    Window,     // the window's own tree: the tab strip, and the keys nexus binds
    Page,       // the page only
    Both,       // a pointer move: the page and the strip each track the pointer
};

// The route of `event` while the sprint tab shows. `inPage` is true if the pointer is over the page's rectangle;
// `pressInPage` is true if the button now held was pressed over the page. Every Command chord (Command-1 to Command-0,
// Command-T, Command-W, the text scale's keys) and Escape (which hides the overlay) stay with the window, but for
// Command-Up and Command-Down, which scroll the page to its top and its bottom as on macOS; other keys,
// text, a paste and input-method composition go to the page; the pointer's presses and the wheel go where the pointer is, and a
// release where its press went.
PageRoute route_page_event(const PrAppEvent& event, bool inPage, bool pressInPage);

// The script nexus runs in each of the page's windows before the page's own scripts. Prax's QuickJS has no Intl, and
// its toLocaleString ignores the locale: the script supplies the part of Intl.DateTimeFormat (format, formatToParts)
// and Intl.NumberFormat the board uses, en-US only, with the Date toLocale*String forms over it, and groups the digits
// of Number and BigInt toLocaleString. `standardZone` and `daylightZone` are the short names of the local time zone
// (the system's tzname), which a date's offset picks between. Each part is used only if the engine lacks what it
// replaces.
std::string page_prelude(std::string_view standardZone, std::string_view daylightZone);

// The local time zone's names from the system, standard first, then daylight: tzname after tzset on POSIX (short
// names, such as EST and EDT), _get_tzname after _tzset on Windows (which gives the long names, such as Eastern
// Standard Time). Empty where the system has none.
struct ZoneNames {
    std::string standard;
    std::string daylight;
};
ZoneNames local_zone_names();

// The Cost breakdown panel as laid out, in CSS px, which board.h measures from the page after each paint (the page gives
// no other way to know how tall the header and tiles above it are): its top in the document; the gap above it, from the
// block before it, which is the page's gap between blocks; and the gap below it, to the block after it. A negative top
// is not measured yet.
struct PanelFit {
    double top = -1;
    double gap = 0;
    double below = 0;
};

// The style sheet nexus adds to a dashboard's page: the profile's own (PageLook::style), and, once its one panel to fit
// is measured, a rule that stretches it down to one gap above the bottom of the first screen, so that its border and
// rounded corners show with the page's own gap below them, and the next block starts at or below the screen's bottom
// (the owner 2026-11-10: not flush to the bottom, but no panel peeking in below it): a min-height of the viewport's
// height (100vh) less the top and the gap, and a bottom margin of at least the gap. page_view.h adds it to each
// document's head, as a style element with the id kPageStyleId, before the document paints, and sets it again when the
// measures move.
std::string page_style(const PageLook& look, const PanelFit& fit);

// Whether a click on a link would take the sprint tab off the board, so that board.h opens the link in the system's
// browser instead and the tab stays on the board. `href` is the link's URL as the page resolves it, `document` the
// board's document's URL, and `target` the link's target attribute. A link to another document leaves, wherever it
// is (another site, or another page of the board's server); so does a link with target _blank, which a browser opens
// in a new tab. A link to a place in the board's own document (the same URL but for its fragment) stays, as does a
// link with no URL or a javascript: one, which runs in the page.
bool link_leaves_page(std::string_view href, std::string_view document, std::string_view target);
constexpr std::string_view kPageStyleId = "nexus-page-style";

// Whether `url` is a web address, the only kind a page's link opens (v1: src/url_opener.h web_link): http:// or https://
// with something after it, and nothing in it that a shell or a program's arguments could take for its own.
bool web_link(std::string_view url);

// Whether a page may ask for `url` at all: the web's addresses, and those a page makes itself (data, blob, about). The
// fetcher under a page answers other schemes too, which are this machine's and never a web page's.
bool page_may_ask(std::string_view url);

} // namespace nexus::app::window_prax
