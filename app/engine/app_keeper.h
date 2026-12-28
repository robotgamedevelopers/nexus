// Which of the application's processes run, and when: the program with the window (Nexus.app) keeps one server child and
// one window child, and this says what it does as they come and go. No process, no time and no I/O of its own: time is an
// argument (AwakeClock's seconds), the acts are carried out by application_pair.h, and what happens is told back.
//
//   - A child that ends by itself is started again, the server with a wait that doubles from 1 s to 30 s, a window
//     likewise. A window lost costs the server nothing. A server lost takes the window with it, whose link is gone.
//   - The window's restart (v1.0.80 src/client_restart.h): the new one is started first and waits; only then is the old
//     one asked for what it holds, and it ends once it has given it. A new one that does not come up leaves the old one
//     as it was, and the person is told.
//   - Quitting the window (v1's /quit) ends the window alone: the server and every AI's session go on, and opening
//     nexus again starts a window.
//   - Quitting nexus: the window first, which saves what was typed, then the server, whose own end, with its store
//     closed, is its acknowledgement. Neither is killed before its time is up.
//
// Model: app/engine/models/EngineAppKeeper.tla, walked by app/engine/app_keeper_walk.cpp.
#pragma once

#include "core/boot/ordered_stop.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace nexus::app::engine {

class AppKeeper {
public:
    enum class Child : std::uint8_t {
        server,
        window,
        next,   // a new window, waiting to be given what the window holds
        old,    // the window it replaced, ending
    };
    enum class Life : std::uint8_t { none, starting, up, leaving };
    enum class Goal : std::uint8_t { run, no_window, quit };
    enum class Act : std::uint8_t {
        start,          // the child, as at a launch
        recover,        // the server, in place of one that was lost
        ask_handover,   // the window: it gives what it holds, saved, and ends
        give_handover,  // to the new window, which is the window from here on
        end_link,       // the server is told that the window it spoke with is gone
        let_go,         // the child's connection is closed: it saves and ends by itself
        kill,           // the child is ended at once
        failed,         // the person is told: the child was lost and will be started again
        refused,        // the person is told: the window's restart failed, and the window stays
    };
    // What a turn of the clock did.
    enum class Turn : std::uint8_t {
        nothing, server_late, window_late, next_late, old_late, server_starts, window_starts, server_let_go,
    };
    struct Order { Act act; Child child; };

    static constexpr double kServerStartSeconds = 60;   // it opens its store, however large
    // v1.0.80 src/client_restart.h kRestartReadySeconds and kRestartStopSeconds.
    static constexpr double kWindowStartSeconds = 20, kWindowEndSeconds = 2;
    static constexpr double kHandoverSeconds = 5;
    static constexpr double kServerEndSeconds = core::boot::kServerEndMs / 1000.0;
    static constexpr double kSettledSeconds = 60;       // up this long, a child's next loss waits the least again
    static double backoff(int losses) { return std::min(30.0, static_cast<double>(1u << std::clamp(losses - 1, 0, 5))); }

    void begin(double now) {
        start_server(now, Act::start);
        start_window(now);
    }

    // ---- What the children did ----

    // The new window said hello: it now waits for what the window holds.
    void hello(Child child, double now) {
        if (child != Child::next || next_.life != Life::starting || asked_) return;
        asked_ = true;
        window_.deadline = now + kHandoverSeconds;
        order(Act::ask_handover, Child::window);
    }
    void ready(Child child, double now) {
        if (child != Child::server && child != Child::window) return;
        Slot& s = slot(child);
        if (s.life != Life::starting) return;
        s.life = Life::up;
        s.up_since = now;
    }
    // The server says that it is still opening its store: its time runs from now.
    void opening(Child child, double now) {
        if (child == Child::server && server_.life == Life::starting) server_.deadline = now + kServerStartSeconds;
    }
    // The window gave what it holds, and is ending.
    void handed_over(double now) {
        if (window_.life != Life::up || !asked_) return;
        asked_ = false;
        end_link();
        if (next_.life == Life::none) {
            // The new one went while the old one was packing up: a fresh one reads what the old one saved.
            window_.life = Life::leaving;
            window_.deadline = now + kWindowEndSeconds;
            window_.start_at = now;
            return;
        }
        old_ = {Life::leaving, now + kWindowEndSeconds};
        next_ = {};
        window_.life = Life::starting;
        window_.deadline = now + kWindowStartSeconds;
        linked_ = true;
        order(Act::give_handover, Child::window);
    }
    // The window could not save what it holds, so it did not end (v1.0.80 src/client_restart.h: a save that fails stops the
    // restart). One that is to end is let go all the same.
    void handover_refused(double now) {
        if (window_.life == Life::up && asked_) {
            drop_next();
            order(Act::refused, Child::next);
        } else if (window_.life == Life::leaving) {
            order(Act::let_go, Child::window);
            window_.deadline = now + kWindowEndSeconds;
        }
    }
    // The child is gone, or was given up on (and is ended): it exited, broke its connection or stopped answering.
    void lost(Child child, double now) {
        const Life was = slot(child).life;
        if (was == Life::none) return;
        slot(child).life = Life::none;
        switch (child) {
            case Child::server: server_lost(now); break;
            case Child::window: window_lost(was, now); break;
            case Child::next: if (!asked_) order(Act::refused, Child::next); break;
            case Child::old: break;
        }
    }

    // ---- What the person asked ----

    // False: there is no window to restart, or one is being restarted.
    bool restart_window(double now) {
        if (goal_ != Goal::run || window_.life != Life::up || next_.life != Life::none || old_.life != Life::none || asked_)
            return false;
        next_ = {Life::starting, now + kWindowStartSeconds};
        order(Act::start, Child::next);
        return true;
    }
    void quit_window(double now) {
        if (goal_ != Goal::run) return;
        goal_ = Goal::no_window;
        window_leaves(now);
    }
    void open_window(double now) {
        if (goal_ != Goal::no_window) return;
        goal_ = Goal::run;
        window_.start_at = now;
    }
    void quit(double now) {
        if (goal_ == Goal::quit) return;
        const bool had_window = goal_ == Goal::run;
        goal_ = Goal::quit;
        if (had_window) window_leaves(now);
    }

    // ---- The clock ----

    // One thing that is due, if any; call it until it says nothing.
    Turn turn(double now, std::uint64_t saving_ms = 0) {
        for (Slot* s : {&server_, &window_}) {
            if (s->life == Life::up && now - s->up_since >= kSettledSeconds) s->losses = 0;
        }
        // Only a leaving server gets this allowance. Keep its original deadline, so polling cannot renew it.
        const double extra = server_.life == Life::leaving
            ? static_cast<double>(core::boot::server_end_ms(saving_ms) - core::boot::kServerEndMs) / 1000.0 : 0;
        if (late(server_, now - extra)) return give_up(Child::server, now, Turn::server_late);
        if (late(window_, now) || (asked_ && now >= window_.deadline)) return give_up(Child::window, now, Turn::window_late);
        if (late(next_, now) && !asked_) return give_up(Child::next, now, Turn::next_late);
        if (late(old_, now)) return give_up(Child::old, now, Turn::old_late);
        if (goal_ == Goal::quit) {
            if (window_.life == Life::none && next_.life == Life::none && old_.life == Life::none &&
                (server_.life == Life::starting || server_.life == Life::up)) {
                server_.life = Life::leaving;
                server_.deadline = now + kServerEndSeconds;
                order(Act::let_go, Child::server);
                return Turn::server_let_go;
            }
            return Turn::nothing;
        }
        if (server_.life == Life::none && now >= server_.start_at) {
            start_server(now, Act::recover);
            return Turn::server_starts;
        }
        if (goal_ == Goal::run && window_.life == Life::none && old_.life == Life::none && server_.life != Life::none &&
            now >= window_.start_at) {
            start_window(now);
            return Turn::window_starts;
        }
        return Turn::nothing;
    }

    // The next thing to carry out, oldest first.
    bool take(Order& out) {
        if (orders_.empty()) return false;
        out = orders_.front();
        orders_.pop_front();
        return true;
    }

    Life life(Child child) const { return const_cast<AppKeeper*>(this)->slot(child).life; }
    Goal goal() const { return goal_; }
    // The window was asked for what it holds, for the new one.
    bool asked() const { return asked_; }
    // The server speaks with the window there is.
    bool linked() const { return linked_; }
    bool done() const {
        return goal_ == Goal::quit && server_.life == Life::none && window_.life == Life::none &&
               next_.life == Life::none && old_.life == Life::none;
    }
    // How long until the lost child is started again; 0 when it is due, or not lost.
    double due_in(Child child, double now) const {
        const Slot& s = child == Child::server ? server_ : window_;
        return s.life == Life::none ? std::max(0.0, s.start_at - now) : 0.0;
    }
    void plant_fault(bool server_first) { fault_server_first_ = server_first; }

private:
    struct Slot {
        Life life = Life::none;
        double deadline = 0;    // of a start or an end
        double start_at = 0;    // a lost one's next start
        double up_since = 0;
        int losses = 0;
    };

    Slot& slot(Child child) {
        switch (child) {
            case Child::server: return server_;
            case Child::window: return window_;
            case Child::next: return next_;
            case Child::old: break;
        }
        return old_;
    }
    void order(Act act, Child child) { orders_.push_back({act, child}); }
    static bool late(const Slot& s, double now) {
        return (s.life == Life::starting || s.life == Life::leaving) && now >= s.deadline;
    }
    void start_server(double now, Act act) {
        server_.life = Life::starting;
        server_.deadline = now + kServerStartSeconds;
        order(act, Child::server);
    }
    void start_window(double now) {
        window_.life = Life::starting;
        window_.deadline = now + kWindowStartSeconds;
        linked_ = true;
        order(Act::start, Child::window);
    }
    void end_link() {
        if (linked_ && server_.life != Life::none) order(Act::end_link, Child::server);
        linked_ = false;
    }
    void drop_next() {
        if (next_.life != Life::none) order(Act::kill, Child::next);
        next_ = {};
        asked_ = false;
    }
    Turn give_up(Child child, double now, Turn turn) {
        order(Act::kill, child);
        lost(child, now);
        return turn;
    }
    void server_lost(double now) {
        linked_ = false;
        if (goal_ == Goal::quit) return;
        server_.start_at = now + backoff(++server_.losses);
        drop_next();
        if (window_.life == Life::starting || window_.life == Life::up) {
            order(Act::let_go, Child::window);
            window_.life = Life::leaving;
            window_.deadline = now + kWindowEndSeconds;
        }
        window_.start_at = now;
        if (goal_ == Goal::run) order(Act::failed, Child::server);
    }
    void window_lost(Life was, double now) {
        end_link();
        if (was == Life::leaving || goal_ != Goal::run) return;
        drop_next();
        window_.start_at = now + backoff(++window_.losses);
        order(Act::failed, Child::window);
    }
    void window_leaves(double now) {
        const bool packing = asked_;    // it was asked for the new one's sake: it still saves and ends
        drop_next();
        if (window_.life == Life::up) {
            if (!packing) order(Act::ask_handover, Child::window);
            window_.deadline = now + kHandoverSeconds;
        } else if (window_.life == Life::starting) {
            order(Act::let_go, Child::window);
            window_.deadline = now + kWindowEndSeconds;
        } else {
            return;
        }
        window_.life = Life::leaving;
        if (fault_server_first_ && goal_ == Goal::quit) {
            server_.life = Life::leaving;
            server_.deadline = now + kServerEndSeconds;
            order(Act::let_go, Child::server);
        }
    }

    Slot server_, window_, next_, old_;
    Goal goal_ = Goal::run;
    bool asked_ = false, linked_ = false, fault_server_first_ = false;
    std::deque<Order> orders_;
};

}  // namespace nexus::app::engine
