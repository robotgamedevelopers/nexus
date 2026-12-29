// Seeded trace walk of mail and the server's end: the real BusEngine, EngineBusWakeSink and DriverSessionManager over one
// in-memory store that outlives them, with a fake driver process. Each step is a message from another AI, the turn's
// end, the person's /stop or prompt, or the server ending (what was not synced is lost) and the next one starting, now
// and then with one more that ends between the bus's commit and the driver's. After each step the ticks run until
// nothing more is given. The trace records each bus message's stage, actual driver writes, and the resend notice
// on the last write. TLC checks both cold replay and the queued first delivery of a saved unwritten steer.
// Orderly shutdown's durable session queue is exercised by the server's ordered-stop tests.
//
// Usage: app_engine_cut_mail_walk SEED STEPS OUT.tla [--faulty-KIND]
//   KIND: dropped, forgetssteers, twoplaces (DriverFaultToggles), order, stale (altered observations).
//   Seeds 8101..8107 with STEPS=1 emit AppCutMailMixedData for the split and recovery checks.
//   --held-replay checks that fresh mail retries a replay after three failed starts.
//   --order runs just the two cross-queue order checks.
//   An odd seed walks Antigravity, which is written no steer while it answers, so that the session holds it; an even one
//   the Mock harness, which is written it at once.
//   --faulty-heldorder inverts two parked bodies in the decoded observation (seed 3323).
#include "app/bus/bus.h"
#include "app/drivers/json.h"
#include "app/drivers/child_process.h"
#include "app/drivers/sessions.h"
#include "app/drivers/tests/muse_answers.h"
#include "app/engine/bus_wake_sink.h"
#include "app/engine/engine.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
namespace proto = drivers::proto;

constexpr std::size_t kMsgs = 12;
constexpr const char* kDir = "/cut-mail-walk";

struct WalkHost : drivers::MockProcessHost {
    using drivers::MockProcessHost::MockProcessHost;
    bool fail_spawn = false;
    unsigned failures = 0;
    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        if (fail_spawn) {
            ++failures;
            return drivers::Status::failed("cut mail fixture: failed spawn");
        }
        return drivers::MockProcessHost::spawn(spec, fds, out);
    }
};

struct MixedObservation {
    bus::WakeDeliveryRequest request;
    bus::WakeDeliveryOutcome outcome;
    std::size_t before, after;
};

// Fail just the first singleton's session commit. Its bus take is already durable.
struct WalkSink final : engine::EngineBusWakeSink {
    using engine::EngineBusWakeSink::EngineBusWakeSink;
    std::vector<MixedObservation>* observations = nullptr;
    const std::vector<std::string>* prompts = nullptr;
    store::MemFs* fail_stage = nullptr;
    std::uint64_t failed_attempt = 0;
    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        if (fail_stage && req.replay_order && req.message_ids.size() == 1) {
            failed_attempt = req.expected_attempt;
            fail_stage->fail_next_write();
            fail_stage = nullptr;
        }
        const auto before = prompts->size();
        auto result = engine::EngineBusWakeSink::deliver(req);
        if (observations) observations->push_back({req, result, before, prompts->size()});
        return result;
    }
};

struct World {
    store::MemFs fs;
    std::vector<std::string> prompts;  // what the driver was written: every turn's prompt and steer
    bool trace_mixed = false;
    std::vector<std::size_t> wire_sizes;
    std::vector<std::vector<unsigned>> muse_inputs;
    struct MockWrite {
        bool steer;
        std::uint64_t turn;
        std::uint64_t active;
    };
    // Sample during the synchronous write callback, before polling can complete or replace the turn.
    std::uint64_t active_turn() const {
        const auto* s = mgr ? mgr->session(sid) : nullptr;
        return s ? s->open_turn : 0;
    }
    std::vector<MockWrite> mock_writes;
    std::string parked;
    std::vector<MixedObservation> observations;
    std::string checkpoint;
    std::function<std::vector<std::string>(std::string_view)> extra;
    bool antigravity = false;
    std::string prompt_id;             // the call Antigravity's open turn answers
    WalkHost host{[this](std::string_view line) {
        if (extra) return extra(line);
        drivers::JsonValue call;
        if (antigravity && drivers::parse_json(std::string(line), call).is_ok() && call.get("id") != nullptr) {
            const std::string method = call.get_str("method").value_or("");
            if (method == "session/new" || method == "session/load") {
                return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + call.get("id")->dump() +
                                                R"(,"result":{"sessionId":"walk"}})"};
            }
            if (method == "session/prompt") {
                prompt_id = call.get("id")->dump();
                prompts.emplace_back(line);
            }
            return std::vector<std::string>{};
        }
        proto::ServerMessage m;
        if (proto::decode_server_message(line, m).is_ok()) {
            if (const auto* send = std::get_if<proto::Send>(&m)) {
                prompts.push_back(send->prompt);
                if (trace_mixed) {
                    mock_writes.push_back({false, send->turn, active_turn()});
                    wire_sizes.push_back(line.size());
                }
            }
            if (const auto* steer = std::get_if<proto::Steer>(&m)) {
                prompts.push_back(steer->text);
                if (trace_mixed) {
                    mock_writes.push_back({true, steer->turn, active_turn()});
                    wire_sizes.push_back(line.size());
                }
            }
        }
        return std::vector<std::string>{};
    }};
    drivers::DriverFaultToggles faults;
    bus::ManualClock clock{1'796'000'000'000ull};
    bus::BuiltinSecretScanner scanner;
    std::unique_ptr<store::Store> st;
    std::unique_ptr<drivers::DriverSessionManager> mgr;
    std::unique_ptr<engine::A2StoreBusBackend> backend;
    std::unique_ptr<WalkSink> sink;
    std::unique_ptr<bus::BusEngine> bus;
    std::uint64_t from = 0, to = 0;
    std::string sid;
    bool startup_replay_offered = false;

    ~World() { drop(); }
    void drop() {
        bus.reset();
        sink.reset();
        backend.reset();
        mgr.reset();
        st.reset();
    }
    bool open() {
        if (!store::Store::open(fs, kDir, store::OpenOptions{}, st).is_ok()) return false;
        startup_replay_offered = false;
        backend = std::make_unique<engine::A2StoreBusBackend>(*st);
        const auto replays_opener = engine::opening_replay_probe(*st, clock);
        if (!drivers::DriverSessionManager::open(*st, host, "srv-cut-mail", "/nx/home", mgr, faults,
                                                  clock.now_ms(), replays_opener).is_ok()) return false;
        mgr->set_wall_wrapper([](const drivers::SessionConfig&, const drivers::HarnessLaunchOptions&,
                                 std::vector<std::string>& argv, std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return drivers::Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
        sink = std::make_unique<WalkSink>(*mgr, clock);
        sink->prompts = &prompts;
        if (trace_mixed) sink->observations = &observations;
        bus::BusOptions opts;
        opts.auto_dispatch = true;
        bus = std::make_unique<bus::BusEngine>(*backend, clock, scanner, *sink, opts);
        return true;
    }
    bool first_open() {
        if (!fs.make_dir(kDir).is_ok() || !open()) return false;
        if (!bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a6").ok) return false;
        if (!bus->add_ai("quill").ok || !bus->add_ai("wren").ok) return false;
        if (!bus->open_session("quill", from).ok || !bus->open_session("wren", to, "main", "local", true).ok) return false;
        sid = std::to_string(to);
        drivers::SessionConfig cfg;
        cfg.session_id = sid;
        cfg.ai_name = "wren";
        cfg.harness = antigravity ? drivers::Harness::Antigravity : drivers::Harness::Mock;
        cfg.include_project_tools = false;
        const auto home = std::filesystem::current_path() / "cut-mail-home";  // the harness writes its room there
        std::error_code ec;
        std::filesystem::create_directories(home, ec);
        cfg.account_home = home.string();
        cfg.binary = "/bin/mock";
        return mgr->create_or_update_session(cfg).is_ok();
    }
    // half: the first recovery is cut after exact bus replay and before the driver acknowledges it.
    bool restart(bool half) {
        for (int life = half ? 0 : 1; life < 2; ++life) {
            st->abandon_lock_for_test();
            drop();
            fs.clean_reboot();
            clock.advance(1000);
            if (!open()) return false;
            // Replay exact attempts before the generic pass can lose their TakenPending provenance.
            const auto unwritten = mgr->unwritten_cut_gives(sid);
            const auto maybe_read = mgr->cut_gives(sid);
            if (std::find_first_of(unwritten.begin(), unwritten.end(), maybe_read.begin(), maybe_read.end()) !=
                unwritten.end()) {
                std::fprintf(stderr, "cut_mail_walk: an attempt is both unwritten and possibly read\n");
                return false;
            }
            if (unwritten.empty() && maybe_read.empty()) continue;
            if (!bus->give_cut_turn_again(unwritten, maybe_read).ok) return false;
            if (life == 0) continue;  // crash after the committed replay, before acknowledgement
            if (!mgr->session(sid)->driver_alive && !bus->on_driver_exit(to).ok) return false;
            if (!mgr->cut_gives_requeued(sid).is_ok()) return false;
        }
        // As in the engine, reconcile other interrupted deliveries after acknowledging exact replay.
        return bus->simulate_restart_recovery().ok;
    }
    void offer_startup_replay() {
        if (startup_replay_offered) return;
        startup_replay_offered = true;
        (void)bus->dispatch_cut_replays();
    }
    // As UnifiedServerEngine::tick_bus.
    void settle() {
        offer_startup_replay();
        for (int n = 0; n < 8; ++n) {
            clock.advance(10);
            (void)mgr->poll_session(sid, 0, clock.now_ms());
            const auto* s = mgr->session(sid);
            bus::DriverSessionState d;
            d.driver_running = s->driver_alive && !s->driver_down;
            d.turn_open = s->open_turn != 0;
            d.not_ready = mgr->driver_not_ready(sid);
            d.is_human_turn = d.turn_open && !s->open_turn_is_peer && !s->open_turn_is_wake;
            bus->on_driver_poll(to, d);
            if (!d.driver_running) (void)bus->on_driver_exit(to);
            (void)bus->tick();
            (void)bus->dispatch_all();
        }
    }
};

// Cold crash after a peer opener and a later person prompt, or ordered stop with
// one written steer and one held. Observe the bytes accepted by the driver across
// prompt boundaries, including repeated bodies in one line.
std::vector<std::size_t> order_case(bool held) {
    World w;
    w.antigravity = held;
    if (!w.first_open()) return {};
    w.settle();
    const std::string a = "ORDER-PEER-A";
    const std::string later = held ? "ORDER-PEER-B" : "ORDER-PERSON-P";
    const auto send = [&](const std::string& body) {
        bus::SendRequest req;
        req.from_session = w.from;
        req.to = "wren";
        req.subject = "order";
        req.body = body;
        if (!w.bus->send(req).status.ok) return false;
        w.settle();
        return true;
    };
    if (held) {
        if (!w.mgr->submit_prompt(w.sid, "start a turn", nullptr, false, w.clock.now_ms()).is_ok()) return {};
        w.settle();
        w.host.enqueue_stdout_all(
            R"({"method":"session/update","params":{"sessionId":"walk","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"working"}}}})");
        w.settle();
        w.clock.advance(1000);
        w.settle();
    }
    if (!send(a)) return {};
    const auto* s = w.mgr->session(w.sid);
    if (!s || !s->open_turn || s->open_turn_is_peer == held) return {};
    if (held) {
        if (!w.mgr->begin_mcp_wait(w.sid, "fixture-wait").is_ok() || !send(later)) return {};
        s = w.mgr->session(w.sid);
        if (!s || s->pending_steers.size() != 1 || s->pending_steers.front().text.find(later) == std::string::npos)
            return {};
        w.mgr->end_drivers([&] { return w.clock.now_ms(); },
                            [&](int ms) { w.clock.advance(static_cast<std::uint64_t>(ms)); });
    } else if (!w.mgr->submit_prompt(w.sid, later, nullptr, false, w.clock.now_ms()).is_ok()) {
        return {};
    }
    const auto observe = [&](std::size_t from) {
        std::vector<std::size_t> writes;
        for (std::size_t i = from; i < w.prompts.size(); ++i) {
            const auto& p = w.prompts[i];
            for (std::size_t pos = 0; pos < p.size();) {
                const auto first = p.find(a, pos);
                const auto second = p.find(later, pos);
                const auto wake = p.find("The session was interrupted. Please continue", pos);
                const auto next = std::min({first, second, wake});
                if (next == std::string::npos) break;
                writes.push_back(next == wake ? 0 : next == first ? 1 : 2);
                pos = next + 1;
            }
        }
        return writes;
    };
    const auto from = w.prompts.size();
    if (observe(0) != std::vector<std::size_t>{1} || !w.restart(false)) return {};
    s = w.mgr->session(w.sid);
    if (!s || std::none_of(s->queue.begin(), s->queue.end(), [&](const auto& q) {
            return q.text.find(later) != std::string::npos;
        })) return {};
    for (int i = 0; i < 12; ++i) {
        w.clock.advance(1000);
        w.settle();
        s = w.mgr->session(w.sid);
        if (!s) return {};
        if (s->open_turn == 0) continue;
        proto::Done done;
        done.turn = s->open_turn;
        done.outcome = proto::Outcome::Ok;
        if (held && w.prompt_id.empty()) return {};
        w.host.enqueue_stdout_all(held ? R"({"jsonrpc":"2.0","id":)" + w.prompt_id +
                                            R"(,"result":{"stopReason":"end_turn"}})"
                                      : proto::encode_driver_message(done));
        w.settle();
    }
    return observe(from);
}


// Fresh ordinary mail has rank zero. Legal individual messages can exceed the native cap when joined.
int large_ordinary_mail_case() {
    World w;
    w.antigravity = true;
    const auto fail = [](const char* why) {
        std::fprintf(stderr, "large ordinary mail: %s\n", why);
        return 1;
    };
    if (!w.first_open() || !w.bus->set_duty("wren", bus::Duty::Off).ok ||
        !w.mgr->submit_prompt(w.sid, "start the idle recipient", nullptr, false, w.clock.now_ms()).is_ok())
        return fail("cannot start the recipient");
    w.settle();
    const auto finish_turn = [&] {
        w.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + w.prompt_id +
                                  R"(,"result":{"stopReason":"end_turn"}})");
        w.settle();
    };
    if (w.prompts.size() != 1 || w.prompt_id.empty()) return fail("recipient did not boot");
    finish_turn();
    const auto* idle = w.mgr->session(w.sid);
    if (!idle || !idle->driver_alive || idle->open_turn != 0 || w.mgr->driver_not_ready(w.sid))
        return fail("recipient is not ready and idle");

    constexpr std::size_t count = 18;
    const auto marker = [](std::size_t i) { return "MAIL-OVERFLOW-" + std::to_string(i) + "-END"; };
    std::vector<std::string> ids;
    for (std::size_t i = 0; i < count; ++i) {
        bus::SendRequest req;
        req.from_session = w.from;
        req.to = "wren";
        req.subject = "ordinary";
        req.body = marker(i) + std::string(960u * 1024u, 'x');
        const auto receipt = w.bus->send(req);
        if (!receipt.status.ok || receipt.message_id.empty()) return fail("individually valid mail was refused");
        ids.push_back(receipt.message_id);
    }
    if (w.prompts.size() != 1 || !w.bus->set_duty("wren", bus::Duty::Available).ok)
        return fail("mail did not wait for duty to resume");

    const auto disposition = w.bus->dispatch_session(w.to);
    if (!disposition.status.ok || w.prompts.size() == 1) {
        const auto stranded = w.bus->snapshot();
        const auto retained = std::count_if(stranded.messages.begin(), stranded.messages.end(), [&](const auto& msg) {
            return std::find(ids.begin(), ids.end(), msg.id) != ids.end() && msg.replay_order == 0 && msg.attempt == 0 &&
                   msg.stage == bus::MessageStage::Queued;
        });
        std::fprintf(stderr, "ordinary oversize: %zu attempted, %zu driver writes, %zu queued original IDs\n",
                     disposition.attempted_messages, w.prompts.size() - 1, static_cast<std::size_t>(retained));
        return fail("oversized ordinary batch did not deliver a fitting prefix");
    }
    for (std::size_t i = 0; i < count && w.mgr->session(w.sid)->open_turn != 0; ++i) finish_turn();

    std::vector<std::size_t> observed;
    for (std::size_t i = 1; i < w.prompts.size(); ++i) {
        const auto& prompt = w.prompts[i];
        if (prompt.size() > proto::kMaxWriteLineBytes) return fail("accepted an oversized ACP request");
        std::vector<std::pair<std::size_t, std::size_t>> positions;
        for (std::size_t j = 0; j < count; ++j) {
            const auto body = marker(j);
            for (auto at = prompt.find(body); at != std::string::npos; at = prompt.find(body, at + body.size()))
                positions.emplace_back(at, j);
        }
        std::sort(positions.begin(), positions.end());
        for (const auto& position : positions) observed.push_back(position.second);
    }
    if (observed.size() != count) return fail("lost or repeated a body");
    const auto final_state = w.bus->snapshot();
    for (std::size_t i = 0; i < count; ++i) {
        if (observed[i] != i) return fail("mail was delivered out of order");
        const auto msg = std::find_if(final_state.messages.begin(), final_state.messages.end(),
                                      [&](const auto& row) { return row.id == ids[i]; });
        if (msg == final_state.messages.end() || msg->stage != bus::MessageStage::Delivered || msg->replay_order != 0)
            return fail("the ordinary receipt was not delivered");
    }
    return 0;
}

// Both writes fit Mock separately. The cut gives them one replay rank, but
// their combined line cannot fit. Keep the later person's prompt behind both.
int large_replay_case(bool cut_timer) {
    World w;
    const auto fail = [](const char* why) {
        std::fprintf(stderr, "cut_mail_walk: %s\n", why);
        return 1;
    };
    if (!w.first_open()) return fail("cannot open large replay fixture");
    w.settle();
    const auto send = [&](const std::string& body) {
        bus::SendRequest req;
        req.from_session = w.from;
        req.to = "wren";
        req.subject = "large";
        req.body = body;
        const auto receipt = w.bus->send(req);
        w.settle();
        return receipt.status.ok ? receipt.message_id : std::string{};
    };
    constexpr auto timer = "TIMER-BEFORE-LARGE-STEERS";
    constexpr auto wake = "The session was interrupted. Please continue";
    if (cut_timer) {
        bus::ScheduleRequest request;
        request.from_session = w.to;
        request.to = "wren";
        request.subject = "self timer";
        request.body = timer;
        request.in = "5m";
        if (!w.bus->schedule(request).status.ok) return fail("cannot schedule timer opener");
        w.clock.advance(6 * 60 * 1000);
        w.settle();
        if (w.prompts.size() != 1 || w.prompts.front().find(timer) == std::string::npos ||
            !w.mgr->session(w.sid)->turn_gives.empty()) return fail("timer must open without a peer claim");
    }
    const std::size_t prefix = cut_timer ? 1 : 0;
    const auto a = "LARGE-OPENER " + std::string(600 * 1024, 'a');
    const auto b = "LARGE-STEER " + std::string(600 * 1024, 'b');
    const auto first = send(a);
    const auto turn = w.mgr->session(w.sid)->open_turn;
    const auto second = send(b);
    const auto* s = w.mgr->session(w.sid);
    if (first.empty() || second.empty() || first == second || !turn || s->open_turn != turn ||
        s->turn_gives.size() != 2 || w.prompts.size() != prefix + 2 ||
        w.prompts[prefix].find(a) == std::string::npos || w.prompts[prefix + 1].find(b) == std::string::npos)
        return fail("expected separate opener and steer in one turn");
    constexpr auto person = "PERSON-AFTER-LARGE-REPLAY";
    if (!w.mgr->submit_prompt(w.sid, person, nullptr, false, w.clock.now_ms()).is_ok() ||
        w.prompts.size() != prefix + 2 || !w.restart(true)) return fail("failed to cut large turn");
    std::uint64_t failed = 0;
    if (cut_timer) {
        w.sink->fail_stage = &w.fs;
        w.offer_startup_replay();
        failed = w.sink->failed_attempt;
        const auto& pending = w.mgr->session(w.sid)->queue;
        if (!failed || !w.st->failed() || w.prompts.size() != 3 || pending.size() != 2 ||
            !pending.front().is_wake || pending.back().text != person)
            return fail("failed singleton stage must leave only the wake and person");
        if (!w.restart(false)) return fail("cannot reopen after failed singleton stage");
    }
    w.offer_startup_replay();
    const auto& q = w.mgr->session(w.sid)->queue;
    if (w.prompts.size() != prefix + 2 || q.size() != prefix + 3 || (cut_timer && !q.front().is_wake) ||
        !q[prefix].give || !q[prefix + 1].give || q[prefix].give == q[prefix + 1].give ||
        q[prefix].give == failed || q[prefix + 1].give == failed ||
        !q[prefix].replay_order || q[prefix].replay_order != q[prefix + 1].replay_order ||
        q[prefix].text.find(a) == std::string::npos || q[prefix + 1].text.find(b) == std::string::npos ||
        q.back().text != person)
        return fail("expected two separate startup claims ahead of the person before any poll");
    w.settle();
    for (int i = 0; i < 4; ++i) {
        proto::Done done;
        done.turn = w.mgr->session(w.sid)->open_turn;
        if (!done.turn) break;
        done.outcome = proto::Outcome::Ok;
        w.host.enqueue_stdout_all(proto::encode_driver_message(done));
        w.settle();
    }
    const auto marked = [](const std::string& line, const std::string& id, const std::string& body) {
        const auto header = line.find("(id " + id + ")");
        const auto at = line.find(body);
        const auto notice = line.find("(From nexus: this message is given to you again");
        return header < at && at < notice && notice != std::string::npos;
    };
    const auto replay = 2 + 2 * prefix;
    if (w.prompts.size() != replay + 3 || !marked(w.prompts[replay], first, a) ||
        !marked(w.prompts[replay + 1], second, b) ||
        w.prompts[replay].find("nexus restarted or your driver started fresh while you were away.") == std::string::npos ||
        w.prompts.back().find(person) == std::string::npos)
        return fail("expected exactly two marked replays then the person");
    for (std::size_t i = prefix + 2; i < w.prompts.size(); ++i) {
        const auto& line = w.prompts[i];
        if (line.find(timer) != std::string::npos ||
            (line.find(wake) != std::string::npos) != (cut_timer && i == 3) ||
            (line.find("this message is given to you again") != std::string::npos) !=
                (i == replay || i == replay + 1))
            return fail("timer redelivery, misplaced wake or incorrect resend notice");
    }
    return 0;
}

// Startup hands A to the durable queue before the driver starts. Fresh B must
// lift the failed-start hold without steering past A or duplicating either message.
int held_replay_case(bool resume, bool unranked = false) {
    World w;
    const auto fail = [](const char* why) {
        std::fprintf(stderr, "cut_mail_walk: %s\n", why);
        return 1;
    };
    if (!w.first_open()) return fail("cannot open fixture");
    w.settle();
    const auto send = [&](const char* text) {
        bus::SendRequest req;
        req.from_session = w.from;
        req.to = "wren";
        req.subject = "retry";
        req.body = text;
        return w.bus->send(req).status.ok;
    };
    constexpr auto first = "HELD-REPLAY-A";
    constexpr auto fresh = "FRESH-RETRY-B";
    if (unranked) {
        // A stopped turn can leave an unwritten peer delivery in the driver's
        // queue with its original give, without any ranked bus replay.
        if (!w.mgr->submit_prompt(w.sid, "BEFORE-STOP", nullptr, false, w.clock.now_ms()).is_ok() ||
            !w.mgr->submit_bus_prompt(w.sid, first, drivers::BusGive{w.to, 42}).is_ok() ||
            !w.mgr->blank_slate(w.sid).is_ok() || w.prompts.size() != 1)
            return fail("could not park the unranked peer delivery");
    } else {
        if (!send(first)) return fail("opener refused");
        w.settle();
        if (w.prompts.size() != 1 || w.prompts.front().find(first) == std::string::npos)
            return fail("opener was not written once");
    }
    if (!w.restart(false)) return fail("cold restart failed");
    w.host.fail_spawn = true;
    constexpr auto person = "PERSON-LIFTS-STOP";
    if (resume) {
        // The engine stages the replay before processing window input on its first tick.
        w.offer_startup_replay();
        if (!w.bus->stop_by_person("wren").ok || !w.mgr->blank_slate(w.sid).is_ok())
            return fail("cannot stop staged replay");
        if (!w.mgr->submit_prompt(w.sid, person, nullptr, false, w.clock.now_ms()).is_ok() ||
            !w.bus->prompted_by_person("wren").ok) return fail("cannot release stop");
    }
    w.settle();
    const auto* held = w.mgr->session(w.sid);
    if (!held || !held->starts_held || held->failed_starts != 3 || held->queue.size() != (resume ? 2u : 1u) ||
        (resume && held->queue.front().text != person) ||
        (unranked ? (held->queue.back().replay_order != 0 || held->queue.back().give != 42)
                  : held->queue.back().replay_order == 0) ||
        held->queue.back().text.find(first) == std::string::npos ||
        w.prompts.size() != 1)
        return fail("expected replay A queued behind three failed starts");
    // Another fresh message buys one retry budget, even if the driver stays down.
    constexpr auto retry = "STILL-DOWN-RETRY";
    if (!send(retry)) return fail("retry mail refused");
    w.settle();
    if (w.host.failures != 6 || !w.mgr->session(w.sid)->starts_held || w.prompts.size() != 1)
        return fail("expected exactly three more failed starts for fresh input");
    w.host.fail_spawn = false;
    w.settle();
    if (!w.mgr->session(w.sid)->starts_held || w.mgr->session(w.sid)->failed_starts != 3 ||
        w.host.failures != 6 || w.prompts.size() != 1)
        return fail("held replay retried without fresh input");
    if (!send(fresh)) return fail("fresh mail refused");
    w.settle();
    if (w.mgr->session(w.sid)->starts_held || w.prompts.size() == 1)
        return fail("fresh mail did not restart the held replay");
    // B may steer A or open after A ends. Finish the person's turn first if present.
    for (int i = 0; i < 3; ++i) {
        proto::Done done;
        done.turn = w.mgr->session(w.sid)->open_turn;
        if (!done.turn) break;
        done.outcome = proto::Outcome::Ok;
        w.host.enqueue_stdout_all(proto::encode_driver_message(done));
        w.settle();
    }
    std::string writes;
    for (std::size_t i = 1; i < w.prompts.size(); ++i) writes += w.prompts[i] + "\n";
    const auto a = writes.find(first);
    if (resume && (writes.find(person) >= a || writes.find(person) != writes.rfind(person)))
        return fail("the prompt lifting stop must go once before the replay");
    const auto r = writes.find(retry);
    const auto b = writes.find(fresh);
    if (b == std::string::npos || a >= r || r >= b || writes.rfind(first) != a ||
        writes.rfind(retry) != r || writes.rfind(fresh) != b)
        return fail("expected replay before both fresh messages exactly once each");
    return 0;
}

int bus_owned_held_replay_case(bool split) {
    bool refuse = true;
    unsigned start_checks = 0;
    World w;
    const auto fail = [](const char* why) {
        std::fprintf(stderr, "cut_mail_walk: %s\n", why);
        return 1;
    };
    if (!w.first_open()) return fail("cannot open fixture");
    w.settle();
    const std::string mail = split ? "LARGE-REPLAY-A " + std::string(600 * 1024, 'a') : "BUS-OWNED-REPLAY-A";
    const std::string steer = split ? "LARGE-STEER " + std::string(600 * 1024, 'b') : "";
    constexpr auto person = "PERSON-RESUMES-REFUSED-START";
    constexpr auto fresh = "NEW-RETRY-B";
    const auto send = [&](const std::string& text) {
        bus::SendRequest req;
        req.from_session = w.from;
        req.to = "wren";
        req.subject = "retry";
        req.body = text;
        return w.bus->send(req);
    };
    const auto a = send(mail);
    if (!a.status.ok) return fail("opener refused");
    w.settle();
    const auto turn = w.mgr->session(w.sid)->open_turn;
    if (turn == 0 || w.prompts.size() != 1 || w.prompts.front().find(mail) == std::string::npos)
        return fail("opener was not written");
    std::string steer_id;
    if (split) {
        const auto receipt = send(steer);
        if (!receipt.status.ok) return fail("large steer refused");
        steer_id = receipt.message_id;
        w.settle();
        if (w.prompts.size() != 2 || w.prompts.back().find(steer) == std::string::npos ||
            w.mgr->session(w.sid)->turn_gives.size() != 2) return fail("expected two separate deliveries");
    }
    const auto written = w.prompts.size();
    if (!w.bus->stop_by_person("wren").ok || !w.mgr->blank_slate(w.sid).is_ok() ||
        w.mgr->session(w.sid)->open_turn != turn || !w.restart(false))
        return fail("cannot cut the turn before its stop is answered");
    w.settle();  // The startup offer cannot take A while /stop holds it.
    const auto stopped = w.bus->snapshot();
    const auto replay = std::find_if(stopped.messages.begin(), stopped.messages.end(), [&](const auto& m) {
        return m.id == a.message_id;
    });
    if (!w.bus->stopped("wren") || !w.mgr->session(w.sid)->queue.empty() ||
        replay == stopped.messages.end() || !replay->given_again || replay->replay_order == 0 || replay->attempt != 0)
        return fail("expected warned replay on the bus and no driver queue owner");

    w.mgr->set_start_refusal([&](const drivers::SessionConfig&) {
        ++start_checks;
        return refuse ? std::string("fixture refuses the start") : std::string();
    });
    if (!w.mgr->submit_prompt(w.sid, person, nullptr, false, w.clock.now_ms()).is_ok())
        return fail("could not accept the prompt that lifts stop");
    const auto before = start_checks;
    const auto spawns = w.host.spawned_specs().size();
    const auto& queue = w.mgr->session(w.sid)->queue;
    if (!w.mgr->start_is_refused(w.sid) || queue.size() != 1 || queue.front().text != person ||
        !queue.front().resumes_stopped_session || !w.bus->prompted_by_person("wren").ok)
        return fail("expected only the stop-lifting prompt to be queued after refusal");
    // Startup already ran while stopped. Only ordinary dispatch can stage these
    // claims now. Neither the oversized refusal nor the retry may start a driver.
    const auto first = w.bus->dispatch_session(w.to);
    if (!first.status.ok || first.delivered_messages != 1 || queue.size() != 2 ||
        queue[0].text != person || queue[1].text.find(mail) == std::string::npos)
        return fail("expected just the oldest replay behind the person");
    if (split) {
        const auto second = w.bus->dispatch_session(w.to);
        if (!second.status.ok || second.delivered_messages != 1 || queue.size() != 3 ||
            queue[2].text.find(steer) == std::string::npos || queue[2].give == queue[1].give ||
            queue[1].replay_order != queue[2].replay_order) return fail("missing distinct second replay");
    }
    const auto staged = w.bus->snapshot();
    const auto claimed = [&](const std::string& id, std::size_t i) {
        return std::any_of(staged.messages.begin(), staged.messages.end(), [&](const auto& m) {
            return m.id == id && m.stage == bus::MessageStage::Delivered && m.given_again &&
                   m.attempt != 0 && m.attempt == queue[i].give && queue[i].replay_order == replay->replay_order;
        });
    };
    if (!claimed(a.message_id, 1) || (split && !claimed(steer_id, 2)))
        return fail("queue and bus disagree about replay ownership");
    w.settle();
    if (before == 0 || start_checks != before || w.host.spawned_specs().size() != spawns ||
        w.prompts.size() != written || !w.mgr->start_is_refused(w.sid))
        return fail("staging spent a start during refusal");
    refuse = false;
    w.settle();
    if (start_checks != before || w.host.spawned_specs().size() != spawns ||
        w.prompts.size() != written || !w.mgr->start_is_refused(w.sid))
        return fail("old replay retried the refused start without fresh mail");
    const auto last = send(fresh);
    if (!last.status.ok) return fail("fresh mail refused");
    w.settle();
    if (w.host.spawned_specs().size() != spawns + 1 || w.mgr->start_is_refused(w.sid))
        return fail("fresh mail did not retry the refused start once");

    for (int i = 0; i < 4; ++i) {
        proto::Done done;
        done.turn = w.mgr->session(w.sid)->open_turn;
        if (!done.turn) break;
        done.outcome = proto::Outcome::Ok;
        w.host.enqueue_stdout_all(proto::encode_driver_message(done));
        w.settle();
    }
    if (w.prompts.size() != written * 2 + 2 || w.host.spawned_specs().size() != spawns + 1)
        return fail("unexpected extra start, wake or write");
    const auto marked = [&](std::size_t i, const std::string& id, const std::string& body) {
        const auto& line = w.prompts[i];
        const auto header = line.find("(id " + id + ")");
        const auto at = line.find(body);
        const auto notice = line.find("this message is given to you again");
        return header < at && at < notice && notice != std::string::npos && at == line.rfind(body);
    };
    if (w.prompts[written].find(person) == std::string::npos ||
        !marked(written + 1, a.message_id, mail) || (split && !marked(written + 2, steer_id, steer)) ||
        w.prompts.back().find("(id " + last.message_id + ")") == std::string::npos ||
        w.prompts.back().find(fresh) == std::string::npos)
        return fail("expected stop-lifting prompt, ordered warned replays, then fresh mail");
    std::string writes;
    for (std::size_t i = written; i < w.prompts.size(); ++i) writes += w.prompts[i] + "\n";
    for (const auto& token : {std::string(person), mail, std::string(fresh)})
        if (writes.find(token) != writes.rfind(token)) return fail("repeated words after release");
    if ((split && writes.find(steer) != writes.rfind(steer)) ||
        writes.find("The session was interrupted. Please continue") != std::string::npos ||
        w.prompts[written].find("this message is given to you again") != std::string::npos ||
        w.prompts.back().find("this message is given to you again") != std::string::npos)
        return fail("unexpected wake, duplicate steer or misplaced replay notice");
    return 0;
}

const char* tb(bool b) { return b ? "TRUE" : "FALSE"; }

#include "cut_mail_mixed.inc"

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--large-ordinary-mail") == 0) return large_ordinary_mail_case();
    if (argc == 2 && std::strcmp(argv[1], "--large-replay") == 0) return large_replay_case(false);
    if (argc == 2 && std::strcmp(argv[1], "--timer-stage-failure") == 0) return large_replay_case(true);
    if (argc == 2 && std::strcmp(argv[1], "--held-replay") == 0)
        return held_replay_case(false) || held_replay_case(true) || held_replay_case(true, true);
    if (argc == 2 && std::strcmp(argv[1], "--bus-owned-held-replay") == 0)
        return bus_owned_held_replay_case(false);
    if (argc == 2 && std::strcmp(argv[1], "--refused-large-replay") == 0)
        return bus_owned_held_replay_case(true);
    if (argc == 2 && std::strcmp(argv[1], "--order") == 0) {
        bool ok = true;
        for (bool held : {false, true}) {
            const auto seen = order_case(held);
            const auto expected = held ? std::vector<std::size_t>{0, 1, 2} : std::vector<std::size_t>{1, 2};
            if (seen == expected) continue;
            std::fprintf(stderr, "cut_mail_walk: expected replay 1 before later %s 2, got", held ? "steer" : "prompt");
            for (auto n : seen) std::fprintf(stderr, " %zu", n);
            std::fprintf(stderr, "\n");
            ok = false;
        }
        return ok ? 0 : 1;
    }
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t steps = std::strtoull(argv[2], nullptr, 10);
    if (seed >= 8101 && seed <= 8107 && steps == 1)
        return mixed_trace(seed, argv[3], argc >= 5 ? argv[4] : "");
    World w;
    w.antigravity = seed % 2 == 1;
    bool reverse_order = false;
    bool stale_claim = false;
    bool held_order = false;
    if (argc >= 5) {
        if (std::strcmp(argv[4], "--faulty-dropped") == 0) w.faults.forget_turn_gives = true;
        else if (std::strcmp(argv[4], "--faulty-forgetssteers") == 0) w.faults.forget_steer_gives = true;
        else if (std::strcmp(argv[4], "--faulty-heldorder") == 0) held_order = true;
        else if (std::strcmp(argv[4], "--faulty-stale") == 0) stale_claim = true;
        else if (std::strcmp(argv[4], "--faulty-order") == 0) reverse_order = true;
        else if (std::strcmp(argv[4], "--faulty-twoplaces") == 0) w.faults.stop_keeps_gives = true;
        else {
            std::fprintf(stderr, "cut_mail_walk: unknown argument %s\n", argv[4]);
            return 2;
        }
    }
    auto next_rand = [&seed]() -> std::uint32_t {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((seed >> 32) & 0xFFFFFFFFu);
    };
    if (!w.first_open()) return 1;
    w.settle();

    std::vector<std::string> ids(kMsgs);  // by message number - 1; empty: not sent
    const auto body = [](std::size_t m) { return "MAIL-" + std::string(1, static_cast<char>('A' + m)) + "-BODY"; };
    std::vector<std::string> trace;
    std::map<std::string, int> kinds;
    std::size_t observed = 0;
    std::array<std::size_t, kMsgs> counts{};
    std::array<bool, kMsgs> notices{};
    // A requeue clears a bus row's attempt. Keep prior mappings so a stale
    // durable claim is observable even between replay and the next dispatch.
    std::map<std::uint64_t, std::vector<std::size_t>> attempts;
    std::uint64_t original = 0;
    bool injected = false;
    std::vector<std::uint64_t> parked;  // original, still unwritten attempts before a stop or cut
    const auto record = [&](const std::string& op, std::size_t m) {
        const auto* s = w.mgr->session(w.sid);
        const bus::BusState bs = w.bus->snapshot();
        // Project the two independent durable records. A delivered bus row alone says
        // nothing about whether the session has kept or written the same attempt.
        store::Bytes raw;
        drivers::SessionSnapshot saved;
        if (!w.st->try_get_bytes(drivers::DriverSessionManager::kSessionKind, w.sid, raw) ||
            !drivers::decode_session_record(store::ByteSpan(raw), saved).is_ok()) {
            std::fprintf(stderr, "cut_mail_walk: cannot read persisted ownership\n");
            std::exit(1);
        }
        // A stop or cut transfers the original attempt with the body. A
        // bus replay under a fresh attempt would not preserve its owner.
        bool retained = true;
        if (op == "stop" || op == "restart") {
            for (auto give : parked) {
                const auto copies = std::count_if(saved.queue.begin(), saved.queue.end(),
                                                  [give](const auto& q) { return give != 0 && q.give == give; });
                if (copies != 1) retained = false;
                // Observe the actual fault at the stop commit. Cold recovery
                // independently removes stale claims before requeuing mail.
                if (op == "stop" && w.faults.stop_keeps_gives && copies == 1 &&
                    std::find(saved.unwritten_turn_gives.begin(), saved.unwritten_turn_gives.end(), give) !=
                        saved.unwritten_turn_gives.end()) injected = true;
            }
        }
        parked.clear();
        for (const auto& p : saved.pending_steers) parked.push_back(p.give);
        std::string claims, local, held_queue, durable_held, batch;
        const auto add = [](std::string& list, std::size_t id) {
            if (!list.empty()) list += ", ";
            list += std::to_string(id);
        };
        std::array<std::uint64_t, kMsgs> current{};
        for (const auto& msg : bs.messages) {
            if (msg.attempt == 0) continue;
            const auto id = std::find(ids.begin(), ids.end(), msg.id);
            if (id == ids.end()) continue;
            const auto number = static_cast<std::size_t>(id - ids.begin()) + 1;
            current[number - 1] = msg.attempt;
            auto& members = attempts[msg.attempt];
            if (std::find(members.begin(), members.end(), number) == members.end()) members.push_back(number);
        }
        // Seed 1 starts with a send and a cut. Substitute only the first
        // delivery ID in the decoded copy after the same message is replayed.
        if (stale_claim && trace.empty() && op == "send") original = current[0];
        if (stale_claim && trace.size() == 1 && op == "restart" && original != 0 &&
            current[0] != 0 && current[0] != original && saved.turn_gives.size() == 1 &&
            saved.turn_gives.front() == current[0]) {
            saved.turn_gives.front() = original;
            injected = true;
        }
        std::array<bool, kMsgs> claimed{};
        const auto project = [&](std::uint64_t attempt) {
            const auto found = attempts.find(attempt);
            if (found == attempts.end()) {
                add(claims, 0);  // invalid reference, outside the model's message numbers
                return;
            }
            for (const auto id : found->second) {
                if (current[id - 1] != attempt || claimed[id - 1]) add(claims, 0);
                claimed[id - 1] = true;
                add(claims, id);
            }
        };
        for (const auto* gives : {&saved.turn_gives, &saved.unwritten_turn_gives, &saved.cut_gives, &saved.unwritten_cut_gives})
            for (auto attempt : *gives) project(attempt);
        // Seed 3323 parks a two-message steer at its second stop. Invert only
        // the bodies in the decoded copy, preserving the shared delivery ID.
        if (held_order && trace.size() == 4 && op == "stop" && saved.queue.size() == 1) {
            auto& text = saved.queue.front().text;
            const auto a = text.find(body(0));
            const auto b = text.find(body(1));
            if (a < b && b != std::string::npos && current[0] != 0 && current[0] == current[1]) {
                text.replace(b, body(1).size(), body(0));
                text.replace(a, body(0).size(), body(1));
                injected = true;
            }
        }
        // A delivery ID identifies the bundle, but only its bytes give the order.
        const auto read_bundle = [&](const auto& prompt, std::string& list) {
            const auto& text = prompt.text;
            std::size_t seen = 0;
            for (auto pos = text.find("MAIL-"); pos != std::string::npos; pos = text.find("MAIL-", pos + 5)) {
                for (std::size_t i = 0; i < kMsgs; ++i) {
                    if (text.compare(pos, body(i).size(), body(i)) != 0) continue;
                    add(list, prompt.give != 0 && current[i] == prompt.give ? i + 1 : 0);
                    ++seen;
                    break;
                }
            }
            if (prompt.give != 0 && seen == 0) add(list, 0);
        };
        for (const auto& q : saved.queue) read_bundle(q, local);
        for (const auto& p : s->pending_steers) read_bundle(p, held_queue);
        for (const auto& p : saved.pending_steers) read_bundle(p, durable_held);
        // Scan by byte offset, including repeated tokens in the same write.
        for (; observed < w.prompts.size(); ++observed) {
            const auto& line = w.prompts[observed];
            for (auto pos = line.find("MAIL-"); pos != std::string::npos; pos = line.find("MAIL-", pos + 5)) {
                for (std::size_t i = 0; i < kMsgs; ++i) {
                    if (line.compare(pos, body(i).size(), body(i)) != 0) continue;
                    add(batch, i + 1);
                    ++counts[i];
                    const auto note = line.find("(From nexus: this message is given to you again", pos);
                    notices[i] = note < line.find("MAIL-", pos + 5);
                    break;
                }
            }
        }
        std::string stages, writes, marked;
        for (std::size_t i = 0; i < kMsgs; ++i) {
            const char* stage = "none";
            for (const auto& msg : bs.messages) {
                if (ids[i].empty() || msg.id != ids[i]) continue;
                const auto has = [&](const std::string& text) { return text.find(body(i)) != std::string::npos; };
                const bool held = std::any_of(s->pending_steers.begin(), s->pending_steers.end(),
                                              [&](const auto& p) { return has(p.text); });
                const bool kept = std::any_of(s->queue.begin(), s->queue.end(), [&](const auto& q) { return has(q.text); });
                switch (msg.stage) {
                    case bus::MessageStage::Queued:
                    case bus::MessageStage::Held: stage = held || kept ? "twice" : "queued"; break;
                    case bus::MessageStage::Delivered: {
                        if (held || kept) {
                            stage = held ? (kept ? "twice" : "held") : "kept";
                            break;
                        }
                        // Written into the open turn, or into one that is over: by what the driver was last written.
                        std::size_t last = 0;
                        for (std::size_t p = 0; p < w.prompts.size(); ++p)
                            if (w.prompts[p].find(body(i)) != std::string::npos) last = p + 1;
                        stage = s->open_turn != 0 && last > 0 && [&] {
                            for (std::size_t p = w.prompts.size(); p-- > 0;) {
                                if (w.prompts[p].find("TURN-ENDED") != std::string::npos) return last > p + 1;
                            }
                            return true;
                        }() ? "given" : "done";
                        break;
                    }
                    case bus::MessageStage::TakenPending:
                    case bus::MessageStage::WakeFailed:
                    case bus::MessageStage::Unknown:
                    case bus::MessageStage::Returned:
                    case bus::MessageStage::Refused: stage = "other"; break;  // no step of the model leaves one
                }
            }
            stages += std::string(i ? ", " : "") + "\"" + stage + "\"";
            writes += (i ? ", " : "") + std::to_string(counts[i]);
            marked += std::string(i ? ", " : "") + tb(notices[i]);
        }
        trace.push_back("[op |-> \"" + op + "\", m |-> " + std::to_string(m) + ", stage |-> <<" + stages +
                        ">>, writes |-> <<" + writes + ">>, marked |-> <<" + marked + ">>, batch |-> <<" + batch +
                        ">>, claims |-> {" + claims + "}, local |-> <<" + local + ">>, heldQ |-> <<" +
                        held_queue + ">>, durableHeld |-> <<" + durable_held + ">>, retained |-> " + tb(retained) +
                        ", open |-> " +
                        tb(s->open_turn != 0) + ", nonPeer |-> " + tb(s->open_turn != 0 && !s->open_turn_is_peer) +
                        ", stopped |-> " + tb(s->stopped_by_person) + "]");
        ++kinds[op];
    };
    const auto over = [&w] { w.prompts.push_back("TURN-ENDED"); };  // the walk's own mark between two turns

    const auto waits_in_session = [&w] {  // held for the open turn, or kept after a stop
        const auto* now = w.mgr->session(w.sid);
        return !now->pending_steers.empty() || !now->queue.empty();
    };
    const auto waits_in_bus = [&w] {
        const bus::BusState bs = w.bus->snapshot();
        return std::any_of(bs.messages.begin(), bs.messages.end(), [](const auto& m) {
            return m.stage == bus::MessageStage::Queued || m.stage == bus::MessageStage::Held;
        });
    };
    // The duplicate-owner fault needs a held steer when /stop records its queue. Cut before the provider
    // can close the stopped turn and clear its old attempt. Use the same actions as the rest of the walk.
    constexpr std::array<std::uint32_t, 4> two_places_prefix{60, 0, 50, 75};  // person, send, stop, restart
    std::size_t sent = 0;
    while (trace.size() < steps) {
        const auto* s = w.mgr->session(w.sid);
        const bool in_two_places_prefix = w.faults.stop_keeps_gives && trace.size() < two_places_prefix.size();
        const std::uint32_t roll = in_two_places_prefix ? two_places_prefix[trace.size()] : next_rand() % 100;
        if (roll < 25) {
            if (sent == kMsgs || (w.antigravity && s->open_turn != 0 && !s->stopped_by_person && waits_in_session())) continue;
            bus::SendRequest req;
            req.from_session = w.from;
            req.to = "wren";
            req.subject = "s";
            req.body = body(sent);
            const auto r = w.bus->send(req);
            if (!r.status.ok) return 1;
            ids[sent++] = r.message_id;
            w.settle();
            record("send", sent);
        } else if (roll < 50) {
            if (s->open_turn == 0) continue;
            proto::Done d;
            d.turn = s->open_turn;
            d.outcome = proto::Outcome::Ok;
            const std::uint64_t ending = s->open_turn;
            const std::size_t written = w.prompts.size();
            w.host.enqueue_stdout_all(w.antigravity ? R"({"jsonrpc":"2.0","id":)" + w.prompt_id +
                                                          R"(,"result":{"stopReason":"end_turn"}})"
                                                    : proto::encode_driver_message(d));
            w.settle();
            // Antigravity's turn goes on where a steer waited for its answer.
            if (w.mgr->session(w.sid)->open_turn != ending)
                w.prompts.insert(w.prompts.begin() + static_cast<std::ptrdiff_t>(written), "TURN-ENDED");
            record("end", 0);
        } else if (roll < 60) {
            if (!w.bus->stop_by_person("wren").ok || !w.mgr->blank_slate(w.sid).is_ok()) return 1;
            w.settle();
            record("stop", 0);
        } else if (roll < 75) {
            if (s->open_turn != 0 || (w.antigravity && waits_in_session() && waits_in_bus())) continue;
            if (!w.bus->prompted_by_person("wren").ok) return 1;
            over();
            if (!w.mgr->submit_prompt(w.sid, "person", nullptr, false, w.clock.now_ms()).is_ok()) return 1;
            w.settle();
            record("person", 0);
        } else {
            // This model step isolates bus replay. Do not cut a running session that already owns queued mail.
            if (waits_in_session() && s->pending_steers.empty() && !s->stopped_by_person) continue;
            over();
            if (!w.restart(next_rand() % 3 == 0)) return 1;
            w.settle();
            record("restart", 0);
        }
    }
    if (w.faults.stop_keeps_gives && !injected) {
        std::fprintf(stderr, "cut_mail_walk: no shared attempt in the stopped queue and turn claims\n");
        return 1;
    }
    if (held_order && !injected) {
        std::fprintf(stderr, "cut_mail_walk: no parked pair for held order witness\n");
        return 1;
    }
    if (stale_claim && !injected) {
        std::fprintf(stderr, "cut_mail_walk: no replayed opener for stale claim witness\n");
        return 1;
    }
    // Independent of the random sequence. One real cross-queue recovery per seed.
    auto order = order_case(w.antigravity);
    if (order.empty()) {
        std::fprintf(stderr, "cut_mail_walk: no cross-queue recovery observation\n");
        return 1;
    }
    if (reverse_order) {
        // Change order alone. A missing write or an already inverted pair is no witness.
        if (order.size() < 2 || order[order.size() - 2] != 1 || order.back() != 2) return 1;
        std::swap(order[order.size() - 2], order.back());
    }
    std::ofstream f(argv[3]);
    f << "------------------------- MODULE AppCutMailTraceData -------------------------\n"
         "\\* Written by app/tests/cut_mail_walk.cpp, for AppCutMailTrace.tla.\n"
         "EXTENDS TLC\nTraceHolds == " << tb(w.antigravity) << "\nTraceMsgs == " << kMsgs << "\nTraceOrder == <<";
    for (std::size_t i = 0; i < order.size(); ++i) f << (i ? ", " : "") << order[i];
    f << ">>\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) f << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    f << ">>\n=============================================================================\n";
    f.close();
    for (const auto& [k, v] : kinds) std::printf("%s %d, ", k.c_str(), v);
    std::printf("\nrecords %zu\n", trace.size());
    return f ? 0 : 1;
}
