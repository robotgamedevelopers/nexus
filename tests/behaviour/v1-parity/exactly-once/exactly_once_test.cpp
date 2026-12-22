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
//   4. A turn's end is matched to its turn id: an end or an error that names another turn, or no turn, or another
//      request, does not end the open turn (v1: src/server/supervisor.cpp 1348-1391, 1501-1503;
//      drivers/rpc/nexus_rpc/backends.py 2706, a turn ends on its own session/prompt answer).
// tests/fixtures/v1-parity/exactly-once/README.md has every v1 source and test behind each case.
//
// The objects: DriverSessionManager (app/drivers/sessions.cpp) and BusEngine (app/bus/bus.cpp) on one A2 Store
// (engine::A2StoreBusBackend for the bus) over a store::MemFs, a ManualClock, and a process host of this file's own that
// plays bo's harness. Between them sits EngineSink below, a copy of the engine's coupling (EngineBusWakeSink,
// app/engine/engine.cpp:66-157 at v2 a172a85b1, in that file's anonymous namespace), and Rig::tick, a copy of the
// engine's driver poll and bus dispatch (engine.cpp:3101-3143). The row's product change moves the engine's own into a
// header these cases then use; until then a change to either copy's original must be made here too.
//
// A crash: after it, no write reaches the store (the MemFs fails every write and sync) and none reaches a driver (the
// host refuses), so what the store holds is what a server that died there leaves. Then the store is reopened from what
// was synced, the manager and the bus are opened on it as the engine opens them (open(false): no
// simulate_restart_recovery), and bo's driver is started again.
//
// No real time, no sockets, no processes, no files: everything is in memory. Each case prints PASS or the checks it
// failed; the last line is the PARITY line the inverse step reads (../expected-fail.tsv holds today's count).

#include "../common/parity_line.h"
#include "app/bus/bus.h"
#include "app/drivers/process.h"
#include "app/drivers/protocol.h"
#include "app/drivers/sessions.h"
#include "app/engine/engine.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <limits>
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
// v1's receipt for it until then (src/sync/hub.cpp:2342-2344).
constexpr std::string_view kGivesItAgain = "nexus gives it again";

long long g_passed = 0;
long long g_failed = 0;
std::string g_case;
bool g_case_ok = true;

void check(bool ok, const std::string& what) {
    if (ok) {
        ++g_passed;
        return;
    }
    ++g_failed;
    g_case_ok = false;
    std::fprintf(stderr, "FAIL %s: %s\n", g_case.c_str(), what.c_str());
}

// A step the case needs before it can state anything (a session that would not open, a turn that would not start).
// It counts as a failed check, named SETUP, and the case stops there.
bool setup(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failed;
        g_case_ok = false;
        std::fprintf(stderr, "FAIL %s: SETUP %s\n", g_case.c_str(), what.c_str());
    }
    return ok;
}

void start_case(const std::string& name) {
    g_case = name;
    g_case_ok = true;
}

void end_case() { std::printf("%s %s\n", g_case_ok ? "PASS" : "FAIL", g_case.c_str()); }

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

// ---- The engine's coupling of the bus to the driver manager (a copy; see the head of this file) ------------------------

class EngineSink final : public bus::WakeSink {
public:
    EngineSink(dr::DriverSessionManager& drivers, bus::Clock& clock) : drivers_(drivers), clock_(clock) {}

    // Called once the driver manager has answered, before the bus writes what the answer means.
    std::function<void()> after_deliver;

    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        bus::WakeDeliveryOutcome out = deliver_as_engine(req);
        if (after_deliver) after_deliver();
        return out;
    }

    ReconcileProbe probe_attempt(std::uint64_t session_id, std::uint64_t, const std::string&) override {
        const std::string sid = std::to_string(session_id);
        const dr::SessionSnapshot* snap = drivers_.session(sid);
        if (snap == nullptr || !snap->driver_alive || snap->driver_down) {
            return ReconcileProbe::ConfirmedNotAccepted;
        }
        return ReconcileProbe::StillPending;
    }

private:
    bus::WakeDeliveryOutcome deliver_as_engine(const bus::WakeDeliveryRequest& req) {
        bus::WakeDeliveryOutcome out;
        const std::string sid = resolve_session_id(req.session_id, req.recipient_ai);
        if (sid.empty()) {
            out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
            out.detail = "no driver session for " + req.recipient_ai + "." + std::to_string(req.session_id);
            return out;
        }
        const dr::SessionSnapshot* snap = drivers_.session(sid);
        if (snap && (snap->stopped_by_person ||
                     (snap->open_turn == 0 && !snap->queue.empty() &&
                      !snap->queue.front().is_peer && !snap->queue.front().is_wake))) {
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = "waiting for the person's prompt: " + sid;
            return out;
        }
        if (snap == nullptr || !snap->driver_alive || snap->driver_down) {
            out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
            out.detail = "driver session offline: " + sid;
            return out;
        }
        if (snap->open_turn != 0) {
            if (req.is_turn_open_steer) {
                const auto s = drivers_.steer_open_turn(sid, req.prompt, /*person=*/false);
                if (s.is_ok()) {
                    out.kind = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
                    out.vendor_turn_id = "turn-" + sid + "-" + std::to_string(snap->open_turn);
                    out.detail = "steered open driver turn " + sid;
                    return out;
                }
                out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
                out.detail = s.message();
                return out;
            }
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = "driver turn already open: " + sid;
            return out;
        }
        if (!snap->credits.can_auto_send(clock_.now_ms(), snap->config.harness, snap->config.account_has_fallback)) {
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = "driver session held for credits: " + sid;
            return out;
        }
        std::uint64_t turn_id = 0;
        const auto s = drivers_.submit_prompt(sid, req.prompt, &turn_id, /*is_peer=*/req.peer_talk);
        if (s.is_ok() && turn_id != 0) {
            out.kind = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
            out.vendor_turn_id = "turn-" + sid + "-" + std::to_string(turn_id);
            out.detail = "delivered to driver session " + sid;
            return out;
        }
        if (s.code() == dr::Status::Code::Conflict || turn_id == 0) {
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = s.message().empty() ? "driver busy" : s.message();
            return out;
        }
        out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
        out.detail = s.message();
        return out;
    }

    std::string resolve_session_id(std::uint64_t session_id, const std::string& recipient_ai) const {
        if (session_id != 0) {
            const std::string exact = std::to_string(session_id);
            if (drivers_.session(exact) != nullptr) return exact;
        }
        const std::string target_low = bus::ascii_lower(recipient_ai);
        std::string fallback;
        for (const auto& id : drivers_.session_ids()) {
            const dr::SessionSnapshot* snap = drivers_.session(id);
            if (snap == nullptr) continue;
            if (bus::ascii_lower(snap->config.ai_name) != target_low) continue;
            if (snap->driver_alive && !snap->driver_down) return id;
            if (fallback.empty()) fallback = id;
        }
        return fallback;
    }

    dr::DriverSessionManager& drivers_;
    bus::Clock& clock_;
};

dr::Status pass_through_wall(const dr::SessionConfig&, const dr::HarnessLaunchOptions&, std::vector<std::string>&,
                             std::vector<int>&) {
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
        opts.auto_dispatch = true;  // as the engine opens it (engine.cpp:1943)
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
        cfg.account_home = "/srv/fixture-account";
        cfg.include_project_tools = false;
        if (!drv->create_or_update_session(cfg).is_ok()) return false;
        if (!drv->start_driver(bo_id).is_ok()) return false;
        tick();
        return true;
    }

    // From the next durable sync on (after `after` more), nothing the server writes lands anywhere.
    void crash_after_syncs(std::size_t after) {
        syncs = 0;
        mem.set_step_observer([this, after](const char* what, const std::string&) {
            if (std::string_view(what) != "sync" || crashed) return;
            if (++syncs >= after) crash_now();
        });
    }

    void crash_now() {
        crashed = true;
        host.server_dead = true;
        mem.fail_next_write(1 << 30);
        mem.fail_next_sync(1 << 30);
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
            if (const auto at = json.find(marker); at != std::string::npos) {
                const char* b = json.data() + at + marker.size();
                (void)std::from_chars(b, json.data() + json.size(), recorded_open_turn);
            }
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
    // dispatch (engine.cpp:3101-3143).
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

    std::string receipt(const std::string& id) const { return bus->delivery_status("ada", id); }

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

    // The person's /stop in bo's tab, as the engine applies it (apply_slash_command, engine.cpp:2455-2478).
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

std::size_t crash_points() {
    Rig r;
    start_case("1-idle-crash-points");
    if (!setup(r.open(), "rig open")) {
        end_case();
        return 0;
    }
    r.crash_after_syncs(std::numeric_limits<std::size_t>::max());  // counts, never crashes
    const std::string id = idle_send(r, "MAIL-IDLE-CLEAN. Please read.");
    const std::size_t n = r.syncs;
    check(!id.empty() && has(r.receipt(id), "DELIVERED"), "with no crash, the send ends DELIVERED: " + r.receipt(id));
    check(n > 0, "the send writes to the store");
    end_case();
    return n;
}

void crash_after_write_case(std::size_t k) {
    Rig r;
    start_case("1-idle-crash-after-write-" + std::to_string(k));
    if (!setup(r.open(), "rig open")) return end_case();
    const std::string body = "MAIL-IDLE-" + std::to_string(k) + ". Please read.";
    r.crash_after_syncs(k);
    const std::string id = idle_send(r, body);
    if (!setup(r.crashed, "the crash came")) return end_case();
    const std::size_t before_writes = r.host.count(body, std::size_t{0});
    if (!setup(r.reboot(), "reboot")) return end_case();
    if (id.empty() || !r.stage(id).has_value()) {
        // Its send never committed: not the bus's to give.
        check(r.host.count(body, std::size_t{1}) == 0, "a send that never committed is not given after the restart");
        return end_case();
    }
    const bool cut = before_writes > 0 && r.recorded_open_turn != 0;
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
    check(before_writes + after_writes >= 1, "the message reaches bo (written " + std::to_string(before_writes) +
                                                 " times before the crash, " + std::to_string(after_writes) + " after)");
    check(after_writes <= 1, "after the restart it is written to bo at most once (" + std::to_string(after_writes) +
                                 ")");
    if (before_writes > 0 && !cut) {
        check(after_writes == 0, "given in a turn that ended before the crash: never given again (" +
                                     std::to_string(after_writes) + ")");
    }
    if (cut) {
        check(after_writes == 1, "the turn the restart cut gives it again (" + std::to_string(after_writes) + ")");
        check(after_marked == 1, "and that writing says it is given again");
        check(!has(first_receipt, "DELIVERED") && has(first_receipt, kGivesItAgain),
              "until then the receipt says nexus gives it again: " + first_receipt);
    }
    check(has(r.receipt(id), "DELIVERED"), "once bo's turns are done the receipt says DELIVERED: " + r.receipt(id));
    end_case();
}

// ada's message is steered into bo's running turn (bo's Antigravity harness, still generating its prompt, so the steer
// waits in the driver unwritten), and nexus dies before the driver writes it. v1 writes into a turn only what goes at
// once (supervisor.cpp:1763-1816 into) and keeps the rest durably in the driver's waiting list (hub.cpp:1848-1858), so
// what the bus has marked is on disk. After the restart: given to bo once, and never DELIVERED before it was written.
void steer_unwritten_then_crash_case() {
    Rig r;
    r.harness = dr::Harness::Antigravity;
    start_case("1-steer-unwritten-then-crash");
    if (!setup(r.open(), "rig open")) return end_case();
    if (!setup(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens")) return end_case();
    if (!setup(r.bo_turn() != 0, "bo's turn is open")) return end_case();
    const std::string body = "MAIL-STEER-UNWRITTEN. Please read.";
    const std::string id = r.send("Steer", body);
    r.tick();
    if (!setup(!id.empty(), "ada's send")) return end_case();
    if (!setup(r.host.count(body) == 0, "the steer waits unwritten (Antigravity still generating)")) return end_case();
    const std::string before = r.receipt(id);
    check(!has(before, "DELIVERED"), "not DELIVERED while no line of it reached bo: " + before);
    r.crash_now();
    if (!setup(r.reboot(), "reboot")) return end_case();
    for (int i = 0; i < 12; ++i) {
        r.tick();
        if (const auto t = r.bo_turn(); t != 0) {
            r.host.say(R"({"jsonrpc":"2.0","id":999999,"result":{"stopReason":"end_turn"}})");
        }
    }
    check(r.host.count(body) == 1, "given to bo once after the restart (" + std::to_string(r.host.count(body)) + ")");
    end_case();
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
bool claude_steered(ClaudeSteered& c, const std::string& body) {
    c.r.harness = dr::Harness::Claude;
    if (!setup(c.r.open(), "rig open")) return false;
    if (!setup(c.r.person_prompt("PERSON-ONE. work on it"), "person's turn opens")) return false;
    c.turn = c.r.bo_turn();
    if (!setup(c.turn != 0, "bo's turn is open")) return false;
    c.body = body;
    c.id = c.r.send("Steer", body);
    c.r.tick();
    if (!setup(!c.id.empty(), "ada's send")) return false;
    const std::size_t at = c.r.host.first(body);
    if (!setup(at < c.r.host.written.size(), "the steer line was written to bo")) return false;
    c.uuid = json_str(c.r.host.written[at].line, "uuid");
    return setup(!c.uuid.empty(), "the steer line carries its uuid");
}

// Written into the turn and not yet taken in by Claude: v1.0.80 says WRITTEN, not DELIVERED (hub.cpp:2314-2318,
// 9aa0d3be4; tests/server/notes_test.cpp heldTurnShownWhileItTalks), and DELIVERED once the harness takes it in.
void written_untaken_receipt_case() {
    ClaudeSteered c;
    start_case("2-written-untaken-receipt");
    if (!claude_steered(c, "MAIL-WRITTEN. Please read.")) return end_case();
    const std::string written = c.r.receipt(c.id);
    check(!has(written, "DELIVERED") && has(written, "WRITTEN"),
          "written, not taken in: the receipt says WRITTEN, not DELIVERED: " + written);
    c.r.host.say(claude_taken(c.uuid));
    c.r.tick();
    check(has(c.r.receipt(c.id), "DELIVERED"), "taken in: DELIVERED: " + c.r.receipt(c.id));
    end_case();
}

// Written, not taken in, and the person stops bo: the stopped turn ends, and ada's message goes back, held while bo is
// stopped, and is given once after the person's next prompt, which goes first (v1 supervisor.cpp giveBack 1684-1730
// with sync::keptByStop; tests/server/supervisor_test.cpp testBlankSlateDropsGivenBackSteers, notes_test.cpp
// stopStaysStopped). Its receipt says it is held for the person (STOPPED), not DELIVERED: the row's words, which go
// past v1 (v1.0.80 says DELIVERED here; no v1 test pins it).
void stop_written_untaken_case() {
    ClaudeSteered c;
    start_case("2-stop-written-untaken");
    if (!claude_steered(c, "MAIL-STOP-UNTAKEN. Please read.")) return end_case();
    if (!setup(c.r.person_stop(), "the person's stop")) return end_case();
    // Claude answers the interrupt; the first result is the pre-steer boundary, the second ends the turn.
    c.r.host.say(claude_result());
    c.r.tick();
    c.r.host.say(claude_result());
    for (int i = 0; i < 4; ++i) c.r.tick();
    c.r.clock.advance(20'000);  // past the steer's 15 s wait for Claude's ack (adapters.h kClaudeSteerAckTimeoutMs)
    for (int i = 0; i < 4; ++i) c.r.tick();
    if (!setup(c.r.bo_turn() == 0, "the stopped turn ended")) return end_case();
    const std::string held = c.r.receipt(c.id);
    check(!has(held, "DELIVERED") && has(held, "STOPPED"), "held for the person, not DELIVERED: " + held);
    check(c.r.host.count(c.body) == 1, "not written again while bo is stopped");
    const std::size_t mark = c.r.host.written.size();
    if (!setup(c.r.person_prompt("PERSON-TWO. go on"), "the person's prompt")) return end_case();
    for (int i = 0; i < 12; ++i) {
        if (c.r.bo_turn() != 0) c.r.host.say(claude_result());
        c.r.tick();
    }
    const std::size_t person_at = c.r.host.first("PERSON-TWO", mark);
    const std::size_t mail_at = c.r.host.first(c.body, mark);
    check(c.r.host.count(c.body) == 2, "given again once after the person's prompt (written " +
                                           std::to_string(c.r.host.count(c.body)) + " times in all)");
    check(mail_at < c.r.host.written.size() && person_at < mail_at, "after the person's prompt, which goes first");
    end_case();
}

// Written and taken in, then the person stops bo: it was given; it is never given again (v1 driver.ts:2647-2655, a
// steer taken in is not given back).
void stop_taken_case() {
    ClaudeSteered c;
    start_case("2-stop-taken");
    if (!claude_steered(c, "MAIL-STOP-TAKEN. Please read.")) return end_case();
    c.r.host.say(claude_taken(c.uuid));
    c.r.tick();
    if (!setup(c.r.person_stop(), "the person's stop")) return end_case();
    c.r.host.say(claude_result({c.uuid}));
    for (int i = 0; i < 4; ++i) c.r.tick();
    if (!setup(c.r.bo_turn() == 0, "the stopped turn ended")) return end_case();
    check(has(c.r.receipt(c.id), "DELIVERED"), "DELIVERED: " + c.r.receipt(c.id));
    if (!setup(c.r.person_prompt("PERSON-TWO. go on"), "the person's prompt")) return end_case();
    for (int i = 0; i < 12; ++i) {
        if (c.r.bo_turn() != 0) c.r.host.say(claude_result());
        c.r.tick();
    }
    check(c.r.host.count(c.body) == 1, "never given again");
    end_case();
}

// Accepted into the turn but not yet written (bo's Antigravity harness still generating), then the person stops bo.
// It never reached bo, so it is held for the person and its receipt never said DELIVERED; after the person's prompt,
// which goes first, it is given once.
void stop_unwritten_case() {
    Rig r;
    r.harness = dr::Harness::Antigravity;
    start_case("2-stop-unwritten");
    if (!setup(r.open(), "rig open")) return end_case();
    if (!setup(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens")) return end_case();
    const std::string body = "MAIL-STOP-UNWRITTEN. Please read.";
    const std::string id = r.send("Steer", body);
    r.tick();
    if (!setup(!id.empty() && r.host.count(body) == 0, "ada's message waits unwritten in bo's turn")) return end_case();
    if (!setup(r.person_stop(), "the person's stop")) return end_case();
    r.host.say(R"({"jsonrpc":"2.0","id":999999,"result":{"stopReason":"cancelled"}})");
    for (int i = 0; i < 4; ++i) r.tick();
    if (!setup(r.bo_turn() == 0, "the stopped turn ended")) return end_case();
    const std::string held = r.receipt(id);
    check(!has(held, "DELIVERED") && has(held, "STOPPED"), "held for the person, not DELIVERED: " + held);
    const std::size_t mark = r.host.written.size();
    if (!setup(r.person_prompt("PERSON-TWO. go on"), "the person's prompt")) return end_case();
    for (int i = 0; i < 12; ++i) {
        if (r.bo_turn() != 0) r.host.say(R"({"jsonrpc":"2.0","id":999998,"result":{"stopReason":"end_turn"}})");
        r.tick();
    }
    check(r.host.count(body) == 1, "given once after the person's prompt (" + std::to_string(r.host.count(body)) + ")");
    const std::size_t mail_at = r.host.first(body, mark);
    check(mail_at < r.host.written.size() && r.host.first("PERSON-TWO", mark) < mail_at,
          "after the person's prompt, which goes first");
    end_case();
}

// Written and never taken in, and bo's turn ends by itself (Claude answers twice without taking it). v1 gives it back
// for bo's next turn, first, as another AI's message (giveBack, Supervisor::stop keeps every untaken item in order):
// that next turn is a peer turn, not the person's.
void turn_ends_untaken_case() {
    ClaudeSteered c;
    start_case("2-turn-ends-untaken");
    if (!claude_steered(c, "MAIL-TURN-ENDS. Please read.")) return end_case();
    c.r.host.say(claude_result());
    c.r.tick();
    c.r.host.say(claude_result());
    c.r.tick();
    const auto* s = c.r.bo_snap();
    if (!setup(s != nullptr && s->open_turn != 0 && s->open_turn != c.turn, "bo's next turn opened")) return end_case();
    check(c.r.host.count(c.body) == 2, "written once more, in the next turn");
    check(s->open_turn_is_peer, "the next turn is another AI's message, not the person's prompt");
    end_case();
}

// ---- Clause 3: an unknown-stage message is reported without waiting for new mail ----------------------------------------

// bo's bus session does not confirm acceptance (open_session authoritative=false), and nexus dies after bo's driver
// took ada's message and before the bus wrote it delivered: after the restart its stage is Unknown. The sender's
// receipt says so at once; bo is told of it without a new message to bo having to arrive.
void unknown_reported_case() {
    Rig r;
    r.bo_authoritative = false;
    start_case("3-unknown-reported-without-new-mail");
    if (!setup(r.open(), "rig open")) return end_case();
    r.sink->after_deliver = [&r] { r.crash_now(); };
    const std::string body = "MAIL-UNKNOWN. Please read.";
    const std::string id = r.send("Unknown", body);
    if (!setup(!id.empty() && r.crashed, "the crash between the driver's accept and the bus's delivered")) return end_case();
    if (!setup(r.reboot(), "reboot")) return end_case();
    r.tick();
    if (!setup(r.stage(id) == bus::MessageStage::Unknown, "its stage is unknown")) return end_case();
    check(has(r.receipt(id), "UNKNOWN"), "the receipt says so at once: " + r.receipt(id));
    r.settle_mock();
    // Anything written to bo since the restart that names the message (its id is in the notice), with no new message.
    check(r.host.count(id, std::size_t{1}) >= 1, "bo is told of it with no new message to bo");
    end_case();
}

// ---- Clause 4: a turn's end is matched to its turn id ------------------------------------------------------------------

bool mock_turn(Rig& r) {
    if (!setup(r.open(), "rig open")) return false;
    if (!setup(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens")) return false;
    return setup(r.bo_turn() != 0, "bo's turn is open");
}

// A done naming a turn that is not open does not end the open one (v1 supervisor.cpp:1501-1503 refuses it).
void done_other_turn_case() {
    Rig r;
    start_case("4-done-other-turn");
    if (!mock_turn(r)) return end_case();
    const std::uint64_t t = r.bo_turn();
    proto::Done done;
    done.turn = t + 7;
    done.outcome = proto::Outcome::Ok;
    r.host.say(proto::encode_driver_message(done));
    r.tick();
    check(r.bo_turn() == t, "the open turn stays open");
    end_case();
}

// An error naming a turn that is not open is dropped (v1 supervisor.cpp:1391; supervisor_test.cpp testProtocol
// 286-292).
void error_other_turn_case() {
    Rig r;
    start_case("4-error-other-turn");
    if (!mock_turn(r)) return end_case();
    const std::uint64_t t = r.bo_turn();
    proto::Error err;
    err.cause = "an old turn's failure";
    err.code = proto::ErrorCode::Harness;
    err.turn = t + 7;
    r.host.say(proto::encode_driver_message(err));
    r.tick();
    check(r.bo_turn() == t, "the open turn stays open");
    check(!r.bo_snap()->last_turn_errored, "and is not marked failed");
    end_case();
}

// An error that names no turn is the driver's notice, not the end of the open turn (v1 supervisor.cpp:1371-1373: no
// turn, a Notice and a problem; only an error naming the open turn fails it).
void error_no_turn_case() {
    Rig r;
    start_case("4-error-no-turn");
    if (!mock_turn(r)) return end_case();
    const std::uint64_t t = r.bo_turn();
    proto::Error err;
    err.cause = "the driver's own trouble";
    err.code = proto::ErrorCode::Harness;
    r.host.say(proto::encode_driver_message(err));
    r.tick();
    check(r.bo_turn() == t, "the open turn stays open");
    end_case();
}

// bo's Grok turn, opened by the person; the id of its session/prompt call.
bool grok_turn(Rig& r, std::uint64_t& prompt_id) {
    r.harness = dr::Harness::Grok;
    if (!setup(r.open(), "rig open")) return false;
    if (!setup(r.person_prompt("PERSON-ONE. work on it"), "person's turn opens")) return false;
    if (!setup(r.bo_turn() != 0, "bo's turn is open")) return false;
    const std::size_t at = r.host.first("PERSON-ONE");
    if (!setup(at < r.host.written.size(), "the prompt line was written")) return false;
    const auto id = json_id(r.host.written[at].line);
    if (!setup(id.has_value(), "the prompt line has its id")) return false;
    prompt_id = *id;
    return true;
}

// An ACP error answer to another request (not the turn's session/prompt) does not end or fail the turn: v1's rpc driver
// matches every answer to its call by id, and a turn ends on its own session/prompt answer (backends.py:2706).
void acp_error_other_request_case() {
    Rig r;
    start_case("4-acp-error-other-request");
    std::uint64_t pid = 0;
    if (!grok_turn(r, pid)) return end_case();
    const std::uint64_t t = r.bo_turn();
    r.host.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(pid + 1000) +
               R"(,"error":{"code":-32603,"message":"another call refused"}})");
    r.tick();
    check(r.bo_turn() == t, "the open turn stays open");
    check(!r.bo_snap()->last_turn_errored, "and is not marked failed");
    end_case();
}

// An ACP stopReason answer that is not the turn's session/prompt answer does not end the turn; the turn's own does.
void acp_end_other_request_case() {
    Rig r;
    start_case("4-acp-end-other-request");
    std::uint64_t pid = 0;
    if (!grok_turn(r, pid)) return end_case();
    const std::uint64_t t = r.bo_turn();
    r.host.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(pid + 1000) + R"(,"result":{"stopReason":"end_turn"}})");
    r.tick();
    check(r.bo_turn() == t, "the open turn stays open");
    r.host.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(pid) + R"(,"result":{"stopReason":"end_turn"}})");
    r.tick();
    check(r.bo_turn() == 0, "its own answer ends it");
    end_case();
}

}  // namespace

int main() {
    // Clause 1, at every durable write of an idle send and its turn.
    const std::size_t points = crash_points();
    for (std::size_t k = 1; k <= points; ++k) crash_after_write_case(k);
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
    acp_error_other_request_case();
    acp_end_other_request_case();

    parity_line("v1_parity_exactly_once", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
