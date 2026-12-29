// v1 parity, roadmap row 2.10 (t-sp-exactly-once): a message from another AI is given exactly once.
//
// The row's four clauses, each stated against v2's real objects:
//   1. The driver's accept and the bus's delivered are one transaction: a crash between any two durable writes of a
//      send leaves a state from which the message is neither lost nor given twice unmarked, and a turn a restart cut
//      gives its messages again once, told as given again (v1: src/sync/hub.cpp cutTurnMail 2176-2211, replayPrompt
//      2213-2217; src/server/drivers.cpp 1131-1154).
//   2. A message steered into a turn that is then stopped goes back to held: it waits while the AI is stopped and is
//      given once, after the person's prompt (v1: src/server/supervisor.cpp giveBack 1684-1730, sync::keptByStop).
//   3. An unknown-stage message is reported without waiting for new mail.
//   4. A turn's end is matched to its turn id, as v1 matches it: a done for another turn breaks the protocol (the turn
//      abandoned, the driver ended); an error for another turn is dropped, one naming no turn is a notice; an ACP
//      answer to a call the driver made (a steer's) is that call's, and one with an id no call used fails the turn
//      (v1: src/server/supervisor.cpp 1348-1391, 1501-1503; drivers/rpc/nexus_rpc/driver.py 472-503, 539-540).
// tests/fixtures/v1-parity/exactly-once/README.md has every v1 source and test behind each case.
//
// The objects: DriverSessionManager (app/drivers/sessions.cpp) and BusEngine (app/bus/bus.cpp) on one A2 Store
// (engine::A2StoreBusBackend for the bus) over a store::MemFs, a ManualClock, and a process host of this file's own that
// plays bo's harness. Between them sits the engine's own coupling (app/engine/bus_wake_sink.h, EngineBusWakeSink, moved
// there from engine.cpp unchanged, wrapped here only for a hook after each delivery), and Rig::tick, a copy of the
// part of the engine's tick_bus that matters here (its per-session lambda also projects the window and checks credit
// resets, which these cases do not need): a change to that poll-and-dispatch order must be made here too.
//
// A crash: after it, nothing changes on the disk (MemFs::kill: every write, sync, rename, remove, directory sync,
// truncate, open and mkdir fails) and nothing reaches a driver (the host refuses), so what the store holds is what a
// server that died there leaves. Then the store is reopened from what
// was synced, the manager and the bus are opened on it as the engine opens them (open(false): no
// simulate_restart_recovery), and bo's driver is started again.
//
// No real time, no sockets, no processes, no files: everything is in memory. The card is built on common/v1_check.h:
// CHECK_V1 is a v1 behaviour and is counted; SETUP is the rig and is never counted (a broken rig ends the run with exit
// 2). kExpectedFail lists exactly the cases v2 fails today; ../expected-fail.tsv holds the count of checks that pass.
//
// The crash sweep's cases are fixed: every crash point is sorted by what it turned out to be (the send not yet
// committed, committed but not yet given to bo, given in a turn the crash cut, given in a turn that ended before the
// crash), and each case makes one check per property over all its points. Neither the count of checks nor the case
// names depend on how many durable writes v2's send path makes.

#include "../common/v1_check.h"
#include "app/broker/bus_duty_host.h"
#include "app/bus/bus.h"
#include "app/drivers/json.h"
#include "app/drivers/child_process.h"
#include "app/drivers/protocol.h"
#include "app/drivers/sessions.h"
#include "app/engine/bus_wake_sink.h"
#include "app/engine/engine.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

using namespace nexus::app;
namespace dr = nexus::app::drivers;
namespace proto = nexus::app::drivers::proto;
namespace st = nexus::app::store;

constexpr const char* kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
// v1's words for a message a restart cut the turn of, given again (src/sync/hub.cpp:2213-2217 replayPrompt).
constexpr std::string_view kGivenAgain = "this message is given to you again";
// v1's receipt for it until then (src/sync/hub.cpp:2340-2342).
constexpr std::string_view kGivesItAgain = "nexus gives it again";

bool has(std::string_view hay, std::string_view needle) { return hay.find(needle) != std::string_view::npos; }

std::optional<std::uint64_t> json_id(std::string_view line) {
    const std::string_view marker = "\"id\":";
    const auto at = line.find(marker);
    if (at == std::string_view::npos) return std::nullopt;
    const char* begin = line.data() + at + marker.size();
    const char* stop = line.data() + line.size();
    while (begin < stop && *begin == ' ') ++begin;
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(begin, stop, value);
    if (parsed.ec != std::errc{}) return std::nullopt;
    return value;
}

std::string json_str(std::string_view line, std::string_view key) {
    const std::string marker = "\"" + std::string(key) + "\":\"";
    const auto at = line.find(marker);
    if (at == std::string_view::npos) return {};
    const auto stop = line.find('"', at + marker.size());
    if (stop == std::string_view::npos) return {};
    return std::string(line.substr(at + marker.size(), stop - at - marker.size()));
}

// The cases v2 fails today, each with why (row 2.10, t-sp-exactly-once). v1p::finish() fails a failing case not listed
// here, a listed case that passes, and an entry that names no case.
const std::map<std::string, std::string> kExpectedFail = {
    {"1-crash-cut-turn",
     "a crash with bo's turn open never gives its message again: its receipt says DELIVERED"},
    {"1-crash-before-given",
     "a crash after the driver's record and before its write cannot be told from one after the write (bus_given.h): bo is "
     "told of the message at once, as one it may have had, and it is not given again; v1 gives it again, marked"},
    {"1-steer-unwritten-then-crash",
     "a steer accepted but not yet written is DELIVERED at once and is not in the driver's record: a crash loses it"},
    {"4-done-other-turn", "a done for a turn not open is ignored; v1 abandons the open turn and ends the driver"},
};

// ---- bo's harness: one process at a time, every line written to it kept, its output given when the case says --------

struct Proc {
    std::int64_t pid = 0;
    std::deque<std::string> out;
    bool dead = false;
};

struct Written {
    std::int64_t pid = 0;
    std::size_t boot = 0;  // the rig's boot the line was written in (0 before the first crash)
    std::string line;
};

class RigHost final : public dr::ProcessHost {
public:
    std::vector<std::unique_ptr<Proc>> procs;
    std::vector<Written> written;
    bool server_dead = false;  // the server crashed: nothing it writes after reaches a driver
    std::size_t boot = 0;

    dr::Status spawn(const dr::HarnessLaunchSpec&, const std::vector<int>&,
                     std::unique_ptr<dr::ProcessHandle>& out) override {
        if (server_dead) return dr::Status::failed("the server crashed");
        auto p = std::make_unique<Proc>();
        p->pid = static_cast<std::int64_t>(1000 + procs.size());
        out = std::make_unique<Handle>(*this, *p);
        procs.push_back(std::move(p));
        return dr::Status::ok();
    }

    // The live process's next stdout line.
    void say(std::string line) {
        for (auto it = procs.rbegin(); it != procs.rend(); ++it) {
            if (!(*it)->dead) {
                (*it)->out.push_back(std::move(line));
                return;
            }
        }
    }

    // Lines written since the boot named, or in every boot.
    std::size_t count(std::string_view needle, std::optional<std::size_t> in_boot = std::nullopt) const {
        std::size_t n = 0;
        for (const auto& w : written) {
            if (in_boot && w.boot != *in_boot) continue;
            if (has(w.line, needle)) ++n;
        }
        return n;
    }

    // The index of the first line written that holds needle, at or after from; written.size() if none.
    std::size_t first(std::string_view needle, std::size_t from = 0) const {
        for (std::size_t i = from; i < written.size(); ++i) {
            if (has(written[i].line, needle)) return i;
        }
        return written.size();
    }

private:
    class Handle final : public dr::ProcessHandle {
    public:
        Handle(RigHost& host, Proc& p) : host_(host), p_(p) {}
        ~Handle() override { p_.dead = true; }
        dr::Status write_line(std::string_view line) override {
            if (host_.server_dead) return dr::Status::failed("the server crashed");
            if (p_.dead) return dr::Status::failed("driver stdin closed");
            host_.written.push_back(Written{p_.pid, host_.boot, std::string(line)});
            // A session open is answered at once with a session id: no prompt is written before it (row 2.3).
            if (has(line, "\"method\":\"session/new\"") || has(line, "\"method\":\"session/load\"")) {
                dr::JsonValue doc;
                if (dr::parse_json(line, doc).is_ok() && doc.get("id")) {
                    p_.out.push_back("{\"jsonrpc\":\"2.0\",\"id\":" + doc.get("id")->dump() +
                                     ",\"result\":{\"sessionId\":\"bo-vendor\"}}");
                }
            }
            return dr::Status::ok();
        }
        dr::Status close_stdin() override { return dr::Status::ok(); }
        dr::Status read_lines(int, std::vector<std::string>& lines, bool& eof) override {
            lines.clear();
            eof = false;
            if (host_.server_dead) return dr::Status::ok();
            while (!p_.out.empty()) {
                lines.push_back(std::move(p_.out.front()));
                p_.out.pop_front();
            }
            eof = p_.dead;
            return dr::Status::ok();
        }
        dr::ProcessExit poll_exit() override {
            dr::ProcessExit ex;
            if (p_.dead) {
                ex.exited = true;
                ex.signal = 9;
            }
            return ex;
        }
        dr::Status terminate(bool) override {
            p_.dead = true;
            return dr::Status::ok();
        }
        std::int64_t pid() const override { return p_.pid; }

    private:
        RigHost& host_;
        Proc& p_;
    };
};

// ---- The engine's coupling of the bus to the driver manager: its own (app/engine/bus_wake_sink.h) ------------------

class EngineSink final : public engine::EngineBusWakeSink {
public:
    using engine::EngineBusWakeSink::EngineBusWakeSink;

    // Called once the driver manager has answered, before the bus writes what the answer means.
    std::function<void()> after_deliver;

    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        bus::WakeDeliveryOutcome out = engine::EngineBusWakeSink::deliver(req);
        if (after_deliver) after_deliver();
        return out;
    }
};

dr::Status pass_through_wall(const dr::SessionConfig&, const dr::HarnessLaunchOptions&, std::vector<std::string>& argv,
                             std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return dr::Status::ok();
}

// ---- The rig: ada sends, bo receives; bo's driver session is the bus session's id ----------------------------------

struct Rig {
    st::MemFs mem;
    bus::ManualClock clock;
    RigHost host;
    dr::Harness harness = dr::Harness::Mock;
    bool bo_authoritative = true;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<dr::DriverSessionManager> drv;
    std::unique_ptr<engine::A2StoreBusBackend> backend;
    bus::BuiltinSecretScanner scanner;
    std::unique_ptr<EngineSink> sink;
    std::unique_ptr<bus::BusEngine> bus;
    std::uint64_t ada = 0;
    std::uint64_t bo = 0;
    std::string bo_id;
    bool crashed = false;
    std::size_t syncs = 0;
    // What bo's session record held when the server last started: the turn it had open (0: none).
    std::uint64_t recorded_open_turn = 0;

    ~Rig() { close_objects(); }

    void close_objects() {
        bus.reset();
        sink.reset();
        backend.reset();
        drv.reset();
        store.reset();
    }

    bool open_objects() {
        if (!st::Store::open(mem, "/exactly-once", st::OpenOptions{}, store).is_ok()) return false;
        if (!dr::DriverSessionManager::open(*store, host, kGuid, "/exactly-once-home", drv, {}, clock.now_ms())
                 .is_ok())
            return false;
        drv->set_wall_wrapper(pass_through_wall);
        drv->set_admin_authority([](const std::string&) { return true; });
        backend = std::make_unique<engine::A2StoreBusBackend>(*store);
        sink = std::make_unique<EngineSink>(*drv, clock);
        bus::BusOptions opts;
        opts.auto_dispatch = true;  // as the engine opens it (UnifiedServerEngine::open_components)
        bus = std::make_unique<bus::BusEngine>(*backend, clock, scanner, *sink, opts);
        return true;
    }

    // ada and bo on the bus, bo's driver session started.
    bool open() {
        if (!open_objects()) return false;
        if (!bus->init_home(kGuid).ok) return false;
        if (!bus->add_ai("ada").ok || !bus->add_ai("bo").ok) return false;
        if (!bus->open_session("ada", ada, "main", "local", true).ok) return false;
        if (!bus->open_session("bo", bo, "main", "local", bo_authoritative).ok) return false;
        bo_id = std::to_string(bo);
        dr::SessionConfig cfg;
        cfg.session_id = bo_id;
        cfg.ai_name = "bo";
        cfg.harness = harness;
        cfg.binary = "/bin/fixture";
        // Antigravity's start writes its room here, and is refused where it cannot.
        const auto home = std::filesystem::current_path() / "exactly-once-account-home";
        std::error_code ec;
        std::filesystem::create_directories(home, ec);
        cfg.account_home = home.string();
        cfg.include_project_tools = false;
        if (!drv->create_or_update_session(cfg).is_ok()) return false;
        if (!drv->start_driver(bo_id).is_ok()) return false;
        tick();
        return true;
    }

    // After `after` more durable syncs (of a file or a directory), nothing the server does lands anywhere.
    void crash_after_syncs(std::size_t after) {
        syncs = 0;
        mem.set_step_observer([this, after](const char* what, const std::string&) {
            const std::string_view step(what);
            if ((step != "sync" && step != "syncdir") || crashed) return;
            if (++syncs >= after) crash_now();
        });
    }

    void crash_now() {
        crashed = true;
        host.server_dead = true;
        mem.kill();
    }

    // The server starts again on what was synced. The engine's first tick finds bo's driver gone (the bus reconciles
    // what it had taken for it), and then bo's driver is started again (the person's start, or nexus's).
    bool reboot() {
        if (store) store->abandon_lock_for_test();
        close_objects();
        mem.set_step_observer(nullptr);
        mem.crash(st::MemFs::CrashPlan{});
        for (auto& p : host.procs) p->dead = true;
        host.server_dead = false;
        crashed = false;
        ++host.boot;
        clock.advance(1000);
        if (!st::Store::open(mem, "/exactly-once", st::OpenOptions{}, store).is_ok()) return false;
        recorded_open_turn = 0;
        if (const auto rec = store->get(dr::DriverSessionManager::kSessionKind, bo_id)) {
            const std::string json(rec->value.begin(), rec->value.end());
            const std::string_view marker = "\"open_turn\":";
            const auto at = json.find(marker);
            // The record's form is the manager's (sessions.cpp serialize_session); one without the field is unreadable.
            SETUP(at != std::string::npos, "bo's session record names its open turn");
            const char* b = json.data() + at + marker.size();
            SETUP(std::from_chars(b, json.data() + json.size(), recorded_open_turn).ec == std::errc{},
                  "bo's record's open turn is a number");
        }
        store.reset();
        if (!open_objects()) return false;
        if (drv->session(bo_id) == nullptr) return false;
        tick();
        if (drv->session(bo_id)->driver_down) (void)drv->admin_start(bo_id, true, clock.now_ms());
        if (!drv->session(bo_id)->driver_alive) (void)drv->start_driver(bo_id);
        return true;
    }

    // One pass of the engine's tick_bus: every driver polled and its state given to the bus, then the bus's tick and
    // dispatch (UnifiedServerEngine::tick_bus).
    void tick() {
        clock.advance(10);
        const std::uint64_t now = clock.now_ms();
        for (const auto& id : drv->session_ids()) {
            const dr::SessionSnapshot* before = drv->session(id);
            if (before == nullptr) continue;
            const auto prior_open = before->open_turn;
            const auto prior_next = before->next_turn;
            (void)drv->poll_session(id, 0, now);
            const dr::SessionSnapshot* s = drv->session(id);
            if (s == nullptr) continue;
            std::uint64_t bsid = 0;
            const auto parsed = std::from_chars(id.data(), id.data() + id.size(), bsid);
            if (parsed.ec != std::errc{} || bsid == 0) continue;
            bus::DriverSessionState d;
            d.driver_running = s->driver_alive && !s->driver_down;
            d.turn_open = s->open_turn != 0;
            d.active_children = s->child_count;
            if (prior_open != s->open_turn || prior_next != s->next_turn) d.last_turn_at_ms = now;
            d.is_human_turn = s->open_turn != 0 && !s->open_turn_is_peer && !s->open_turn_is_wake;
            bus->on_driver_poll(bsid, d);
            if (!d.driver_running) (void)bus->on_driver_exit(bsid);
        }
        (void)bus->tick();
        (void)bus->dispatch_all();
    }

    const dr::SessionSnapshot* bo_snap() const { return drv->session(bo_id); }
    std::uint64_t bo_turn() const {
        const auto* s = bo_snap();
        return s ? s->open_turn : 0;
    }

    // ada's message to bo; the id, or empty if the send was refused.
    std::string send(const std::string& subject, const std::string& body) {
        bus::SendRequest req;
        req.from_session = ada;
        req.to = "bo";
        req.subject = subject;
        req.body = body;
        const bus::SendReceipt r = bus->send(req);
        return r.status.ok ? r.message_id : std::string();
    }

    // As nexus_bus_status delivery says it: with what bo's driver holds that its harness has not taken in.
    std::string receipt(const std::string& id) const {
        const auto* snap = drv ? drv->session(bo_id) : nullptr;
        const auto held = snap != nullptr ? engine::held_mail(*snap) : std::vector<bus::HeldByDriver>{};
        const bus::BusState s = bus->snapshot();
        for (const auto& m : s.messages) {
            if (m.id == id && m.from_ai == "ada") return nexus::app::broker::v1_stage_line(s, m, held, clock.now_ms());
        }
        return {};
    }

    std::optional<bus::MessageStage> stage(const std::string& id) const {
        const bus::BusState s = bus->snapshot();
        for (const auto& m : s.messages) {
            if (m.id == id) return m.stage;
        }
        return std::nullopt;
    }

    // The person's prompt in bo's tab, as the engine gives it (dispatch_window_prompts: the driver first, then the
    // bus's stop ends and what it held goes behind it).
    bool person_prompt(const std::string& text) {
        std::uint64_t turn = 0;
        if (!drv->submit_prompt(bo_id, text, &turn, false, clock.now_ms()).is_ok()) return false;
        (void)bus->prompted_by_person("bo");
        tick();
        return true;
    }

    // The person's /stop in bo's tab, as the engine applies it (UnifiedServerEngine::apply_slash_command).
    bool person_stop() {
        if (!bus->stop_by_person("bo").ok) return false;
        for (const auto& id : drv->session_ids()) {
            if (bus::ascii_lower(drv->session(id)->config.ai_name) != "bo") continue;
            if (!drv->blank_slate(id).is_ok()) return false;
        }
        tick();
        return true;
    }

    // bo's Mock harness ends whatever turn is open, as many times as it takes, the clock running.
    void settle_mock(int passes = 12) {
        for (int i = 0; i < passes; ++i) {
            tick();
            if (const auto t = bo_turn(); t != 0) {
                proto::Done done;
                done.turn = t;
                done.outcome = proto::Outcome::Ok;
                host.say(proto::encode_driver_message(done));
            }
        }
        tick();
    }
};

std::string claude_result(const std::vector<std::string>& uuids = {}) {
    std::string line = R"({"type":"result","subtype":"success","is_error":false,"result":"ok")";
    if (!uuids.empty()) {
        line += R"(,"user_message_uuids":[)";
        for (std::size_t i = 0; i < uuids.size(); ++i) {
            if (i) line += ",";
            line += "\"" + uuids[i] + "\"";
        }
        line += "]";
    }
    return line + "}";
}

// The id of the last session/prompt call written to bo (an ACP turn's own call; a steer's id is a string, never this).
std::optional<std::uint64_t> last_prompt_id(const RigHost& host) {
    for (auto it = host.written.rbegin(); it != host.written.rend(); ++it) {
        if (!has(it->line, "\"method\":\"session/prompt\"")) continue;
        if (const auto id = json_id(it->line)) return id;
    }
    return std::nullopt;
}

// bo's ACP harness answers its open turn's own session/prompt call: the turn's end, as the harness gives it.
void acp_end_turn(Rig& r, const char* reason) {
    if (const auto id = last_prompt_id(r.host)) {
        r.host.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(*id) + R"(,"result":{"stopReason":")" + reason + R"("}})");
    }
}

std::string claude_taken(const std::string& uuid) {
    return R"({"type":"command_lifecycle","state":"started","command_uuid":")" + uuid + R"("})";
}

// ---- Clause 1: the driver's accept and the bus's delivered are one transaction ----------------------------------------

// ada sends bo one message while bo is idle; bo's Mock harness takes it as a turn of its own and ends that turn.
// The send and its turn end; until then, nexus dies after its k-th durable write (a sync of the store) from the send
// on, for every k (crash_points counts them in a run with no crash). What must hold after the restart, whatever k
// (v1: one batch holds the driver's turn mail and the delivered mark, drivers.cpp:2142-2151; a turn a restart cut
// gives its mail again once, told so, hub.cpp cutTurnMail and replayPrompt):
//   * the message reaches bo, before the crash or after it;
//   * after the crash it is written to bo at most once; never if it was given in a turn that ended before the crash;
//   * if bo's record shows the turn it was written in still open (the crash cut it), it is written again, that
//     writing says it is given again (kGivenAgain), and until then the receipt says nexus gives it again, never
//     DELIVERED;
//   * once bo's turns are done, the receipt says DELIVERED.

// The send and its turn, as far as they go: the message's id, or empty.
std::string idle_send(Rig& r, const std::string& body) {
    const std::string id = r.send("Idle", body);
    for (int i = 0; i < 6; ++i) {
        r.tick();
        if (const auto t = r.bo_turn(); t != 0) {
            proto::Done done;
            done.turn = t;
            done.outcome = proto::Outcome::Ok;
            r.host.say(proto::encode_driver_message(done));
        }
    }
    r.tick();
    return id;
}

// The clean run: no crash. Its count of durable writes is the sweep's range; it is the rig's, never a check.
std::size_t crash_points() {
    Rig r;
    v1p::Case c("1-crash-none");
    SETUP(r.open(), "rig open");
    r.crash_after_syncs(std::numeric_limits<std::size_t>::max());  // counts, never crashes
    const std::string id = idle_send(r, "MAIL-IDLE-CLEAN. Please read.");
    const std::size_t n = r.syncs;
    SETUP(n > 0, "the send writes to the store");
    CHECK_V1(!id.empty() && has(r.receipt(id), "DELIVERED"), "with no crash, the send ends DELIVERED: " + r.receipt(id));
    return n;
}

// What a crash point turned out to be.
enum class CrashKind { NotCommitted, NotGiven, CutTurn, EndedBefore };

// What one crash point showed, property by property (true: it held there).
struct CrashPoint {
    std::size_t k = 0;
    CrashKind kind = CrashKind::NotCommitted;
    bool reaches = true;              // written to bo before the crash or after it
    bool at_most_once_after = true;   // written to bo at most once after the restart
    bool not_given = true;            // (not committed, or ended before) never written after the restart
    bool given_again_once = true;     // (cut) written again exactly once after the restart
    bool marked = true;               // (cut) that writing says it is given again
    bool receipt_gives_again = true;  // (cut) until then the receipt says nexus gives it again, never DELIVERED
    bool delivered_at_end = true;     // once bo's turns are done, the receipt says DELIVERED
    std::string detail;
};

CrashPoint crash_after_write(std::size_t k) {
    CrashPoint p;
    p.k = k;
    Rig r;
    SETUP(r.open(), "rig open");
    const std::string body = "MAIL-IDLE-" + std::to_string(k) + ". Please read.";
    r.crash_after_syncs(k);
    std::string id = idle_send(r, body);
    SETUP(r.crashed, "the crash came at durable write " + std::to_string(k));
    const std::size_t before_writes = r.host.count(body, std::size_t{0});
    SETUP(r.reboot(), "reboot");
    if (id.empty()) {
        // A send whose commit was uncertain is told as failed and may have landed (row 3.8): the store says which.
        for (const auto& m : r.bus->snapshot().messages) {
            if (m.body == body) id = m.id;
        }
    }
    if (id.empty() || !r.stage(id).has_value()) {
        // Its send never committed: not the bus's to give.
        p.kind = CrashKind::NotCommitted;
        p.not_given = r.host.count(body, std::size_t{1}) == 0;
        return p;
    }
    const bool cut = before_writes > 0 && r.recorded_open_turn != 0;
    p.kind = cut ? CrashKind::CutTurn : before_writes > 0 ? CrashKind::EndedBefore : CrashKind::NotGiven;
    const std::string first_receipt = r.receipt(id);
    for (int i = 0; i < 12; ++i) {
        r.tick();
        if (const auto t = r.bo_turn(); t != 0) {
            proto::Done done;
            done.turn = t;
            done.outcome = proto::Outcome::Ok;
            r.host.say(proto::encode_driver_message(done));
        }
    }
    r.tick();
    const std::size_t after_writes = r.host.count(body, std::size_t{1});
    std::size_t after_marked = 0;
    for (const auto& w : r.host.written) {
        if (w.boot == 1 && has(w.line, body) && has(w.line, kGivenAgain)) ++after_marked;
    }
    p.reaches = before_writes + after_writes >= 1;
    p.at_most_once_after = after_writes <= 1;
    if (p.kind == CrashKind::EndedBefore) p.not_given = after_writes == 0;
    if (cut) {
        p.given_again_once = after_writes == 1;
        p.marked = after_marked == 1;
        p.receipt_gives_again = !has(first_receipt, "DELIVERED") && has(first_receipt, kGivesItAgain);
    }
    p.delivered_at_end = has(r.receipt(id), "DELIVERED");
    p.detail = "written " + std::to_string(before_writes) + " before, " + std::to_string(after_writes) +
               " after (marked " + std::to_string(after_marked) + "); receipt after the restart: " + first_receipt +
               "; at the end: " + r.receipt(id);
    return p;
}

// One check of a property over every crash point of a kind: it names each point where it did not hold.
void check_all(const std::vector<CrashPoint>& points, bool CrashPoint::*held, const std::string& what) {
    std::string failed;
    for (const auto& p : points) {
        if (!(p.*held)) failed += "\n  at durable write " + std::to_string(p.k) + ": " + p.detail;
    }
    CHECK_V1(failed.empty(), what + failed);
}

// Clause 1, at every durable write of an idle send and its turn, sorted into four fixed cases.
void crash_sweep() {
    const std::size_t n = crash_points();
    std::map<CrashKind, std::vector<CrashPoint>> by_kind;
    for (std::size_t k = 1; k <= n; ++k) {
        CrashPoint p = crash_after_write(k);
        by_kind[p.kind].push_back(std::move(p));
    }
    // No vacuous pass: the sweep reaches a crash that cut bo's turn with the message in it, and one after that turn
    // ended. The rig's, never counted.
    SETUP(!by_kind[CrashKind::CutTurn].empty(), "some crash point cut bo's turn open with the message in it");
    SETUP(!by_kind[CrashKind::EndedBefore].empty(), "some crash point came after bo's turn with the message had ended");
    {
        v1p::Case c("1-crash-before-commit");
        check_all(by_kind[CrashKind::NotCommitted], &CrashPoint::not_given,
                  "a send that never committed is not given after the restart");
    }
    {
        v1p::Case c("1-crash-before-given");
        const auto& ps = by_kind[CrashKind::NotGiven];
        check_all(ps, &CrashPoint::reaches, "committed and not yet given: it reaches bo after the restart");
        check_all(ps, &CrashPoint::at_most_once_after, "and is written to bo at most once");
        check_all(ps, &CrashPoint::delivered_at_end, "and once bo's turns are done the receipt says DELIVERED");
    }
    {
        v1p::Case c("1-crash-cut-turn");
        const auto& ps = by_kind[CrashKind::CutTurn];
        check_all(ps, &CrashPoint::given_again_once, "the turn the restart cut gives it again exactly once");
        check_all(ps, &CrashPoint::marked, "and that writing says it is given again");
        check_all(ps, &CrashPoint::receipt_gives_again,
                  "until then the receipt says nexus gives it again, never DELIVERED");
        check_all(ps, &CrashPoint::delivered_at_end, "once bo's turns are done the receipt says DELIVERED");
    }
    {
        v1p::Case c("1-crash-after-turn-ended");
        const auto& ps = by_kind[CrashKind::EndedBefore];
        check_all(ps, &CrashPoint::not_given, "given in a turn that ended before the crash: never given again");
        check_all(ps, &CrashPoint::delivered_at_end, "the receipt says DELIVERED");
    }
}

// ada's message is steered into bo's running turn (bo's Antigravity harness, still generating its prompt, so the steer
// waits in the driver unwritten), and nexus dies before the driver writes it. v1 writes into a turn only what goes at
// once (supervisor.cpp:1763-1816 into) and keeps the rest durably in the driver's waiting list (hub.cpp:1848-1858), so
// what the bus has marked is on disk. After the restart: given to bo once, and never DELIVERED before it was written.
void steer_unwritten_then_crash_case() {
    Rig r;
    r.harness = dr::Harness::Antigravity;
    v1p::Case case_("1-steer-unwritten-then-crash");
    SETUP(r.open(), "rig open");
    SETUP(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens");
    SETUP(r.bo_turn() != 0, "bo's turn is open");
    const std::string body = "MAIL-STEER-UNWRITTEN. Please read.";
    const std::string id = r.send("Steer", body);
    r.tick();
    SETUP(!id.empty(), "ada's send");
    SETUP(r.host.count(body) == 0, "the steer waits unwritten (Antigravity still generating)");
    const std::string before = r.receipt(id);
    CHECK_V1(!has(before, "DELIVERED"), "not DELIVERED while no line of it reached bo: " + before);
    r.crash_now();
    SETUP(r.reboot(), "reboot");
    for (int i = 0; i < 12; ++i) {
        r.tick();
        if (const auto t = r.bo_turn(); t != 0) {
            acp_end_turn(r, "end_turn");
        }
    }
    CHECK_V1(r.host.count(body) == 1, "given to bo once after the restart (" + std::to_string(r.host.count(body)) + ")");
}

// ---- Clause 2: a message steered into a turn that is then stopped goes back to held ------------------------------------

struct ClaudeSteered {
    Rig r;
    std::string id;
    std::string body;
    std::string uuid;
    std::uint64_t turn = 0;
};

// bo's Claude turn opened by the person, and ada's message written into it as a steer (its uuid kept).
void claude_steered(ClaudeSteered& c, const std::string& body) {
    c.r.harness = dr::Harness::Claude;
    SETUP(c.r.open(), "rig open");
    SETUP(c.r.person_prompt("PERSON-ONE. work on it"), "person's turn opens");
    c.turn = c.r.bo_turn();
    SETUP(c.turn != 0, "bo's turn is open");
    c.body = body;
    c.id = c.r.send("Steer", body);
    c.r.tick();
    SETUP(!c.id.empty(), "ada's send");
    const std::size_t at = c.r.host.first(body);
    SETUP(at < c.r.host.written.size(), "the steer line was written to bo");
    c.uuid = json_str(c.r.host.written[at].line, "uuid");
    SETUP(!c.uuid.empty(), "the steer line carries its uuid");
}

// Written into the turn and not yet taken in by Claude: v1.0.80 says WRITTEN, not DELIVERED (hub.cpp:2314-2318,
// 9aa0d3be4; tests/server/notes_test.cpp heldTurnShownWhileItTalks), and DELIVERED once the harness takes it in.
void written_untaken_receipt_case() {
    ClaudeSteered c;
    v1p::Case case_("2-written-untaken-receipt");
    claude_steered(c, "MAIL-WRITTEN. Please read.");
    const std::string written = c.r.receipt(c.id);
    CHECK_V1(!has(written, "DELIVERED") && has(written, "WRITTEN"),
          "written, not taken in: the receipt says WRITTEN, not DELIVERED: " + written);
    c.r.host.say(claude_taken(c.uuid));
    c.r.tick();
    CHECK_V1(has(c.r.receipt(c.id), "DELIVERED"), "taken in: DELIVERED: " + c.r.receipt(c.id));
}

// Written, not taken in, and the person stops bo: the stopped turn ends, and ada's message goes back, held while bo is
// stopped, and is given once after the person's next prompt, which goes first (v1 supervisor.cpp giveBack 1684-1730
// with sync::keptByStop; tests/server/supervisor_test.cpp testBlankSlateDropsGivenBackSteers, notes_test.cpp
// stopStaysStopped). Its receipt says it is held for the person (STOPPED), not DELIVERED: the row's words, which go
// past v1 (v1.0.80 says DELIVERED here; no v1 test pins it).
void stop_written_untaken_case() {
    ClaudeSteered c;
    v1p::Case case_("2-stop-written-untaken");
    claude_steered(c, "MAIL-STOP-UNTAKEN. Please read.");
    SETUP(c.r.person_stop(), "the person's stop");
    // Claude answers the interrupt; the first result is the pre-steer boundary, the second ends the turn.
    c.r.host.say(claude_result());
    c.r.tick();
    c.r.host.say(claude_result());
    for (int i = 0; i < 4; ++i) c.r.tick();
    c.r.clock.advance(20'000);  // past the steer's 15 s wait for Claude's ack (adapters.h kClaudeSteerAckTimeoutMs)
    for (int i = 0; i < 4; ++i) c.r.tick();
    SETUP(c.r.bo_turn() == 0, "the stopped turn ended");
    const std::string held = c.r.receipt(c.id);
    CHECK_V1(!has(held, "DELIVERED") && has(held, "STOPPED"), "held for the person, not DELIVERED: " + held);
    CHECK_V1(c.r.host.count(c.body) == 1, "not written again while bo is stopped");
    const std::size_t mark = c.r.host.written.size();
    SETUP(c.r.person_prompt("PERSON-TWO. go on"), "the person's prompt");
    for (int i = 0; i < 12; ++i) {
        if (c.r.bo_turn() != 0) c.r.host.say(claude_result());
        c.r.tick();
    }
    const std::size_t person_at = c.r.host.first("PERSON-TWO", mark);
    const std::size_t mail_at = c.r.host.first(c.body, mark);
    CHECK_V1(c.r.host.count(c.body) == 2, "given again once after the person's prompt (written " +
                                           std::to_string(c.r.host.count(c.body)) + " times in all)");
    CHECK_V1(mail_at < c.r.host.written.size() && person_at < mail_at, "after the person's prompt, which goes first");
}

// Written and taken in, then the person stops bo: it was given; it is never given again (v1 driver.ts:2647-2655, a
// steer taken in is not given back).
void stop_taken_case() {
    ClaudeSteered c;
    v1p::Case case_("2-stop-taken");
    claude_steered(c, "MAIL-STOP-TAKEN. Please read.");
    c.r.host.say(claude_taken(c.uuid));
    c.r.tick();
    SETUP(c.r.person_stop(), "the person's stop");
    c.r.host.say(claude_result({c.uuid}));
    for (int i = 0; i < 4; ++i) c.r.tick();
    SETUP(c.r.bo_turn() == 0, "the stopped turn ended");
    CHECK_V1(has(c.r.receipt(c.id), "DELIVERED"), "DELIVERED: " + c.r.receipt(c.id));
    SETUP(c.r.person_prompt("PERSON-TWO. go on"), "the person's prompt");
    for (int i = 0; i < 12; ++i) {
        if (c.r.bo_turn() != 0) c.r.host.say(claude_result());
        c.r.tick();
    }
    CHECK_V1(c.r.host.count(c.body) == 1, "never given again");
}

// Accepted into the turn but not yet written (bo's Antigravity harness still generating), then the person stops bo.
// It never reached bo, so it is held for the person and its receipt never said DELIVERED; after the person's prompt,
// which goes first, it is given once.
void stop_unwritten_case() {
    Rig r;
    r.harness = dr::Harness::Antigravity;
    v1p::Case case_("2-stop-unwritten");
    SETUP(r.open(), "rig open");
    SETUP(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens");
    const std::string body = "MAIL-STOP-UNWRITTEN. Please read.";
    const std::string id = r.send("Steer", body);
    r.tick();
    SETUP(!id.empty() && r.host.count(body) == 0, "ada's message waits unwritten in bo's turn");
    SETUP(r.person_stop(), "the person's stop");
    acp_end_turn(r, "cancelled");
    for (int i = 0; i < 4; ++i) r.tick();
    SETUP(r.bo_turn() == 0, "the stopped turn ended");
    const std::string held = r.receipt(id);
    CHECK_V1(!has(held, "DELIVERED") && has(held, "STOPPED"), "held for the person, not DELIVERED: " + held);
    const std::size_t mark = r.host.written.size();
    SETUP(r.person_prompt("PERSON-TWO. go on"), "the person's prompt");
    for (int i = 0; i < 12; ++i) {
        if (r.bo_turn() != 0) acp_end_turn(r, "end_turn");
        r.tick();
    }
    CHECK_V1(r.host.count(body) == 1, "given once after the person's prompt (" + std::to_string(r.host.count(body)) + ")");
    const std::size_t mail_at = r.host.first(body, mark);
    CHECK_V1(mail_at < r.host.written.size() && r.host.first("PERSON-TWO", mark) < mail_at,
          "after the person's prompt, which goes first");
}

// Written and never taken in, and bo's turn ends by itself (Claude answers twice without taking it). v1 gives it back
// for bo's next turn, first, as another AI's message (giveBack, Supervisor::stop keeps every untaken item in order):
// that next turn is a peer turn, not the person's.
void turn_ends_untaken_case() {
    ClaudeSteered c;
    v1p::Case case_("2-turn-ends-untaken");
    claude_steered(c, "MAIL-TURN-ENDS. Please read.");
    c.r.host.say(claude_result());
    c.r.tick();
    c.r.host.say(claude_result());
    c.r.tick();
    const auto* s = c.r.bo_snap();
    SETUP(s != nullptr && s->open_turn != 0 && s->open_turn != c.turn, "bo's next turn opened");
    CHECK_V1(c.r.host.count(c.body) == 2, "written once more, in the next turn");
    CHECK_V1(s->open_turn_is_peer, "the next turn is another AI's message, not the person's prompt");
}

// ---- Clause 3: an unknown-stage message is reported without waiting for new mail ----------------------------------------

// bo's bus session does not confirm acceptance (open_session authoritative=false), and nexus dies after bo's driver
// took ada's message and before the bus wrote it delivered: after the restart its stage is Unknown. The sender's
// receipt says so at once; bo is told of it without a new message to bo having to arrive, as a notice: its content is
// never given again (Rowan, 2026-12-22; app/bus/tests/bus_test.cpp:703-704 "neither message automatically replayed").
void unknown_reported_case() {
    Rig r;
    r.bo_authoritative = false;
    v1p::Case case_("3-unknown-reported-without-new-mail");
    SETUP(r.open(), "rig open");
    r.sink->after_deliver = [&r] { r.crash_now(); };
    const std::string body = "MAIL-UNKNOWN. Please read.";
    const std::string id = r.send("Unknown", body);
    SETUP(!id.empty() && r.crashed, "the crash between the driver's accept and the bus's delivered");
    SETUP(r.reboot(), "reboot");
    r.tick();
    SETUP(r.stage(id) == bus::MessageStage::Unknown, "its stage is unknown");
    CHECK_V1(has(r.receipt(id), "UNKNOWN"), "the receipt says so at once: " + r.receipt(id));
    r.settle_mock();
    // Anything written to bo since the restart that names the message (its id is in the notice), with no new message.
    CHECK_V1(r.host.count(id, std::size_t{1}) >= 1, "bo is told of it with no new message to bo");
    CHECK_V1(r.host.count(body, std::size_t{1}) == 0, "and its content is not given again");
}

// ---- Clause 4: a turn's end is matched to its turn id, as v1 matches it -----------------------------------------------

void mock_turn(Rig& r) {
    SETUP(r.open(), "rig open");
    SETUP(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens");
    SETUP(r.bo_turn() != 0, "bo's turn is open");
}

// A done naming a turn that is not open is a protocol break in v1: the open turn is abandoned and the driver ended
// (src/server/supervisor.cpp:1501-1503; tests/server/supervisor_test.cpp testProtocol 270-285).
void done_other_turn_case() {
    Rig r;
    v1p::Case case_("4-done-other-turn");
    mock_turn(r);
    const std::uint64_t t = r.bo_turn();
    proto::Done done;
    done.turn = t + 7;
    done.outcome = proto::Outcome::Ok;
    r.host.say(proto::encode_driver_message(done));
    for (int i = 0; i < 3; ++i) r.tick();
    CHECK_V1(r.bo_turn() == 0, "the open turn is abandoned");
    CHECK_V1(!r.bo_snap()->driver_alive, "and the driver is ended");
}

// An error naming a turn that is not open is dropped (v1 supervisor.cpp:1391; supervisor_test.cpp testProtocol
// 286-292); one naming the open turn fails it (:1374-1390).
void error_other_turn_case() {
    Rig r;
    v1p::Case case_("4-error-other-turn");
    mock_turn(r);
    const std::uint64_t t = r.bo_turn();
    proto::Error err;
    err.cause = "an old turn's failure";
    err.code = proto::ErrorCode::Harness;
    err.turn = t + 7;
    r.host.say(proto::encode_driver_message(err));
    r.tick();
    CHECK_V1(r.bo_turn() == t, "the open turn stays open");
    CHECK_V1(!r.bo_snap()->last_turn_errored, "and is not marked failed");
    err.turn = t;
    r.host.say(proto::encode_driver_message(err));
    r.tick();
    CHECK_V1(r.bo_turn() == 0 && r.bo_snap()->last_turn_errored, "an error naming the open turn fails it (control)");
}

// An error that names no turn is the driver's notice, not the end of the open turn (v1 supervisor.cpp:1371-1373); the
// turn's own done ends it.
void error_no_turn_case() {
    Rig r;
    v1p::Case case_("4-error-no-turn");
    mock_turn(r);
    const std::uint64_t t = r.bo_turn();
    proto::Error err;
    err.cause = "the driver's own trouble";
    err.code = proto::ErrorCode::Harness;
    r.host.say(proto::encode_driver_message(err));
    r.tick();
    CHECK_V1(r.bo_turn() == t, "the open turn stays open");
    proto::Done done;
    done.turn = t;
    done.outcome = proto::Outcome::Ok;
    r.host.say(proto::encode_driver_message(done));
    r.tick();
    CHECK_V1(r.bo_turn() == 0, "its own done ends it (control)");
}

// bo's Grok turn, opened by the person, with ada's message steered into it (Grok's _x.ai/interject): the ids of the
// turn's session/prompt call and of the steer's call.
void grok_steered_turn(Rig& r, std::uint64_t& prompt_id, std::uint64_t& steer_id) {
    r.harness = dr::Harness::Grok;
    SETUP(r.open(), "rig open");
    SETUP(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens");
    SETUP(r.bo_turn() != 0, "bo's turn is open");
    const auto pid = last_prompt_id(r.host);
    SETUP(pid.has_value(), "the turn's session/prompt call has its id");
    prompt_id = *pid;
    const std::string id = r.send("Steer", "MAIL-INTERJECT. Please read.");
    r.tick();
    SETUP(!id.empty(), "ada's send");
    const std::size_t at = r.host.first("MAIL-INTERJECT");
    SETUP(at < r.host.written.size() && has(r.host.written[at].line, "_x.ai/interject"),
               "ada's message was written as an interject call");
    const auto sid = json_id(r.host.written[at].line);
    SETUP(sid.has_value() && *sid != prompt_id, "the interject call has its own id");
    steer_id = *sid;
}

// The harness refuses the steer's call: that is the steer's answer, not the turn's (v1 drivers/rpc/nexus_rpc/
// driver.py:472-503, a steer's answer marks it taken or refused and the turn reads on). The turn's own answer ends it.
void acp_steer_refused_case() {
    Rig r;
    v1p::Case case_("4-acp-steer-refused");
    std::uint64_t pid = 0, sid = 0;
    grok_steered_turn(r, pid, sid);
    const std::uint64_t t = r.bo_turn();
    r.host.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(sid) +
               R"(,"error":{"code":-32603,"message":"interject refused"}})");
    r.tick();
    CHECK_V1(r.bo_turn() == t, "the open turn stays open");
    CHECK_V1(!r.bo_snap()->last_turn_errored, "and is not marked failed");
    acp_end_turn(r, "end_turn");
    r.tick();
    // It ends, and what the harness refused opens the next turn (v1 driver.py:472-503: "it stays, for the next turn").
    CHECK_V1(r.bo_turn() != t && !r.bo_snap()->last_turn_errored, "its own answer ends it (control)");
}

// The harness answers the steer's call: the steer's answer, not the turn's end (v1 driver.py:472-503).
void acp_steer_answered_case() {
    Rig r;
    v1p::Case case_("4-acp-steer-answered");
    std::uint64_t pid = 0, sid = 0;
    grok_steered_turn(r, pid, sid);
    const std::uint64_t t = r.bo_turn();
    r.host.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(sid) + R"(,"result":{"stopReason":"end_turn"}})");
    r.tick();
    CHECK_V1(r.bo_turn() == t, "the open turn stays open");
    acp_end_turn(r, "end_turn");
    r.tick();
    CHECK_V1(r.bo_turn() == 0, "its own answer ends it (control)");
}

// An answer with an id no call used fails the turn: v1 raises "The harness returned an unexpected response ID."
// (driver.py:539-540), as an error answer and as a result answer alike. For an error v2 says the harness's own words.
void acp_stray_answer_case(bool error_form) {
    Rig r;
    v1p::Case case_(error_form ? "4-acp-stray-error" : "4-acp-stray-result");
    std::uint64_t pid = 0, sid = 0;
    grok_steered_turn(r, pid, sid);
    const std::uint64_t t = r.bo_turn();
    const std::uint64_t stray = std::max(pid, sid) + 1000;
    r.host.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(stray) +
               (error_form ? R"(,"error":{"code":-32603,"message":"no such call"}})"
                           : R"(,"result":{"stopReason":"end_turn"}})"));
    r.tick();
    CHECK_V1(r.bo_turn() != t, "the turn ends");
    bool failed = false;  // in the conversation: the next turn's open clears the snapshot's own fields
    for (const auto& item : r.bo_snap()->transcript)
        failed = failed || has(item.text, error_form ? "no such call" : "unexpected response ID");
    CHECK_V1(failed, "failed, not completed");
    // The steer nobody answered goes back, as at any turn's end, and opens the next one (v1 supervisor.cpp:2155 giveBack).
    CHECK_V1(r.host.count("MAIL-INTERJECT") == 2 && r.bo_turn() == t + 1, "ada's message, which it did not take, is the next turn's");
}

}  // namespace

int main() {
    v1p::card("v1_parity_exactly_once");
    v1p::expected_fail(kExpectedFail);
    // Clause 1.
    crash_sweep();
    steer_unwritten_then_crash_case();
    // Clause 2.
    written_untaken_receipt_case();
    stop_written_untaken_case();
    stop_taken_case();
    stop_unwritten_case();
    turn_ends_untaken_case();
    // Clause 3.
    unknown_reported_case();
    // Clause 4.
    done_other_turn_case();
    error_other_turn_case();
    error_no_turn_case();
    acp_steer_refused_case();
    acp_steer_answered_case();
    acp_stray_answer_case(true);
    acp_stray_answer_case(false);
    // Every Rig is torn down by now: each lives in its case's function.
    return v1p::finish();
}
