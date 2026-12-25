// What the process that keeps the application's server does as the program with the window (Nexus.app) comes and goes. It
// stands between the two, as v1.0.80's supervisor stood between launchd and the server: the server is its child, and
// Nexus.app connects to it. No process, no time and no I/O of its own: time is an argument (AwakeClock's seconds), the
// acts are carried out by keeper_process.cpp.
//
//   - No end of Nexus.app's, a crash among them, costs the server anything: it is told that its window is gone, and every
//     AI's session goes on. The next Nexus.app is linked to the same server.
//   - A server that is lost is started again, whether an app is there or not, with a wait that doubles from 1 s to 30 s.
//     The app sees its connection close, which is a lost server to it (app_keeper.h).
//   - Only the request to stop (SIGTERM) ends the server: it is asked, has its time, and is then killed.
//   - One app at a time.
//
// Model: app/engine/models/EngineServerKeeper.tla, walked by app/engine/server_keeper_walk.cpp.
#pragma once

#include "app/engine/app_keeper.h"

#include <cstdint>
#include <deque>

namespace nexus::app::engine {

class ServerKeeper {
public:
    enum class Server : std::uint8_t { none, starting, greeted, up, leaving };
    enum class App : std::uint8_t { none, waiting, greeted, ready };
    enum class Act : std::uint8_t {
        start,          // the server
        recover,        // the server, in place of one that was lost
        greet,          // the app: the server's own hello
        say_ready,      // the app: the server is up
        end_link,       // the server is told that the window it spoke with is gone
        let_go,         // the server's connection is closed: it ends its drivers, closes its store and exits
        kill,           // the server is ended at once
        drop_app,       // the app's connection is closed
    };

    void begin(double now) { start(now, Act::start); }

    // ---- The app ----

    // False: it is refused, for another is there or nexus is ending.
    bool app_comes() {
        if (app_ != App::none || stopping_) return false;
        app_ = App::waiting;
        greet_app();
        return true;
    }
    void app_gone() {
        if (app_ == App::none) return;
        app_ = App::none;
        gone_ += mine_;
        mine_ = 0;
        if (linked_ && takes()) {
            if (!fault_forgets_) ++gone_;
            order(Act::end_link);
        }
        linked_ = false;
    }
    // It sent a word of its window's, or that its window is gone; both are passed on.
    void window_spoke() { linked_ = true; }
    void link_ended() {
        linked_ = false;
        ++mine_;
    }

    // ---- The server ----

    void hello() {
        if (server_ != Server::starting) return;
        server_ = Server::greeted;
        greet_app();
    }
    void ready(double now) {
        if (server_ != Server::greeted) return;
        server_ = Server::up;
        up_since_ = now;
        greet_app();
    }
    // It has read the oldest end of a link. True: the app that told it is still there, and is told.
    bool answered() {
        if (gone_ != 0) {
            --gone_;
            return false;
        }
        if (mine_ != 0) --mine_;
        return talks();
    }
    // Whether what the server says is for the app that is there, and not for a window of one that is gone.
    bool passes() const { return talks() && gone_ == 0; }
    void lost(double now) {
        if (server_ == Server::none) return;
        server_ = Server::none;
        start_at_ = now + AppKeeper::backoff(++losses_);
        if (app_ != App::none) order(Act::drop_app);
        app_ = App::none;
        linked_ = false;
        mine_ = gone_ = 0;
    }
    // It stopped answering, or did not come up or end in time.
    void give_up(double now) {
        if (server_ == Server::none) return;
        order(Act::kill);
        lost(now);
    }

    // ---- The person and the clock ----

    void stop(double now) {
        if (stopping_) return;
        stopping_ = true;
        if (server_ == Server::none) return;
        server_ = Server::leaving;
        deadline_ = now + AppKeeper::kServerEndSeconds;
        order(Act::let_go);
    }

    enum class Turn : std::uint8_t { nothing, late, starts };
    // One thing that is due, if any; call it until it says nothing.
    Turn turn(double now) {
        if (server_ == Server::up && now - up_since_ >= AppKeeper::kSettledSeconds) losses_ = 0;
        const bool timed = server_ == Server::starting || server_ == Server::greeted || server_ == Server::leaving;
        if (timed && now >= deadline_) {
            give_up(now);
            return Turn::late;
        }
        if (server_ == Server::none && !stopping_ && now >= start_at_) {
            start(now, Act::recover);
            return Turn::starts;
        }
        return Turn::nothing;
    }

    bool take(Act& out) {
        if (orders_.empty()) return false;
        out = orders_.front();
        orders_.pop_front();
        return true;
    }

    Server server() const { return server_; }
    App app() const { return app_; }
    bool linked() const { return linked_; }
    std::uint32_t mine() const { return mine_; }
    std::uint32_t gone() const { return gone_; }
    bool stopping() const { return stopping_; }
    bool done() const { return stopping_ && server_ == Server::none; }
    // The server reads what it is sent; the app was greeted, so it may be sent to.
    bool takes() const { return server_ == Server::greeted || server_ == Server::up; }
    bool talks() const { return app_ == App::greeted || app_ == App::ready; }
    void plant_fault(bool forgets) { fault_forgets_ = forgets; }

private:
    void order(Act act) { orders_.push_back(act); }
    void start(double now, Act act) {
        server_ = Server::starting;
        deadline_ = now + AppKeeper::kServerStartSeconds;
        order(act);
    }
    void greet_app() {
        if (app_ == App::waiting && takes()) {
            app_ = App::greeted;
            order(Act::greet);
        }
        if (app_ == App::greeted && server_ == Server::up) {
            app_ = App::ready;
            order(Act::say_ready);
        }
    }

    Server server_ = Server::none;
    App app_ = App::none;
    bool linked_ = false, stopping_ = false, fault_forgets_ = false;
    std::uint32_t mine_ = 0, gone_ = 0;     // ends of links the server has not answered: this app's, and those before it
    int losses_ = 0;
    double deadline_ = 0, start_at_ = 0, up_since_ = 0;
    std::deque<Act> orders_;
};

}  // namespace nexus::app::engine
