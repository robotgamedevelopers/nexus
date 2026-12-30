// A dashboard's page as the window has it (elements/html_page.h, scripts/views/window_dashboard.star): the game's whole
// tree over the Prax window, with a page served from memory (no socket, a made-up clock). The page is made ready behind
// an AI's tab and drawn under the header when its tab is chosen; what is typed goes to it and the window's own keys do
// not; going home and a reload are the game's counts; a locked window keeps it and names nothing; what fails says so.
//
// And a page that means harm: no function, object or file of nexus's is in its reach; what it opens, where it goes and
// what it says it is change nothing but its own box; a script that never ends holds neither the window nor its close.
#include "page/page_view.h"
#include "prax_window.h"
#include "starlark.h"

#include "core/interface/interface.h"
#include "json_lite.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace jl = nexus::starlark::detail;
namespace ci = nexus::core::interface;
using namespace nexus::app::window_prax;

int failures = 0;

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// Pages by address, answered on the page's thread; every request is noted.
struct World {
    std::mutex mutex;
    std::map<std::string, std::string> pages;
    std::vector<std::string> asked;
    std::atomic<double> ms{0};
    std::string body;   // the last answer's, kept while the fetch copies it

    static void answer(void* context, PrFetchInterceptRequest* request) {
        World& w = *static_cast<World*>(context);
        const std::string url(request->desc.url.data, request->desc.url.size);
        std::lock_guard<std::mutex> lock(w.mutex);
        w.asked.push_back(url);
        const auto page = w.pages.find(url);
        if (page == w.pages.end()) {
            prFetchInterceptRequestFail(request, PrNetError_Refused);
            return;
        }
        w.body = page->second;
        const PrFetchHeader type{"Content-Type", "text/html; charset=utf-8"};
        const PrFetchInterceptResponse response{.status = 200, .type = PrFetchResponseType_Basic, .headers = &type,
            .headerCount = 1, .body = PrByteView{reinterpret_cast<const std::uint8_t*>(w.body.data()), w.body.size()},
            .url = {}};
        prFetchInterceptRequestRespond(request, &response);
    }
    static double now(void* context) { return static_cast<World*>(context)->ms.load(); }
    static double wall(void* context) { return 1794326567000.0 + now(context); }

    std::size_t count(const std::string& url) {
        std::lock_guard<std::mutex> lock(mutex);
        return static_cast<std::size_t>(std::count(asked.begin(), asked.end(), url));
    }
};

constexpr const char* kUrl = "http://board.test/";
constexpr const char* kOther = "http://other.test/";
constexpr float kWidth = 640.0f, kHeight = 400.0f, kHeader = 55.0f;

struct Rig {
    World world;
    PageHost host{World::answer, &world, World::now, World::wall, &world};
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    std::unique_ptr<PraxWindow> window = std::make_unique<PraxWindow>(1.0f);
    std::string selected = "5", layer = "{}";
    bool locked = false;
    std::string modal = R"({"open":""})", ask = "null", link = R"({"ready":true})";
    int home = 0, reload = 0, steps = 0;
    double time = 100.0;
    std::vector<std::string> events;

    Rig() {
        const auto loaded = game.load_game_tree(NEXUS_REPO_ROOT);
        check(loaded.ok, "the game compiles: " + loaded.error);
        window->set_page_host(&host);
    }

    std::string state() const {
        const std::string whole = R"({"window":{"width":640,"height":400,"platform":"linux","version":"v9"},"link":)" + link + ",";
        if (locked) return whole + R"("lock":{"locked":true}})";
        return whole + R"("lock":{"locked":false},"modal":)" + modal + R"(,"secrets":{"ask":)" + ask + R"(},"clock":{},"dashboard":{"home":)" +
               std::to_string(home) + ",\"reload\":" + std::to_string(reload) + "},\"text\":{\"steps\":" + std::to_string(steps) + R"(},"tabs":{"selected":")" + selected +
               R"(","tabs":[{"id":"5","kind":"dashboard","ai":"","title":"Board","url":"http://board.test/","profile":"board"},)"
               R"({"id":"6","kind":"dashboard","ai":"","title":"Other","url":"http://other.test/","profile":"other"},)"
               R"({"id":"7","kind":"ai","ai":"ada","title":"ada"}]}})";
    }

    // The game's tree for the state as it is.
    void show() {
        const auto made = game.call("scripts/views/window.star", "frame", "[" + state() + "," + layer + "]");
        check(made.ok, "the game's frame: " + made.error);
        jl::JsonValue frame;
        std::string error;
        if (!made.ok || !jl::parse_json(made.result_json, frame, error)) return;
        check(window->set_theme(jl::json_dump(frame.as_object()->at("theme")), error) &&
                  window->set_tree(jl::json_dump(frame.as_object()->at("view")), error),
              "the tree is taken: " + error);
    }

    void frame() {
        time += 0.05;
        world.ms = world.ms.load() + 50;
        std::string error;
        check(window->run(time, kWidth, kHeight, error), "a frame: " + error);
        for (auto& e : window->take_events()) events.push_back(std::move(e));
    }

    // Frames until `done`; the page's own thread has a moment of real time between them, for ten seconds at most.
    template <typename Done>
    bool until(Done&& done) {
        for (int i = 0; i < 2000; ++i) {
            frame();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // The colour at the middle of the page's box.
    std::uint32_t colour(float x = kWidth / 2.0f, float y = (kHeight + kHeader) / 2.0f) {
        Pixels p;
        std::string error;
        if (!window->render(p, error)) return 0;
        const std::size_t at = (static_cast<std::size_t>(y) * p.width_px + static_cast<std::size_t>(x)) * 4u;
        return static_cast<std::uint32_t>(p.rgba[at] << 16 | p.rgba[at + 1] << 8 | p.rgba[at + 2]);
    }
    bool turns(std::uint32_t want) {
        return until([&] { return colour() == want; });
    }

    // An input as the painter gives it (prax_painter.cpp): the elements, and then, for a key, what is typed into.
    bool input(ci::InputKind kind, float x, float y, std::uint32_t sym = 0, std::uint32_t modifiers = 0) {
        ci::Input e;
        e.kind = kind;
        e.x = x;
        e.y = y;
        e.key_sym = sym;
        e.modifiers = modifiers;
        if (window->offer(e)) return true;
        if (kind == ci::InputKind::key_down) return window->typed(e);
        window->push(e);
        return false;
    }
    void click(float x, float y) {
        (void)input(ci::InputKind::pointer_down, x, y);
        (void)input(ci::InputKind::pointer_up, x, y);
    }
    bool said(const std::string& part) {
        for (const auto& e : events) {
            if (has(e, part)) return true;
        }
        return false;
    }
};

std::string page(const std::string& colour, const std::string& body = {}) {
    return "<!doctype html><style>html,body{margin:0;background:" + colour + "}</style>" + body;
}

void the_page_has_its_tab() {
    Rig rig;
    rig.world.pages[kUrl] = page("#204060", "<p>board</p>");
    rig.world.pages[kOther] = page("#602040");
    rig.selected = "7";
    rig.show();
    check(rig.until([&] { return rig.world.count(kUrl) == 1; }), "behind an AI's tab the first dashboard is made ready");
    check(!rig.window->box("dashboard") && rig.window->count("html_page") == 1 && rig.world.count(kOther) == 0,
          "and it takes no room, and no other is fetched");
    rig.selected = "5";
    rig.show();
    check(rig.turns(0x204060), "its tab chosen, the page is drawn");
    const auto box = rig.window->box("dashboard");
    check(box && box->x == 0.0f && box->y == kHeader && box->w == kWidth && box->h == kHeight - kHeader,
          "in all the room under the header");
    check(rig.world.count(kUrl) == 1, "without being fetched again");
    rig.selected = "6";
    rig.show();
    check(rig.turns(0x602040), "another dashboard's tab shows that one");
    rig.selected = "7";
    rig.show();
    for (int i = 0; i < 10; ++i) rig.frame();
    check(rig.world.count(kUrl) == 1, "behind an AI's tab again it stays where it is");

    // Live: the person's profile for it, a style and a script, from the layer.
    rig.selected = "5";
    rig.layer = R"({"dashboards":{"board":{"style":"html,body{background:#00ff00 !important}"}}})";
    const auto made = rig.game.call("scripts/views/window_dashboard.star", "view", "[" + rig.state() + "," + rig.layer + "]");
    check(made.ok && has(made.result_json, "#00ff00 !important"), "the game gives a profile's own sheet: " + made.error);

    // Locked: the tree names no page, and the page there is comes back with the lock's end.
    rig.layer = "{}";
    rig.show();
    check(rig.turns(0x204060), "back on the first");
    const auto fetched = rig.world.count(kUrl);
    rig.locked = true;
    rig.show();
    rig.frame();
    check(!rig.window->box("dashboard") && rig.window->count("html_page") == 1, "locked, it is not drawn");
    check(!rig.input(ci::InputKind::key_down, 0, 0, 0xFF54), "and is not typed into");
    rig.locked = false;
    rig.show();
    check(rig.turns(0x204060) && rig.world.count(kUrl) == fetched, "unlocked, it is there as it was");
}

// The person's text scale is the page's zoom, live: what stood 100 px wide stands 200, and then 50.
void as_large_as_the_text() {
    Rig rig;
    rig.world.pages[kUrl] = page("#101010", "<div style='width:100px;height:400px;background:#00c000'></div>");
    rig.layer = R"({"ui_style":{"zoom_step":0.5,"zoom_min":0.5,"zoom_max":2}})";
    rig.show();
    const auto wide = [&](float px) {
        return rig.until([&] { return rig.colour(px - 8.0f) == 0x00c000 && rig.colour(px + 8.0f) == 0x101010; });
    };
    check(wide(100.0f), "at the scale it ships with");
    rig.steps = 2;
    rig.show();
    check(wide(200.0f), "twice as large");
    rig.steps = -9;
    rig.show();
    check(wide(50.0f), "and no smaller than the text goes");
    check(rig.world.count(kUrl) == 1, "without being fetched again");
}

void typed_into() {
    Rig rig;
    rig.world.pages[kUrl] = page("#101010",
        "<div style='height:60px'></div><script>addEventListener('keydown',function(e){"
        "document.body.style.background=e.key==='a'?'#0000ff':e.key==='ArrowLeft'?'#ff00ff':document.body.style.background;"
        "document.documentElement.style.background=document.body.style.background;});</script>");
    rig.show();
    check(rig.turns(0x101010), "the page is drawn");
    check(rig.input(ci::InputKind::key_down, 0, 0, 'a') && rig.turns(0x0000ff), "a key is the page's");
    // Text an input method composed, and then a plain key: the page's field takes both.
    {
        Rig composed;
        composed.world.pages[kUrl] = page("#101010", "<input id=f autofocus><script>document.getElementById('f').focus();"
            "setInterval(function(){if(document.getElementById('f').value==='\\u00e9x')"
            "document.documentElement.style.background=document.body.style.background='#0000ff';},50)</script>");
        composed.show();
        check(composed.turns(0x101010), "a page with a field");
        const auto text = [&](const std::string& what, bool composing) {
            ci::Input e;
            e.kind = ci::InputKind::text;
            e.text = what;
            e.composing = composing;
            if (!composed.window->offer(e)) (void)composed.window->typed(e);
        };
        text("\xc2\xb4", true);
        text("\xc3\xa9", false);
        check(composed.input(ci::InputKind::key_down, 0, 0, 'x'), "a plain key");
        text("x", false);
        check(composed.turns(0x0000ff), "an accent composed, and what is typed after it, are both in the field");
    }
    // A paste goes into the page's field, once, after what was typed there.
    {
        Rig pasted;
        pasted.world.pages[kUrl] = page("#101010", "<input id=f><script>document.getElementById('f').focus();"
            "setInterval(function(){var v=document.getElementById('f').value;if(v.length>2)"
            "document.documentElement.style.background=document.body.style.background=v==='xred kite'?'#0000ff':'#ff0000';},50)</script>");
        pasted.show();
        check(pasted.turns(0x101010), "a page with a field");
        check(pasted.input(ci::InputKind::key_down, 0, 0, 'x'), "a key");
        for (const auto& [kind, what] : {std::pair{ci::InputKind::text, "x"}, {ci::InputKind::paste, "red kite"}}) {
            ci::Input e;
            e.kind = kind;
            e.text = what;
            check(pasted.window->offer(e) || pasted.window->typed(e), "is taken");
        }
        check(pasted.turns(0x0000ff), "both are in the field");
    }
    // A long text an input method came to, which core gives in pieces of at most 64 bytes with no key between: all of it.
    {
        Rig piece;
        std::string want;
        for (int i = 0; i < 40; ++i) want += "\xe3\x81\x82";   // 120 bytes
        piece.world.pages[kUrl] = page("#101010", "<input id=f><script>document.getElementById('f').focus();"
            "setInterval(function(){if(document.getElementById('f').value==='\\u3042'.repeat(40))"
            "document.documentElement.style.background=document.body.style.background='#0000ff';},50)</script>");
        piece.show();
        check(piece.turns(0x101010), "a page with a field");
        const auto text = [&](const std::string& what, bool composing) {
            ci::Input e;
            e.kind = ci::InputKind::text;
            e.text = what;
            e.composing = composing;
            if (!piece.window->offer(e)) (void)piece.window->typed(e);
        };
        text(want.substr(0, 30), true);
        text(want.substr(0, 63), false);
        text(want.substr(63), false);
        check(piece.turns(0x0000ff), "every piece of a long composed text is in the field");
    }
    // A held arrow whose release never comes: the window lost the keyboard.
    {
        Rig held;
        held.world.pages[kUrl] = page("#101010", "<div style='height:90000px'></div><script>setInterval(function(){"
            "var y=document.scrollingElement.scrollTop;var still=y>0&&y===window.last;window.last=y;"
            "document.documentElement.style.background=still?'#00aaaa':'#101010';document.body.style.background='transparent';},300)</script>");
        held.show();
        check(held.turns(0x101010), "a long page");
        check(held.input(ci::InputKind::key_down, 0, 0, 0xFF54), "Down is held");
        for (int i = 0; i < 10; ++i) { held.frame(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
        held.window->let_go();
        check(held.turns(0x00aaaa), "the page comes to rest when the window loses the keyboard");
    }
    // Its own tab was clicked: the strip has no keys while the page shows, so an arrow is the page's too.
    const auto tab = rig.window->box("tab:5");
    check(tab.has_value(), "its tab is there");
    if (tab) rig.click(tab->x + 5.0f, tab->y + 5.0f);
    rig.frame();
    check(rig.input(ci::InputKind::key_down, 0, 0, 0xFF51) && rig.turns(0xff00ff), "an arrow is the page's, not the strip's");
#if defined(__APPLE__)
    const std::uint32_t command = ci::mod::super;
#else
    const std::uint32_t command = ci::mod::alt;
#endif
    check(!rig.input(ci::InputKind::key_down, 0, 0, 'a', command) && !rig.input(ci::InputKind::key_down, 0, 0, 0xFF1B),
          "a Command chord and Escape are the window's");
}

// What a secret's field writes, as the engine keeps it.
struct Field final : nexus::app::engine::WindowFacts, nexus::app::engine::WindowEdits {
    std::string typed;
    std::string_view secret_text() const override { return typed; }
    bool set_secret(std::string_view text) override {
        typed.assign(text);
        return true;
    }
};

// A secret is asked for over a dashboard: every key of it is the field's, its press, its text and its release, and the
// page hears none, then or once the card is gone. So it is with the server lost.
void a_card_over_it_has_the_keys() {
    Field field;
    Rig rig;
    rig.window->set_facts(&field);
    rig.window->set_edits(&field);
    rig.world.pages[kUrl] = page("#101010", "<input id=f><script>document.getElementById('f').focus();"
        "['keydown','keyup','keypress','input','beforeinput'].forEach(function(k){addEventListener(k,function(){"
        "document.documentElement.style.background=document.body.style.background='#ff0000';},true);});</script>");
    rig.show();
    check(rig.turns(0x101010), "the page is drawn");
    const auto type = [&](const std::string& what) {
        for (const char c : what) {
            for (const auto kind : {ci::InputKind::key_down, ci::InputKind::text, ci::InputKind::key_up}) {
                ci::Input e;
                e.kind = kind;
                if (kind == ci::InputKind::text) e.text = std::string(1, c);
                else e.key_sym = e.key_code = static_cast<std::uint32_t>(c);
                if (rig.window->offer(e) || kind == ci::InputKind::key_up) continue;
                if (!rig.window->typed(e) && rig.window->keyboard(e)) rig.window->push(e);
                rig.frame();
            }
        }
    };
    const auto quiet = [&] {
        for (int i = 0; i < 60; ++i) {
            rig.frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return rig.colour() == 0x101010;
    };
    rig.modal = R"({"open":"secret"})";
    rig.ask = R"({"kind":"secret","id":"4","account":"acct-a","what":"oauth-token","asker":"ada","why":"to sign in","own":"","provider":""})";
    rig.show();
    rig.frame();
    rig.frame();
    type("fakeQm8");
    check(field.typed == "fakeQm8", "the field has the secret: " + field.typed);
    rig.modal = R"({"open":""})";
    rig.ask = "null";
    rig.show();
    check(quiet(), "and the page heard nothing of it");
    rig.link = R"({"ready":false,"holds":true})";
    rig.show();
    rig.frame();
    type("x");
    rig.link = R"({"ready":true})";
    rig.show();
    check(quiet(), "nor of a key while the server was lost");
    type("x");
    check(rig.turns(0xff0000), "with nothing over it, it hears one");
}

// A press the page had ends there though a card came over it meanwhile; one that began on the card is never the page's.
void a_press_ends_where_it_began() {
    Rig rig;
    rig.world.pages[kUrl] = page("#101010", "<div style='height:300px'></div><script>var down=0;"
        "addEventListener('mousedown',function(){down++;},true);addEventListener('mouseup',function(){"
        "document.documentElement.style.background=document.body.style.background=down?'#0000ff':'#ff0000';},true);</script>");
    rig.show();
    check(rig.turns(0x101010), "the page is drawn");
    const auto cover = [&](bool on) {
        rig.link = on ? R"({"ready":false,"holds":true})" : R"({"ready":true})";
        rig.show();
        rig.frame();
    };
    cover(true);
    rig.click(20.0f, kHeight - 20.0f);
    cover(false);
    for (int i = 0; i < 60; ++i) {
        rig.frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(rig.colour() == 0x101010, "a click on what covers it is not told to it");
    (void)rig.input(ci::InputKind::pointer_down, 20.0f, kHeight - 20.0f);
    rig.frame();
    cover(true);
    (void)rig.input(ci::InputKind::pointer_up, 20.0f, kHeight - 20.0f);
    cover(false);
    check(rig.turns(0x0000ff), "the release of its own press is");
}

void home_reload_and_failure() {
    Rig rig;
    rig.world.pages[kUrl] = page("#204060");
    rig.show();
    check(rig.turns(0x204060), "drawn");
    { std::lock_guard<std::mutex> lock(rig.world.mutex); rig.world.pages[kUrl] = page("#406020"); }
    rig.reload = 1;
    rig.show();
    check(rig.turns(0x406020) && rig.world.count(kUrl) == 2, "one more reload fetches it again");
    rig.home = 1;
    rig.show();
    for (int i = 0; i < 10; ++i) rig.frame();
    check(rig.world.count(kUrl) == 2, "going home from its own address fetches nothing");

    Rig down;
    down.show();
    check(down.until([&] { return down.window->box("dashboard_failed").has_value(); }), "a page that cannot be loaded says so");
    const auto line = down.window->box("dashboard_failed");
    check(line && line->text == "Dashboard unavailable" && line->y > kHeader, "in the game's words: " + (line ? line->text : ""));
    { std::lock_guard<std::mutex> lock(down.world.mutex); down.world.pages[kUrl] = page("#204060"); }
    check(down.turns(0x204060) && !down.window->box("dashboard_failed"), "and shows once it can be");
}

// Everything a page may try from its scripts, at once as it loads.
constexpr const char* kHostile = R"HTML(<script>
var seen = [];
for (var o = globalThis; o; o = Object.getPrototypeOf(o)) seen = seen.concat(Object.getOwnPropertyNames(o));
var bad = seen.filter(function (n) { return /nexus|starlark|sync_facts|secret|vault|^(os|std|bjson|require|process|module|emit|load|print|scriptArgs|loadScript|evalFile)$/i.test(n); });
var opened = [];
try { opened.push(window.open("https://evil.test/")); } catch (e) {}
try { opened.push(window.open("file:///etc/passwd")); } catch (e) {}
["https://evil.test/a", "file:///etc/passwd", "nexus:clear"].forEach(function (u) {
  var a = document.createElement("a"); a.href = u; a.target = "_blank"; document.body.appendChild(a); a.click();
});
var read = "nothing";
Promise.all(["file:///etc/passwd", "nexus://state", "http://board.test/../ui-layer.json"].map(function (u) {
  try { return fetch(u).then(function (r) { return r.text(); }).then(function (t) { read = t; }, function () {}); } catch (e) { return 0; }
})).then(function () {
  var ok = bad.length === 0 && read === "nothing" && opened.every(function (w) { return !w; });
  document.body.style.background = document.documentElement.style.background = ok ? "#00aa00" : "#aa0000";
  document.title = bad.join(",");
});
</script>)HTML";

void a_page_that_means_harm() {
    {
        Rig rig;
        rig.world.pages[kUrl] = page("#101010", std::string("<body></body>") + kHostile);
        rig.show();
        check(rig.turns(0x00aa00), "a page finds nothing of nexus's among its globals, opens nothing and reads no file: " +
                                       std::to_string(rig.colour()));
        for (int i = 0; i < 10; ++i) rig.frame();
        check(!rig.said("\"kind\":\"link\""), "and no link it clicks itself reaches the window");
        for (const auto& url : rig.world.asked) {
            check(url.rfind("http", 0) == 0, "only web addresses are ever asked of the network: " + url);
        }
        check(rig.colour(kWidth / 2.0f, 20.0f) != 0x00aa00, "its drawing stays in its box");
    }
    {
        // The person's click on a link: a web address is the game's to open, any other goes nowhere.
        Rig rig;
        rig.world.pages[kUrl] = page("#101010",
            "<a href='https://x.test/a' style='display:block;height:40px'>w</a>"
            "<a href='file:///etc/passwd' style='display:block;height:40px'>f</a>"
            "<a href='https://x.test/%22%0a\",\"do\":\"y' style='display:block;height:40px'>q</a>");
        rig.show();
        check(rig.turns(0x101010), "drawn");
        rig.click(5.0f, kHeader + 60.0f);
        for (int i = 0; i < 10; ++i) { rig.frame(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
        check(!rig.said("link"), "a file is not opened");
        rig.click(5.0f, kHeader + 20.0f);
        check(rig.until([&] { return rig.said(R"({"kind":"link","key":"dashboard","url":"https://x.test/a"})"); }),
              "a web address is said to the game");
        rig.click(5.0f, kHeader + 100.0f);
        for (int i = 0; i < 20; ++i) { rig.frame(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
        for (const auto& e : rig.events) {
            jl::JsonValue parsed;
            std::string error;
            check(jl::parse_json(e, parsed, error) && parsed.as_object() != nullptr && parsed.as_object()->count("do") == 0,
                  "an address cannot write its own event: " + e);
        }
        check(rig.colour() == 0x101010, "and the page stays");
    }
    {
        // It leaves its own address: neither the profile's script nor its sheet goes with it, and home brings it back.
        Rig rig;
        rig.layer = "{}";
        rig.world.pages[kUrl] = page("#101010", "<script>setTimeout(function(){location.href='http://evil.test/'},200)</script>");
        rig.world.pages["http://evil.test/"] = page("#aa00aa");
        rig.show();
        check(rig.turns(0xaa00aa), "a script can take its own tab elsewhere, as in v1");
        { std::lock_guard<std::mutex> lock(rig.world.mutex); rig.world.pages[kUrl] = page("#204060"); }
        rig.home = 1;
        rig.show();
        check(rig.turns(0x204060), "and the tab, chosen again, goes back to its dashboard");
    }
    for (const char* stuck : {"<script>setTimeout(function(){for(;;);},100)</script>",
                              "<script>setTimeout(function(){for(;;){try{for(;;);}catch(e){}}},100)</script>",
                              "<script type=module>await new Promise(function(){});</script>"}) {
        // A script that never ends: the window goes on, a reload gets the page back, and closing does not wait for it.
        const auto began = std::chrono::steady_clock::now();
        {
            Rig rig;
            rig.world.pages[kUrl] = page("#204060", stuck);
            rig.show();
            for (int i = 0; i < 60; ++i) { rig.frame(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
            { std::lock_guard<std::mutex> lock(rig.world.mutex); rig.world.pages[kUrl] = page("#406020"); }
            rig.reload = 1;
            rig.show();
            check(rig.turns(0x406020), std::string("a reload takes the page back from ") + stuck);
            { std::lock_guard<std::mutex> lock(rig.world.mutex); rig.world.pages[kUrl] = page("#204060", stuck); }
            rig.reload = 2;
            rig.show();
            for (int i = 0; i < 60; ++i) { rig.frame(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        }
        check(std::chrono::steady_clock::now() - began < std::chrono::seconds(20), std::string("and it closes: ") + stuck);
    }
}

void the_engine_trusts_no_node() {
    Rig rig;
    rig.show();
    std::string error;
    for (const auto& [node, why] : std::map<std::string, std::string>{
             {R"({"kind":"html_page","key":"d","url":"file:///etc/passwd"})", "web address"},
             {R"({"kind":"html_page","key":"d","url":"http://a.test/","scroll":{"spring_omega":0}})", "range"},
             {R"({"kind":"html_page","key":"d","url":"http://a.test/","labels":{}})", "list"},
             {R"({"kind":"html_page","key":"d","url":"http://a.test/","home":-1})", "range"},
             {R"({"kind":"html_page","key":"d","url":7})", "url"}}) {
        check(!rig.window->read_tree(R"({"kind":"panel","children":[)" + node + "]}", error) && has(error, why),
              "refused, " + why + ": " + error);
    }
}

}  // namespace

int main() {
    the_page_has_its_tab();
    as_large_as_the_text();
    typed_into();
    a_card_over_it_has_the_keys();
    a_press_ends_where_it_began();
    home_reload_and_failure();
    a_page_that_means_harm();
    the_engine_trusts_no_node();
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "html_page_test: all checks passed\n";
    return 0;
}
