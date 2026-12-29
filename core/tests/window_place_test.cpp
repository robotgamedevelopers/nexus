// The window's place (window/place.h): where it opens, and where a stored frame is put back.
#include "check.h"
#include "window/place.h"

#include <cmath>
#include <string>

namespace {

namespace win = nexus::core::window;

bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

win::PlaceScreen screen(std::uint32_t id, win::PlaceRect frame, win::PlaceRect work, double max_w = 0,
                         double max_h = 0) {
    return win::PlaceScreen{id, frame, work, max_w, max_h};
}

void same_place() {
    const win::PlaceScreen screens[] = {screen(1, {0, 0, 1000, 800}, {0, 0, 1000, 800})};
    const win::PlaceFrame saved{1, 10, 20, 400, 300};
    const auto placed = win::place_window(&saved, 1000, 780, screens, 1);
    CHECK(placed.have);
    CHECK(placed.shown.display == 1);
    CHECK(near(placed.shown.x, 10) && near(placed.shown.y, 20));
    CHECK(placed.shown.width == 400 && placed.shown.height == 300);
    CHECK(near(placed.origin_x, 10) && near(placed.origin_y, 480));
}

void off_the_screen() {
    const win::PlaceScreen screens[] = {screen(1, {0, 0, 1000, 800}, {0, 0, 1000, 800})};
    const win::PlaceFrame saved{1, -500, 20, 400, 300};
    const auto placed = win::place_window(&saved, 1000, 780, screens, 1);
    CHECK(placed.shown.display == 1);
    CHECK(near(placed.origin_x, 0) && near(placed.origin_y, 480));
    CHECK(placed.shown.width == 400 && placed.shown.height == 300);
}

void smaller_screen() {
    const win::PlaceScreen screens[] = {screen(1, {0, 0, 1000, 800}, {0, 0, 1000, 800}, 500, 400)};
    const win::PlaceFrame saved{1, 10, 20, 900, 700};
    const auto placed = win::place_window(&saved, 1000, 780, screens, 1);
    CHECK(placed.shown.width == 500 && placed.shown.height == 400);
    CHECK(placed.shown.display == 1);
}

void full_screen_opens_in_the_work_area() {
    const win::PlaceScreen screens[] = {screen(4, {0, 0, 1000, 800}, {0, 40, 1000, 720}, 1000, 680)};
    const win::PlaceFrame saved{4, 0, 0, 1000, 800};
    const auto placed = win::place_window(&saved, 1000, 780, screens, 1);
    CHECK(placed.shown.display == 4);
    CHECK(placed.shown.width == 1000 && placed.shown.height == 680);
}

void display_gone_and_it_fits() {
    const win::PlaceScreen screens[] = {screen(7, {100, 0, 1000, 800}, {100, 0, 1000, 800}),
                                         screen(8, {2000, 0, 800, 600}, {2000, 0, 800, 600})};
    const win::PlaceFrame saved{99, 10, 20, 400, 300};
    const auto placed = win::place_window(&saved, 1000, 780, screens, 2);
    CHECK(placed.shown.display == 7);
    CHECK(near(placed.shown.x, 10) && near(placed.shown.y, 20));
    CHECK(near(placed.origin_x, 110) && near(placed.origin_y, 480));
}

void display_gone_and_it_does_not_fit() {
    const win::PlaceScreen screens[] = {screen(7, {100, 0, 1000, 800}, {100, 0, 1000, 800})};
    const win::PlaceFrame saved{99, 900, 20, 400, 300};
    const auto placed = win::place_window(&saved, 1000, 780, screens, 1);
    CHECK(placed.shown.display == 7);
    CHECK(near(placed.origin_x, 400) && near(placed.origin_y, 250));
    CHECK(placed.shown.width == 400 && placed.shown.height == 300);
}

void nothing_stored_is_centred() {
    const win::PlaceScreen screens[] = {screen(1, {0, 0, 1440, 900}, {0, 0, 1440, 900})};
    const auto placed = win::place_window(nullptr, 1000, 780, screens, 1);
    CHECK(placed.have);
    CHECK(placed.shown.display == 1);
    CHECK(placed.shown.width == 1000 && placed.shown.height == 780);
    CHECK(near(placed.shown.x, 220) && near(placed.shown.y, 60));
    CHECK(near(placed.origin_x, 220) && near(placed.origin_y, 60));
}

void another_display_moving_leaves_this_one() {
    win::PlaceScreen screens[] = {screen(1, {0, 0, 1440, 900}, {0, 0, 1440, 900}),
                                   screen(2, {1440, 0, 800, 600}, {1440, 0, 800, 600})};
    const win::PlaceFrame saved{2, 15, 25, 200, 100};
    const auto before = win::place_window(&saved, 1000, 780, screens, 2);
    screens[0].frame = {0, -400, 1440, 900};
    screens[0].work = screens[0].frame;
    const auto after = win::place_window(&saved, 1000, 780, screens, 2);
    CHECK(before.shown.display == 2 && after.shown.display == 2);
    CHECK(near(before.origin_x, after.origin_x) && near(before.origin_y, after.origin_y));
    CHECK(near(before.shown.x, 15) && near(after.shown.x, 15));
    screens[1].frame = {2000, -100, 800, 600};
    screens[1].work = screens[1].frame;
    const auto moved = win::place_window(&saved, 1000, 780, screens, 2);
    CHECK(moved.shown.display == 2);
    CHECK(near(moved.shown.x, 15) && near(moved.shown.y, 25));
    CHECK(near(moved.origin_x, 2015));
    CHECK(!near(moved.origin_y, before.origin_y));
}

void the_file_round_trips() {
    const win::PlaceFrame frame{3, 12.5, 8, 1000, 780};
    const auto text = win::encode_window_place(frame);
    const auto back = win::decode_window_place(text);
    CHECK(back && back->display == 3 && near(back->x, 12.5) && near(back->y, 8));
    CHECK(back->width == 1000 && back->height == 780);
    CHECK(win::write_window_place("window-place", frame));
    const auto read = win::read_window_place("window-place");
    CHECK(read && read->display == frame.display && read->width == frame.width && read->height == frame.height);
    CHECK(!win::read_window_place("no-such-place").has_value());
    CHECK(!win::decode_window_place("window 1 2 3\n").has_value());
}

}  // namespace

int main() {
    same_place();
    off_the_screen();
    smaller_screen();
    full_screen_opens_in_the_work_area();
    display_gone_and_it_fits();
    display_gone_and_it_does_not_fit();
    nothing_stored_is_centred();
    another_display_moving_leaves_this_one();
    the_file_round_trips();
    return check::finish("core_window_place_test");
}
