// Row 3.8 (t-sp-after-commit), part 2, area bus: the restart half of BUS-1 / ENG-1 (audit 06 M1).
//
// A delivery's finish is refused by a sticky store failure (MemFs::fail_next_write, armed after the driver's answer
// and before the finish commit; the A2 store then refuses every write until it is reopened, so the engine fails stop),
// and the server restarts: the store, the driver session manager and the bus are opened again from what is durable.
// The kept answer is gone with the old bus, the take is still TakenPending, and the engine's own sink
// (app/engine/bus_wake_sink.h) answers the bus's probe from the driver's record (app/drivers/bus_given.h).
//
// The record is stored before the prompt's line is written, so for a turn or a steer it cannot say whether the driver
// had the line: the message is Unknown, and the AI is told of it as one it may have had: at once by the engine's tick
// (row 2.10, WakeSink::tell), or with the tab's next mail where only that tab is dispatched, as here. A prompt in the
// driver's queue is the driver's.
//
// What would be wrong: a message the driver may have had given again as if it were new (the probe of before, by
// liveness: Fault::ProbeByLiveness is the negative control and must do that), one that never reached the driver told
// DELIVERED and lost (evidence taken as proof), or one it never took left undelivered (a probe that trusts a stale
// attempt of the same tab).
//
// v1 (the spec, v1.0.80): a pass holds what it tells the drivers until its batch is durable (src/server/pass.h:1-24,
// Drivers::release at src/server/drivers.cpp:2475-2540), and fails stop when the store fails (src/server/server.cpp:
// 3180-3195; src/store/store.cpp:805, 845 refuse every later write), so the driver is never given what the store lost.
//
// Unit test: MemFs store, MockProcessHost (no driver process), bus::ManualClock, no sockets or network. Made-up names.
#include "app/bus/bus.h"
#include "app/drivers/bus_given.h"
#include "app/drivers/child_process.h"
#include "app/drivers/sessions.h"
#include "app/engine/bus_wake_sink.h"
#include "app/engine/engine.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace engine = nexus::app::engine;
namespace store = nexus::app::store;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line, const std::string& detail = {}) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s%s%s\n", line, expr, detail.empty() ? "" : "\n  got: ", detail.c_str());
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)
#define CHECK_D(x, d) check(static_cast<bool>(x), #x, __LINE__, (d))

constexpr const char* kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a5";
constexpr const char* kDir = "/bus-deliver-restart";

// A MemFs whose directory sync fails while fail_dir_sync is set: a commit then lands and answers Uncertain.
class DirSyncFailFs final : public store::MemFs {
public:
    bool fail_dir_sync = false;
    store::Status sync_dir(const std::string& dir) override {
        if (fail_dir_sync) return store::Status::failed("made-up directory sync failure");
        return store::MemFs::sync_dir(dir);
    }
};

constexpr const char* kMayHave = "has unknown status and may have been accepted before driver exit";

// The engine's sink, with MemFs's next write refused once the driver has answered: the bus's next commit, the finish
// (BusEngine::record_finish_locked), then fails and the store refuses every write after it.
class FinishFaultSink final : public bus::WakeSink {
public:
    FinishFaultSink(bus::WakeSink& inner, store::MemFs& fs) : inner_(inner), fs_(fs) {}
    bool arm = false;
    int armed = 0;
    DirSyncFailFs* uncertain_give = nullptr;  // set: the driver's own commit of this delivery is uncertain
    std::vector<bus::WakeDeliveryRequest> requests;
    std::vector<bus::WakeDeliveryOutcome::Kind> answers;

    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        requests.push_back(req);
        if (uncertain_give != nullptr) uncertain_give->fail_dir_sync = true;
        bus::WakeDeliveryOutcome out = inner_.deliver(req);
        answers.push_back(out.kind);
        if (arm) {
            arm = false;
            ++armed;
            fs_.fail_next_write(1);
        }
        return out;
    }
    ReconcileProbe probe_attempt(std::uint64_t s, std::uint64_t a, const std::string& m) override {
        return inner_.probe_attempt(s, a, m);
    }

private:
    bus::WakeSink& inner_;
    store::MemFs& fs_;
};

// One server's worth of objects over a MemFs that outlives them (a restart drops them all and opens them again).
// Member order is destruction order reversed: the bus goes first, then the sinks, the backend, the manager, the store.
struct Server {
    std::unique_ptr<store::Store> st;
    std::unique_ptr<drivers::DriverSessionManager> mgr;
    std::unique_ptr<engine::A2StoreBusBackend> backend;
    bus::ManualClock clock{1'796'000'000'000ull};
    bus::BuiltinSecretScanner scanner;
    std::unique_ptr<engine::EngineBusWakeSink> sink;
    std::unique_ptr<FinishFaultSink> faulty;
    std::unique_ptr<bus::BusEngine> bus;

    bool open(store::MemFs& fs, drivers::ProcessHost& host, engine::EngineBusWakeSink::Fault fault) {
        if (!store::Store::open(fs, kDir, store::OpenOptions{}, st).is_ok() || st == nullptr) return false;
        if (!drivers::DriverSessionManager::open(*st, host, "srv-bus-deliver", "/nx-bus-deliver/home", mgr).is_ok() ||
            mgr == nullptr) {
            return false;
        }
        // As the drivers' own rigs: a stand-in wall, and every made-up AI is the admin seat so the shipped library
        // starts its Mock driver (admin changes only the start decision, not the turn, steer or persist paths).
        mgr->set_wall_wrapper([](const drivers::SessionConfig&, const drivers::HarnessLaunchOptions&,
                                 std::vector<std::string>&, std::vector<int>&) { return drivers::Status::ok(); });
        mgr->set_admin_authority([](const std::string&) { return true; });
        backend = std::make_unique<engine::A2StoreBusBackend>(*st);
        sink = std::make_unique<engine::EngineBusWakeSink>(*mgr, clock, fault);
        faulty = std::make_unique<FinishFaultSink>(*sink, fs);
        bus = std::make_unique<bus::BusEngine>(*backend, clock, scanner, *faulty);
        return true;
    }
};

// A driver whose writes fail while the host says so; the lines it took are kept by the host, and it says what the host
// queued for it.
class FailingWritesHost final : public drivers::ProcessHost {
public:
    bool fail_writes = false;
    bool lose_write_confirmation = false;
    int failed_writes = 0;
    std::string rejected;
    std::vector<std::string> writes;
    std::vector<std::string> says;

    drivers::Status spawn(const drivers::HarnessLaunchSpec&, const std::vector<int>&,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        out = std::make_unique<Handle>(*this);
        return drivers::Status::ok();
    }

private:
    class Handle final : public drivers::ProcessHandle {
    public:
        explicit Handle(FailingWritesHost& host) : host_(host) {}
        drivers::Status write_line(std::string_view line) override {
            return write_line_with_evidence(line).status;
        }
        drivers::ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            if (host_.fail_writes) {
                ++host_.failed_writes;
                host_.rejected = line;
                return {drivers::Status::failed("made-up EPIPE"), true};
            }
            host_.writes.emplace_back(line);
            if (host_.lose_write_confirmation) {
                return {drivers::Status::failed("made-up loss of write confirmation"), false};
            }
            return {drivers::Status::ok()};
        }
        drivers::Status close_stdin() override { return drivers::Status::ok(); }
        drivers::Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
            lines_out = std::move(host_.says);
            host_.says.clear();
            eof_out = false;
            return drivers::Status::ok();
        }
        drivers::ProcessExit poll_exit() override { return {}; }
        drivers::Status terminate(bool) override { return drivers::Status::ok(); }
        std::int64_t pid() const override { return 4949; }

    private:
        FailingWritesHost& host_;
    };
};

std::size_t count_in(const std::vector<std::string>& writes, std::string_view needle) {
    std::size_t n = 0;
    for (const auto& w : writes) n += w.find(needle) != std::string::npos ? 1u : 0u;
    return n;
}

bool delivered(const bus::BusEngine& b, const std::string& from_ai, const std::string& id) {
    return b.delivery_status(from_ai, id).rfind("DELIVERED ", 0) == 0;
}

struct Home {
    std::uint64_t from = 0;
    std::uint64_t to = 0;
};

// A fresh home: two AIs, their tabs, and the recipient's Mock driver session (its id is the bus tab's, as the engine
// keeps them).
bool make_home(Server& s, Home& h) {
    if (!s.bus->init_home(kGuid).ok) return false;
    if (!s.bus->add_ai("quill").ok || !s.bus->add_ai("wren").ok) return false;
    if (!s.bus->open_session("quill", h.from).ok) return false;
    if (!s.bus->open_session("wren", h.to, "main", "local", /*authoritative_acceptance=*/true).ok) return false;
    drivers::SessionConfig cfg;
    cfg.session_id = std::to_string(h.to);
    cfg.ai_name = "wren";
    cfg.harness = drivers::Harness::Mock;
    cfg.binary = "/bin/mock";
    return s.mgr->create_or_update_session(cfg).is_ok();
}

// The restart cut a turn, so the AI is told to go on first (owed_work_test.cpp): that turn is opened and ended here,
// so what follows is only the mail.
void go_on_goes_and_ends(Server& s, const Home& h, drivers::MockProcessHost& host) {
    const std::string sid = std::to_string(h.to);
    for (int i = 0; i < 3 && s.mgr->session(sid)->open_turn == 0; ++i) (void)s.mgr->poll_session(sid, 0, s.clock.now_ms());
    CHECK(s.mgr->session(sid)->open_turn != 0 && s.mgr->session(sid)->open_turn_is_wake);
    drivers::proto::Done done;
    done.turn = s.mgr->session(sid)->open_turn;
    done.outcome = drivers::proto::Outcome::Ok;
    host.enqueue_stdout_all(drivers::proto::encode_driver_message(done));
    CHECK(s.mgr->poll_session(sid, 0, s.clock.now_ms()).is_ok());
    CHECK(s.mgr->session(sid)->open_turn == 0 && s.mgr->session(sid)->queue.empty());
}

// The driver took m1 (its record names the turn and the attempt), the finish was refused, the server restarted.
// Right: m1 is not given again as new; the tab's next message is given once, and with it m1 is shown once more, said to
// be one the AI may have had. fault ProbeByLiveness (the probe before): the restart requeues m1 and it is given as new.
void driver_had_it(engine::EngineBusWakeSink::Fault fault) {
    const bool control = fault == engine::EngineBusWakeSink::Fault::ProbeByLiveness;
    store::MemFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    std::vector<std::string> writes;
    drivers::MockProcessHost host{[&writes](std::string_view line) {
        writes.emplace_back(line);
        return std::vector<std::string>{};
    }};
    Home h;
    std::string m1_id;
    std::uint64_t attempt = 0;
    {
        Server s;
        if (!s.open(fs, host, fault) || !make_home(s, h)) {
            CHECK(!"setup: the first server did not open");
            return;
        }
        CHECK(s.mgr->start_driver(std::to_string(h.to)).is_ok());
        const bus::SendReceipt m1 = s.bus->send(bus::SendRequest{h.from, {}, "wren", "first", "made-up-body-m1-had", {}, {}});
        CHECK(m1.status.ok);
        m1_id = m1.message_id;
        s.faulty->arm = true;
        const bus::DispatchReport rep = s.bus->dispatch_session(h.to);
        // The fault fired where it was meant to: after the driver accepted, on the finish.
        CHECK(s.faulty->armed == 1);
        CHECK(s.faulty->answers.size() == 1 && s.faulty->answers[0] == bus::WakeDeliveryOutcome::Kind::AcceptedInTurn);
        CHECK(!rep.status.ok);
        CHECK(s.st->failed());
        CHECK(count_in(writes, "made-up-body-m1-had") == 1);
        attempt = s.faulty->requests.empty() ? 0 : s.faulty->requests[0].expected_attempt;
        CHECK(attempt != 0);
        // The driver's record carries the attempt: written with the turn, before the fault.
        CHECK(s.mgr->bus_given(h.to).attempt == attempt);
        CHECK(!delivered(*s.bus, "quill", m1_id));
    }
    fs.clean_reboot();  // the restart: what was synced is what there is

    Server s;
    if (!s.open(fs, host, fault)) {
        CHECK(!"setup: the restarted server did not open");
        return;
    }
    CHECK(s.mgr->bus_given(h.to).attempt == attempt);
    CHECK(s.bus->simulate_restart_recovery().ok);
    go_on_goes_and_ends(s, h, host);
    (void)s.bus->dispatch_session(h.to);
    const std::size_t m1_given = count_in(writes, "made-up-body-m1-had");
    if (control) {
        // The negative control: the check below would catch the probe of before.
        CHECK_D(m1_given == 2, std::to_string(m1_given));
        CHECK(count_in(writes, kMayHave) == 0);
        return;
    }
    CHECK_D(m1_given == 1, std::to_string(m1_given));
    CHECK(!delivered(*s.bus, "quill", m1_id));
    CHECK(s.faulty->requests.empty());  // nothing of m1 was handed to the driver again

    // The tab is not held behind m1: the next message is given, once. (The turn m1 opened was closed by the restart.)
    const bus::SendReceipt m2 = s.bus->send(bus::SendRequest{h.from, {}, "wren", "second", "made-up-body-m2-had", {}, {}});
    CHECK(m2.status.ok);
    (void)s.bus->dispatch_session(h.to);
    CHECK_D(count_in(writes, "made-up-body-m2-had") == 1, std::to_string(count_in(writes, "made-up-body-m2-had")));
    CHECK(count_in(writes, "made-up-body-m1-had") == 2);
    CHECK(count_in(writes, kMayHave) == 1 && count_in({writes.back()}, kMayHave) == 1);
}

// The driver's own commit of m1's turn is uncertain: it lands, the store fails, and the line is never written. The
// server restarts and the record names the attempt.
// Right: m1 reads neither DELIVERED nor lost: the AI is shown it, said to be one it may have had. Evidence taken as
// proof would read DELIVERED, and the text would never reach anyone.
void uncertain_give_never_written() {
    DirSyncFailFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    std::vector<std::string> writes;
    drivers::MockProcessHost host{[&writes](std::string_view line) {
        writes.emplace_back(line);
        return std::vector<std::string>{};
    }};
    Home h;
    std::string m1_id;
    std::uint64_t attempt = 0;
    {
        Server s;
        if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None) || !make_home(s, h)) {
            CHECK(!"setup: the first server did not open");
            return;
        }
        CHECK(s.mgr->start_driver(std::to_string(h.to)).is_ok());
        const bus::SendReceipt m1 = s.bus->send(bus::SendRequest{h.from, {}, "wren", "first", "made-up-body-m1-unsent", {}, {}});
        CHECK(m1.status.ok);
        m1_id = m1.message_id;
        s.faulty->uncertain_give = &fs;
        CHECK(!s.bus->dispatch_session(h.to).status.ok);
        CHECK(s.st->outcome_uncertain());  // the fault fired, on the driver's commit
        CHECK(s.faulty->answers.size() == 1 && s.faulty->answers[0] != bus::WakeDeliveryOutcome::Kind::AcceptedInTurn);
        CHECK(count_in(writes, "made-up-body-m1-unsent") == 0);
        attempt = s.faulty->requests.empty() ? 0 : s.faulty->requests[0].expected_attempt;
    }
    fs.fail_dir_sync = false;
    fs.clean_reboot();

    Server s;
    if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None)) {
        CHECK(!"setup: the restarted server did not open");
        return;
    }
    CHECK(attempt != 0 && s.mgr->bus_given(h.to).attempt == attempt);  // the commit landed
    CHECK(s.bus->simulate_restart_recovery().ok);
    CHECK(!delivered(*s.bus, "quill", m1_id));
    go_on_goes_and_ends(s, h, host);
    CHECK(s.bus->send(bus::SendRequest{h.from, {}, "wren", "second", "made-up-body-m2-unsent", {}, {}}).status.ok);
    CHECK(s.bus->dispatch_session(h.to).status.ok);
    CHECK_D(count_in(writes, "made-up-body-m1-unsent") == 1, std::to_string(count_in(writes, "made-up-body-m1-unsent")));
    CHECK(count_in(writes, kMayHave) == 1);
}

// A host whose machine starts no process while `refuse` is set.
class RefusingHost final : public drivers::MockProcessHost {
public:
    using drivers::MockProcessHost::MockProcessHost;
    bool refuse = false;
    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        if (refuse) return drivers::Status::failed("made-up: no process can be started");
        return drivers::MockProcessHost::spawn(spec, preserve_fds, out);
    }
};

// The driver never had m1 (it could not be started: FailedStart), the finish was refused, the server restarted. The driver's
// record names an earlier attempt of the same tab (m0's), which must not count for m1.
// Right: after the restart m1 is given once and reads DELIVERED; m0 is not given again.
void driver_never_had_it() {
    store::MemFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    std::vector<std::string> writes;
    RefusingHost host{[&writes](std::string_view line) {
        writes.emplace_back(line);
        return std::vector<std::string>{};
    }};
    Home h;
    std::string m0_id, m1_id;
    std::uint64_t attempt0 = 0;
    {
        Server s;
        if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None) || !make_home(s, h)) {
            CHECK(!"setup: the first server did not open");
            return;
        }
        CHECK(s.mgr->start_driver(std::to_string(h.to)).is_ok());
        const bus::SendReceipt m0 = s.bus->send(bus::SendRequest{h.from, {}, "wren", "zero", "made-up-body-m0", {}, {}});
        CHECK(m0.status.ok);
        m0_id = m0.message_id;
        CHECK(s.bus->dispatch_session(h.to).status.ok);
        CHECK(delivered(*s.bus, "quill", m0_id));
        attempt0 = s.faulty->requests.empty() ? 0 : s.faulty->requests[0].expected_attempt;
        CHECK(attempt0 != 0 && s.mgr->bus_given(h.to).attempt == attempt0);
    }
    fs.clean_reboot();  // a clean restart: m0's turn is closed, the driver is down until started
    {
        Server s;
        if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None)) {
            CHECK(!"setup: the second server did not open");
            return;
        }
        CHECK(s.bus->simulate_restart_recovery().ok);
        go_on_goes_and_ends(s, h, host);
        host.exit_all(0);  // and its driver ends, idle
        for (int i = 0; i < 4; ++i) (void)s.mgr->poll_session(std::to_string(h.to), 0, s.clock.now_ms() + 1000);
        const bus::SendReceipt m1 = s.bus->send(bus::SendRequest{h.from, {}, "wren", "first", "made-up-body-m1-never", {}, {}});
        CHECK(m1.status.ok);
        m1_id = m1.message_id;
        s.faulty->arm = true;
        host.refuse = true;
        const bus::DispatchReport rep = s.bus->dispatch_session(h.to);
        CHECK(s.faulty->armed == 1);
        CHECK(s.faulty->answers.size() == 1 && s.faulty->answers[0] == bus::WakeDeliveryOutcome::Kind::FailedStart);
        CHECK(!rep.status.ok);
        CHECK(s.st->failed());
        CHECK(count_in(writes, "made-up-body-m1-never") == 0);
        CHECK(s.mgr->bus_given(h.to).attempt == attempt0);  // only m0's attempt is on record
        host.refuse = false;
    }
    fs.clean_reboot();

    Server s;
    if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None)) {
        CHECK(!"setup: the third server did not open");
        return;
    }
    CHECK(s.bus->simulate_restart_recovery().ok);
    CHECK(s.mgr->start_driver(std::to_string(h.to)).is_ok());
    (void)s.bus->dispatch_session(h.to);
    CHECK_D(count_in(writes, "made-up-body-m1-never") == 1, std::to_string(count_in(writes, "made-up-body-m1-never")));
    CHECK_D(delivered(*s.bus, "quill", m1_id), s.bus->delivery_status("quill", m1_id));
    CHECK(count_in(writes, "made-up-body-m0") == 1);
    CHECK(delivered(*s.bus, "quill", m0_id));
}

// The evidence is spent by the first record that holds the prompt and never written outside a bus give.
void evidence_only_with_a_bus_give() {
    store::MemFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    drivers::MockProcessHost host{[](std::string_view) { return std::vector<std::string>{}; }};
    Server s;
    Home h;
    if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None) || !make_home(s, h)) {
        CHECK(!"setup: the server did not open");
        return;
    }
    const std::string sid = std::to_string(h.to);
    CHECK(s.mgr->start_driver(sid).is_ok());
    std::uint64_t turn = 0;
    CHECK(s.mgr->submit_prompt(sid, "made-up person prompt", &turn, /*is_peer=*/false).is_ok() && turn != 0);
    CHECK(s.mgr->bus_given(h.to).attempt == 0);
    CHECK(s.st->list(std::string(drivers::kBusGivenKind)).empty());
    // A turn is open, so the bus's prompt joins the queue: that record holds it, and carries the attempt.
    std::uint64_t queued = 0;
    CHECK(s.mgr->submit_bus_prompt(sid, "made-up peer prompt", drivers::BusGive{h.to, 41}, &queued).is_ok());
    CHECK(queued == 0);
    CHECK(s.mgr->bus_given(h.to).attempt == 41);
    CHECK(s.mgr->bus_given(h.to).as == drivers::BusGivenAs::Queued);
    // A refused write stores neither the record nor the attempt.
    fs.fail_next_write(1);
    CHECK(!s.mgr->steer_bus_turn(sid, "made-up peer steer", drivers::BusGive{h.to, 42}).is_ok());
    CHECK(s.mgr->bus_given(h.to).attempt == 41);
}

// The store takes the prompt's record before its line is written (DRV-1); the write then fails, so the driver never had
// m1. The record is taken back with its evidence, the bus's finish is refused, the server restarts.
// Right: m1 is given once. Evidence left behind would read it DELIVERED, and it would never reach anyone.
void write_failed_then_finish_refused() {
    store::MemFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    FailingWritesHost host;
    Home h;
    std::string m1_id;
    {
        Server s;
        if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None) || !make_home(s, h)) {
            CHECK(!"setup: the first server did not open");
            return;
        }
        CHECK(s.mgr->start_driver(std::to_string(h.to)).is_ok());
        const bus::SendReceipt m1 = s.bus->send(bus::SendRequest{h.from, {}, "wren", "first", "made-up-body-m1-epipe", {}, {}});
        CHECK(m1.status.ok);
        m1_id = m1.message_id;
        host.fail_writes = true;
        s.faulty->arm = true;
        CHECK(!s.bus->dispatch_session(h.to).status.ok);
        CHECK(host.failed_writes == 1);  // both faults fired
        CHECK(s.faulty->armed == 1 && s.st->failed());
        CHECK(s.faulty->answers.size() == 1 && s.faulty->answers[0] != bus::WakeDeliveryOutcome::Kind::AcceptedInTurn);
        CHECK(s.mgr->bus_given(h.to).attempt == 0);
    }
    host.fail_writes = false;
    fs.clean_reboot();

    Server s;
    if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None)) {
        CHECK(!"setup: the restarted server did not open");
        return;
    }
    CHECK(s.mgr->bus_given(h.to).attempt == 0);
    CHECK(s.bus->simulate_restart_recovery().ok);
    CHECK(s.mgr->start_driver(std::to_string(h.to)).is_ok());
    (void)s.bus->dispatch_session(h.to);
    CHECK_D(count_in(host.writes, "made-up-body-m1-epipe") == 1,
            std::to_string(count_in(host.writes, "made-up-body-m1-epipe")));
    CHECK_D(delivered(*s.bus, "quill", m1_id), s.bus->delivery_status("quill", m1_id));
}

void ambiguous_direct_write_leaves_mail_pending_until_reconciliation() {
    store::MemFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    FailingWritesHost host;
    Server s;
    Home h;
    if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None) || !make_home(s, h)) {
        CHECK(!"setup: the server did not open");
        return;
    }
    CHECK(s.mgr->start_driver(std::to_string(h.to)).is_ok());
    constexpr auto body = "direct-mail-without-write-confirmation";
    const auto sent = s.bus->send(bus::SendRequest{h.from, {}, "wren", "hello", body, {}, {}});
    CHECK(sent.status.ok);
    host.lose_write_confirmation = true;
    (void)s.bus->dispatch_session(h.to);
    host.lose_write_confirmation = false;
    CHECK(count_in(host.writes, body) == 1);
    CHECK(s.faulty->answers.size() == 1 && s.faulty->answers.front() != bus::WakeDeliveryOutcome::Kind::AcceptedInTurn);
    const auto given = s.mgr->bus_given(h.to);
    CHECK(given.attempt != 0 && given.as == drivers::BusGivenAs::Sending);
    const auto has_stage = [&](bus::MessageStage stage) {
        for (const auto& message : s.bus->snapshot().messages) {
            if (message.id == sent.message_id) return message.stage == stage && message.attempt == given.attempt;
        }
        return false;
    };
    CHECK(has_stage(bus::MessageStage::TakenPending));
    CHECK(s.bus->on_driver_exit(h.to).ok);
    CHECK(has_stage(bus::MessageStage::Unknown));
    CHECK(count_in(host.writes, body) == 1);
}

// After a queued delivery the driver owns the only copy left to send. Lose power at
// the first durable transaction after a zero-byte rejection of its queued write.
void queued_write_rejected_then_power_lost() {
    store::MemFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    FailingWritesHost host;
    Home h;
    std::string sid, id;
    std::uint64_t attempt = 0;
    const std::string body = "queued-mail-after-rejected-write";
    {
        Server s;
        if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None) || !make_home(s, h)) {
            CHECK(!"setup: the first server did not open");
            return;
        }
        sid = std::to_string(h.to);
        CHECK(s.mgr->start_driver(sid).is_ok());
        drivers::proto::Done done;
        CHECK(s.mgr->submit_prompt(sid, "first", &done.turn).is_ok() && done.turn != 0);
        CHECK(s.mgr->submit_prompt(sid, "made-up-older-queue-entry", nullptr, /*is_peer=*/true).is_ok());
        // Leave an idle queue. The real bus delivery joins it and starts the earlier prompt.
        host.fail_writes = true;
        host.says.push_back(drivers::proto::encode_driver_message(done));
        CHECK(!s.mgr->poll_session(sid, 0, s.clock.now_ms()).is_ok());
        host.fail_writes = false;
        const auto sent = s.bus->send(bus::SendRequest{h.from, {}, "wren", "queued", body, {}, {}});
        CHECK(sent.status.ok);
        id = sent.message_id;
        CHECK(s.bus->dispatch_session(h.to).status.ok);
        CHECK(delivered(*s.bus, "quill", id));
        const auto accepted = s.mgr->bus_given(h.to);
        attempt = accepted.attempt;
        CHECK(attempt != 0 && accepted.as == drivers::BusGivenAs::Queued);
        CHECK(s.mgr->has_queued_bus_attempt(attempt));
        done.turn = s.mgr->session(sid)->open_turn;
        CHECK(done.turn != 0 && count_in(host.writes, "made-up-older-queue-entry") == 1);

        // This fake rejects before recording any bytes. A native failure after a partial
        // Windows pipe write cannot establish that. Do not classify it by error text.
        const int before = host.failed_writes;
        bool cut = false;
        fs.set_step_observer([&](const char* op, const std::string& path) {
            if (host.failed_writes == before || std::string_view(op) != "syncdir" || path != kDir) return;
            // MemFs finishes the directory sync already in progress, publishing the
            // journal floor. Every later operation, including shutdown writes, fails.
            cut = true;
            fs.kill();
        });
        host.fail_writes = true;
        host.says.push_back(drivers::proto::encode_driver_message(done));
        CHECK(!s.mgr->poll_session(sid, 0, s.clock.now_ms()).is_ok());
        fs.set_step_observer({});
        CHECK(cut && host.failed_writes == before + 1);
        CHECK(host.rejected.find(body) != std::string::npos);
        CHECK(count_in(host.writes, body) == 0);
    }
    host.fail_writes = false;
    fs.clean_reboot();
    Server s;
    if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None)) {
        CHECK(!"setup: the restarted server did not open");
        return;
    }
    CHECK(delivered(*s.bus, "quill", id));
    CHECK(s.mgr->has_queued_bus_attempt(attempt));
    CHECK(s.mgr->cut_gives(sid).empty() && s.mgr->unwritten_cut_gives(sid).empty());
    CHECK(s.bus->simulate_restart_recovery().ok);
    for (int i = 0; i < 4; ++i) {
        CHECK(s.mgr->poll_session(sid, 0, s.clock.now_ms()).is_ok());
        CHECK(s.bus->dispatch_session(h.to).status.ok);
    }
    const auto* snap = s.mgr->session(sid);
    CHECK(snap && snap->open_turn_is_peer && snap->open_turn != 0 && snap->queue.empty());
    CHECK(snap && snap->turn_gives == std::vector<std::uint64_t>{attempt});
    CHECK(count_in(host.writes, body) == 1);
    CHECK(count_in(host.writes, "this message is given to you again") == 0);
    CHECK(delivered(*s.bus, "quill", id));
}

// Evidence follows the prompt: a steer whose write failed takes it back; a prompt that joined the driver's queue keeps
// it when the drain's open of an earlier prompt fails and puts the stored record back.
void evidence_taken_back_only_with_its_prompt() {
    store::MemFs fs;
    CHECK(fs.make_dir(kDir).is_ok());
    FailingWritesHost host;
    Server s;
    Home h;
    if (!s.open(fs, host, engine::EngineBusWakeSink::Fault::None) || !make_home(s, h)) {
        CHECK(!"setup: the server did not open");
        return;
    }
    const std::string sid = std::to_string(h.to);
    CHECK(s.mgr->start_driver(sid).is_ok());
    std::uint64_t turn = 0;
    CHECK(s.mgr->submit_prompt(sid, "made-up person prompt", &turn, /*is_peer=*/false).is_ok() && turn != 0);
    host.fail_writes = true;
    CHECK(!s.mgr->steer_bus_turn(sid, "made-up peer steer", drivers::BusGive{h.to, 51}).is_ok());
    CHECK(host.failed_writes == 1);
    CHECK(!s.st->failed());
    CHECK(s.mgr->bus_given(h.to).attempt == 0);

    // An earlier prompt waits; the turn ends, and its open fails to write: the queue holds it with no turn open.
    std::uint64_t queued = 9;
    CHECK(s.mgr->submit_prompt(sid, "made-up waiting prompt", &queued, /*is_peer=*/true).is_ok() && queued == 0);
    drivers::proto::Done done;
    done.turn = turn;
    host.says.push_back(drivers::proto::encode_driver_message(done));
    (void)s.mgr->poll_session(sid, 0, s.clock.now_ms());
    const drivers::SessionSnapshot* snap = s.mgr->session(sid);
    CHECK(snap != nullptr && snap->open_turn == 0 && snap->queue.size() == 1);
    const int failed_before = host.failed_writes;
    CHECK(s.mgr->submit_bus_prompt(sid, "made-up queued peer prompt", drivers::BusGive{h.to, 52}, &queued).is_ok());
    CHECK(host.failed_writes == failed_before + 1);  // the drain tried the earlier prompt
    snap = s.mgr->session(sid);
    CHECK(snap != nullptr && snap->open_turn == 0 && snap->queue.size() == 2);
    CHECK(s.mgr->bus_given(h.to).attempt == 52 && s.mgr->bus_given(h.to).as == drivers::BusGivenAs::Queued);
    CHECK(s.sink->probe_attempt(h.to, 52, {}) == bus::WakeSink::ReconcileProbe::ConfirmedAccepted);

    // Through the bus: a message that joins the driver's queue is the driver's, DELIVERED at once. Told busy instead,
    // the bus would hand the driver another copy at every tick.
    const bus::SendReceipt m = s.bus->send(bus::SendRequest{h.from, {}, "wren", "queued", "made-up-body-queued", {}, {}});
    CHECK(m.status.ok);
    CHECK(s.bus->dispatch_session(h.to).status.ok);
    CHECK_D(delivered(*s.bus, "quill", m.message_id), s.bus->delivery_status("quill", m.message_id));
    CHECK(s.bus->dispatch_session(h.to).status.ok);
    snap = s.mgr->session(sid);
    CHECK_D(snap != nullptr && snap->queue.size() == 3, std::to_string(snap ? snap->queue.size() : 0));
}

}  // namespace

int main() {
    driver_had_it(engine::EngineBusWakeSink::Fault::None);
    driver_had_it(engine::EngineBusWakeSink::Fault::ProbeByLiveness);
    driver_never_had_it();
    evidence_only_with_a_bus_give();
    uncertain_give_never_written();
    write_failed_then_finish_refused();
    ambiguous_direct_write_leaves_mail_pending_until_reconciliation();
    evidence_taken_back_only_with_its_prompt();
    queued_write_rejected_then_power_lost();
    std::printf("app_engine_bus_deliver_restart_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
