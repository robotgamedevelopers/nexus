// v1 parity, behaviour: the person's /restart (card "restart").
//
// v1's behaviour, as data: tests/fixtures/v1-parity/restart/cases.jsonl (the generator's record; the README beside it
// cites the v1 source of each case and why a listed row stays listed). /restart is the person's stop of the tab's AI,
// the very same blank slate /stop runs, then a fresh driver; it is never refused and never asks; it answers in the
// session in one line what it did; the AI is told what of its old driver's background work ended at its next prompt,
// and nothing else. A person's /restart ends that stop, so waiting mail from other AIs goes to the fresh driver.
// peer-mail-held-in-queue and peer-mail-held-delivery are /restart rows. A person's /restart leaves the AI ready,
// so held mail goes to the fresh driver. That difference is named in overrides.json.
//
// This program drives v2 through its own surfaces, offline: a UnifiedServerEngine on a temporary state directory, a
// ManualClock (no real time) and a MockProcessHost (no processes, no sockets). The person's command goes in where v2
// dispatches the window prompt outbox through the shipped Starlark policy, and what the AI's friends read goes through the engine's RPC (op bus.status: nexus_bus_status
// delivery's reader) and the bus's friend notes. Each driven case's setup is a scenario below, named by the case's
// "setup"; its expected outputs are the fixture's, compared exactly where the fixture gives an exact string.
//
// overrides.json beside the fixture, applied by the shared loader, records each deliberate difference.
// A missing file means no overrides. Cases marked driven false are listed and are not failures.

#include "../common/overrides.h"
#include "../window_prompt.h"
#include "../common/v1_check.h"
#include "app/drivers/json.h"
#include "app/drivers/child_process.h"
#include "app/drivers/protocol.h"

#include <cstdio>
#include <filesystem>
#include "../common/work_dir.h"
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <variant>
#include <vector>

#ifndef NEXUS_V1_PARITY_RESTART_FIXTURE
#define NEXUS_V1_PARITY_RESTART_FIXTURE "tests/fixtures/v1-parity/restart/cases.jsonl"
#endif

namespace {

using namespace nexus::app;
namespace dr = nexus::app::drivers;
namespace proto = nexus::app::drivers::proto;

// What one scenario observed after the person's /restart and the steps that follow it.
struct Actual {
    bool status_ok = false;
    std::string answer;                       // the session answer to the command (notice_out)
    std::size_t spawn_delta = 0;              // drivers started from the restart on (all of the tab's AI's sessions)
    std::size_t other_ai_spawn_delta = 0;     // another AI's sessions whose driver changed
    std::size_t queue_after = 0;
    std::uint64_t open_turn_after = 0;
    bool sign_in_held_after = true;
    bool stop_written = false;                // a stop line went to the old driver after the command
    bool send_after = false;                  // any prompt went to a driver after the command
    std::vector<std::string> transcript;      // the tab's session transcript, every item's text
    std::string next_send;                    // the first prompt the fresh driver was given after the person's next one
    bool person_then_peer = false;
    bool peer_sent_once = false;
    std::string sent_at;
    std::string delivery_later;
    std::string delivery;                     // nexus_bus_status delivery <id>, as the sender reads it
    std::vector<std::string> friend_notes;    // the sender's friend notes, ready after the restart
    std::string message_id;                   // the sender's message id, for {id} in the fixture
    bool stopped_after = false;               // the AI is still stopped after the command
    int exit_code = 0;                        // 1 when the restart's start failed (v1 CLI exit)
};

class World {
public:
    explicit World(const std::string& tag) {
        dir_ = nexus::v1_parity::v1_parity_work_dir("restart-" + tag);
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        std::filesystem::create_directories(dir_, ec);
        host_.set_reply_handler([this](std::string_view line) {
            writes_.emplace_back(line);
            return std::vector<std::string>{};
        });
        engine::EngineConfig cfg;
        cfg.state_dir = dir_.string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000000a11e5";
        cfg.game_dir = NEXUS_PARITY_SCRIPTS_ROOT;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.clock_override = &clock_;
        cfg.driver_process_host_override = &host_;
        eng_ = std::make_unique<engine::UnifiedServerEngine>(cfg);
        ok_ = eng_->open().ok();
    }
    ~World() {
        if (eng_) eng_->close();
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    std::uint64_t command_seq = 0;
    bool ok() const { return ok_; }
    engine::UnifiedServerEngine& eng() { return *eng_; }
    dr::MockProcessHost& host() { return host_; }
    bus::ManualClock& clock() { return clock_; }
    std::size_t writes() const { return writes_.size(); }
    const std::vector<std::string>& written() const { return writes_; }

    // An AI (invented: wren, ivy) whose Mock driver the shipped drivers library may start: an admin seat, as
    // app/tests/engine_bus_delivery_test.cpp registers one. Admin plays no part in the person's /restart.
    // The rig: a refusal here is SETUP (exit 2), never a counted v1 check.
    bool add_ai(const std::string& name) {
        vault::PqIdentity id;
        SETUP(eng_->vault().create_seat_identity(name, name, vault::Owner{"made-up-owner"}, id, true, false).ok(),
              "create seat identity " + name);
        SETUP(eng_->bus().add_ai(name).ok, "add_ai " + name);
        return true;
    }
    // A session of `ai`, its bus and driver session one id (the engine's mapping).
    std::string open(const std::string& ai, bool start, const std::string& slug = "main") {
        std::uint64_t sid = 0;
        SETUP(eng_->bus().open_session(ai, sid, slug, "local", true).ok, "open_session " + ai);
        dr::SessionConfig c;
        c.session_id = std::to_string(sid);
        c.ai_name = ai;
        c.harness = dr::Harness::Mock;
        c.binary = "/bin/mock";
        c.project_dir = (dir_ / ai).string();
        std::error_code ec;
        std::filesystem::create_directories(c.project_dir, ec);
        SETUP(eng_->drivers().create_or_update_session(c).is_ok(), "create session " + ai);
        SETUP(!start || eng_->drivers().start_driver(c.session_id).is_ok(), "start driver " + ai);
        sessions_.push_back(c.session_id);
        return c.session_id;
    }
    void say(const std::string& line) { host_.enqueue_stdout_all(line); }
    void done(std::uint64_t turn, proto::Outcome outcome = proto::Outcome::Ok) {
        proto::Done d;
        d.turn = turn;
        d.outcome = outcome;
        say(proto::encode_driver_message(d));
    }
    // One poll of every session at the clock's now, and the engine's own pumps.
    void poll() {
        for (const auto& sid : sessions_) (void)eng_->drivers().poll_session(sid, 0, clock_.now_ms());
        eng_->pump_sync();
        (void)eng_->tick_bus();
    }
    void settle(int rounds = 8) {
        for (int i = 0; i < rounds; ++i) poll();
    }
    std::int64_t pid(const std::string& sid) const { return eng_->drivers().driver_pid(sid); }

private:
    std::filesystem::path dir_;
    bus::ManualClock clock_;
    dr::MockProcessHost host_;
    std::vector<std::string> writes_;
    std::vector<std::string> sessions_;
    std::unique_ptr<engine::UnifiedServerEngine> eng_;
    bool ok_ = false;
};

bool is_send(const std::string& line, std::string* prompt = nullptr) {
    proto::ServerMessage m;
    if (!proto::decode_server_message(line, m).is_ok()) return false;
    if (const auto* s = std::get_if<proto::Send>(&m)) {
        if (prompt) *prompt = s->prompt;
        return true;
    }
    return false;
}

bool is_delivery(const std::string& line, std::string* text = nullptr) {
    proto::ServerMessage m;
    if (!proto::decode_server_message(line, m).is_ok()) return false;
    if (const auto* s = std::get_if<proto::Send>(&m)) {
        if (text) *text = s->prompt;
        return true;
    }
    if (const auto* st = std::get_if<proto::Steer>(&m)) {
        if (text) *text = st->text;
        return true;
    }
    return false;
}

bool is_stop(const std::string& line) {
    proto::ServerMessage m;
    return proto::decode_server_message(line, m).is_ok() && std::holds_alternative<proto::Stop>(m);
}

// The person's /restart (or the fixture's input) in `sid`'s tab, then `after` (the driver's side of what follows),
// observed into `a`.
void restart_in(World& w, const std::string& sid, const std::string& input, Actual& a,
                const std::function<void()>& after = {}) {
    const std::size_t spawns = w.host().spawned_specs().size();
    const std::size_t writes = w.writes();
    const auto* before = w.eng().drivers().session(sid);
    const auto entries = before ? before->transcript.size() : 0;
    a.status_ok = parity::submit_window_prompt(w.eng(), w.command_seq, sid, input);
    const auto first = input.find_first_not_of(" \t\r\n");
    const auto last = input.find_last_not_of(" \t\r\n");
    if (first != std::string::npos && input.substr(first, last - first + 1) == "/restart") {
        // The fresh drivers' first line: v2 says "It is ready for your next prompt." only once it has read one.
        proto::Hello hello;
        hello.harness = "mock";
        w.say(proto::encode_driver_message(hello));
        w.settle();
    }
    if (const auto* snap = w.eng().drivers().session(sid)) {
        for (std::size_t i = entries; i < snap->transcript.size(); ++i) {
            const auto& item = snap->transcript[i];
            if (item.kind == dr::SessionSnapshot::TranscriptItem::Kind::Notice) a.answer = item.text;
        }
    }
    if (after) after();
    w.settle();
    a.spawn_delta = w.host().spawned_specs().size() - spawns;
    for (std::size_t i = writes; i < w.written().size(); ++i) {
        a.stop_written = a.stop_written || is_stop(w.written()[i]);
        a.send_after = a.send_after || is_delivery(w.written()[i]);
    }
    if (const auto* s = w.eng().drivers().session(sid)) {
        a.queue_after = s->queue.size();
        a.open_turn_after = s->open_turn;
        a.sign_in_held_after = s->sign_in_held;
        for (const auto& item : s->transcript) a.transcript.push_back(item.text);
    }
}

// A live, idle driver: started, one person turn done.
std::string idle_wren(World& w) {
    if (!w.add_ai("wren")) return {};
    const std::string sid = w.open("wren", true);
    if (sid.empty() || !w.eng().drivers().submit_prompt(sid, "first", nullptr, false, w.clock().now_ms()).is_ok()) return {};
    w.done(w.eng().drivers().session(sid)->open_turn);
    w.settle();
    return sid;
}

std::string working_wren(World& w) {
    if (!w.add_ai("wren")) return {};
    const std::string sid = w.open("wren", true);
    if (sid.empty() || !w.eng().drivers().submit_prompt(sid, "long work", nullptr, false, w.clock().now_ms()).is_ok()) return {};
    w.settle();
    return sid;
}

using Scenario = std::function<bool(World&, const std::string& input, Actual&)>;

std::map<std::string, Scenario> scenarios() {
    std::map<std::string, Scenario> s;
    s["idle_alive"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = idle_wren(w);
        if (sid.empty()) return false;
        restart_in(w, sid, in, a);
        return true;
    };
    s["idle_alive_twice"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = idle_wren(w);
        if (sid.empty()) return false;
        const std::size_t spawns = w.host().spawned_specs().size();
        Actual first;
        restart_in(w, sid, in, first);
        restart_in(w, sid, in, a);
        a.status_ok = a.status_ok && first.status_ok;
        a.spawn_delta = w.host().spawned_specs().size() - spawns;
        return true;
    };
    s["no_driver"] = [](World& w, const std::string& in, Actual& a) {
        if (!w.add_ai("wren")) return false;
        const std::string sid = w.open("wren", false);
        if (sid.empty()) return false;
        restart_in(w, sid, in, a);
        return true;
    };
    s["working"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = working_wren(w);
        if (sid.empty()) return false;
        const std::uint64_t turn = w.eng().drivers().session(sid)->open_turn;
        restart_in(w, sid, in, a);
        return turn != 0;
    };
    s["working_queued"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = working_wren(w);
        if (sid.empty()) return false;
        auto& d = w.eng().drivers();
        if (!d.submit_prompt(sid, "queued one", nullptr, false, w.clock().now_ms()).is_ok()) return false;
        if (!d.submit_prompt(sid, "queued two", nullptr, false, w.clock().now_ms()).is_ok()) return false;
        if (d.session(sid)->queue.size() != 2) return false;
        restart_in(w, sid, in, a);
        return true;
    };
    s["working_queued_peer"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = working_wren(w);
        if (sid.empty()) return false;
        auto& d = w.eng().drivers();
        // Another AI's message waiting for the driver (invented id and text).
        const std::string peer = "Nexus message from ivy (id nx-1-00000000000000000000000000000abc)\nSubject: hello\n\nping";
        if (!d.submit_prompt(sid, peer, nullptr, true, w.clock().now_ms()).is_ok()) return false;
        if (d.session(sid)->queue.empty()) return false;
        const auto before = w.writes();
        restart_in(w, sid, in, a);
        const std::string person = "resume at the bench";
        std::uint64_t resumed = 0;
        if (!d.submit_prompt(sid, person, &resumed, false, w.clock().now_ms()).is_ok() || !resumed) return false;
        w.settle();
        const auto boundary = w.writes();
        w.done(resumed);
        w.settle();
        if (const auto* session = d.session(sid); session && session->open_turn != 0) {
            w.done(session->open_turn);
            w.settle();
        }
        std::vector<std::string> prompts;
        for (auto i = before; i < w.writes(); ++i) {
            std::string prompt;
            if (!is_delivery(w.written()[i], &prompt)) continue;
            if (i < boundary && !prompts.empty()) return false;
            if (i >= boundary && prompts.empty()) return false;
            prompts.push_back(prompt);
        }
        a.person_then_peer = prompts.size() == 2 && prompts[0].find(person) != std::string::npos &&
                             prompts[0].find(peer) == std::string::npos && prompts[1].find(peer) != std::string::npos;
        return true;
    };
    s["two_sessions"] = [](World& w, const std::string& in, Actual& a) {
        if (!w.add_ai("wren") || !w.add_ai("ivy")) return false;
        const std::string w1 = w.open("wren", true);
        const std::string w2 = w.open("wren", true, "second");
        const std::string i1 = w.open("ivy", true);
        if (w1.empty() || w2.empty() || i1.empty()) return false;
        w.settle();
        const std::int64_t ivy_pid = w.pid(i1);
        restart_in(w, w1, in, a);
        a.other_ai_spawn_delta = w.pid(i1) == ivy_pid ? 0 : 1;
        return true;
    };
    s["sign_in_held"] = [](World& w, const std::string& in, Actual& a) {
        if (!w.add_ai("wren")) return false;
        const std::string sid = w.open("wren", true);
        auto& d = w.eng().drivers();
        if (sid.empty() || !d.submit_prompt(sid, "initial", nullptr, false, w.clock().now_ms()).is_ok()) return false;
        proto::Error nc;
        nc.cause = "Not signed in";
        nc.fix = "Sign in";
        nc.turn = d.session(sid)->open_turn;
        nc.code = proto::ErrorCode::NoCredential;
        w.say(proto::encode_driver_message(nc));
        w.settle();
        if (!d.session(sid)->sign_in_held) return false;
        restart_in(w, sid, in, a);
        return true;
    };
    s["idle_children"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = idle_wren(w);
        if (sid.empty()) return false;
        proto::ChildAgents kids;
        kids.count = 1;
        kids.labels = {"bench"};
        w.say(proto::encode_driver_message(kids));
        w.settle();
        restart_in(w, sid, in, a);
        if (a.spawn_delta != 1 || a.send_after || !a.stop_written ||
            w.eng().drivers().session(sid)->child_count != 0) return false;
        // The person's next prompt, to the fresh driver: what the AI is told comes ahead of it.
        const std::size_t from = w.writes();
        if (!w.eng().drivers().submit_prompt(sid, "next", nullptr, false, w.clock().now_ms()).is_ok()) return false;
        w.settle();
        for (std::size_t i = from; i < w.written().size() && a.next_send.empty(); ++i)
            (void)is_send(w.written()[i], &a.next_send);
        return true;
    };
    s["peer_waiting_bus"] = [](World& w, const std::string& in, Actual& a) {
        if (!w.add_ai("wren") || !w.add_ai("ivy")) return false;
        const std::string sid = w.open("wren", true);
        if (sid.empty() || w.open("ivy", true).empty()) return false;
        // Hold the mail off duty until after the restart, so the stop is not what keeps it.
        if (!w.eng().drivers().submit_prompt(sid, "long work", nullptr, false, w.clock().now_ms()).is_ok()) return false;
        w.settle();
        if (!w.eng().bus().set_duty("wren", bus::Duty::Off).ok) return false;
        a.sent_at = bus::utc_time(w.clock().now_ms());
        const std::string sent = w.eng().handle_rpc(
            "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"please look at the bench log"})");
        dr::JsonValue doc;
        if (!dr::parse_json(sent, doc).is_ok() || !doc.get_str("message_id")) return false;
        a.message_id = *doc.get_str("message_id");
        w.settle();
        restart_in(w, sid, in, a);
        if (!w.eng().bus().set_duty("wren", bus::Duty::On).ok) return false;
        // Deliver at the clock that sent the mail, then move an hour with no second send.
        w.settle();
        auto receipt = [&]() -> std::string {
            const auto status = w.eng().handle_rpc("ivy", R"({"op":"bus.status","message_id":")" + a.message_id + R"("})" );
            dr::JsonValue got;
            if (!dr::parse_json(status, got).is_ok()) return {};
            return got.get_str("delivery").value_or("");
        };
        a.delivery = receipt();
        const auto start = w.writes();
        w.clock().advance(3'600'000);
        w.settle();
        for (auto i = start; i < w.writes(); ++i) a.send_after |= is_delivery(w.written()[i]);
        a.delivery_later = receipt();
        int n = 0;
        for (const auto& line : w.written()) {
            std::string prompt;
            if (is_delivery(line, &prompt) && prompt.find("please look at the bench log") != std::string::npos) ++n;
        }
        a.peer_sent_once = n == 1;
        a.friend_notes = w.eng().bus().take_ready_friend_notes("ivy");
        std::fprintf(stderr, "peer-mail-held-delivery sends=%d delivery=%s\n", n, a.delivery.c_str());
        return true;
    };
    s["peer_held_in_hub"] = [](World& w, const std::string& in, Actual& a) {
        if (!w.add_ai("wren") || !w.add_ai("ivy")) return false;
        const std::string sid = w.open("wren", true);
        if (sid.empty() || w.open("ivy", true).empty()) return false;
        auto& d = w.eng().drivers();
        if (!d.submit_prompt(sid, "long work", nullptr, false, w.clock().now_ms()).is_ok()) return false;
        w.settle();
        const std::string queued = "queued-held-mail-body-ALPHA";
        if (!d.submit_prompt(sid, queued, nullptr, true, w.clock().now_ms()).is_ok()) return false;
        if (!d.session(sid) || d.session(sid)->queue.size() != 1) return false;
        Actual stopped;
        restart_in(w, sid, "/stop", stopped);
        if (!w.eng().bus().stopped("wren")) return false;
        if (!d.session(sid) || !d.session(sid)->stopped_by_person || d.session(sid)->queue.size() != 1) return false;
        const std::string bus_body = "bus-held-mail-body-BETA";
        const std::string sent = w.eng().handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"hello","body":")") + bus_body + R"("})" );
        dr::JsonValue doc;
        if (!dr::parse_json(sent, doc).is_ok() || !doc.get_str("message_id")) return false;
        w.settle();
        if (!d.session(sid) || d.session(sid)->queue.size() != 1) return false;
        const auto from = w.writes();
        restart_in(w, sid, in, a);
        for (int step = 0; step < 2; ++step) {
            const auto* session = d.session(sid);
            if (!session || session->open_turn == 0) break;
            w.done(session->open_turn);
            w.settle();
        }
        int queued_n = 0;
        int bus_n = 0;
        for (auto i = from; i < w.writes(); ++i) {
            const std::string& line = w.written()[i];
            if (line.find(queued) != std::string::npos) ++queued_n;
            if (line.find(bus_body) != std::string::npos) ++bus_n;
        }
        a.peer_sent_once = queued_n == 1 && bus_n == 1;
        a.friend_notes = w.eng().bus().take_ready_friend_notes("ivy");
        std::fprintf(stderr, "friend-note-person queued=%d bus=%d\n", queued_n, bus_n);
        return true;
    };
    s["peer_written_into_stopped_turn"] = [](World& w, const std::string& in, Actual& a) {
        if (!w.add_ai("wren") || !w.add_ai("ivy")) return false;
        const std::string sid = w.open("wren", true);
        if (sid.empty() || w.open("ivy", true).empty()) return false;
        if (!w.eng().drivers().submit_prompt(sid, "long work", nullptr, false, w.clock().now_ms()).is_ok()) return false;
        w.settle();
        a.sent_at = bus::utc_time(w.clock().now_ms());
        const std::string sent = w.eng().handle_rpc(
            "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"written while the turn is open"})");
        dr::JsonValue doc;
        if (!dr::parse_json(sent, doc).is_ok() || !doc.get_str("message_id")) return false;
        a.message_id = *doc.get_str("message_id");
        w.settle();
        const std::uint64_t turn = w.eng().drivers().session(sid)->open_turn;
        if (turn == 0) return false;
        restart_in(w, sid, in, a);
        a.friend_notes = w.eng().bus().take_ready_friend_notes("ivy");
        return true;
    };
    s["stopped_peer_queued"] = [](World& w, const std::string& in, Actual& a) {
        (void)in;
        if (!w.add_ai("wren") || !w.add_ai("ivy")) return false;
        const std::string sid = w.open("wren", true);
        if (sid.empty() || w.open("ivy", true).empty()) return false;
        w.settle();
        if (!w.eng().bus().stop_by_person("wren").ok) return false;
        if (!w.eng().drivers().blank_slate(sid).is_ok()) return false;
        a.sent_at = bus::utc_time(w.clock().now_ms());
        const std::string sent = w.eng().handle_rpc(
            "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"while wren is stopped"})");
        dr::JsonValue doc;
        if (!dr::parse_json(sent, doc).is_ok() || !doc.get_str("message_id")) return false;
        a.message_id = *doc.get_str("message_id");
        w.settle();
        const auto status = w.eng().handle_rpc("ivy", R"({"op":"bus.status","message_id":")" + a.message_id + R"("})");
        dr::JsonValue st;
        if (!dr::parse_json(status, st).is_ok()) return false;
        a.delivery = st.get_str("delivery").value_or("");
        a.status_ok = true;
        a.stopped_after = w.eng().bus().stopped("wren");
        return !a.delivery.empty();
    };
    s["person_stopped"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = idle_wren(w);
        if (sid.empty()) return false;
        if (!w.eng().bus().stop_by_person("wren").ok) return false;
        if (!w.eng().drivers().blank_slate(sid).is_ok()) return false;
        restart_in(w, sid, in, a);
        a.stopped_after = w.eng().bus().stopped("wren");
        return true;
    };
    s["working_deadline"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = working_wren(w);
        if (sid.empty()) return false;
        const auto now = w.clock().now_ms();
        restart_in(w, sid, in, a);
        if (w.clock().now_ms() != now) return false;
        bool immediate = false;
        bool exited = false;
        for (const auto& line : a.transcript) {
            if (line.find("was ended with its child agents before the turn's end") != std::string::npos)
                immediate = true;
            if (line.find("exited") != std::string::npos) exited = true;
        }
        return immediate && !exited;
    };
    s["working_exit"] = [](World& w, const std::string& in, Actual& a) {
        const std::string sid = working_wren(w);
        if (sid.empty()) return false;
        const auto* before = w.eng().drivers().session(sid);
        if (!before || before->open_turn == 0 || !before->driver_alive) return false;
        w.host().exit_all(1);
        if (!w.eng().drivers().session(sid)->driver_alive) return false;
        restart_in(w, sid, in, a);
        bool exit_cut = false;
        bool immediate = false;
        for (const auto& line : a.transcript) {
            if (line.find("exited before the turn's end") != std::string::npos) exit_cut = true;
            if (line.find("was ended with its child agents") != std::string::npos) immediate = true;
        }
        return exit_cut && !immediate;
    };
    return s;
}

std::string subst(std::string text, const Actual& a) {
    for (std::size_t at = text.find("{id}"); at != std::string::npos; at = text.find("{id}", at + a.message_id.size()))
        text.replace(at, 4, a.message_id);
    const auto sent = text.find("{sent}");
    if (sent != std::string::npos) text.replace(sent, 6, a.sent_at);
    return text;
}

bool any_contains(const std::vector<std::string>& lines, const std::string& needle) {
    for (const auto& l : lines)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

// Compares one case's expectations with what was observed; each mismatch is printed. Returns the mismatches.
int compare(const std::string& id, const dr::JsonValue& expect, const Actual& a) {
    int bad = 0;
    auto fail = [&](const std::string& what, const std::string& want, const std::string& got) {
        ++bad;
        std::fprintf(stderr, "  %s: %s\n    want: %s\n    got:  %s\n", id.c_str(), what.c_str(), want.c_str(), got.c_str());
    };
    const auto* obj = expect.as_object();
    SETUP(obj != nullptr, id + ": the fixture's expect is not an object");
    for (const auto& [key, v] : *obj) {
        const std::string* str = v.as_string();
        const std::string want = str ? subst(*str, a) : v.dump();
        if (key == "status_ok") {
            if (a.status_ok != v.as_bool().value_or(false)) fail(key, want, a.status_ok ? "true" : "false");
        } else if (key == "answer") {
            if (a.answer != want) fail(key, want, a.answer);
        } else if (key == "answer_prefix") {
            if (a.answer.rfind(want, 0) != 0) fail(key, want, a.answer);
        } else if (key == "answer_not_contains") {
            if (a.answer.find(want) != std::string::npos) fail(key, want, a.answer);
        } else if (key == "spawn_delta") {
            if (std::to_string(a.spawn_delta) != want) fail(key, want, std::to_string(a.spawn_delta));
        } else if (key == "other_ai_spawn_delta") {
            if (std::to_string(a.other_ai_spawn_delta) != want) fail(key, want, std::to_string(a.other_ai_spawn_delta));
        } else if (key == "queue_after") {
            if (std::to_string(a.queue_after) != want) fail(key, want, std::to_string(a.queue_after));
        } else if (key == "open_turn_after") {
            if (std::to_string(a.open_turn_after) != want) fail(key, want, std::to_string(a.open_turn_after));
        } else if (key == "sign_in_held_after") {
            if (a.sign_in_held_after != v.as_bool().value_or(true)) fail(key, want, a.sign_in_held_after ? "true" : "false");
        } else if (key == "stop_written") {
            if (a.stop_written != v.as_bool().value_or(false)) fail(key, want, a.stop_written ? "true" : "false");
        } else if (key == "no_send_after") {
            if (a.send_after == v.as_bool().value_or(true)) fail(key, want, a.send_after ? "a prompt was sent" : "none sent");
        } else if (key == "transcript_contains" || key == "transcript_prefix_contains" || key == "transcript_contains_suffix") {
            if (!any_contains(a.transcript, want)) fail(key, want, "(not in the session's transcript)");
        } else if (key == "transcript_not_contains") {
            if (any_contains(a.transcript, want)) fail(key, "(absent) " + want, "(present)");
        } else if (key == "next_send_prefix") {
            if (a.next_send.rfind(want, 0) != 0) fail(key, want, a.next_send.empty() ? "(no prompt sent)" : a.next_send);
        } else if (key == "next_send_contains") {
            if (a.next_send.find(want) == std::string::npos) fail(key, want, a.next_send.empty() ? "(no prompt sent)" : a.next_send);
        } else if (key == "person_then_peer") {
            if (a.person_then_peer != v.as_bool().value_or(false))
                fail(key, want, a.person_then_peer ? "true" : "false");
        } else if (key == "delivery_later") {
            if (a.delivery_later != want) fail(key, want, a.delivery_later);
        } else if (key == "friend_note_not_contains") {
            if (any_contains(a.friend_notes, want)) fail(key, "(absent) " + want, "(present)");
        } else if (key == "delivery") {
            if (a.delivery != want) fail(key, want, a.delivery);
        } else if (key == "friend_note_contains") {
            if (!any_contains(a.friend_notes, want)) fail(key, want, a.friend_notes.empty() ? "(no notes)" : a.friend_notes[0]);
        } else if (key == "answer_suffix") {
            if (a.answer.size() < want.size() || a.answer.compare(a.answer.size() - want.size(), want.size(), want) != 0)
                fail(key, want, a.answer);
        } else if (key == "stopped_after") {
            if (a.stopped_after != v.as_bool().value_or(false))
                fail(key, want, a.stopped_after ? "true" : "false");
        } else if (key == "peer_sent_once") {
            if (a.peer_sent_once != v.as_bool().value_or(false))
                fail(key, want, a.peer_sent_once ? "true" : "false");
        } else if (key == "delivery_prefix") {
            if (a.delivery.rfind(want, 0) != 0) fail(key, want, a.delivery);
        } else if (key == "delivery_later_prefix") {
            if (a.delivery_later.rfind(want, 0) != 0) fail(key, want, a.delivery_later);
        } else if (key == "exit") {
            if (std::to_string(a.exit_code) != want) fail(key, want, std::to_string(a.exit_code));
        } else {
            SETUP(false, id + ": fixture key " + key + " unknown to this test (add it here)");
        }
    }
    return bad;
}


}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_restart");
    const std::filesystem::path path = argc > 1 ? argv[1] : NEXUS_V1_PARITY_RESTART_FIXTURE;
    std::ifstream in(path);
    SETUP(static_cast<bool>(in), "v1_parity_restart: cannot read the fixture " + path.string());
    namespace br = nexus::app::broker;
    br::JsonValue cases = br::JsonValue::make_array();
    int lineno = 0;
    for (std::string line; std::getline(in, line);) {
        ++lineno;
        if (line.empty()) continue;
        br::JsonValue row;
        std::string err;
        SETUP(br::parse_json(line, row, err, true),
              "v1_parity_restart: " + path.string() + ":" + std::to_string(lineno) + " is not JSON: " + err);
        cases.array_val.push_back(std::move(row));
    }
    std::string ov_err;
    int differ = 0;
    SETUP(nexus::v1_parity::apply_case_overrides(cases, path.parent_path() / "overrides.json", "v1_parity_restart",
                                                 ov_err, differ),
          ov_err);
    const auto table = scenarios();
    int listed = 0;
    for (const br::JsonValue& row : cases.array_val) {
        dr::JsonValue c;
        SETUP(dr::parse_json(br::dump_json(row), c).is_ok(), "v1_parity_restart: a case did not reparse");
        const std::string id = c.get_str("id").value_or("?");
        const dr::JsonValue* expect = c.get("expect");
        if (!c.get_bool("driven").value_or(false)) {
            ++listed;
            std::printf("LISTED %s (not driven)\n", id.c_str());
            continue;
        }
        const std::string setup = c.get_str("setup").value_or("");
        const auto it = table.find(setup);
        SETUP(it != table.end(), id + ": no scenario " + setup + " in this test");
        SETUP(expect != nullptr, id + ": the fixture has no expect");
        v1p::Case cc(id);
        World w(id);
        SETUP(w.ok(), id + ": engine opens");
        Actual a;
        // The scenario's own steps past the rig (a prompt accepted, a turn open) are v1 behaviour: one counted check
        // per case, as before.
        if (!it->second(w, c.get_str("input").value_or("/restart"), a)) {
            CHECK_V1(false, "its setup " + setup + " could not be built on v2");
            continue;
        }
        const int bad = compare(id, *expect, a);
        if (CHECK_V1(bad == 0, std::to_string(bad) + (bad == 1 ? " mismatch" : " mismatches")))
            std::printf("PASS   %s\n", id.c_str());
    }
    std::printf("v1_parity_restart: %d by a named difference, %d listed (fixture only)\n", differ, listed);
    return v1p::finish();
}
