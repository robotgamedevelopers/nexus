// A seeded walk over the real core/window Overlay (window/overlay.h) on a made-up window and OS (overlay_fake.h). It
// writes one of two traces of the same run, chosen by the output's module name: CoreOverlayTraceData (what shows,
// hides and has the keyboard, for CoreOverlayTrace.tla) or CoreToggleMotionTraceData (what is seen, for
// CoreToggleMotionTrace.tla). Each record is the code's own state after the step.
//
// --faulty-strand: a hide gives the keyboard to no app. --faulty-switchkept: the app switcher is never told to the
// overlay. --faulty-linger: an ordered-out window stays on the screen.
#include <string>
#include <vector>

#include "overlay_fake.h"
#include "walk.h"

namespace {

namespace win = nexus::core::window;
using overlay_fake::Port;
using win::OverlayAct;
using win::OverlayOp;

constexpr int kLevels = 1000;  // CoreToggleMotionTrace.cfg's N

// 0 exactly at alpha 0 and N exactly at 1; in between it stays in between, and never falls where alpha does not.
int level_of(double alpha) {
    if (alpha <= 0) return 0;
    if (alpha >= 1) return kLevels;
    const int l = 1 + static_cast<int>(alpha * (kLevels - 1));
    return l > kLevels - 1 ? kLevels - 1 : l;
}

const char* act_name(OverlayAct a) { return a == OverlayAct::show ? "Show" : a == OverlayAct::hide ? "Hide" : "None"; }

const char* phase_name(win::TogglePhase p) {
    switch (p) {
        case win::TogglePhase::still: return "still";
        case win::TogglePhase::veiled: return "veiled";
        case win::TogglePhase::in: return "in";
        case win::TogglePhase::out: return "out";
    }
    return "?";
}

struct Reached { int reveals = 0, stale = 0, fades = 0, cancelled = 0, reversed = 0, refused = 0, restored = 0, lost = 0, switched = 0, stayed = 0; };

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "strand" && args.faulty != "switchkept" && args.faulty != "linger") return 2;
    const std::size_t slash = args.out.find_last_of("/\\");
    const std::size_t start = slash == std::string::npos ? 0 : slash + 1;
    const std::string module = args.out.substr(start, args.out.rfind('.') - start);
    const bool motion_trace = module == "CoreToggleMotionTraceData";

    walk::Random rng(args.seed);
    Port port;
    port.strand = args.faulty == "strand";
    port.linger = args.faulty == "linger";
    port.grant = [&] { return rng.below(3) != 0; };
    port.recover = [&] { return rng.below(2) == 0; };
    win::Overlay overlay(port);
    // Each third seed is a copy of nexus that did not get the hotkey: it is shown by other means.
    const bool has_hotkey = args.seed % 3 != 0;
    overlay.set_hotkey(has_hotkey);
    Reached reached;
    std::vector<std::string> records;

    const auto record = [&](const char* op, OverlayAct act) {
        records.push_back(std::string("[op |-> \"") + op + "\", act |-> \"" + act_name(act) + "\", visible |-> " +
                          walk::boolean(overlay.visible()) + ", active |-> " + walk::boolean(overlay.active()) +
                          ", keyed |-> " + walk::boolean(overlay.keyed()) + ", armed |-> " +
                          walk::boolean(overlay.key_check_pending()) + ", veiled |-> " + walk::boolean(overlay.veiled()) +
                          ", fading |-> " + walk::boolean(overlay.motion().hiding()) + ", prior |-> " +
                          walk::boolean(port.keyboard == Port::Keyboard::prior) + "]");
    };
    const auto record_look = [&](const char* op, bool hotkey, bool timed) {
        records.push_back(std::string("[op |-> \"") + op + "\", hotkey |-> " + walk::boolean(hotkey) + ", timed |-> " +
                          walk::boolean(timed) + ", phase |-> \"" + phase_name(overlay.motion().phase()) +
                          "\", onScreen |-> " + walk::boolean(port.on) + ", level |-> " +
                          std::to_string(port.on ? level_of(port.alpha) : 0) + "]");
    };
    port.on_step = [&](const win::OverlayStep& s) {
        const auto& timing = overlay.settings().timing;
        const bool shows = s.act == OverlayAct::show, hides = s.act == OverlayAct::hide;
        if (motion_trace) {
            if (shows) record_look("show", s.by_hotkey, timing.show_seconds > 0);
            else if (hides) record_look("hide", s.by_hotkey, timing.hide_seconds > 0);
            else if (s.op == OverlayOp::reveal) record_look("reveal", false, false);
            else if (s.op == OverlayOp::motion) record_look("frame", false, false);
        }
        reached.fades += s.ended;
        reached.reveals += s.op == OverlayOp::reveal;
        reached.refused += s.op == OverlayOp::key_check && hides;
        reached.stayed += s.op == OverlayOp::key_check && !overlay.active() && overlay.visible();
        reached.restored += s.op == OverlayOp::restore;
        reached.lost += s.op == OverlayOp::observe && hides;
        reached.switched += s.op == OverlayOp::switched && hides;
        if (motion_trace) return;
        switch (s.op) {
            case OverlayOp::hotkey: return record("hotkey", s.act);
            case OverlayOp::present: return record("present", s.act);
            case OverlayOp::escape: return record("escape", s.act);
            case OverlayOp::switched: return record("switch", s.act);
            case OverlayOp::observe: return record("observe", s.act);
            case OverlayOp::key_check: return record("keycheck", s.act);
            case OverlayOp::restore: return record("restore", s.act);
            case OverlayOp::reveal: return record("reveal", s.act);
            case OverlayOp::motion: if (s.ended) record("fadeend", s.act); return;
        }
    };
    if (motion_trace) record_look("init", false, false);
    else record("init", OverlayAct::none);

    double now = 100;
    std::uint64_t tick = 0;
    const std::size_t want = static_cast<std::size_t>(args.steps) + 1;
    for (int rounds = 0; records.size() < want && rounds < args.steps * 100; ++rounds) {
        now += static_cast<double>(rng.below(20000)) / 1e6;
        if (rng.below(12) == 0) now += 0.6;  // past the key check
        overlay.begin_tick(++tick);
        switch (rng.below(20)) {
            case 0: case 1: case 2:
                if (!has_hotkey) { overlay.present(now); break; }
                reached.cancelled += overlay.veiled();
                reached.reversed += overlay.motion().hiding();
                overlay.hotkey(now);
                break;
            case 3: if (rng.below(3) == 0) overlay.present(now); break;
            case 4: if (rng.below(3) == 0) overlay.dismiss(now); break;
            case 5:
                if (rng.below(2) != 0) break;
                if (args.faulty == "switchkept") {
                    if (motion_trace || !overlay.active()) break;
                    record("switch", OverlayAct::none);
                    ++reached.switched;
                } else {
                    overlay.note_switched_away();
                }
                break;
            case 6: case 9: case 10:
                if (!overlay.active()) break;
                port.keyboard = rng.below(2) == 0 ? Port::Keyboard::prior : Port::Keyboard::other;
                if (!motion_trace) record("lose", OverlayAct::none);
                break;
            case 7:
                if (!overlay.visible() || overlay.active() || overlay.veiled()) break;
                port.keyboard = Port::Keyboard::overlay;
                if (!motion_trace) record("click", OverlayAct::none);
                break;
            case 8: {
                // The application's settings change while it runs: a toggle at once, or longer and smaller.
                win::OverlaySettings next = overlay.settings();
                const win::ToggleTiming choices[] = {{0, 0.12, 0.98}, {0.12, 0, 0.98}, {0.3, 0.2, 0.9}, {}, {}, {}};
                next.timing = choices[rng.below(6)];
                next.protect_focus = rng.below(4) != 0;
                overlay.configure(next);
                break;
            }
            default: break;
        }
        overlay.frame(now);
        // A frame of nexus's own: for this tick, or a late one from a tick before the show, which must not reveal.
        if (rng.below(2) == 0) {
            const bool was = overlay.veiled();
            const std::uint64_t answers = tick - rng.below(tick > 2 ? 3 : 1);
            overlay.frame_ready(answers, now);
            reached.stale += was && overlay.veiled();
        }
    }
    if (records.size() < want) {
        std::fprintf(stderr, "overlay_walk: only %zu records\n", records.size());
        return 1;
    }
    // With no hotkey nothing fades or is cancelled, and a refused show stays.
    if (args.faulty.empty() && !has_hotkey && (reached.reveals == 0 || reached.stale == 0 || reached.stayed == 0 ||
                                               reached.restored == 0 || reached.lost == 0 || reached.switched == 0)) {
        std::fprintf(stderr, "overlay_walk: seed %u (no hotkey) reached too little: reveals %d, stale frames %d, stayed %d, "
                     "restored %d, lost %d, switched %d\n", args.seed, reached.reveals, reached.stale, reached.stayed,
                     reached.restored, reached.lost, reached.switched);
        return 1;
    }
    // A walk that never did one of these checks too little, and a planted fault must have fired.
    if (args.faulty == "switchkept" && reached.switched == 0) return 1;
    if (args.faulty.empty() && has_hotkey && (reached.reveals == 0 || reached.stale == 0 || reached.fades == 0 || reached.cancelled == 0 ||
                                reached.reversed == 0 || reached.refused == 0 || reached.restored == 0 || reached.lost == 0 ||
                                reached.switched == 0)) {
        std::fprintf(stderr, "overlay_walk: seed %u reached too little: reveals %d, stale frames %d, fades %d, cancelled %d, "
                     "reversed %d, refused %d, restored %d, lost %d, switched %d\n", args.seed, reached.reveals, reached.stale,
                     reached.fades, reached.cancelled, reached.reversed, reached.refused, reached.restored, reached.lost,
                     reached.switched);
        return 1;
    }
    return walk::write(args.out, module, records, motion_trace ? "" : "TraceHasHotkey == " + walk::boolean(has_hotkey)) ? 0 : 1;
}
