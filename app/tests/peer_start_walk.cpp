// The walk of another AI's message to an AI whose driver is not running (roadmap row 2.6, t-sp-peer-start): a trace
// of the code, for app/bus/models/AppPeerStart.tla.
//
// It drives the real objects and writes down what they hold. Nothing in a record is written by hand:
//   * UnifiedServerEngine (app/engine/engine.cpp), with its own DriverSessionManager and BusEngine; another AI's
//     message goes in through the bus.send rpc, the person's prompt and /stop through the window's prompt outbox
//     (dispatch_window_prompts), a sign-in through DriverSessionManager::resume_after_sign_in;
//   * a process host of the walk's own (WalkHost below, speaking the Mock driver protocol): it plays the driver, and is
//     the outside world: a turn's end, the driver's end (idle or in a turn), a missing login or a usage limit with a
//     reset time (the driver says so and ends), and a start that fails (the driver ends before it reads a line);
//   * the manual clock the unit tests use. No real time, no socket, no network, nothing outside the working directory.
//
// Two AIs: ada, whose one session receives every message, and bo, who sends them (bo has no driver session: see
// Walk::add). ada's driver is never started when the walk begins. Each step picks one operation or outside event with the seeded generator, applies it, lets the
// engine tick until nothing it holds changes for three ticks (its own settle: a start that fails is reaped and tried
// again, held mail is given), then records the state the code holds, read through DriverSessionManager::session,
// BusEngine::snapshot, BusEngine::stopped and BusEngine::retry_at, and what the host saw: the drivers it was asked
// to spawn and the times each message's body was written to one. The model's time unit is one minute of the clock.
//
// AppPeerStartTrace.tla requires each record to be the AppPeerStart action its op names, applied to the record
// before, followed by the bus's passes (Dispatch) until none is enabled, and the passes and spawns to be as many as
// the model's.
//
// usage: app_engine_peer_start_walk SEED STEPS OUT.tla [--faulty-KIND] [--script=op,op,...] [--debug]
// A script replaces the seeded choice with the operations given (for one finding's shortest sequence); the
// operations are send, done, exit, stop, prompt, signout, signin, creditsout+N (out of credits until N minutes ahead),
// tick, break and fix. --debug writes each step, each engine tick of its settle and each record on stderr.
//
// The two --faulty-KIND switches make this build do one wrong thing a real bug would, in the walk only (the product
// has no switch for them): stoppedmail (a start for another AI's message while the person has the AI stopped: after a
// step that leaves held mail and the driver not running, the walk starts it, as a sink that skipped the stop would),
// everypass (the retry time is ignored: before every engine tick the walk changes the other AI's driver holds, which
// clears every session's retry time, as a feed that wrote every pass would). A fault that never fires fails the walk.
#include "app/bus/tests/walk.h"
#include "app/drivers/peer_start.h"
#include "app/drivers/protocol.h"
#include "app/drivers/sessions.h"
#include "app/engine/engine.h"
#include "app/sync/prompt_outbox.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

using namespace nexus::app;
namespace dr = nexus::app::drivers;
namespace proto = nexus::app::drivers::proto;

constexpr std::uint64_t kBaseMs = 1'796'140'800'000ULL;  // 2026-12-01T16:00:00Z, synthetic
constexpr std::uint64_t kUnitMs = 60'000;                // one model time unit: a minute
// The walk's own bounds: messages in all, messages not yet given at once, and the clock in model units.
constexpr int kMailMax = 24;
constexpr int kOutstandingMax = 3;
constexpr std::int64_t kClockMax = 400;
// The record's word for BusEngine's kRetryOnNewMail (the model's Never).
constexpr std::int64_t kNever = -1;

// Every "MAIL-<k>." in a line, once each.
std::set<int> mail_tokens(std::string_view line) {
    std::set<int> found;
    const std::string_view marker = "MAIL-";
    for (auto at = line.find(marker); at != std::string_view::npos; at = line.find(marker, at + 1)) {
        const char* begin = line.data() + at + marker.size();
        const char* end = line.data() + line.size();
        int value = 0;
        const auto parsed = std::from_chars(begin, end, value);
        if (parsed.ec == std::errc{} && parsed.ptr < end && *parsed.ptr == '.') found.insert(value);
    }
    return found;
}

// One driver process, as the host knows it.
struct Proc {
    std::int64_t pid = 0;
    bool dead = false;
    int status = 0;
    std::optional<int> signal;
    std::deque<std::string> out;  // stdout lines not yet read
    std::uint64_t turn = 0;       // the turn of the last Send line
    bool turn_open = false;       // a Send line was written and no end was said for it
};

class WalkHost final : public dr::ProcessHost {
public:
    std::string ada_dir;                       // a spawn is ada's if it runs in her project directory
    bool failing = false;                      // the outside world: a driver started now ends at once
    std::vector<std::unique_ptr<Proc>> procs;  // every process ever spawned; never erased
    std::map<int, int> mail_writes;            // message number -> times its body was written to a driver
    int spawns = 0;
    bool debug = false;                        // --debug: each spawn and each line written, on stderr

    dr::Status spawn(const dr::HarnessLaunchSpec& spec, const std::vector<int>&,
                     std::unique_ptr<dr::ProcessHandle>& out) override {
        if (ada_dir.empty() || spec.cwd.find(ada_dir) == std::string::npos) {
            return dr::Status::failed("peer-start walk: a spawn outside ada's directory: " + spec.cwd);
        }
        auto p = std::make_unique<Proc>();
        p->pid = static_cast<std::int64_t>(2000 + procs.size());
        if (failing) {
            // It ends before it reads a line (a broken binary, a missing library): a failed start.
            p->dead = true;
            p->status = 2;
        }
        ++spawns;
        if (debug) std::fprintf(stderr, "    spawn pid %lld%s\n", static_cast<long long>(p->pid), failing ? " (ends at once)" : "");
        out = std::make_unique<Handle>(*this, *p);
        procs.push_back(std::move(p));
        return dr::Status::ok();
    }

    // The last driver spawned, if it still runs.
    Proc* live() {
        if (procs.empty() || procs.back()->dead) return nullptr;
        return procs.back().get();
    }

private:
    void wrote(Proc& p, std::string_view line) {
        for (int k : mail_tokens(line)) ++mail_writes[k];
        proto::ServerMessage msg;
        if (!proto::decode_server_message(line, msg).is_ok()) return;
        if (const auto* send = std::get_if<proto::Send>(&msg)) {
            p.turn = send->turn;
            p.turn_open = true;
        } else if (std::get_if<proto::Stop>(&msg) && p.turn_open) {
            // A driver told to stop ends its turn and says so.
            proto::Done done;
            done.turn = p.turn;
            done.outcome = proto::Outcome::Stopped;
            p.out.push_back(proto::encode_driver_message(done));
            p.turn_open = false;
        }
    }

    class Handle final : public dr::ProcessHandle {
    public:
        Handle(WalkHost& host, Proc& p) : host_(host), p_(p) {}
        // The POSIX handle's destructor kills and reaps a child that still runs (process_posix.cpp).
        ~Handle() override {
            if (!p_.dead) {
                p_.dead = true;
                p_.signal = 9;
            }
        }
        dr::Status write_line(std::string_view line) override {
            if (host_.debug) {
                std::fprintf(stderr, "    write pid %lld%s: %.80s\n", static_cast<long long>(p_.pid),
                             p_.dead ? " (ended: refused)" : "", std::string(line).c_str());
            }
            if (p_.dead) return dr::Status::failed("driver stdin closed");
            host_.wrote(p_, line);
            return dr::Status::ok();
        }
        dr::Status close_stdin() override { return dr::Status::ok(); }
        dr::Status read_lines(int, std::vector<std::string>& lines, bool& eof) override {
            lines.clear();
            while (!p_.out.empty()) {
                lines.push_back(std::move(p_.out.front()));
                p_.out.pop_front();
            }
            eof = p_.dead;
            return dr::Status::ok();
        }
        dr::ProcessExit poll_exit() override {
            if (!p_.dead) return dr::ProcessExit{};
            dr::ProcessExit ex;
            ex.exited = true;
            if (p_.signal) ex.signal = p_.signal;
            else ex.status = p_.status;
            return ex;
        }
        dr::Status terminate(bool force) override {
            if (!p_.dead) {
                p_.dead = true;
                p_.signal = force ? 9 : 15;
            }
            return dr::Status::ok();
        }
        std::int64_t pid() const override { return p_.pid; }

    private:
        WalkHost& host_;
        Proc& p_;
    };
};

enum class Op { Send, Done, Exit, Stop, Prompt, SignOut, SignIn, CreditsOut, Tick, Break, Fix };

const char* op_name(Op op) {
    switch (op) {
    case Op::Send: return "send";
    case Op::Done: return "done";
    case Op::Exit: return "exit";
    case Op::Stop: return "stop";
    case Op::Prompt: return "prompt";
    case Op::SignOut: return "signout";
    case Op::SignIn: return "signin";
    case Op::CreditsOut: return "creditsout";
    case Op::Tick: return "tick";
    case Op::Break: return "break";
    case Op::Fix: return "fix";
    }
    return "?";
}

// What the code holds of ada's session, and of her messages (indexed by the walk's message number, from 1).
struct State {
    bool running = false;       // SessionSnapshot::driver_alive && !driver_down
    bool turn = false;          // SessionSnapshot::open_turn != 0
    bool stopped = false;       // SessionSnapshot::stopped_by_person
    bool bus_stopped = false;   // BusEngine::stopped
    bool signed_out = false;    // SessionSnapshot::sign_in_held
    std::int64_t credits_until = 0;  // the credit hold's end (peer_start.h), in model units; 0: none
    bool wake = false;          // SessionSnapshot::wake_pending
    std::uint32_t failed_starts = 0;
    bool starts_held = false;
    std::int64_t retry = 0;     // BusEngine::retry_at for the session, in model units: 0 none or passed, kNever
    std::int64_t clock = 0;
    std::vector<std::string> stage;
    std::vector<bool> tried;    // BusMessage::turn != 0
    std::vector<int> given;     // the host: times its body was written to a driver
    // Not in the record: totals the settle watches so that it ends only when the code stands still.
    std::uint64_t attempts = 0;
    int spawns = 0;
};

std::string tla_str(const std::string& s) { return "\"" + s + "\""; }

// One record: the step and the state after it, rendered once the walk knows how many messages it sent.
struct Record {
    std::string op;
    std::int64_t t = 0;
    bool failing = false;
    std::uint64_t tries = 0;
    int spawned = 0;
    State st;

    std::string text(int msgs) const {
        std::string stage = "<<";
        std::string tried = "<<";
        std::string given = "<<";
        for (int k = 0; k < msgs; ++k) {
            const bool sent = k < static_cast<int>(st.stage.size());
            stage += std::string(k ? ", " : "") + tla_str(sent ? st.stage[k] : "unused");
            tried += std::string(k ? ", " : "") + walk::boolean(sent && st.tried[k]);
            given += std::string(k ? ", " : "") + std::to_string(sent ? st.given[k] : 0);
        }
        stage += ">>";
        tried += ">>";
        given += ">>";
        return "[op |-> " + tla_str(op) + ", t |-> " + std::to_string(t) + ", failing |-> " + walk::boolean(failing) +
               ", tries |-> " + std::to_string(tries) + ", spawned |-> " + std::to_string(spawned) +
               ", running |-> " + walk::boolean(st.running) + ", turn |-> " + walk::boolean(st.turn) +
               ", stopped |-> " + walk::boolean(st.stopped) + ", busStopped |-> " + walk::boolean(st.bus_stopped) +
               ", signedOut |-> " + walk::boolean(st.signed_out) +
               ", creditsUntil |-> " + std::to_string(st.credits_until) + ", wake |-> " + walk::boolean(st.wake) +
               ", failedStarts |-> " + std::to_string(st.failed_starts) +
               ", startsHeld |-> " + walk::boolean(st.starts_held) +
               ", retry |-> " + (st.retry == kNever ? std::string("TraceNever") : std::to_string(st.retry)) +
               ", clock |-> " + std::to_string(st.clock) + ", stage |-> " + stage + ", tried |-> " + tried +
               ", given |-> " + given + "]";
    }
};

// A time of the clock in model units; one that is not a whole unit past the start is no time of the model's, and is
// written as -2 so that the trace rejects it.
std::int64_t units(std::uint64_t ms) {
    if (ms < kBaseMs || (ms - kBaseMs) % kUnitMs != 0) return -2;
    return static_cast<std::int64_t>((ms - kBaseMs) / kUnitMs);
}

std::string json_field(std::string_view json, std::string_view key) {
    const std::string marker = "\"" + std::string(key) + "\":\"";
    const auto at = json.find(marker);
    if (at == std::string_view::npos) return {};
    const auto end = json.find('"', at + marker.size());
    if (end == std::string_view::npos) return {};
    return std::string(json.substr(at + marker.size(), end - at - marker.size()));
}

struct Walk {
    std::filesystem::path dir;
    bus::ManualClock clock{kBaseMs};
    WalkHost host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::uint64_t cmd_seq = 0;
    std::string sid;                    // ada's session, as the session manager names it
    std::uint64_t bus_sid = 0;          // and as the bus does
    std::vector<std::string> mail_ids;  // the bus's id of each message the walk sent, in order
    int next_person = 1;
    std::string fault;
    int fired = 0;                      // times the walk's fault did its wrong thing
    bool debug = false;                 // --debug: each tick of each settle, on stderr
    bool everypass_flip = false;

    ~Walk() {
        if (eng) eng->close();
        eng.reset();
        std::error_code ec;
        if (!dir.empty()) std::filesystem::remove_all(dir, ec);
    }

    // An AI of the bus, with a session; with a driver session too when it receives (ada). The sender has none: the
    // engine polls every driver session in a tick only within a time budget (DriverPolling, 2 ms of real time), so
    // with one driver session the walk's ticks poll it every time, and no record depends on the bench's speed.
    bool add(const std::string& ai, std::uint64_t& bus_id, std::string& session_id, bool driver) {
        vault::PqIdentity id;
        if (!eng->vault().create_seat_identity(ai, ai, vault::Owner::glenn, id, true, false).ok()) return false;
        if (!eng->bus().add_ai(ai).ok) return false;
        if (!eng->bus().open_session(ai, bus_id, "main", "local", true).ok) return false;
        session_id = std::to_string(bus_id);
        if (!driver) return true;
        dr::SessionConfig c;
        c.session_id = session_id;
        c.ai_name = ai;
        c.harness = dr::Harness::Mock;
        c.binary = "/bin/walk-driver";
        c.account = "acct-" + ai;
        c.project_dir = (dir / ("proj-" + ai)).string();
        std::error_code ec;
        std::filesystem::create_directories(c.project_dir, ec);
        if (ai == "ada") host.ada_dir = c.project_dir;
        return eng->drivers().create_or_update_session(c).is_ok();
    }

    bool open(std::uint32_t seed, const std::string& faulty) {
        fault = faulty;
        // The state directory is under the working directory, and is removed at the end.
        std::error_code ec;
        dir = std::filesystem::current_path(ec) / ("peer-start-walk-state-" + std::to_string(seed) +
                                                   (faulty.empty() ? "" : "-" + faulty));
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        if (ec) return false;
        engine::EngineConfig cfg;
        cfg.state_dir = dir.string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-00000000a2e7";
        cfg.game_dir = NEXUS_TEST_REPO_ROOT;
        cfg.repo_root = NEXUS_TEST_REPO_ROOT;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.day1_bridge_nova_clis = false;  // never a host nova-* binary
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        if (!eng->open().ok()) return false;
        std::uint64_t bo_bus = 0;
        std::string bo_sid;
        if (!add("ada", bus_sid, sid, true) || !add("bo", bo_bus, bo_sid, false)) return false;
        settle();
        return true;
    }

    State observe() {
        State st;
        const std::uint64_t now = clock.now_ms();
        const dr::SessionSnapshot* snap = eng->drivers().session(sid);
        st.running = snap->driver_alive && !snap->driver_down;
        st.turn = snap->open_turn != 0;
        st.stopped = snap->stopped_by_person;
        st.bus_stopped = eng->bus().stopped("ada");
        st.signed_out = snap->sign_in_held;
        if (dr::credits_hold_peers(*snap, now)) {
            const std::uint64_t until = dr::credits_hold_until_ms(*snap, now);
            st.credits_until = until == 0 ? -2 : units(until);
        }
        st.wake = snap->wake_pending;
        st.failed_starts = snap->failed_starts;
        st.starts_held = snap->starts_held;
        const std::uint64_t retry = eng->bus().retry_at(bus_sid);
        st.retry = retry == bus::kRetryOnNewMail ? kNever : (retry == 0 || retry <= now) ? 0 : units(retry);
        st.clock = units(now);
        const bus::BusState bs = eng->bus().snapshot();
        st.attempts = bs.next_attempt;
        st.spawns = host.spawns;
        for (std::size_t k = 0; k < mail_ids.size(); ++k) {
            std::string stage = "missing";
            bool tried = false;
            for (const auto& m : bs.messages) {
                if (m.id != mail_ids[k]) continue;
                tried = m.turn != 0;
                // The model's four stages; any other (TakenPending, Unknown, Returned, ...) is written by its number.
                if (m.stage == bus::MessageStage::Queued) stage = "queued";
                else if (m.stage == bus::MessageStage::Held) stage = "held";
                else if (m.stage == bus::MessageStage::WakeFailed) stage = "wake_failed";
                else if (m.stage == bus::MessageStage::Delivered) stage = "delivered";
                else stage = "stage-" + std::to_string(static_cast<int>(m.stage));
            }
            st.stage.push_back(stage);
            st.tried.push_back(tried);
            const auto w = host.mail_writes.find(static_cast<int>(k) + 1);
            st.given.push_back(w == host.mail_writes.end() ? 0 : w->second);
        }
        return st;
    }

    static std::string key(const State& s) {
        return Record{"", 0, false, 0, 0, s}.text(static_cast<int>(s.stage.size())) + " " +
               std::to_string(s.attempts) + " " + std::to_string(s.spawns);
    }

    // The engine's own tick, until the state it holds has stood still for three ticks. The clock does not move.
    void settle() {
        std::string last;
        int same = 0;
        for (int i = 0; i < 64 && same < 3; ++i) {
            if (fault == "everypass") {
                // The wrong thing: a change of the other AI's holds at every pass, which clears every retry time.
                const std::uint64_t retry = eng->bus().retry_at(bus_sid);
                if (retry != 0 && retry > clock.now_ms()) ++fired;
                everypass_flip = !everypass_flip;
                bus::DriverHolds h;
                h.signed_out = everypass_flip;
                (void)eng->bus().set_driver_holds("bo", h);
            }
            if (debug) std::fprintf(stderr, "  tick %d begins: attempts %llu\n", i,
                                    static_cast<unsigned long long>(eng->bus().snapshot().next_attempt));
            (void)eng->tick_bus();
            if (debug) {
                const State d = observe();
                const dr::SessionSnapshot* snap = eng->drivers().session(sid);
                std::fprintf(stderr, "  tick %d: attempts %llu spawns %d alive %d down %d turn %d failed %u held %d retry %lld"
                             " stage %s\n", i, static_cast<unsigned long long>(d.attempts), d.spawns,
                             snap->driver_alive ? 1 : 0, snap->driver_down ? 1 : 0, d.turn ? 1 : 0, d.failed_starts,
                             d.starts_held ? 1 : 0, static_cast<long long>(d.retry),
                             d.stage.empty() ? "-" : d.stage.back().c_str());
            }
            const std::string now = key(observe());
            same = now == last ? same + 1 : 0;
            last = now;
        }
    }

    // The person types text in ada's tab: the window's prompt outbox, then the engine's dispatch.
    bool window_prompt(const std::string& text) {
        sync::SyncCommand command;
        command.client_id = "walk";
        command.client_epoch = 1;
        command.cmd_seq = ++cmd_seq;
        command.name = sync::kCmdSessionSubmitPrompt;
        std::string id;
        return eng->store().transact([&](store::Transaction& tx) {
            return sync::enqueue_prompt_in_tx(tx, command, {sid, text}, id);
        }).is_ok();
    }

    int outstanding(const State& st) const {
        int n = 0;
        for (const auto& s : st.stage) n += s != "delivered" ? 1 : 0;
        return n;
    }

    bool enabled(Op op, const State& st) {
        Proc* p = host.live();
        switch (op) {
        case Op::Send: return static_cast<int>(mail_ids.size()) < kMailMax && outstanding(st) < kOutstandingMax;
        case Op::Done: return st.running && st.turn && p != nullptr && p->turn_open;
        case Op::Exit: return st.running && p != nullptr;
        case Op::Stop: return !st.stopped;
        case Op::Prompt: return !st.turn;
        case Op::SignOut: return st.running && st.turn && !st.signed_out && p != nullptr && p->turn_open;
        case Op::SignIn: return st.signed_out;
        case Op::CreditsOut: return st.running && st.turn && st.credits_until == 0 && p != nullptr && p->turn_open &&
                                    st.clock + 3 <= kClockMax;
        case Op::Tick: return st.clock < kClockMax;
        case Op::Break: return !host.failing;
        case Op::Fix: return host.failing;
        }
        return false;
    }

    // The driver says the turn's error, and ends.
    void says_error_and_ends(Proc& p, proto::ErrorCode code, std::optional<std::uint64_t> resets_at, int status) {
        proto::Error e;
        e.cause = code == proto::ErrorCode::NoCredential ? "no login" : "usage limit reached";
        e.fix = code == proto::ErrorCode::NoCredential ? "sign in" : "wait";
        e.turn = p.turn;
        e.code = code;
        e.resets_at = resets_at;
        p.out.push_back(proto::encode_driver_message(e));
        p.turn_open = false;
        p.dead = true;
        p.status = status;
    }

    // One step: the operation, the engine's settle, and the record.
    Record apply(Op op, std::int64_t t, const State& before) {
        Record r;
        r.op = op_name(op);
        r.t = t;
        Proc* p = host.live();
        switch (op) {
        case Op::Send: {
            const std::string body = "MAIL-" + std::to_string(mail_ids.size() + 1) + ".";
            const std::string out = eng->handle_rpc(
                "bo", std::string(R"({"op":"bus.send","to":"ada","subject":"walk","body":")") + body + R"("})");
            if (out.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "peer-start walk: bus.send was refused: %s\n", out.c_str());
                std::exit(1);
            }
            mail_ids.push_back(json_field(out, "message_id"));
            break;
        }
        case Op::Done: {
            proto::Done done;
            done.turn = p->turn;
            done.outcome = proto::Outcome::Ok;
            p->out.push_back(proto::encode_driver_message(done));
            p->turn_open = false;
            break;
        }
        case Op::Exit:
            // Idle, it ends cleanly; in a turn, it crashes.
            p->dead = true;
            if (before.turn) p->signal = 9;
            else p->status = 0;
            break;
        case Op::Stop:
            (void)window_prompt("/stop");
            break;
        case Op::Prompt:
            (void)window_prompt("PERSON-" + std::to_string(next_person++) + ".");
            break;
        case Op::SignOut:
            says_error_and_ends(*p, proto::ErrorCode::NoCredential, std::nullopt, 1);
            break;
        case Op::SignIn:
            (void)eng->drivers().resume_after_sign_in(sid, clock.now_ms());
            break;
        case Op::CreditsOut:
            says_error_and_ends(*p, proto::ErrorCode::UsageLimit,
                                (kBaseMs + static_cast<std::uint64_t>(t) * kUnitMs) / 1000, 0);
            break;
        case Op::Tick:
            clock.advance(kUnitMs);
            break;
        case Op::Break:
        case Op::Fix:
            host.failing = !host.failing;
            break;
        }
        settle();
        if (fault == "stoppedmail") {
            // The wrong thing: held mail for a stopped AI, and its driver is started for it.
            const State now = observe();
            bool held = false;
            for (const auto& s : now.stage) held = held || s == "held";
            if (now.stopped && held && !now.running) {
                (void)eng->drivers().start_driver(sid);
                ++fired;
                settle();
            }
        }
        r.failing = host.failing;
        r.st = observe();
        r.tries = r.st.attempts - before.attempts;
        r.spawned = r.st.spawns - before.spawns;
        return r;
    }
};

struct Choice {
    Op op;
    unsigned weight;
};

// By weight; an operation that is not possible in the state is drawn again. A broken outside world is fixed more
// often than it breaks, so that mail flows between the failed starts.
constexpr std::array<Choice, 11> kChoices = {{
    {Op::Send, 10},   {Op::Done, 12},       {Op::Exit, 4},  {Op::Stop, 3},  {Op::Prompt, 6}, {Op::SignOut, 2},
    {Op::SignIn, 6},  {Op::CreditsOut, 3},  {Op::Tick, 8},  {Op::Break, 3}, {Op::Fix, 6},
}};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "stoppedmail" && args.faulty != "everypass") {
        std::fprintf(stderr, "peer-start walk: unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    // A script instead of the seeded choice: "op,op,..." (for one finding's shortest sequence).
    std::vector<std::pair<Op, std::int64_t>> script;
    for (int i = 4; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg.rfind("--script=", 0) != 0) continue;
        std::string_view rest = arg.substr(9);
        while (!rest.empty()) {
            const auto comma = rest.find(',');
            std::string_view item = rest.substr(0, comma);
            rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            std::int64_t ahead = 0;
            if (const auto plus = item.find('+'); plus != std::string_view::npos) {
                (void)std::from_chars(item.data() + plus + 1, item.data() + item.size(), ahead);
                item = item.substr(0, plus);
            }
            bool found = false;
            for (const auto& c : kChoices) {
                if (item == op_name(c.op)) {
                    script.emplace_back(c.op, c.op == Op::CreditsOut ? (ahead > 0 ? ahead : 1) : 0);
                    found = true;
                }
            }
            if (!found) {
                std::fprintf(stderr, "peer-start walk: unknown script step %.*s\n", static_cast<int>(item.size()),
                             item.data());
                return 2;
            }
        }
    }

    Walk w;
    for (int i = 4; i < argc; ++i) w.debug = w.debug || std::string_view(argv[i]) == "--debug";
    w.host.debug = w.debug;
    if (!w.open(args.seed, args.faulty)) {
        std::fprintf(stderr, "peer-start walk: the engine did not open\n");
        return 1;
    }
    walk::Random rng(args.seed);
    std::vector<Record> records;
    State st = w.observe();
    records.push_back(Record{"init", 0, false, 0, 0, st});
    unsigned total = 0;
    for (const auto& c : kChoices) total += c.weight;
    std::int64_t max_t = 0;
    const int steps = script.empty() ? args.steps : static_cast<int>(script.size());
    for (int i = 0; i < steps; ++i) {
        Op op = Op::Send;
        std::int64_t t = 0;
        if (!script.empty()) {
            op = script[static_cast<std::size_t>(i)].first;
            if (!w.enabled(op, st)) {
                std::fprintf(stderr, "peer-start walk: script step %d (%s) is not possible here\n", i + 1, op_name(op));
                return 1;
            }
            if (op == Op::CreditsOut) t = st.clock + script[static_cast<std::size_t>(i)].second;
        } else {
            // The seeded choice: an operation by weight, again until one is possible in this state.
            for (;;) {
                unsigned pick = rng.below(total);
                const Choice* chosen = &kChoices[0];
                for (const auto& c : kChoices) {
                    if (pick < c.weight) {
                        chosen = &c;
                        break;
                    }
                    pick -= c.weight;
                }
                op = chosen->op;
                if (w.enabled(op, st)) break;
            }
            if (op == Op::CreditsOut) t = st.clock + 1 + static_cast<std::int64_t>(rng.below(3));
        }
        if (t > max_t) max_t = t;
        if (w.debug) std::fprintf(stderr, "step %d: %s\n", i + 1, op_name(op));
        records.push_back(w.apply(op, t, st));
        st = records.back().st;
        if (w.debug) {
            std::fprintf(stderr, "  record %d: %s\n", i + 2,
                         records.back().text(static_cast<int>(st.stage.size() > 0 ? st.stage.size() : 1)).c_str());
        }
    }
    if (!args.faulty.empty()) {
        std::printf("peer-start walk: fault %s fired %d times\n", args.faulty.c_str(), w.fired);
        if (w.fired == 0) {
            std::fprintf(stderr, "peer-start walk: the fault %s never fired in this walk\n", args.faulty.c_str());
            return 1;
        }
    }
    const int msgs = std::max<int>(1, static_cast<int>(w.mail_ids.size()));
    const std::int64_t max_time = std::max<std::int64_t>({st.clock, max_t, 1}) + 1;
    std::vector<std::string> lines;
    lines.reserve(records.size());
    for (const auto& r : records) lines.push_back(r.text(msgs));
    const std::string defs = "(* app/tests/peer_start_walk.cpp, seed " + std::to_string(args.seed) +
                             (args.faulty.empty() ? "" : ", faulty " + args.faulty) + " *)\nTraceMsgs == " +
                             std::to_string(msgs) + "\nTraceTime == " + std::to_string(max_time) +
                             "\nTraceNever == TraceTime + 1";
    if (!walk::write(args.out, "AppPeerStartTraceData", lines, defs)) return 1;
    return 0;
}
