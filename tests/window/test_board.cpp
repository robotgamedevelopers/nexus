// A dashboard tab's page (src/board.h) over Prax's HTML stack, headless: a fixture board served from memory through the
// board's test network (Prax's null network and an intercepting fetcher: no socket, no live board), shown by the nexus
// view over a Prax UI context with no window and no GPU. The page's clocks are made up and stepped by the test; the
// fixture's script uses what the served board uses: a 1 s poll of /api/sprint with fetch, Intl.DateTimeFormat's parts,
// toLocaleTimeString, toLocaleString on Number and BigInt, session storage and a reload on a new build. Text is set in
// the system's fonts and scripts run in QuickJS: a functional test. The last two tests, but on Windows, are over the
// network a window's board has, from a server of their own on 127.0.0.1, with the system's clocks.

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <regex>
#include <filesystem>
#include <functional>
#include <random>
#include <set>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <chrono>
#include <csignal>
#include <fstream>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#endif

#include "pr/css_view.h"
#include "pr/dom.h"
#include "pr/font_set.h"
#include "pr/html.h"
#include "pr/kit.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#include "pr/ui.h"

#include "board.h"
#include "ui_compositor.h"
#include "model.h"
#include "style.h"
#include "view.h"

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

bool has(const std::string& s, const std::string& part) {
    return s.find(part) != std::string::npos;
}

constexpr const char* kUrl = "http://board.test:8080/";
// A second dashboard, on another server: a plain page.
constexpr const char* kOtherUrl = "http://other.test:9000/";

// The fixture: a dark page whose own background is the board's --bg, with an opaque tile, and the board's script
// habits.
constexpr const char* kPage = R"HTML(<!doctype html>
<html lang="en" data-theme="dark"><head><meta charset="utf-8"><title>fixture</title>
<style>:root, :root[data-theme="dark"] { --bg: #0d0f12; } body { background: var(--bg); margin: 0; }
.tile { background: #14171b; }</style></head>
<body><div class="tile" id="n">-</div><div id="clock">-</div><div id="zone">-</div><div id="polls">0</div>
<div id="again">first</div>
<script>
var polls = 0, build = null;
try { if (sessionStorage.getItem("reloaded") === "yes") document.getElementById("again").textContent = "reloaded"; } catch (e) {}
function zone(d) {
  var p = new Intl.DateTimeFormat("en-US", { timeZoneName: "short" }).formatToParts(d)
    .filter(function (x) { return x.type === "timeZoneName"; })[0];
  return p ? p.value : "";
}
function tick() {
  var d = new Date();
  var parts = new Intl.DateTimeFormat("en-US", { hour: "numeric", minute: "2-digit", second: "2-digit", hour12: true }).formatToParts(d);
  var period = parts.filter(function (q) { return q.type === "dayPeriod"; })[0];
  document.getElementById("clock").textContent = d.toLocaleTimeString("en-US", { hour: "numeric", minute: "2-digit", second: "2-digit" }) + "|" + (period ? period.value : "");
  document.getElementById("zone").textContent = zone(d);
}
function poll() {
  fetch("/api/sprint", { cache: "no-store" }).then(function (r) { return r.json(); }).then(function (j) {
    polls++;
    document.getElementById("polls").textContent = "polls " + polls;
    document.getElementById("n").textContent = "landed " + j.landed.toLocaleString("en-US") + " cents " + BigInt(j.cents).toLocaleString("en-US");
    if (build == null) build = j.build;
    else if (build !== j.build) { sessionStorage.setItem("reloaded", "yes"); location.reload(); }
  });
}
tick(); poll(); setInterval(function () { tick(); poll(); }, 1000);
</script></body></html>)HTML";

// The served board's first screen in its shape: a header and a row of tiles, then the Cost breakdown panel (the pie in
// a column of its own beside the table) and the next block below it, sized in rem as the board sizes them.
constexpr const char* kSpendPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>spend</title>
<style>html, body { margin: 0; } body { padding: 2rem 2rem 4rem; }
.top { height: 7.5rem; margin-bottom: 2rem; } .hero { height: 10rem; margin-bottom: 2rem; }
.panel { border: 1px solid #333; border-radius: 1.5rem; overflow: hidden; }
.panel-head { padding: 2rem 3rem 1rem; } .panel.folded > .scroll { display: none; }
.spend { margin-bottom: 4rem; }
.spend-body { display: grid; grid-template-columns: 3fr 7fr; align-items: stretch; }
.pie-wrap { display: flex; align-items: flex-start; justify-content: center; padding: 2rem 3rem; }
.pie { width: 100%; max-width: 12rem; aspect-ratio: 1 / 1; height: auto; }
.next { height: 20rem; } .rest { height: 3000px; }</style></head>
<body><header class="top">board</header><section class="hero" id="hero">tiles</section>
<section class="panel spend" id="spend"><div class="panel-head"><h2>Cost breakdown</h2></div>
<div class="scroll spend-body"><div class="pie-wrap"><svg class="pie" id="pie" viewBox="0 0 100 100"></svg></div>
<div class="rows toprows"><div>stream</div><div>a</div><div>b</div></div></div></section>
<section class="next" id="next">cards by state</section><section class="rest">work</section>
</body></html>)HTML";

// The board's links: one to another site (the repo's), one to another page of the board's server, one to a place on
// the board but with target _blank, one to a place on the board, one the page's own script handles, and one to
// another site that the page cancels itself.
constexpr const char* kLinksPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>links</title>
<style>html, body { margin: 0; } a { display: block; height: 40px; } .far { height: 3000px; }</style></head>
<body><a id="repo" href="https://github.test/nova-sprint">nova-sprint</a>
<a id="card" href="/cards/12">card 12</a>
<a id="blank" href="#later" target="_blank">later, new tab</a>
<a id="here" href="#later"><span id="inner">later</span></a>
<a id="script" href="javascript:void(document.title='ran')">run</a>
<a id="kept" href="https://github.test/kept">kept</a>
<div class="far"></div><div id="later">later</div>
<script>document.getElementById("kept").addEventListener("click", function (e) { e.preventDefault(); });</script>
</body></html>)HTML";

// Links whose schemes are not the web's, and a web link the page's own script clicks as the page loads (a script's
// click is not the person's).
constexpr const char* kSchemesPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>schemes</title>
<style>html, body { margin: 0; } a { display: block; height: 40px; }</style></head>
<body><a id="file" href="file:///tmp/notes.txt">file</a>
<a id="custom" href="nexus-test:open">custom</a>
<a id="custom-blank" href="nexus-test:open" target="_blank">custom, new tab</a>
<a id="web" href="https://github.test/web">web</a>
<a id="web-blank" href="https://github.test/blank" target="_blank">web, new tab</a>
<script>document.getElementById("web").click(); document.getElementById("web-blank").click();</script>
</body></html>)HTML";

// The served board's header and footer in their shape (nova-sprint's index.html): the logo tile and the wordmark in the
// brand's h1, the live clock on the right, the footer's link to the repository; and a link to another repository.
// Its "friends" section ids and labels are nova-sprint's own, so the word stays in this page only.
constexpr const char* kBrandPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>nova-sprint</title>
<style>:root { --text: #e6e8eb; } html, body { margin: 0; color: var(--text); }
.top { display: flex; align-items: center; justify-content: space-between; padding: 2rem; }
.brand, .meta, .right { display: contents; }
.brand h1 { margin: 0 1rem 0 0; display: inline-flex; align-items: center; gap: 1rem; font-size: 2.5rem; line-height: 3rem; font-weight: 650; letter-spacing: -.01em; }
img#logo.logo-tile { width: 6rem; height: 6rem; flex: none; border-radius: 22.5%; }
.wordmark { font-family: ui-rounded, "SF Pro Rounded", "Nunito", system-ui, sans-serif; font-weight: 800; font-size: 5.5rem; line-height: 6rem; letter-spacing: -.02em; color: var(--text); text-transform: lowercase; }
.wordmark.nofit { display: none; }
footer { margin-top: 3rem; font-size: 1.5rem; line-height: 2.25rem; text-align: center; }
a { display: inline-block; }</style></head>
<body><header class="top"><div class="brand"><h1><img id="logo" class="logo-tile" width="120" height="120"
alt="nova-sprint" src="data:image/gif;base64,R0lGODlhAQABAAAAACw="><span class="wordmark" id="wordmark">nova-sprint</span></h1>
<div class="meta"><span class="chip" id="ver-chip">version <b id="ver">v99.fixture</b></span><span class="chip">epoch <b>3</b></span></div></div>
<div class="right"><span class="live" id="live">Live</span></div></header>
<section class="panel friends"><div class="panel-head"><h2 id="ai-heading">Friends</h2><span id="friends-sub"></span></div>
<div id="friends"><div class="row head"><div id="ai-column">friend</div></div></div></section>
<p><a id="other" href="https://github.com/mas-bandwidth/nova-tools">nova-tools</a></p>
<footer id="foot"><a id="repo" href="https://github.com/mas-bandwidth/nova-sprint">https://github.com/mas-bandwidth/nova-sprint</a></footer>
<footer id="more"><span id="note">made by the sprint</span> <a id="repo2" href="https://github.com/mas-bandwidth/nova-sprint/">repo</a></footer>
</body></html>)HTML";

// A page whose code is a script of its own, app.js, as nova-sprint's board loads its code: the script says which build
// of it ran, and fills the page from one fetch of /api/sprint.
constexpr const char* kScriptedPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>scripted</title>
<style>html, body { margin: 0; background: #0d0f12; color: #e6e8eb; }</style></head>
<body><div id="build">-</div><div id="data">waiting</div><script src="/app.js"></script></body></html>)HTML";

std::string appScript(const char* build) {
    return std::string("document.getElementById('build').textContent = 'app ") + build + "';\n"
        "fetch('/api/sprint').then(function (r) { return r.json(); }).then(function (j) {\n"
        "  document.getElementById('data').textContent = 'landed ' + j.landed;\n"
        "});\n";
}

// What the fixture server answers, and what it was asked.
struct Server {
    bool down = false;              // every request fails as a refused connection
    const char* page = kPage;       // the page's HTML
    std::string build = "b1";
    bool numberPages = false;       // identify successive responses at the same URL
    int pages = 0;                  // requests for the page
    int polls = 0;                  // requests for /api/sprint
    bool holdPolls = false;
    std::vector<PrFetchInterceptRequest*> held;
    int cards = 0;                  // requests for a card's page, /cards/...
    int others = 0;                 // requests for the second dashboard's page
    std::string script = appScript("one");  // the page's /app.js
    int scripts = 0;                // requests for /app.js
    std::string body;               // the last answer's body, kept while the fetch copies it
    std::function<void()> pageAsked;    // called on the page's thread, mid-step, as each request for the page comes

    static void answer(void* context, PrFetchInterceptRequest* request) {
        Server& s = *static_cast<Server*>(context);
        std::string url(request->desc.url.data, request->desc.url.size);
        if (s.down) {
            prFetchInterceptRequestFail(request, PrNetError_Refused);
            return;
        }
        PrFetchHeader type{"Content-Type", "text/html; charset=utf-8"};
        uint16_t status = 200;
        if (url == kUrl) {
            ++s.pages;
            if (s.pageAsked) s.pageAsked();
            s.body = s.page;
            if (s.numberPages) s.body += "<span hidden id='response-" + std::to_string(s.pages) + "'></span>";
        } else if (has(url, "/api/sprint")) {
            ++s.polls;
            if (s.holdPolls) { s.held.push_back(request); return; }
            type.value = PrStringView{"application/json", 16};
            s.body = R"({"landed": 1234567, "cents": "12345678901", "build": ")" + s.build + "\"}";
        } else if (url == std::string(kUrl) + "app.js") {
            ++s.scripts;
            type.value = PrStringView{"text/javascript", 15};
            s.body = s.script;
        } else if (url == kOtherUrl) {
            ++s.others;
            s.body = "<!doctype html><title>other</title><p>the second dashboard</p>";
        } else if (has(url, "/cards/")) {
            ++s.cards;
            s.body = "<!doctype html><title>card</title><p>a card</p>";
        } else {
            status = 404;
            s.body = "not here";
        }
        PrFetchInterceptResponse response{
            .status = status,
            .type = PrFetchResponseType_Basic,
            .headers = &type,
            .headerCount = 1,
            .body = PrByteView{reinterpret_cast<const uint8_t*>(s.body.data()), s.body.size()},
            .url = {},
        };
        prFetchInterceptRequestRespond(request, &response);
    }
};

// The page's clocks: monotonic from 0 and a wall clock from a fixed instant, both stepped by the test.
// Read on the page's thread (board.h), stepped on the test's.
struct Clock {
    std::atomic<double> ms{0};
    static double now(void* context) { return static_cast<Clock*>(context)->ms.load(); }
    static double wall(void* context) { return 1794326567000.0 + static_cast<Clock*>(context)->ms.load(); }
};

// The window with no window, the sprint tab first and one AI, and the board over the fixture.
struct Harness {
    Server server;
    Clock clock;
    Model model{std::vector<AIInfo>{AIInfo{"f1", "m"}}, std::vector<std::string>{"Dashboard"}};
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTree* tree = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Look look;
    View view;
    PraxBoard* board = nullptr;
    std::vector<std::string> opened;    // what the board gave the system to open: the test's opener, no browser
    bool visible = true;
    double time = 1000;
    PrVec2 extent{1000, 780};       // the window's, px

    // `offered`: the board starts with no address and waits for one (offer), as a window's does; otherwise kUrl.
    // `live`: the address of a server of the test's own on this machine, which the board reaches over the network it has
    // in a window, with the system's clocks.
    explicit Harness(bool prewarm = false, std::string storageDirectory = {}, bool offered = false,
        const std::string& live = {}) {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 1};
        tree = prLayoutTreeCreate(&desc);
        ui = createUi(tree);
        PrKitTheme theme = windowTheme(fonts, false);
        kit = prKitCreate(ui, &theme);
        PraxBoard::Desc b;
        if (prewarm) b.initialExtent = extent;
        b.storageDirectory = std::move(storageDirectory);
        b.look = {"@sprint", "@sprint", ".panel.spend"};
        b.kit = kit;
        b.fonts = fonts;
        if (!offered)
            b.url = live.empty() ? kUrl : live;
        if (live.empty()) {
            b.answer = Server::answer;
            b.answerContext = &server;
            b.now = Clock::now;
            b.wallNow = Clock::wall;
            b.clockContext = &clock;
        }
        b.visible = [this] { return visible; };
        b.open = [this](const std::string& url) { opened.push_back(url); };
        board = new PraxBoard(b);
        view.model = &model;
        view.look = &look;
        view.board = board;
        view.extent = extent;
    }

    ~Harness() {
        board->onPage([&](PrHtmlPage*) {
            for (auto* request : server.held) prFetchInterceptRequestFail(request, PrNetError_Refused);
            server.held.clear();
        });
        delete board;
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    // One frame, `seconds` (50 ms) after the last on both clocks. The test waits for the page's thread at the frame's
    // start and end, so that each frame shows what the frame before handed the page, as a frame of the app does once
    // the page has caught up: the checks see one order of events.
    void frame(double seconds = 0.05) {
        time += seconds;
        clock.ms = clock.ms.load() + seconds * 1000;
        board->frame(time, prAppDisplayDefault());
        board->wait();
        view.extent = extent;
        PrUiFrameDesc desc{.time = time, .delta = seconds, .extent = extent, .maxRounds = 4,
            .display = prAppDisplayDefault(), .preferences = {}};
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Harness& h = *static_cast<Harness*>(context);
            buildWindow(h.view, h.kit, kPrLayoutNodeNone);
        }, this);
        board->wait();
    }

    void frames(int n) {
        for (int i = 0; i < n; ++i)
            frame();
    }

    std::string text() { return board->bodyText(); }

    // Runs `fn` with the page's document on the page's thread (board.h onPage), if there is one.
    void dom(const std::function<void(PrDomDocument* document)>& fn) {
        board->onPage([&](PrHtmlPage* page) {
            PrDomDocument* d = page != nullptr ? prHtmlWindowDocument(prHtmlPageWindow(page)) : nullptr;
            if (d != nullptr) {
                fn(d);
            }
        });
    }

    static PrDomElement* byId(PrDomDocument* d, const char* id) {
        return prDomNodeGetElementById(prDomDocumentAsNode(d), PrStringView{id, std::strlen(id)});
    }

    bool hasStyle() {
        bool has = false;
        dom([&](PrDomDocument* d) {
            has = prDomNodeGetElementById(prDomDocumentAsNode(d), PrStringView{kSprintStyleId.data(),
                kSprintStyleId.size()}) != nullptr;
        });
        return has;
    }

    // The text of the document that a frame shows, whatever its origin.
    std::string frameText(const char* id) {
        std::string text;
        dom([&](PrDomDocument* d) {
            PrHtmlElement* frame = prHtmlElementQuery(prDomElementAsEventTarget(byId(d, id)));
            PrHtmlWindow* window = frame != nullptr ? prHtmlElementContentWindow(frame) : nullptr;
            PrDomDocument* shown = window != nullptr ? prHtmlWindowDocument(window) : nullptr;
            if (shown == nullptr) return;
            PrRawString content = prDomNodeTextContent(prDomElementAsNode(prDomDocumentElement(shown)));
            const PrStringView view = prRawStringView(&content);
            text.assign(view.data != nullptr ? view.data : "", view.size);
            prRawStringReset(&content);
        });
        return text;
    }

    // An element's border box in the viewport, CSS px, as laid out now.
    PrDomRect rect(const char* id) {
        PrDomRect r{};
        dom([&](PrDomDocument* d) { r = prCssElementGetBoundingClientRect(byId(d, id)); });
        return r;
    }

    // The viewport's height, CSS px: the page's pane below the tab strip.
    double viewportHeight() {
        double height = 0;
        dom([&](PrDomDocument* d) { height = prCssElementClientHeight(prCssDocumentScrollingElement(d)); });
        return height;
    }

    // The page's own scroll: where it is, where it is set, and how far it goes.
    double scrollTop() {
        double top = 0;
        dom([&](PrDomDocument* d) { top = prCssElementScrollTop(prCssDocumentScrollingElement(d)); });
        return top;
    }

    void setScrollTop(double top) {
        dom([&](PrDomDocument* d) { prCssElementSetScrollTop(prCssDocumentScrollingElement(d), top); });
    }

    double scrollMax() {
        double max = 0;
        dom([&](PrDomDocument* d) {
            PrDomElement* s = prCssDocumentScrollingElement(d);
            max = prCssElementScrollHeight(s) - prCssElementClientHeight(s);
        });
        return max;
    }

    // A click of the primary button at the centre of the element, as the window passes it to the board, and a frame.
    void click(const char* id) {
        const PrDomRect r = rect(id);
        const PrRect pane = board->pane();
        PrAppEvent e{};
        e.kind = PrAppEventKind_PointerDown;
        e.pointer.position = PrVec2{pane.left + float(r.x + r.width / 2), pane.top + float(r.y + r.height / 2)};
        e.pointer.primary = true;
        e.pointer.clicks = 1;
        board->event(e);
        e.kind = PrAppEventKind_PointerUp;
        board->event(e);
        frames(3);
    }
};

// The page loads, its first answer paints, and the board's script runs: the digits grouped, the clock in en-US with
// its period, and the zone the system names for the date.
void loadsPollsAndFormats() {
    Harness h;
    h.frames(10);
    CHECK(h.server.pages == 1);
    CHECK(h.board->settled());
    CHECK(h.board->problem().empty());
    std::string t = h.text();
    CHECK(has(t, "landed 1,234,567 cents 12,345,678,901"));
    CHECK(std::regex_search(t, std::regex(R"(\d{1,2}:\d{2}:\d{2} (AM|PM)\|(AM|PM))")));
    if (failures != 0)
        std::fprintf(stderr, "the page's text: %s\n", t.c_str());
    std::time_t wall = std::time_t(Clock::wall(&h.clock) / 1000);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &wall);
#else
    localtime_r(&wall, &local);
#endif
    const ZoneNames zones = localZoneNames();
    std::string zone = local.tm_isdst > 0 ? zones.daylight : zones.standard;
    CHECK(has(t, "first"));
    CHECK(!zone.empty() && has(t, zone));
    CHECK(h.hasStyle());
    // The page is opaque: its canvas is the page's own --bg (#0d0f12), which the recorded list fills edge to edge.
    PrColor canvas = h.board->canvas();
    CHECK(canvas.a == 1.0f);
    CHECK(std::fabs(canvas.r - 0x0d / 255.0f) < 0.01f && std::fabs(canvas.g - 0x0f / 255.0f) < 0.01f &&
        std::fabs(canvas.b - 0x12 / 255.0f) < 0.01f);
    // A second's frames: the 1 s poll runs again.
    int polls = h.server.polls;
    h.frames(22);
    CHECK(h.server.polls > polls);
}

// Background polling continues both behind an AI tab and while the overlay is hidden.
void backgroundUpdatesAndOptOut() {
    Harness h;
    h.frames(10);
    CHECK(h.board->settled());
    CHECK(h.model.select_tab(1));
    h.frame();
    int polls = h.server.polls;
    h.frames(100);
    CHECK(h.server.polls > polls && h.server.pages == 1);
    h.visible = false;
    h.frame();
    polls = h.server.polls;
    h.frames(100);
    CHECK(h.server.polls > polls && h.server.pages == 1);
    h.board->setBackgroundUpdates(false);
    h.frame();
    polls = h.server.polls;
    h.frames(100);
    CHECK(h.server.polls == polls);
    h.board->setBackgroundUpdates(true);
    h.frames(3);
    CHECK(h.server.polls > polls);
}

// A slow network request never delays a tab switch or overlay reveal. Local DOM changes still paint.
void preparationRendersWithoutNetwork() {
    Harness h;
    h.frames(10);
    CHECK(h.board->settled());
    h.model.select_tab(1);
    h.frame();
    h.board->onPage([&](PrHtmlPage*) { h.server.holdPolls = true; });
    h.frames(30);
    CHECK(!h.server.held.empty() && !h.board->settled());
    h.dom([&](PrDomDocument* d) {
        prDomNodeSetTextContent(prDomElementAsNode(Harness::byId(d, "n")), PrStringView{"latest local data", 17});
    });
    const int pages = h.server.pages;
    const int polls = h.server.polls;
    h.board->prepare(h.extent);
    h.view.pendingBoardId = h.model.tab(0).id;
    h.model.select_tab(0);    // selected on the press (view.cpp select); the page prepares behind it
    h.frames(3);
    CHECK(h.board->prepared() && h.model.active() == 0);
    CHECK(h.server.pages == pages && h.server.polls == polls);
    CHECK(has(h.text(), "latest local data"));
    h.visible = false;
    h.frame();
    h.board->prepare({});
    const auto reveal = h.board->postedStep();
    h.board->wait();
    CHECK(h.board->readyToReveal(reveal));
    CHECK(!h.board->settled() && h.server.pages == pages);
}

// A new build reloads the page, and nexus's script runs again in the new document: the clock and the digits are still
// formatted, and the style is added again.
void aNewBuildReloadsWithThePrelude() {
    Harness h;
    h.frames(10);
    h.server.build = "b2";
    h.frames(40);
    CHECK(h.server.pages == 2);
    std::string t = h.text();
    CHECK(has(t, "reloaded"));
    CHECK(has(t, "landed 1,234,567"));
    CHECK(std::regex_search(t, std::regex(R"(\d{1,2}:\d{2}:\d{2} (AM|PM))")));
    CHECK(h.hasStyle());
}

// A board that cannot be reached says so and what to do, and loads once it can, trying again every 10 s.
void anUnreachableBoardSaysWhyAndRecovers() {
    Harness h;
    h.server.down = true;
    h.frames(10);
    CHECK(has(h.board->problem(), "cannot load the dashboard from http://board.test:8080/"));     // the log's detail
    CHECK(has(h.board->problem(), "`dashboard` line in nexus-server's config"));
    CHECK(h.board->loadFailed());       // the window shows only its short line (ui_text dashboard_failed)
    h.server.down = false;
    h.frames(100);      // 5 s: not yet
    CHECK(!h.board->problem().empty() && h.server.pages == 0);
    h.frames(120);      // past 10 s
    CHECK(h.server.pages == 1);
    CHECK(h.board->problem().empty() && has(h.text(), "landed 1,234,567"));
    CHECK(!h.board->loadFailed());
}

// The board waits for the address the server gives and says so; an empty one is none, and it keeps waiting. Once
// given, the address is the page's.
void theServersAddressLoads() {
    Harness h(true, {}, true);
    h.model.select_tab(0);
    for (int i = 0; i < 20 && h.board->problem().empty(); ++i) h.frame();
    CHECK(h.board->problem().find("waiting for nexus-server") != std::string::npos && h.server.pages == 0);
    h.board->offer({});
    h.frames(20);
    CHECK(h.board->problem().find("waiting for nexus-server") != std::string::npos && h.server.pages == 0);
    h.board->offer(kUrl, "sprint", {"@sprint", "@sprint", ".panel.spend"});
    for (int i = 0; i < 200 && !h.board->settled(); ++i) h.frame();
    CHECK(h.board->settled() && h.server.pages == 1);
    CHECK(h.board->problem().empty() && has(h.text(), "first"));
}

// Each tab takes only its own profile, even at the same URL. Editing a profile reloads the
// document so that old page globals go away along with its stylesheet.
void namedProfiles() {
    policy::Host host("client");
    WindowApplication window;
    window.update(host, "dashboard", "", false, false, 0, 1);
    const DashboardStyle sprint{"@sprint", "@sprint", ".panel.spend"};
    CHECK(window.surface.dashboardStyle("sprint") == sprint);
    CHECK(window.surface.dashboardStyle("Dashboard") == DashboardStyle{});
    CHECK(window.surface.dashboardStyle("Sprint") == DashboardStyle{});
    CHECK(window.surface.dashboardStyle("Other") == DashboardStyle{});
    AccountSurface surface;
    CHECK(!readSurfaceFrom(R"({"dashboards":{"Orders":{"script":42}}})", surface));
    CHECK(!readSurfaceFrom(R"({"dashboards":{"Orders":{"unknown":""}}})", surface));
    CHECK(!readSurfaceFrom(R"({"dashboards":{"Orders":{},"Orders":{}}})", surface));
    CHECK(!readSurfaceFrom(R"({"dashboards":{"Orders":{"origin":"https://board.test/path"}}})", surface));
    CHECK(readSurfaceFrom(R"({"dashboards":{"Orders":{"style":"#wordmark{height:56px}",
        "script":"globalThis.label='Orders';","fit_selector":"#totals","origin":"http://board.test:8080"}}})", surface));
    CHECK(surface.dashboardStyle("Orders").fitSelector == "#totals");
    Harness h(true, {}, true);
    h.model.select_tab(0);
    h.server.numberPages = true;
    h.server.page = R"HTML(<!doctype html><title>board</title><p id="wordmark">plain</p>
        <script>if (globalThis.label) document.getElementById("wordmark").textContent = label;</script>)HTML";
    const auto select = [&](const std::string& name, int count) {
        h.board->offer(kUrl, name, surface.dashboardStyle(name));
        // A request can reach the fake server while settled() still describes the previous
        // document. Observe the response marker after the inline script on the page thread.
        // The expected text and stylesheet stay independent assertions below.
        const std::string marker = "response-" + std::to_string(count);
        bool current = false;
        int requests = 0;
        for (int i = 0; i < 200; ++i) {
            h.frame();
            h.dom([&](PrDomDocument* document) {
                requests = h.server.pages;
                current = Harness::byId(document, marker.c_str()) != nullptr;
            });
            if (current && h.board->settled()) break;
        }
        CHECK(current && h.board->settled() && requests == count);
    };
    select("Orders", 1);
    CHECK(has(h.text(), "Orders") && h.hasStyle() && h.rect("wordmark").height == 56);
    surface.dashboards["Orders"].script = "globalThis.label='Today';";
    select("Orders", 2);
    CHECK(has(h.text(), "Today"));
    surface.dashboards["Orders"].origin = "https://other.test";
    select("Orders", 3);
    CHECK(has(h.text(), "plain") && !h.hasStyle());
    surface.dashboards["Orders"].origin.clear();
    select("Orders", 4);
    CHECK(has(h.text(), "Today") && h.hasStyle());
    select("Other", 5);
    CHECK(has(h.text(), "plain") && !h.hasStyle());
}

// A new profile is a new document: from the offer, the board is not settled until the page's thread has finished the
// step that took the offer up, though the request for the new page is answered within that step and the page before
// it had settled. (The page's thread steps on its own as well as at the window's frames, so a test that offered, saw
// the request counted and read settled() could see the old page's settle, under load: the check is made here from
// within that step, where it always falls between the answer and the step's publish.)
void anOfferUnsettlesUntilItsStepEnds() {
    Harness h(true, {}, true);
    h.model.select_tab(0);
    h.server.page = R"HTML(<!doctype html><title>board</title><p id="wordmark">plain</p>
        <script>if (globalThis.label) document.getElementById("wordmark").textContent = label;</script>)HTML";
    h.board->offer(kUrl, "Orders", {});
    for (int i = 0; i < 200 && !h.board->settled(); ++i) h.frame();
    CHECK(h.board->settled() && h.server.pages == 1 && has(h.text(), "plain"));
    int asked = 0;
    bool settledWhenAsked = false;
    h.server.pageAsked = [&] { ++asked; settledWhenAsked = settledWhenAsked || h.board->settled(); };
    DashboardStyle today;
    today.script = "globalThis.label='Today';";
    h.board->offer(kUrl, "Orders", today);
    for (int i = 0; i < 200 && (h.server.pages < 2 || !h.board->settled()); ++i) h.frame();
    CHECK(asked == 1 && !settledWhenAsked);
    CHECK(h.board->settled() && h.server.pages == 2 && has(h.text(), "Today"));
    settledWhenAsked = false;
    h.board->reload();
    for (int i = 0; i < 200 && (h.server.pages < 3 || !h.board->settled()); ++i) h.frame();
    CHECK(asked == 2 && !settledWhenAsked);
    CHECK(h.board->settled() && h.server.pages == 3 && has(h.text(), "Today"));
    h.server.pageAsked = nullptr;
}

// Another dashboard's address, offered once the page has one (its tab shows), is a navigation: the page shows the
// other dashboard, and offering the first again goes back to it. The same address offered again does nothing.
void aNewAddressNavigates() {
    Harness h(true, {}, true);
    h.model.select_tab(0);
    h.board->offer(kUrl, "sprint", {"@sprint", "@sprint", ".panel.spend"});
    for (int i = 0; i < 200 && !h.board->settled(); ++i) h.frame();
    CHECK(h.board->settled() && h.server.pages == 1 && has(h.text(), "first"));
    h.board->offer(kUrl, "sprint", {"@sprint", "@sprint", ".panel.spend"});
    h.frames(5);
    CHECK(h.server.pages == 1);
    h.board->offer(kOtherUrl);
    for (int i = 0; i < 200 && !has(h.text(), "the second dashboard"); ++i) h.frame();
    CHECK(h.server.others == 1 && has(h.text(), "the second dashboard") && h.board->problem().empty());
    CHECK(!h.hasStyle());
    h.board->offer(kUrl, "sprint", {"@sprint", "@sprint", ".panel.spend"});
    for (int i = 0; i < 200 && !has(h.text(), "first"); ++i) h.frame();
    CHECK(h.server.pages == 2 && has(h.text(), "first"));
}

// The Cost breakdown reaches one gap above the bottom of the first screen at a tall window and a short one, the gap the
// page leaves between the tiles and the panel, and the next block starts at or below the bottom; the pie keeps its
// size; scrolling does not move it; folded, the panel takes its own height again.
void theCostBreakdownFillsTheFirstScreen() {
    // At 900 px the panel's own content is some 60 px short of the screen's bottom; at 1600, some 770.
    for (float height : {1600.0f, 900.0f}) {
        Harness h;
        h.server.page = kSpendPage;
        h.extent = PrVec2{1200, height};
        h.frames(10);
        CHECK(h.board->settled());
        double viewport = h.viewportHeight();
        PrDomRect spend = h.rect("spend");
        PrDomRect pie = h.rect("pie");
        PrDomRect hero = h.rect("hero");
        double gap = spend.y - (hero.y + hero.height);
        CHECK(viewport > 300 && viewport < height);
        CHECK(std::fabs(gap - 32) < 1);     // the fixture's 2rem between the tiles and the panel
        CHECK(std::fabs(spend.y + spend.height - (viewport - gap)) < 1);
        CHECK(h.rect("next").y >= viewport);
        CHECK(std::fabs(pie.width - 192) < 1 && std::fabs(pie.height - pie.width) < 1);
        if (failures != 0)
            std::fprintf(stderr, "window %.0f: viewport %.1f, spend %.1f+%.1f, pie %.1fx%.1f\n", double(height),
                viewport, spend.y, spend.height, pie.width, pie.height);

        // Scrolled down and back: the panel's height stays.
        h.setScrollTop(400);
        h.frames(3);
        CHECK(std::fabs(h.rect("spend").height - spend.height) < 1);
        h.setScrollTop(0);
        h.frames(3);
        CHECK(std::fabs(h.rect("spend").y + h.rect("spend").height - (viewport - gap)) < 1);

        // Folded: the head alone.
        h.dom([](PrDomDocument* d) {
            prDomElementSetAttribute(Harness::byId(d, "spend"), PrStringView{"class", 5},
                PrStringView{"panel spend folded", 18});
        });
        h.frames(3);
        CHECK(h.rect("spend").height < 200);
    }
}

// Keys and the wheel through Prax's view: a tap moves a line, a held Down scrolls while held (its repeats ignored) and
// coasts to rest, Page Down a page less a line, the ends bounce and spring back, a notch three lines; a trackpad's
// pixels scroll at once and stop any motion.
void keysAndTheWheelScrollSmoothly() {
    Harness h;
    h.server.page = kSpendPage;
    h.extent = PrVec2{1200, 900};
    h.frames(10);
    CHECK(h.board->settled());
    auto top = [&] { return h.scrollTop(); };
    auto send = [&](PrAppEvent e) { CHECK(h.board->event(e)); };
    auto key = [](PrAppEventKind kind, PrAppKey k, PrAppModifierFlags modifiers, bool repeat) {
        PrAppEvent e{};
        e.kind = kind;
        e.modifiers = modifiers;
        e.keyboard.key = k;
        e.keyboard.repeat = repeat;
        return e;
    };
    auto down = [&](PrAppKey k, PrAppModifierFlags m = 0, bool repeat = false) {
        send(key(PrAppEventKind_KeyDown, k, m, repeat));
    };
    auto up = [&](PrAppKey k) { send(key(PrAppEventKind_KeyUp, k, 0, false)); };
    const double frame = 1.0 / 120;
    auto run = [&](double seconds) { for (double t = 0; t < seconds; t += frame) h.frame(frame); };
    const double bottom = h.scrollMax();

    // A tap of Down: no jump at the press, moving at the next frames, at rest exactly a line on.
    CHECK(top() == 0);
    down(PrAppKey_Down);
    CHECK(top() == 0);
    h.frame(frame);
    h.frame(frame);
    CHECK(top() > 0 && top() < 40);
    run(0.05);
    up(PrAppKey_Down);
    run(2);
    CHECK(top() == 40);

    // Page Down: a page less a line of overlap, with momentum.
    const double page = h.viewportHeight() - 40;
    down(PrAppKey_PageDown);
    run(0.03);
    CHECK(top() > 40 && top() < 40 + page);
    up(PrAppKey_PageDown);
    run(2);
    CHECK(std::fabs(top() - (40 + page)) < 1);

    // Down held for a second, the OS's repeats ignored: a line, then 2000 px/s from 0.08 s on, every frame onward; then it coasts to rest.
    const double from = top();
    down(PrAppKey_Down);
    double last = top();
    for (int i = 0; i < 120; ++i) {
        h.frame(frame);
        if (i % 4 == 3)
            down(PrAppKey_Down, 0, true);
        CHECK(top() >= last);
        last = top();
    }
    CHECK(top() - from > 1580 && top() - from < 1780);
    up(PrAppKey_Down);
    const double released = top();
    run(2);
    CHECK(top() > released + 150 && top() < released + 250);

    // Command-Up: to the top. End: to the bottom, where it bounces past the end and comes back.
    down(PrAppKey_Up, style::kCommand);
    run(2);
    CHECK(top() == 0);
    down(PrAppKey_End);
    run(2);
    CHECK(std::fabs(top() - bottom) < 1);
    down(PrAppKey_Down);
    up(PrAppKey_Down);
    bool bounced = false;
    for (double t = 0; t < 2; t += frame) {
        h.frame(frame);
        CHECK(std::fabs(top() - bottom) < 1);
        bounced = bounced || h.board->overscroll() > 1;
    }
    CHECK(bounced && h.board->overscroll() == 0);
    down(PrAppKey_Home);
    run(2);
    CHECK(top() == 0);

    // A wheel's notch over the page: three lines of Prax's 40 px, with momentum.
    PrAppEvent wheel{};
    wheel.kind = PrAppEventKind_Scroll;
    wheel.scroll = PrAppScrollEvent{.position = PrVec2{600, 450}, .delta = PrVec2{0, 3}, .unit = PrAppScrollUnit_Line};
    send(wheel);
    CHECK(top() == 0);
    h.frame(frame);
    h.frame(frame);
    CHECK(top() > 0 && top() < 120);
    run(2);
    CHECK(top() == 120);

    // A trackpad's pixels: at once, and they stop any motion where it shows.
    send(wheel);
    h.frame(frame);
    h.frame(frame);
    const double mid = top();
    CHECK(mid > 120 && mid < 240);
    PrAppEvent pixels = wheel;
    pixels.scroll.delta = PrVec2{0, 10};
    pixels.scroll.unit = PrAppScrollUnit_Pixel;
    send(pixels);
    CHECK(std::fabs(top() - (mid + 10)) < 1);
    run(1);
    CHECK(std::fabs(top() - (mid + 10)) < 1);

    // Scaled text: a trackpad's pixels are the window's, so the page moves by them over the scale.
    h.board->setTextScale(2);
    h.frames(3);
    const double scaled = top();
    send(pixels);
    CHECK(std::fabs(top() - (scaled + 5)) < 1);
}

// The tab always shows the board. A click on a link that would leave it opens the link through the opener (the
// system's browser in the app; the test's records it) and the page stays on the board: a link to another site, to
// another page of the board's server, and one with target _blank. A link to a place on the board scrolls there in the
// tab, a click inside it included; a javascript: link and a link the page cancels itself open nothing. Whatever else
// takes the page off the board, choosing the sprint tab (Board::home) brings it back; on the board, home loads nothing.
void linksThatLeaveTheBoardOpenInTheBrowser() {
    Harness h;
    h.server.page = kLinksPage;
    h.frames(10);
    CHECK(h.board->settled());
    CHECK(h.board->documentUrl() == kUrl);

    h.click("repo");
    CHECK((h.opened == std::vector<std::string>{"https://github.test/nova-sprint"}));
    CHECK(h.board->documentUrl() == kUrl && h.server.pages == 1);

    h.click("card");
    CHECK(h.opened.size() == 2 && h.opened.back() == "http://board.test:8080/cards/12");
    CHECK(h.board->documentUrl() == kUrl && h.server.cards == 0);

    h.click("blank");
    CHECK(h.opened.size() == 3 && h.opened.back() == "http://board.test:8080/#later");
    CHECK(h.board->documentUrl() == kUrl && h.scrollTop() == 0);

    h.click("script");
    CHECK(h.opened.size() == 3 && h.board->documentUrl() == kUrl);
    h.click("kept");
    CHECK(h.opened.size() == 3 && h.board->documentUrl() == kUrl);

    h.click("inner");
    CHECK(h.opened.size() == 3);
    CHECK(h.board->documentUrl() == std::string(kUrl) + "#later" && h.scrollTop() > 0);
    CHECK(h.server.pages == 1);

    // On the board, at one of its places: home loads nothing.
    h.board->home();
    h.frames(5);
    CHECK(h.server.pages == 1 && h.board->documentUrl() == std::string(kUrl) + "#later");

    // Off the board by another way (here the page navigated from outside, as a script setting location would): home
    // brings it back.
    PrStatus navigated = PrStatus_Io;
    h.board->onPage([&](PrHtmlPage* page) {
        navigated = prHtmlPageNavigate(page, PrStringView{"http://board.test:8080/cards/7", 30});
    });
    CHECK(navigated == PrStatus_Ok);
    h.frames(10);
    CHECK(h.server.cards == 1 && h.board->documentUrl() == "http://board.test:8080/cards/7");
    CHECK(!h.hasStyle());
    h.board->home();
    h.frames(10);
    CHECK(h.server.pages == 2 && h.board->documentUrl() == kUrl && h.board->settled());
}

// The embedded header uses the short name and hides the logo. The footer's link to nova-sprint's
// repository is not rendered, and a footer that held only it is not either; in a footer with more, the rest stays.
// Another link still renders, and still opens in the browser.
void theRepositoryLinkIsHidden() {
    Harness h;
    h.server.page = kBrandPage;
    h.frames(10);
    CHECK(h.board->settled());
    std::string word;
    h.dom([&](PrDomDocument* d) {
        PrRawString t = prDomNodeTextContent(prDomElementAsNode(Harness::byId(d, "wordmark")));
        PrStringView v = prRawStringView(&t);
        word.assign(v.data != nullptr ? v.data : "", v.size);
        prRawStringReset(&t);
        auto version = prDomNodeTextContent(prDomElementAsNode(Harness::byId(d, "ver")));
        const auto value = prRawStringView(&version);
        CHECK(value.size > 1 && value.data[0] == 'v' && std::string_view(value.data, value.size) != "v99.fixture");
        prRawStringReset(&version);
        for (const auto& [id, expected] : {std::pair{"ai-heading", "AIs"}, std::pair{"ai-column", "AI"}}) {
            auto label = prDomNodeTextContent(prDomElementAsNode(Harness::byId(d, id)));
            const auto text = prRawStringView(&label);
            CHECK(std::string_view(text.data, text.size) == expected);
            prRawStringReset(&label);
        }
    });
    CHECK(word == "nexus");
    const PrDomRect mark = h.rect("wordmark");
    const PrDomRect badge = h.rect("ver-chip");
    CHECK(badge.width > 0);
    h.board->onPage([&](PrHtmlPage* page) {
        CHECK(prHtmlPageNavigate(page, {kUrl, std::strlen(kUrl)}) == PrStatus_Ok);
    });
    for (int i = 0; i < 10; ++i) {
        h.frame();
        const auto title = h.rect("wordmark");
        const auto version = h.rect("ver-chip");
        CHECK(title.x == mark.x && title.y == mark.y && title.width == mark.width && title.height == mark.height);
        CHECK(version.x == badge.x && version.y == badge.y);
    }
    CHECK(h.server.pages == 2);
    const PrDomRect logo = h.rect("logo");
    CHECK(mark.width > 50 && mark.height > 80);
    CHECK(logo.width == 0 && logo.height == 0);
    CHECK(logo.y >= badge.y && logo.y <= badge.y + badge.height);
    const PrDomRect repo = h.rect("repo");
    CHECK(repo.width == 0 && repo.height == 0);                     // not rendered
    const PrDomRect foot = h.rect("foot");
    CHECK(foot.width == 0 && foot.height == 0);                     // its footer held nothing else: not rendered
    const PrDomRect repo2 = h.rect("repo2");
    CHECK(repo2.width == 0 && repo2.height == 0);                   // in a footer with more: the link alone goes
    CHECK(h.rect("more").height > 0 && h.rect("note").width > 0);
    const PrDomRect other = h.rect("other");
    CHECK(other.width > 0 && other.height > 0);
    h.click("other");
    CHECK((h.opened == std::vector<std::string>{"https://github.com/mas-bandwidth/nova-tools"}));
}

void largeDashboardRefresh(bool reuse) {
    Harness h;
    std::string page = "<body><div id='streams'>";
    for (int i = 0; i < 250; ++i)
        page += "<div class='row'><span>Stream " + std::to_string(i) + "</span><span>Working</span><span>8</span></div>";
    page += "</div><script>function poll(){fetch('/api/sprint').then(r=>r.json())}poll();";
    if (reuse) page += "function renderOverall(){}";
    page += "</script></body>";
    h.server.page = page.c_str();
    h.frames(10);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 5; ++i) {
        h.model.select_tab(1); h.frame();
        h.board->prepare(h.extent);
        h.view.pendingBoardId = h.model.tab(0).id;
        h.model.select_tab(0);    // selected on the press (view.cpp select); the page prepares behind it
        // The selection never waits; the worker prepares the local frame behind it. No new fetch or document load.
        CHECK(h.model.active() == 0);
        for (int f = 0; f < 200 && h.view.pendingBoardId; ++f)
            h.frame();
        CHECK(!h.view.pendingBoardId);
    }
    CHECK(h.server.pages == 1 && h.server.polls == 1);
    std::printf("250 streams, five returns (%s): %.0f ms\n", reuse ? "reuse" : "reload",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

void activeAndTransferredCellsAnimate() {
    Harness h;
    // "friends" below is nova-sprint's section id, so the word stays in this page only.
    h.server.page = R"HTML(<style>
        #overall .cell { animation: pulse 2.4s ease-in-out infinite; }
        .flash { animation: flash 1.5s ease-out; }
        .cell { display:inline-block;width:20px;height:20px;background-color:rgb(90,50,10) }
        </style><div id="overall"><i id="active" class="cell working"></i></div>
        <div id="friends"><i id="moved" class="cell"></i></div>
        <script>setTimeout(function(){document.querySelector("#moved").classList.add("flash")},500);
        setInterval(function(){
        document.body.setAttribute("data-pulse",getComputedStyle(document.querySelector("#active")).opacity);
        document.body.setAttribute("data-transfer",getComputedStyle(document.querySelector("#moved")).backgroundColor);
        },100)</script>)HTML";
    std::set<std::string> pulses, flashes;
    for (int i = 0; i < 55; ++i) {
        h.frame();
        h.dom([&](PrDomDocument* d) {
            auto sample = [&](const char* key, auto& samples) {
                if (auto* body = prDomDocumentBody(d)) {
                    auto v = prDomElementGetAttribute(body, {key, std::strlen(key)});
                    if (v.size) samples.emplace(v.data, v.size);
                }
            };
            sample("data-pulse", pulses);
            sample("data-transfer", flashes);
        });
    }
    CHECK(pulses.size() > 2);
    CHECK(flashes.size() > 2);
}

// The live board can poll in place. An app relaunch restores its section preference
// and scroll offset from the origin's storage before exposing the first settled frame.
void dashboardReaderState() {
    const auto dir = std::filesystem::temp_directory_path() / ("nexus-board-" + std::to_string(std::random_device{}()));
    constexpr auto page = R"HTML(<body style="height:4000px"><button id="fold">Section</button>
        <script>const button=document.querySelector("#fold");
        button.textContent=localStorage.getItem("section") || "open";
        button.onclick=function(){button.textContent="closed";localStorage.setItem("section","closed")};
        function renderOverall(){}
        function poll(){fetch("/api/sprint").then(r=>r.json())}
        </script></body>)HTML";
    {
        Harness h(false, dir.string());
        h.server.page = page;
        h.frames(10);
        h.click("fold");
        CHECK(has(h.text(), "closed"));
        h.setScrollTop(550);
        h.frames(3);
        h.model.select_tab(1);
        h.frame();
        h.board->prepare(h.extent);
        h.view.pendingBoardId = h.model.tab(0).id;
        h.model.select_tab(0);    // selected on the press (view.cpp select); the page prepares behind it
        h.frames(10);
        CHECK(h.server.pages == 1 && h.server.polls == 0 && h.model.active() == 0);
        CHECK(h.scrollTop() == 550);
    }
    {
        Harness h(false, dir.string());
        h.server.page = page;
        h.frames(10);
        CHECK(has(h.text(), "closed"));
        CHECK(h.scrollTop() == 550);
    }
    std::filesystem::remove_all(dir);
}

// Command-R (Board::reload, the policy's reload_dashboard) loads the page again from its server, as a browser's reload
// does: the document and its script are both fetched again, so a new build of the page's code runs. The window goes on
// showing the page as it was until the new one has loaded and settled (its /api answer drawn): no blank or half-built
// page is handed over in between, and then the new one in one step. A new page that never settles shows after the
// hold's 5 s of frames, as far as it has come.
void reloadFetchesTheNewBuildAndHoldsTheOldPage() {
    Harness h;
    h.server.page = kScriptedPage;
    h.frames(10);
    CHECK(h.server.pages == 1 && h.server.scripts == 1);
    CHECK(h.board->settled() && h.board->problem().empty());
    CHECK(has(h.text(), "app one") && has(h.text(), "landed 1234567"));

    // A new build of the page's code; its answer from /api waits.
    h.server.script = appScript("two");
    h.board->onPage([&](PrHtmlPage*) { h.server.holdPolls = true; });
    const std::uint64_t before = h.board->handedOver();
    h.board->reload();
    h.frames(20);
    CHECK(h.server.pages == 2 && h.server.scripts == 2);
    CHECK(has(h.text(), "app two") && has(h.text(), "waiting"));     // the new document is up, its data not yet
    CHECK(h.board->handedOver() == before);                         // the window still shows the old page
    CHECK(h.board->problem().empty());                              // and says nothing in its place

    // The answer comes: the new page settles, and the window shows it.
    h.board->onPage([&](PrHtmlPage*) {
        h.server.holdPolls = false;
        for (auto* request : h.server.held) Server::answer(&h.server, request);
        h.server.held.clear();
    });
    h.frames(10);
    CHECK(h.board->settled() && has(h.text(), "app two") && has(h.text(), "landed 1234567"));
    CHECK(h.board->handedOver() > before && h.board->problem().empty());

    // A reload whose new page never settles holds the old one for 5 s of frames, then shows what there is.
    h.board->onPage([&](PrHtmlPage*) { h.server.holdPolls = true; });
    const std::uint64_t held = h.board->handedOver();
    h.board->reload();
    h.frames(80);       // 4 s
    CHECK(h.server.pages == 3 && h.board->handedOver() == held);
    h.frames(30);       // past 5 s
    CHECK(h.board->handedOver() > held && h.board->problem().empty());
}

// Under the "Disconnected" card the dashboard holds the page it drew (Glenn, 2026-11-30: "It should not update, just
// hold and render what it has..."; view.h disconnectedHolds, Board::hold): the page's thread goes on and paints a change,
// but the pane keeps the paint it showed; once the link is heard the latest shows. Plant: drop held_ from showPage.
void heldUnderTheCardKeepsThePage() {
    Harness h;
    h.frames(10);
    CHECK(h.board->settled());
    const PrDrawList* before = h.board->shownPaint();
    CHECK(before != nullptr);
    h.view.disconnected = true;
    h.frame();
    const auto handed = h.board->handedOver();
    h.dom([&](PrDomDocument* d) {
        prDomNodeSetTextContent(prDomElementAsNode(Harness::byId(d, "n")), PrStringView{"changed under the card", 22});
    });
    h.frames(10);
    CHECK(h.board->handedOver() > handed);              // the page painted the change
    CHECK(h.board->shownPaint() == before);             // and the pane still shows what it drew
    h.view.disconnected = false;
    h.frame();
    CHECK(h.board->shownPaint() != nullptr && h.board->shownPaint() != before);
}

// The page can open only web addresses, and only on the person's click (url_opener.h webLink, board.cpp linkClicked
// and openWindow): the clicks the page's script makes as it loads open nothing; the person's clicks on links of other
// schemes open nothing and leave the board where it is; the person's click on a web link still opens the browser.
// Plant: drop the trusted-event check (the load opens two links), or webLink (the file and custom links open).
void onlyThePersonsClickOnAWebLinkOpens() {
    Harness h;
    h.server.page = kSchemesPage;
    h.frames(10);
    CHECK(h.board->settled());
    if (!h.opened.empty()) std::fprintf(stderr, "  opened on load: %s\n", h.opened.front().c_str());
    CHECK(h.opened.empty());
    h.click("file");
    h.click("custom");
    h.click("custom-blank");
    CHECK(h.opened.empty());
    CHECK(h.board->documentUrl() == kUrl && h.server.pages == 1);
    h.click("web");
    CHECK((h.opened == std::vector<std::string>{"https://github.test/web"}));
    h.click("web-blank");
    CHECK(h.opened.size() == 2 && h.opened.back() == "https://github.test/blank");
    CHECK(h.board->documentUrl() == kUrl);
}

#if !defined(_WIN32)
// A page that asks for one thing in the ways a page can: from its own server and from itself, which it gets, and from
// this machine's disk, which it does not. It tells its server what came of each; of a document in the page, only that
// it was asked for, and the test looks at what that shows. FILES stands for the directory of the test's own files, as an
// address.
constexpr const char* kAskingPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>asking</title></head><body><p>asking</p>
<script>
var told = {};
function tell(way, value) {
  if (told[way]) return;
  told[way] = true;
  fetch("/told?" + way + "=" + encodeURIComponent(value));
}
function read(way, url, init) {
  fetch(url, init).then(function (r) { return r.text(); }).then(function (t) { tell(way, "got " + t.trim()); },
    function () { tell(way, "refused"); });
}
function put(way, tag, set, got) {
  var e = document.createElement(tag);
  e.onload = function () { tell(way, got(e) ? "got" : "refused"); };
  e.onerror = function () { tell(way, "refused"); };
  set(e);
  document.body.appendChild(e);
}
function nest(way, tag, set) {
  var e = document.createElement(tag);
  e.id = way;
  e.onload = e.onerror = function () { tell(way, "asked"); };
  set(e);
  document.body.appendChild(e);
}
function each(from, base) {
  read(from + "-fetch", base + "words.txt");
  put(from + "-image", "img", function (e) { e.src = base + "picture.svg"; }, function (e) { return e.naturalWidth === 17; });
  put(from + "-script", "script", function (e) { e.src = base + "script.js"; },
    function () { var ran = globalThis.ran; globalThis.ran = false; return ran; });
  put(from + "-module", "script", function (e) { e.type = "module"; e.src = base + "module.js"; }, function () { return true; });
  put(from + "-style", "link", function (e) { e.rel = "stylesheet"; e.href = base + "style.css"; },
    function () { return true; });
  nest(from + "-frame", "object", function (e) { e.type = "text/html"; e.data = base + "frame.html"; });
}
each("web", "/files/");
each("disk", "FILES");
read("disk-upper", "FILES".replace("file:", "FILE:") + "words.txt");
read("disk-opaque", "FILES" + "words.txt", { mode: "no-cors" });
read("disk-symlink", "FILES" + "symlink.txt");
read("disk-localhost", "FILES".replace("file://", "file://localhost") + "words.txt");
read("disk-redirect", "/redirect");
nest("disk-redirect-frame", "object", function (e) { e.type = "text/html"; e.data = "/redirect-frame"; });
read("own-data", "data:text/plain,own");
read("own-blob", URL.createObjectURL(new Blob(["own"])));
nest("own-srcdoc", "iframe", function (e) { e.srcdoc = "<meta charset=utf-8><p>made up words</p>"; });
read("own-blank", "about:blank");
</script></body></html>)HTML";

// The page's own files' contents, which its server serves under /files/ and the disk has in the test's directory.
const std::map<std::string, std::string>& askedFiles() {
    static const std::map<std::string, std::string> files{
        {"words.txt", "made up words"},
        {"picture.svg", R"(<svg xmlns="http://www.w3.org/2000/svg" width="17" height="19"/>)"},
        {"script.js", "globalThis.ran = true;"},
        {"module.js", "export default 1;"},
        {"style.css", "p { color: red }"},
        {"frame.html", "<!doctype html><meta charset=utf-8><title>made up</title><p>made up words</p>"},
    };
    return files;
}

// A small HTTP server on 127.0.0.1, at a port the system picks, on a thread of its own: one request a connection. It
// serves `page` at / and the page's files, redirects to the disk's, and keeps what the page tells it.
class LoopbackServer {
public:
    explicit LoopbackServer(std::string files) : files_(std::move(files)) {
        std::signal(SIGPIPE, SIG_IGN);  // a page that goes away mid-answer ends that answer, not the test
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof at;
        listening_ = listener_ >= 0 && ::bind(listener_, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0 &&
            ::listen(listener_, 64) == 0 && ::getsockname(listener_, reinterpret_cast<sockaddr*>(&at), &size) == 0;
        url = "http://127.0.0.1:" + std::to_string(ntohs(at.sin_port)) + "/";
        if (listening_) thread_ = std::thread([this] { run(); });
    }
    ~LoopbackServer() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (listener_ >= 0) ::close(listener_);
    }
    LoopbackServer(const LoopbackServer&) = delete;
    LoopbackServer& operator=(const LoopbackServer&) = delete;

    bool listening() const { return listening_; }
    std::map<std::string, std::string> told() {
        std::lock_guard lock(mutex_);
        return told_;
    }

    std::string url;
    std::string page;   // set before the board loads it

private:
    void run() {
        while (!stop_) {
            pollfd ready{.fd = listener_, .events = POLLIN, .revents = 0};
            if (::poll(&ready, 1, 20) <= 0) continue;
            const int connection = ::accept(listener_, nullptr, nullptr);
            if (connection < 0) continue;
            const timeval wait{.tv_sec = 2, .tv_usec = 0};
            ::setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
            std::string request;
            char bytes[4096];
            while (request.find("\r\n\r\n") == std::string::npos) {
                const auto n = ::recv(connection, bytes, sizeof bytes, 0);
                if (n <= 0) break;
                request.append(bytes, std::size_t(n));
            }
            const std::size_t start = request.find(' ');
            const std::string path = start == std::string::npos ? std::string() :
                request.substr(start + 1, request.find(' ', start + 1) - start - 1);
            const std::string sent = answer(path);
            for (std::size_t at = 0; at < sent.size();) {
                const auto n = ::send(connection, sent.data() + at, sent.size() - at, 0);
                if (n <= 0) break;
                at += std::size_t(n);
            }
            ::close(connection);
        }
    }

    std::string answer(const std::string& path) {
        std::string status = "200 OK", type = "text/html", more, body;
        if (path == "/") {
            body = page;
        } else if (path == "/redirect" || path == "/redirect-frame") {
            status = "302 Found";
            more = "Location: " + files_ + (path == "/redirect" ? "words.txt" : "frame.html") + "\r\n";
        } else if (path.rfind("/told?", 0) == 0) {
            const std::size_t equals = path.find('=');
            std::lock_guard lock(mutex_);
            told_[path.substr(6, equals - 6)] = path.substr(equals + 1);
        } else if (const auto file = askedFiles().find(path.rfind("/files/", 0) == 0 ? path.substr(7) : "");
                   file != askedFiles().end()) {
            body = file->second;
            if (has(path, ".txt")) type = "text/plain";
            if (has(path, ".svg")) type = "image/svg+xml";
            if (has(path, ".js")) type = "text/javascript";
            if (has(path, ".css")) type = "text/css";
        } else {
            status = "404 Not Found";
        }
        return "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\nConnection: close\r\n" + more + "\r\n" + body;
    }

    std::string files_;
    int listener_ = -1;
    bool listening_ = false;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::map<std::string, std::string> told_;
    std::thread thread_;
};

// The test's own files on the disk, and a symlink to one, in a directory under the test's; its address, with a slash.
std::string filesOnTheDisk() {
    const auto directory = std::filesystem::current_path() / "asked_files";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    for (const auto& [name, text] : askedFiles()) std::ofstream(directory / name) << text;
    std::filesystem::create_symlink("words.txt", directory / "symlink.txt");
    std::string address = "file://";
    for (const char c : directory.string() + "/") {
        char escaped[4];
        std::snprintf(escaped, sizeof escaped, "%%%02X", unsigned(static_cast<unsigned char>(c)));
        const bool plain = std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '.' || c == '-' || c == '_';
        address += plain ? std::string(1, c) : std::string(escaped);
    }
    return address;
}

// Frames until `done`, or 20 s: the network and the page's timers run on the system's clock here.
bool framesUntil(Harness& h, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) return false;
        h.frame(0.01);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

// Over the network a window's board has: a page gets what its server, its own data, its blobs and its blank and srcdoc
// frames give it, and nothing from this machine's disk, whichever way it asks.
void aPageAsksTheWebAndNotTheDisk() {
    const std::string files = filesOnTheDisk();
    LoopbackServer server(files);
    CHECK(server.listening());
    server.page = std::regex_replace(std::string(kAskingPage), std::regex("FILES"), files);
    Harness h(false, {}, false, server.url);
    const std::vector<std::string> got{"web-fetch", "web-image", "web-script", "web-module", "web-style",
        "own-data", "own-blob", "own-blank"};
    const std::vector<std::string> refused{"disk-fetch", "disk-image", "disk-script", "disk-module",
        "disk-style", "disk-upper", "disk-opaque", "disk-symlink", "disk-localhost", "disk-redirect"};
    // Each nested document, and whether it shows what it was asked for.
    const std::map<std::string, bool> frames{{"web-frame", true}, {"own-srcdoc", true}, {"disk-frame", false},
        {"disk-redirect-frame", false}};
    CHECK(framesUntil(h, [&] { return server.told().size() >= got.size() + refused.size() + frames.size(); }));
    auto told = server.told();
    for (const std::string& way : got) {
        if (told[way].rfind("got", 0) != 0) std::fprintf(stderr, "  %s: \"%s\"\n", way.c_str(), told[way].c_str());
        CHECK(told[way].rfind("got", 0) == 0);
    }
    for (const std::string& way : refused) {
        if (told[way] != "refused") std::fprintf(stderr, "  %s: \"%s\"\n", way.c_str(), told[way].c_str());
        CHECK(told[way] == "refused");
    }
    for (const auto& [way, shows] : frames) {
        CHECK(told[way] == "asked");
        if (shows) CHECK(framesUntil(h, [&] { return has(h.frameText(way.c_str()), "made up words"); }));
        const std::string text = h.frameText(way.c_str());
        if (has(text, "made up words") != shows) std::fprintf(stderr, "  %s: \"%s\"\n", way.c_str(), text.c_str());
        CHECK(has(text, "made up words") == shows);
    }
}

// Nor does the page's own address go to the disk: a page that sends itself there is a page that failed to load.
void aPageDoesNotGoToTheDisk() {
    const std::string files = filesOnTheDisk();
    LoopbackServer server(files);
    CHECK(server.listening());
    server.page = "<!doctype html><meta charset=utf-8><title>going</title><p>going</p><script>fetch(\"/told?going=yes\").then(function () { "
        "location.href = \"" + files + "frame.html\"; });</script>";
    Harness h(false, {}, false, server.url);
    std::string text;
    CHECK(framesUntil(h, [&] {
        text = h.text();
        return has(text, "made up words") || h.board->loadFailed();
    }));
    CHECK(server.told()["going"] == "yes");
    CHECK(!has(text, "made up words"));
    CHECK(h.board->loadFailed());
}
#endif

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--reload") {
        reloadFetchesTheNewBuildAndHoldsTheOldPage();
        if (failures != 0) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures != 0 ? 1 : 0;
    }
    largeDashboardRefresh(false);
    largeDashboardRefresh(true);
    activeAndTransferredCellsAnimate();
    dashboardReaderState();
    loadsPollsAndFormats();
    backgroundUpdatesAndOptOut();
    preparationRendersWithoutNetwork();
    heldUnderTheCardKeepsThePage();
    aNewBuildReloadsWithThePrelude();
    reloadFetchesTheNewBuildAndHoldsTheOldPage();
    anUnreachableBoardSaysWhyAndRecovers();
    theServersAddressLoads();
    namedProfiles();
    anOfferUnsettlesUntilItsStepEnds();
    aNewAddressNavigates();
    theCostBreakdownFillsTheFirstScreen();
    keysAndTheWheelScrollSmoothly();
    linksThatLeaveTheBoardOpenInTheBrowser();
    onlyThePersonsClickOnAWebLinkOpens();
    theRepositoryLinkIsHidden();
#if !defined(_WIN32)
    aPageAsksTheWebAndNotTheDisk();
    aPageDoesNotGoToTheDisk();
#endif
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("board tests passed\n");
    return 0;
}
