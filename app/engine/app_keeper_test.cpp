// AppKeeper's times, which its model leaves out (app_keeper.h): how long each thing is waited for, and how the wait
// before a lost child's next start grows and is forgotten. Time is an argument.
#include "app/engine/app_keeper.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using nexus::app::engine::AppKeeper;
using Child = AppKeeper::Child;
using Life = AppKeeper::Life;
using Act = AppKeeper::Act;
using Turn = AppKeeper::Turn;

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "app keeper: %s\n", what);
}

std::vector<AppKeeper::Order> orders(AppKeeper& k) {
    std::vector<AppKeeper::Order> out;
    for (AppKeeper::Order o{}; k.take(o);) out.push_back(o);
    return out;
}
bool only(const std::vector<AppKeeper::Order>& got, Act act, Child child) {
    return got.size() == 1 && got[0].act == act && got[0].child == child;
}

AppKeeper running(double now) {
    AppKeeper k;
    k.begin(now);
    k.ready(Child::server, now);
    k.ready(Child::window, now);
    (void)orders(k);
    return k;
}

void waits_grow() {
    double now = 100;
    auto k = running(now);
    for (const double wait : {1.0, 2.0, 4.0, 8.0, 16.0, 30.0, 30.0}) {
        now += 1;
        k.lost(Child::window, now);
        const auto got = orders(k);
        check(got.size() == 2 && got[0].act == Act::end_link && got[1].act == Act::failed, "a lost window is told of");
        check(k.life(Child::server) == Life::up, "a lost window costs the server nothing");
        check(k.due_in(Child::window, now) == wait, "the wait doubles, to 30 s");
        check(k.turn(now + wait - 0.01) == Turn::nothing, "it is not started before its time");
        now += wait;
        check(k.turn(now) == Turn::window_starts && only(orders(k), Act::start, Child::window), "it is started on time");
        k.ready(Child::window, now);
    }
    now += AppKeeper::kSettledSeconds;
    check(k.turn(now) == Turn::nothing, "a window that stays up is left alone");
    k.lost(Child::window, now);
    check(k.due_in(Child::window, now) == 1, "a minute up, and the next loss waits the least again");
}

void server_comes_back() {
    auto k = running(10);
    k.lost(Child::server, 20);
    auto got = orders(k);
    check(got.size() == 2 && got[0].act == Act::let_go && got[0].child == Child::window && got[1].act == Act::failed,
          "the window of a lost server is let go, and the person told");
    k.lost(Child::window, 20.1);
    check(k.turn(20.5) == Turn::nothing, "no window without a server");
    check(k.turn(21) == Turn::server_starts && only(orders(k), Act::recover, Child::server), "the server recovers");
    check(k.turn(21) == Turn::window_starts, "and the window at once, with no wait of its own");
    check(k.turn(21 + AppKeeper::kWindowStartSeconds) == Turn::window_late, "a window has 20 s to start");
    check(k.life(Child::server) == Life::starting, "and a server longer: its store may be large");
    check(k.turn(21 + AppKeeper::kServerStartSeconds - 0.1) != Turn::server_late, "not a moment less");
}

void restart_and_refusal() {
    auto k = running(10);
    check(k.restart_window(10) && only(orders(k), Act::start, Child::next), "the new window first");
    check(!k.restart_window(11), "one restart at a time");
    check(k.turn(10 + AppKeeper::kWindowStartSeconds) == Turn::next_late, "20 s to say hello");
    auto got = orders(k);
    check(got.size() == 2 && got[0].act == Act::kill && got[1].act == Act::refused, "ended, and the person told why");
    check(k.life(Child::window) == Life::up, "the window goes on");

    check(k.restart_window(35), "it can be asked again");
    (void)orders(k);
    k.hello(Child::next, 36);
    (void)orders(k);
    k.handover_refused(36.5);
    got = orders(k);
    check(got.size() == 2 && got[0].act == Act::kill && got[1].act == Act::refused && k.life(Child::window) == Life::up,
          "a window that cannot save goes on");

    check(k.restart_window(40), "it can be asked again");
    (void)orders(k);
    k.hello(Child::next, 41);
    check(only(orders(k), Act::ask_handover, Child::window), "only then is the old one asked");
    check(k.turn(41 + AppKeeper::kHandoverSeconds) == Turn::window_late, "an old one that hangs is ended");
    got = orders(k);
    check(got.size() == 4 && got[0].act == Act::kill && got[2].act == Act::kill && got[2].child == Child::next &&
              got[3].act == Act::failed, "with the new one that waited for it; a fresh one reads what was saved");
}

void quit_in_order() {
    auto k = running(10);
    k.quit(20);
    check(only(orders(k), Act::ask_handover, Child::window), "the window saves first");
    check(k.turn(21) == Turn::nothing && k.life(Child::server) == Life::up, "the server waits for it");
    k.lost(Child::window, 21);
    (void)orders(k);
    check(k.turn(21) == Turn::server_let_go && only(orders(k), Act::let_go, Child::server), "then the server is let go");
    check(k.turn(21 + AppKeeper::kServerEndSeconds - 0.1) == Turn::nothing, "and not ended before its time is up");
    check(!k.done(), "nexus stays for it");
    k.lost(Child::server, 25);
    check(k.done(), "its own end is the last");
}

void quit_saving_login() {
    for (const auto left : {0, 1000, 17500, 50000}) {
        auto k = running(10);
        k.quit(20);
        k.lost(Child::window, 21);
        (void)orders(k);
        check(k.turn(21) == Turn::server_let_go, "ask the server once");
        const double end = 21 + (left <= 1000 ? 10.0 : left / 1000.0 + 2);
        check(k.turn(end - 0.001, left) == Turn::nothing, "allow a login already being saved to finish");
        check(k.turn(end, left) == Turn::server_late, "the deadline stays relative to the first ask");
    }
}

void quit_window_and_open() {
    auto k = running(10);
    k.quit_window(20);
    (void)orders(k);
    k.lost(Child::window, 20.2);
    (void)orders(k);
    check(k.turn(500) == Turn::nothing && k.life(Child::window) == Life::none && k.life(Child::server) == Life::up,
          "the server goes on with no window");
    check(!k.restart_window(500), "there is no window to restart");
    k.open_window(600);
    check(k.turn(600) == Turn::window_starts, "opened again, at once");
}

}  // namespace

int main() {
    waits_grow();
    server_comes_back();
    restart_and_refusal();
    quit_in_order();
    quit_saving_login();
    quit_window_and_open();
    if (failures == 0) std::printf("app keeper passed\n");
    return failures == 0 ? 0 : 1;
}
