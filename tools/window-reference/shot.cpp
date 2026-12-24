// v1.0.80's window, driven as a person drives it and drawn to a picture: its real FrameHost, View and offscreen frame
// (its tests/window/test_session_menu.cpp is the pattern), over a link that holds a made-up state and answers nothing.
// Built in v1.0.80's own tree by record.sh, never in v2's.
//
//   window_reference_shot <state> <out.png> <scale> [step ...]
//
// A step is one argument, done after four frames, and then drawn four frames more, 60 a second from 1000 s:
//   key:CHORD       a key pressed and let go, as v1 names chords: key:Command+F, key:Enter
//   text:WORDS      typed into what has the keyboard
//   click:X,Y       pressed and let go there, logical px
//   down:X,Y  move:X,Y  up:X,Y
//   scroll:X,Y,DY   DY px, more than 0 towards what is below
//   frames:N        N frames more
//   hide            hide mode, as Command-H
//   lost            the server is no longer heard
//   lock:WHY        the client lock's screen: launch, prompting, idle, sleep, failed or cancelled
//   attach:NAME,N   a file of N bytes held for the prompt
//   double:X,Y      a double click
//   as-opened       nothing: v2's referee leaves its strip as the engine opened it
//   say:PATH        the state becomes the file's
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "pr/font_set.h"
#include "pr/ui.h"

#include "client_lock.h"
#include "frame_host.h"
#include "model.h"
#include "offscreen.h"
#include "state_window.h"
#include "style.h"
#include "tests/window/test_link_port.h"
#include "view.h"

using namespace nexus;

namespace {

struct Window {
    Model model{{}};
    Look look;
    View view;
    FrameHost host;
    test::FakeLink link;
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    std::unique_ptr<OffscreenFrame> off;
    int drawn = 0;

    bool open(const std::string& state, float scale, std::string* why) {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        model = Model({});
        view.model = &model;
        view.look = &look;
        view.pictureLoads.runner = [](std::function<void()> job) { job(); };
        host.model = &model;
        host.view = &view;
        host.connect(&link, "server.test");
        if (!say(state, why)) return false;
        host.pollLink();
        // The first AI's tab, as nexus --tab 1 selects it.
        if (model.tab_count() != 0) {
            (void)model.select_tab(0);
            view.selectedId = model.tab(0).id;
        }
        off = std::make_unique<OffscreenFrame>(view, fonts, PrVec2{1000, 780}, scale, false);
        host.ui = off->ui();
        return true;
    }
    bool say(const std::string& path, std::string* why) {
        LinkState next;
        next.phase = sync::LinkPhase::Connected;
        if (!readStateAt(path, &next.sessions, why)) return false;
        next.sessions.setNextAction(1);   // a server that numbers what it is asked; none of it is done yet
        link.state = std::move(next);
        link.changed = true;
        return true;
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            off->frame([&](double time, const PrAppDisplay& display) { host.beginFrame(off->kit(), fonts, time, display); });
            ++drawn;
        }
    }
    void send(const PrAppEvent& e) {
        if (!host.event(e)) prUiPushEvent(off->ui(), kPrUiViewportMain, &e);
    }
    void pointer(PrAppEventKind kind, PrVec2 at, std::uint32_t click = 1) {
        PrAppEvent e{};
        e.kind = kind;
        e.pointer.position = at;
        e.pointer.primary = true;
        e.pointer.type = PrAppPointerType_Mouse;
        e.pointer.clicks = kind == PrAppEventKind_PointerDown ? click : 0;
        send(e);
    }

    // False for a step it does not know, or that cannot be done.
    bool step(const std::string& s, std::string* why) {
        const auto is = [&](const char* name) { return s.rfind(name, 0) == 0; };
        const std::string rest = s.find(':') == std::string::npos ? std::string() : s.substr(s.find(':') + 1);
        float x = 0, y = 0, dy = 0;
        const int numbers = std::sscanf(rest.c_str(), "%f,%f,%f", &x, &y, &dy);
        if (is("frames:")) {
            frames(std::atoi(rest.c_str()));
            return true;
        }
        if (is("key:")) {
            PrAppEvent e{};
            if (!uiChord(rest, e.keyboard.key, e.modifiers)) {
                *why = "no such chord: " + rest;
                return false;
            }
            e.kind = PrAppEventKind_KeyDown;
            send(e);
            frames(1);
            e.kind = PrAppEventKind_KeyUp;
            send(e);
        } else if (is("text:")) {
            PrAppEvent e{};
            e.kind = PrAppEventKind_Text;
            e.input.text = PrStringView{rest.data(), rest.size()};
            send(e);
        } else if (is("click:") && numbers == 2) {
            pointer(PrAppEventKind_PointerMove, {x, y});
            pointer(PrAppEventKind_PointerDown, {x, y});
            frames(1);
            pointer(PrAppEventKind_PointerUp, {x, y});
        } else if (is("double:") && numbers == 2) {
            pointer(PrAppEventKind_PointerMove, {x, y});
            for (const std::uint32_t click : {1u, 2u}) {
                pointer(PrAppEventKind_PointerDown, {x, y}, click);
                frames(1);
                pointer(PrAppEventKind_PointerUp, {x, y}, click);
                frames(1);
            }
        } else if (is("lock:")) {
            // As WindowLock::showScreen words it (src/window_lock.cpp), for a Linux desktop.
            const LockState state = rest == "prompting" ? LockState::Prompting : LockState::Locked;
            const LockReason reason = rest == "idle" ? LockReason::Idle : rest == "sleep" ? LockReason::Sleep
                                      : rest == "failed" ? LockReason::Failed : rest == "cancelled" ? LockReason::Cancelled
                                      : LockReason::Launch;
            const UiText& words = look.words;
            view.lockScreen = View::LockScreen{lockTitle(state, words),
                                               lockMessage(state, reason, words.lock_method_linux, "", kLockInput, words)};
        } else if (is("attach:")) {
            const auto comma = rest.find(',');
            if (!host.stageFile(rest.substr(0, comma), std::string(std::strtoul(rest.c_str() + comma + 1, nullptr, 10), 'x'))) {
                *why = "not held: " + rest;
                return false;
            }
        } else if (is("down:") && numbers == 2) {
            pointer(PrAppEventKind_PointerDown, {x, y});
        } else if (is("move:") && numbers == 2) {
            pointer(PrAppEventKind_PointerMove, {x, y});
        } else if (is("up:") && numbers == 2) {
            pointer(PrAppEventKind_PointerUp, {x, y});
        } else if (is("scroll:") && numbers == 3) {
            PrAppEvent e{};
            e.kind = PrAppEventKind_Scroll;
            e.scroll.position = {x, y};
            e.scroll.delta = {0, dy};
            e.scroll.unit = PrAppScrollUnit_Pixel;
            send(e);
        } else if (s == "as-opened") {
        } else if (s == "hide") {
            return step("key:Command+H", why);
        } else if (s == "lost") {
            link.state.heardMsAgo = 60000;
            link.changed = true;
        } else if (is("say:")) {
            if (!say(rest, why)) return false;
        } else {
            *why = "no such step: " + s;
            return false;
        }
        frames(4);
        return true;
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    Window w;
    std::string why;
    if (!w.open(argv[1], std::strtof(argv[3], nullptr), &why)) {
        std::fprintf(stderr, "window_reference_shot: %s\n", why.c_str());
        return 2;
    }
    w.frames(4);
    for (int i = 4; i < argc; ++i) {
        if (!w.step(argv[i], &why)) {
            std::fprintf(stderr, "window_reference_shot: %s\n", why.c_str());
            return 2;
        }
    }
    if (!w.off->write(argv[2], false)) return 1;
    std::printf("%s: %d frames\n", argv[2], w.drawn);
    // The window goes before its fonts and its link, and the process ends without tearing either down.
    w.off.reset();
    std::fflush(stdout);
    std::_Exit(0);
}
