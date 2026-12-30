// The parts of the server that tell one AI of another, put together as the engine puts them (app/engine/
// engine_friends.cpp) over stores in memory and drivers scripted here: a BusEngine, a DriverSessionManager, the engine's
// own wake sink, its FriendFacts and the rider. No clock but the one given, no process, no socket, no engine loop: the
// caller says when the drivers are read and when a note may wake. The engine itself is engine_friends_test.cpp's.
#pragma once

#include "app/bus/bus.h"
#include "app/bus/presence.h"
#include "app/drivers/sessions.h"
#include "app/engine/bus_wake_sink.h"
#include "app/engine/friend_facts.h"
#include "app/engine/friend_turns.h"
#include "app/store/fs.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace friends_rig {

using namespace nexus::app;

// What one scripted driver was sent, and what it says next. An exit given ends it on its own.
struct DriverLog {
    std::vector<std::string> written;
    std::deque<std::string> pending;
    std::optional<int> exits;
    bool refuse_writes = false;
    std::vector<drivers::proto::OversizedLine> oversized;  // lines longer than nexus reads
};

class ScriptedHandle final : public drivers::ProcessHandle {
public:
    ScriptedHandle(std::int64_t pid, DriverLog& log) : pid_(pid), log_(log) {}
    drivers::Status write_line(std::string_view line) override {
        if (gone() || log_.refuse_writes) return drivers::Status::failed("scripted driver takes nothing");
        log_.written.emplace_back(line);
        return drivers::Status::ok();
    }
    drivers::ProcessWriteResult write_line_with_evidence(std::string_view line) override {
        return {write_line(line), gone() || log_.refuse_writes};    // refused, it never had it
    }
    drivers::Status close_stdin() override {
        ended_ = true;  // a harness ends with its input
        return drivers::Status::ok();
    }
    drivers::Status read_lines(int, std::vector<std::string>& out, bool& eof) override {
        out.assign(log_.pending.begin(), log_.pending.end());
        log_.pending.clear();
        eof = gone();
        return drivers::Status::ok();
    }
    drivers::ProcessExit poll_exit() override {
        return drivers::ProcessExit{gone(), gone() ? std::optional<int>(log_.exits.value_or(0)) : std::nullopt, {}};
    }
    drivers::Status terminate(bool) override {
        ended_ = true;
        return drivers::Status::ok();
    }
    std::int64_t pid() const override { return pid_; }
    void take_oversized_lines(std::vector<drivers::proto::OversizedLine>& out) override {
        out.insert(out.end(), log_.oversized.begin(), log_.oversized.end());
        log_.oversized.clear();
    }

private:
    bool gone() const { return ended_ || log_.exits.has_value(); }
    std::int64_t pid_;
    DriverLog& log_;
    bool ended_ = false;
};

class ScriptedHost final : public drivers::ProcessHost {
public:
    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>&,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        logs.emplace_back();
        by_cwd[spec.cwd] = &logs.back();
        out = std::make_unique<ScriptedHandle>(5000 + static_cast<std::int64_t>(logs.size()), logs.back());
        return drivers::Status::ok();
    }
    std::deque<DriverLog> logs;
    std::map<std::string, DriverLog*> by_cwd;  // the driver running in a project directory, the newest
};

[[noreturn]] inline void rig_fail(const std::string& why) {
    std::fprintf(stderr, "friends rig: %s\n", why.c_str());
    std::exit(2);
}

struct Rig {
    static constexpr std::uint64_t kStart = 1'796'000'000'000ull;

    bus::ManualClock clock{kStart};
    store::MemFs fs;
    std::unique_ptr<store::Store> db;
    ScriptedHost host;
    std::unique_ptr<drivers::DriverSessionManager> sessions;
    bus::MemoryStoreBackend bus_store;
    bus::BuiltinSecretScanner scanner;
    std::unique_ptr<engine::EngineBusWakeSink> sink;
    std::unique_ptr<bus::BusEngine> mail;
    std::unique_ptr<engine::FriendFacts> facts;
    std::unique_ptr<engine::FriendTurns> turns;
    std::map<std::string, std::uint64_t> sid;

    explicit Rig(engine::FriendFactsConfig config = {}) {
        store::OpenOptions opts;
        opts.create_if_missing = true;
        if (!store::Store::open(fs, "state", opts, db).is_ok()) rig_fail("store");
        if (!drivers::DriverSessionManager::open(*db, host, "0193a6f2-4c1e-7d3b-9a52-0000000f21e4", "/work", sessions)
                 .is_ok()) {
            rig_fail("driver sessions");
        }
        sessions->set_admin_authority([](const std::string&) { return true; });  // a Mock driver runs in an admin seat
        sink = std::make_unique<engine::EngineBusWakeSink>(*sessions, clock);
        mail = std::make_unique<bus::BusEngine>(bus_store, clock, scanner, *sink);
        if (!mail->init_home("0193a6f2-4c1e-7d3b-9a52-0000000f21e4").ok) rig_fail("bus");
        facts = std::make_unique<engine::FriendFacts>(std::move(config));
        turns = std::make_unique<engine::FriendTurns>(
            *mail, *sink, [](const std::string& text) { return text; },
            [this] { if (mail->friends_changed(facts->take_changed())) mail->update_friends(facts->read(clock.now_ms())); });
        sessions->set_turn_rider([this](const std::string& ai, const std::string&) { return turns->rider(ai); });
    }

    // An AI with one tab and a running driver.
    void add(const std::string& ai) {
        if (!mail->add_ai(ai).ok) rig_fail("add_ai " + ai);
        std::uint64_t id = 0;
        if (!mail->open_session(ai, id, "main", "local", true).ok) rig_fail("open_session " + ai);
        sid[ai] = id;
        drivers::SessionConfig c;
        c.session_id = std::to_string(id);
        c.ai_name = ai;
        c.harness = drivers::Harness::Mock;
        c.binary = "/bin/mock";
        c.project_dir = "/work/" + ai;
        if (const auto st = sessions->create_or_update_session(c); !st.is_ok()) rig_fail("session " + ai + ": " + st.message());
        start(ai);
    }
    void start(const std::string& ai) {
        if (const auto st = sessions->start_driver(id(ai)); !st.is_ok()) rig_fail("driver " + ai + ": " + st.message());
    }
    std::string id(const std::string& ai) const { return std::to_string(sid.at(ai)); }
    DriverLog& log(const std::string& ai) { return *host.by_cwd.at("/work/" + ai); }
    const drivers::SessionSnapshot& snap(const std::string& ai) const { return *sessions->session(id(ai)); }

    // The driver says something, and the session manager reads it.
    void says(const std::string& ai, const drivers::proto::DriverMessage& m) {
        log(ai).pending.push_back(drivers::proto::encode_driver_message(m));
        poll(ai);
    }
    void poll(const std::string& ai) { (void)sessions->poll_session(id(ai), 0, clock.now_ms()); }
    void done(const std::string& ai) {
        drivers::proto::Done d;
        d.turn = snap(ai).open_turn;
        says(ai, d);
    }
    drivers::Status person(const std::string& ai, const std::string& text) {
        return sessions->submit_prompt(id(ai), text, nullptr, false, clock.now_ms());
    }

    // The engine's reading of its drivers, given to the bus now.
    void look(const std::string& ai) {
        const auto& s = snap(ai);
        bus::DriverSessionState state;
        state.driver_running = s.driver_alive && !s.driver_down;
        state.turn_open = s.open_turn != 0;
        state.active_children = s.child_count;
        mail->on_driver_poll(sid.at(ai), state);
        facts->session_seen(s, sid.at(ai), true, sessions->shown_activity(id(ai), clock.now_ms()), clock.now_ms());
    }
    void observe() {
        for (const auto& [ai, session] : sid) look(ai);
        mail->update_friends(facts->read(clock.now_ms()));
    }
    // The first note that wakes an AI now, given to it; the AI's name, or "" for none.
    std::string wake_one() {
        std::string woken;
        (void)turns->wake(1, [&](const std::string& ai) { woken = ai; });
        return woken;
    }
};

}  // namespace friends_rig
