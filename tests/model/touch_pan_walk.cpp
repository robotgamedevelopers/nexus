// Drives the real nexus::TouchPan (src/touch_pan.h) with a seeded random walk and writes the trace as a TLA+ module
// (TouchPanTraceData.tla) for models/TouchPanTrace.tla, under which TLC checks that the trace is a behaviour of
// models/TouchPan.tla.
//
//   touch_pan_walk <seed> <steps> [--faulty-cancel | --faulty-caught] <out.tla>
//
// Three fingers (pointer ids 1 to 3) and a mouse (id 9) over a window 1000 px high. Each step is one of: a finger
// coming down, moving (by none, a little, past the slop, or a flick's stride), lifting or cancelled; the mouse pressed,
// moved or released; a frame; or a key. The walk is a pure function of its arguments: its random numbers come from
// the seed (splitmix64), and its time is whole milliseconds it counts itself, never the clock's. Whether a move is past
// the slop (far) and whether it moved (moved) are the walk's own reckoning from where each finger came down and last
// was, not the pan's.
//
// --faulty-cancel records what a pan that forgets to cancel its finger's press would give the window (the cancel
// dropped); --faulty-caught what one that passes on the lift of the finger that stopped a coast would (a tap where the
// coast stopped). TLC must reject the traces of each: the negative checks that show the binding can fail.

#include "finger_scroll.h"
#include "touch_pan.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus;

constexpr uint32_t kFingers[] = {1, 2, 3};
constexpr uint32_t kMouse = 9;
constexpr int kMoves[] = {0, 2, -2, 6, -6, 12, -12, 25, -25, 40, -40};

uint64_t state = 0;

uint64_t next() {
    uint64_t z = (state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

int below(int n) { return int(next() % uint64_t(n)); }

struct Finger {
    bool down = false;
    int y0 = 0;      // where it came down
    int y = 0;       // where it last was
    int stride = 0;  // a flick's move, while it flicks
};

const char* kindName(const PrAppEvent& out, const PrAppEvent& in) {
    if (out.kind == PrAppEventKind_Scroll) {
        switch (out.scroll.phase) {
            case PrAppScrollPhase_Begin: return "begin";
            case PrAppScrollPhase_Change: return "change";
            case PrAppScrollPhase_End: return "end";
            case PrAppScrollPhase_Momentum: return "momentum";
            default: return "scroll?";
        }
    }
    if (out.kind == in.kind) return "pass";
    if (out.kind == PrAppEventKind_PointerCancel) return "cancel";
    return "other?";
}

PrAppEvent pointer(PrAppEventKind kind, uint32_t id, int y, double t) {
    PrAppEvent e{};
    e.kind = kind;
    e.time = t;
    e.pointer.id = id;
    e.pointer.button = 0;
    e.pointer.type = id == kMouse ? PrAppPointerType_Mouse : PrAppPointerType_Touch;
    e.pointer.position = PrVec2{400, float(y)};
    return e;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: touch_pan_walk <seed> <steps> [--faulty-cancel | --faulty-caught] <out.tla>\n");
        return 2;
    }
    state = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    bool faultyCancel = false, faultyCaught = false;
    for (int i = 3; i < argc - 1; ++i) {
        if (std::strcmp(argv[i], "--faulty-cancel") == 0) {
            faultyCancel = true;
        } else if (std::strcmp(argv[i], "--faulty-caught") == 0) {
            faultyCaught = true;
        } else {
            std::fprintf(stderr, "touch_pan_walk: unknown option %s; the options are --faulty-cancel and --faulty-caught\n",
                argv[i]);
            return 2;
        }
    }

    TouchPan pan;
    Finger fingers[3];
    bool mouseDown = false;
    int mouseY = 500;
    int64_t ms = 0;
    uint32_t caughtBy = 0;      // the finger that stopped the last coast, by the walk's own reckoning
    int coasts = 0, catches = 0, rests = 0, pans = 0;
    std::ostringstream trace;
    trace << "  [op |-> \"init\", p |-> 0, pans |-> TRUE, far |-> FALSE, moved |-> FALSE, out |-> <<>>, phase |-> "
             "\"Idle\", caught |-> FALSE]";

    for (int step = 0; step < steps; ++step) {
        std::vector<int> downs, ups;
        for (int i = 0; i < 3; ++i) (fingers[i].down ? downs : ups).push_back(i);
        const bool panning = pan.phase() == TouchPanPhase::Track || pan.phase() == TouchPanPhase::Pan;
        const bool coasting = pan.coasting();
        const bool panAllowed = below(10) != 0;
        const TouchPanPhase before = pan.phase();
        const bool caughtBefore = pan.holding() && !panning;

        std::string op;
        uint32_t id = 0;
        bool far = false, moved = false;
        std::vector<PrAppEvent> out;
        PrAppEvent in{};
        // A coast runs on frames: while one does, most steps are frames, so that coasts come to rest as well as being
        // caught.
        const int roll = coasting && below(50) != 0 ? 80 : below(100);
        const int64_t prior = ms;
        ms += 4 + 4 * below(4);
        const double t = double(ms) / 1000;

        if (!downs.empty() && roll < 55) {
            // A finger that is down: mostly moves, then a lift, now and then a cancel.
            Finger& f = fingers[downs[size_t(below(int(downs.size())))]];
            const int which = int(&f - fingers);
            id = kFingers[which];
            const int r = below(100);
            if (r < 75) {
                op = "move";
                if (f.stride == 0 && below(6) == 0) f.stride = (below(2) ? 1 : -1) * (20 + below(4) * 10);
                const int dy = f.stride != 0 ? f.stride : kMoves[below(int(sizeof kMoves / sizeof kMoves[0]))];
                const int y = f.y + dy;
                far = (y - f.y0 >= 0 ? y - f.y0 : f.y0 - y) >= int(kSlopPixels);
                moved = y != f.y;
                f.y = y;
                in = pointer(PrAppEventKind_PointerMove, id, y, t);
            } else if (r < 97) {
                op = "up";
                f.down = false;
                f.stride = 0;
                in = pointer(PrAppEventKind_PointerUp, id, f.y, t);
            } else {
                op = "cancel";
                f.down = false;
                f.stride = 0;
                in = pointer(PrAppEventKind_PointerCancel, id, f.y, t);
            }
        } else if (!ups.empty() && roll < (downs.empty() ? 40 : 62)) {
            Finger& f = fingers[ups[size_t(below(int(ups.size())))]];
            id = kFingers[&f - fingers];
            op = "down";
            f.down = true;
            f.y0 = f.y = 100 + 10 * below(80);
            f.stride = 0;
            in = pointer(PrAppEventKind_PointerDown, id, f.y, t);
            if (coasting) caughtBy = id;
        } else if (roll < 70) {
            id = kMouse;
            if (!mouseDown) {
                op = "down";
                mouseDown = true;
                mouseY = 100 + 10 * below(80);
                in = pointer(PrAppEventKind_PointerDown, id, mouseY, t);
            } else if (below(3) != 0) {
                op = "move";
                const int y = mouseY + kMoves[below(int(sizeof kMoves / sizeof kMoves[0]))];
                moved = y != mouseY;
                mouseY = y;
                in = pointer(PrAppEventKind_PointerMove, id, mouseY, t);
            } else {
                op = "up";
                mouseDown = false;
                in = pointer(PrAppEventKind_PointerUp, id, mouseY, t);
            }
        } else if (roll < 95) {
            op = "frame";
            ms += 16 - (ms - prior);   // a frame is 16 ms on from the last step
            pan.frame(double(ms) / 1000, out);
        } else {
            op = "key";
            in.kind = PrAppEventKind_KeyDown;
            in.time = t;
        }
        if (op != "frame") pan.event(in, panAllowed, out);

        std::string kinds;
        for (const PrAppEvent& e : out) {
            const std::string k = kindName(e, in);
            if (faultyCancel && k == "cancel") continue;
            kinds += (kinds.empty() ? "\"" : ", \"") + k + "\"";
        }
        if (faultyCaught && caughtBefore && op == "up" && id == caughtBy && out.empty()) kinds = "\"pass\"";
        if (before == TouchPanPhase::Track && pan.phase() == TouchPanPhase::Pan) ++pans;
        if (before == TouchPanPhase::Pan && pan.coasting()) ++coasts;
        if (before == TouchPanPhase::Coast && op == "down" && pan.holding()) ++catches;
        if (before == TouchPanPhase::Coast && op == "frame" && !pan.coasting()) ++rests;

        const bool panningAfter = pan.phase() == TouchPanPhase::Track || pan.phase() == TouchPanPhase::Pan;
        trace << ",\n  [op |-> \"" << op << "\", p |-> " << id << ", pans |-> " << (panAllowed ? "TRUE" : "FALSE")
              << ", far |-> " << (far ? "TRUE" : "FALSE") << ", moved |-> " << (moved ? "TRUE" : "FALSE")
              << ", out |-> <<" << kinds << ">>, phase |-> \"" << touchPanPhaseName(pan.phase())
              << "\", caught |-> " << (pan.holding() && !panningAfter ? "TRUE" : "FALSE") << "]";
    }

    std::ofstream file(argv[argc - 1]);
    if (!file) {
        std::fprintf(stderr, "touch_pan_walk: cannot write %s; check that its directory exists and is writable\n",
            argv[argc - 1]);
        return 1;
    }
    file << "---- MODULE TouchPanTraceData ----\nEXTENDS Integers, Sequences\n"
         << "TraceFingers == {1, 2, 3}\nTraceOthers == {" << kMouse << "}\n"
         << "Trace == <<\n" << trace.str() << "\n>>\n====\n";
    // A walk that never pans, coasts or catches checks little: say what it covered.
    std::printf("touch_pan_walk: %d steps, %d pans, %d coasts, %d caught, %d come to rest\n", steps, pans, coasts,
        catches, rests);
    if (pans == 0 || coasts == 0 || catches == 0 || rests == 0) {
        std::fprintf(stderr, "touch_pan_walk: seed %s covered no %s; choose another seed or more steps\n", argv[1],
            pans == 0 ? "pan" : coasts == 0 ? "coast" : catches == 0 ? "caught coast" : "coast come to rest");
        return 1;
    }
    return 0;
}
