// The image menu's gesture (app/window/image_copy.h ImageMenuGesture; issue #1098) driven through a seeded walk of presses,
// moves, lifts, keys and cancels, each event and the gesture's state after it recorded for ImageMenuTrace.tla, which
// checks it against ImageMenu.tla. No time, no window: the menu is laid out at a fixed place, as the view lays it out.
//
//   image_menu_walk <seed> <steps> <out.tla> [--faulty-open-copies | --faulty-off-press-passes]

#include "../image_menu.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>

namespace {

using namespace nexus::app::window;

const char* phase(ImageMenuGesture::Phase p) {
    switch (p) {
    case ImageMenuGesture::Phase::Closed: return "closed";
    case ImageMenuGesture::Phase::Held: return "held";
    case ImageMenuGesture::Phase::Open: return "open";
    }
    return "closed";
}

const char* tf(bool b) { return b ? "TRUE" : "FALSE"; }

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: image_menu_walk <seed> <steps> <out.tla> [--faulty-open-copies|--faulty-off-press-passes]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    ImageMenuGesture g;
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-open-copies")) g.fault = ImageMenuGesture::Fault::OpenCopies;
        else if (!std::strcmp(argv[i], "--faulty-off-press-passes")) g.fault = ImageMenuGesture::Fault::OffPressPasses;
        else return 2;
    }
    // The menu as the view lays it out at the opening press, (200, 300): its row from there.
    const float ox = 200, oy = 300;
    const ImageMenuLayout layout = layoutImageMenu(ox, oy, 1, 100, 1000, 780, 44, 14);
    // The places an event comes at: on the row near the press, on the row far from it, off the row near it, far off.
    const float px[] = {201, 260, 199, 10};
    const float py[] = {301, 320, 299, 10};
    const char* keys[] = {"up", "down", "enter", "escape", "other"};
    const ImageMenuGesture::Key keyOf[] = {ImageMenuGesture::Key::Up, ImageMenuGesture::Key::Down,
        ImageMenuGesture::Key::Enter, ImageMenuGesture::Key::Escape, ImageMenuGesture::Key::Other};

    out << "---- MODULE ImageMenuTraceData ----\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        std::string op;
        bool secondary = false, onImage = false, onRow = false, far = false, copied = false, passed = false;
        std::string key = "other";
        ImageMenuGesture::Step s;
        const int pick = std::uniform_int_distribution<int>(0, 99)(rng);
        const int at = std::uniform_int_distribution<int>(0, 3)(rng);
        float x = px[at], y = py[at];
        if (pick < 30) {
            op = "down";
            secondary = std::uniform_int_distribution<int>(0, 1)(rng) == 1;
            onImage = std::uniform_int_distribution<int>(0, 2)(rng) != 0;
            // A right press on an image is the press that opens the menu there: at its place.
            if (secondary && onImage) { x = ox; y = oy; }
            onRow = layout.rowAt(x, y).has_value();
            s = g.down(x, y, secondary, onImage, layout);
            passed = !s.consumed;
        } else if (pick < 55) {
            op = "move";
            onRow = layout.rowAt(x, y).has_value();
            far = std::hypot(x - ox, y - oy) > 3;
            s = g.move(x, y, layout);
        } else if (pick < 80) {
            op = "up";
            onRow = layout.rowAt(x, y).has_value();
            s = g.up(x, y, layout);
        } else if (pick < 95) {
            op = "key";
            const int k = std::uniform_int_distribution<int>(0, 4)(rng);
            key = keys[k];
            s = g.key(keyOf[k], 1);
        } else {
            op = "cancel";
            s = g.cancel();
        }
        copied = s.chosen.has_value();
        out << (i ? ",\n" : "") << "[op |-> \"" << op << "\", secondary |-> " << tf(secondary) << ", onImage |-> "
            << tf(onImage) << ", onRow |-> " << tf(onRow) << ", far |-> " << tf(far) << ", key |-> \"" << key
            << "\", phase |-> \"" << phase(g.phase()) << "\", lit |-> " << tf(g.lit().has_value()) << ", copied |-> "
            << tf(copied) << ", passed |-> " << tf(passed) << "]";
    }
    out << "\n>>\n====\n";
    std::printf("image_menu_walk: records %d\n", steps);
    return out ? 0 : 1;
}
