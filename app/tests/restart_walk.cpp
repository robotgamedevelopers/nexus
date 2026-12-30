// The walk of the person's /stop and /restart: a trace of the code, for app/bus/models/AppRestart.tla.
//
// It drives the real objects and writes down what they hold. Nothing in a record is written by hand:
//   * UnifiedServerEngine (app/engine/engine.cpp), with its own DriverSessionManager, BusEngine and
//     SessionCursorEngine; the person's prompt, /stop and /restart go in through the window's prompt outbox
//     (dispatch_window_prompts, apply_slash_command), another AI's message through the bus.send rpc;
//   * a process host of the walk's own (WalkHost below, the mock host with one driver steered at a time): it plays
//     the drivers, and is the outside world: a driver line, a driver exit, a Codex boot reply or error, a write that
//     fails because stdin is closed or the queue is full;
//   * the manual clock the unit tests use. No real time, no socket, no network; nothing outside the working directory
//     but the engine's own fresh state directory under the temporary directory, removed at the end.
//
// Two AIs, three tabs: AI a has tabs a1 and a2, AI b has b1. A seed gives one AI the Codex harness (it boots:
// initialize, then thread open) and the other a harness that does not boot: Mock (the nexus driver protocol itself)
// or Claude (the vendor CLI's stream-json; the host here answers as that CLI does and takes every steer it is sent).
// restart.cpp asks of a harness only whether it boots, so the two are one to it (Grok, Antigravity and Muse boot as
// Codex does, in one step: app/drivers/tests/restart_test.cpp).
// A seed also says whose starts wait for what they need (app/drivers/start_gate.cpp): seeds 1..8 nobody's, 9..16 AI a's,
// 17..24 AI b's, 25..32 both, 33..40 nobody's again; never Mock's, which has no definition and no login. The walk plays both answers:
// the definition (in the engine's place, which reads it off its loop) and the login gate, "arrive" and "refuse".
// Each step picks one operation
// or outside event with the seeded generator, applies it, lets the engine tick until nothing changes, then records
// what the code shows of its state, read through its public accessors (DriverSessionManager::session and
// driver_pid, BusEngine::snapshot and stopped, SessionCursorEngine::stopped) and what the host saw happen to its
// processes (which driver lives, what it was sent: its boot requests, its turns, a stop line). Nothing of the product
// is added for the walk: what the code holds and shows nowhere (a restart's pending mark) the model follows from the
// steps, and AppRestartTrace compares what is shown.
//
// Each message of another AI is an id per tab (1..kMailMax), the least one free when it is sent and free again once
// no copy of it is held, waiting or queued; the record gives the bus's held and waiting messages, each queued
// prompt's messages ({} for a prompt of the person's), and those written to a driver at least once.
//
// AppRestartTrace.tla requires each record to be the AppRestart action its op names, applied to the record before
// (TraceSpec, AppRestartTrace.cfg), and states AppRestart's invariants along the trace (AppRestartObserved.cfg;
// AppRestartObservedSurvey.cfg prints every record that breaks one).
//
// usage: app_engine_restart_walk SEED STEPS OUT.tla [--faulty-KIND] [--script=op:tab,op:tab,...]
// A script replaces the seeded choice with the operations given (for one finding's shortest sequence); the
// operations are prompt, enter, stop, restart, mail, out, done, exit, bootok, booterr, timeout, stdinclose, queuefull,
// queuedrain, arrive and refuse, the tabs a1, a2 and b1.
//
// The four --faulty-KIND switches make this build do one wrong thing a real bug would, in the walk only (the
// product has no switch for them): earlymail (a /restart ends the hold as a prompt does, so held mail is given
// before the person prompts), deadready (the fresh driver of a /restart is dead and its death is not reported),
// oldalive (the old driver ignores the end a /restart gives it), nologin (a start's login is said to be there unasked).
#include "app/bus/tests/walk.h"
#include "app/drivers/hook_calls.h"
#include "app/drivers/protocol.h"
#include "app/drivers/sessions.h"
#include "app/drivers/tests/recovery_walk_probe.h"
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/session_action.h"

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
#include <utility>
#include <variant>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <stdlib.h>
#include <unistd.h>  // mkdtemp on macOS
#endif

namespace nexus::app::bus {

struct BusRetryWalkProbe {
    static bool held(const BusEngine& bus, std::uint64_t session, std::uint64_t now_ms) {
        std::lock_guard<std::mutex> lock(bus.mu_);
        const auto retry = bus.retry_at_.find(session);
        return retry != bus.retry_at_.end() && now_ms < retry->second;
    }
};

} // namespace nexus::app::bus

namespace {

using namespace nexus::app;
namespace dr = nexus::app::drivers;
namespace proto = nexus::app::drivers::proto;

constexpr int kTabs = 3;
constexpr std::array<const char*, kTabs> kTabLabel = {"a1", "a2", "b1"};
constexpr std::array<int, kTabs> kTabAi = {0, 0, 1};
constexpr std::array<const char*, 2> kAiLabel = {"a", "b"};
constexpr std::array<const char*, 2> kAiName = {"ada", "bo"};
// The model's bounds (AppRestart.cfg QMax and MailMax): the walk offers a prompt or a message only inside them.
constexpr std::size_t kQueueMax = 2;
constexpr int kMailMax = 2;
// At most this many engine ticks after a step (AppRestart.tla Settle): enough for anything that settles (it takes a
// few), and a bound on what does not (QueuedIsBusy puts two copies of a message in a booting driver's queue a tick).
constexpr int kSettleTicks = 16;

enum class Wr { Ok, Closed, Full };

// One driver process, as the host knows it.
struct Proc {
    std::int64_t pid = 0;
    int tab = -1;
    std::uint64_t epoch = 0;        // its AI's /restart count when it was spawned
    std::deque<std::string> out;    // stdout lines not yet read
    bool dead = false;
    int status = 0;
    std::optional<int> signal;
    Wr wr = Wr::Ok;
    bool said = false;              // a line of its output has been read
    bool unkillable = false;        // --faulty-oldalive: it ignores terminate
    int term_polls = -1;            // TERMed: the polls of its exit it still outlives (KILL ends it at once)
    bool ghost = false;             // --faulty-deadready: dead, and it does not say so
    // What it was sent.
    std::uint64_t boot_id = 0;      // Codex: the id of the boot request it has not answered
    int boot_kind = 0;              // 1 initialize, 2 thread open
    std::vector<std::string> steer_uuids;  // Claude: the steers written into the open turn, to be taken at its end
    std::vector<std::uint64_t> steer_calls;  // Codex: the steers written into the open turn, answered as it ends
    std::uint64_t turn = 0;         // Mock: the turn of the last Send line
    std::uint64_t turns = 0;        // turn lines written
    bool turn_open = false;         // a turn line was written and no end was sent for it
    bool turn_started = false;      // Codex: turn/started sent for it
    bool stop_written = false;      // a stop line was written since the turn line
};

std::optional<std::uint64_t> json_id(std::string_view line) {
    const std::string_view marker = "\"id\":";
    const auto at = line.find(marker);
    if (at == std::string_view::npos) return std::nullopt;
    const char* begin = line.data() + at + marker.size();
    const char* end = line.data() + line.size();
    while (begin < end && *begin == ' ') ++begin;
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(begin, end, value);
    if (parsed.ec != std::errc{}) return std::nullopt;
    return value;
}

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

// The first line a Mock driver writes.
std::string hello_line() {
    proto::Hello hello;
    hello.harness = "mock";
    return proto::encode_driver_message(hello);
}

// The first line the Claude CLI writes: its session.
std::string claude_init_line(int tab) {
    // With a version that can hold the admin's shell-guard hook: an older one is stopped at its init (hook_calls.h).
    return std::string(R"({"type":"system","subtype":"init","claude_code_version":")") +
           std::string(dr::kGuardHookMinClaudeVersion) + R"(","session_id":"vend-)" + kTabLabel[tab] + R"("})";
}

// The value of a string field in a line of JSON the adapters wrote (no escapes in what the walk looks for).
std::string json_str(std::string_view line, std::string_view key) {
    const std::string marker = "\"" + std::string(key) + "\":\"";
    const auto at = line.find(marker);
    if (at == std::string_view::npos) return {};
    const auto end = line.find('"', at + marker.size());
    if (end == std::string_view::npos) return {};
    return std::string(line.substr(at + marker.size(), end - at - marker.size()));
}

class WalkHost final : public dr::ProcessHost {
public:
    std::array<std::string, kTabs> tab_dir;       // a spawn is of the tab whose project directory it runs in
    std::array<bool, kTabs> codex{};
    std::array<bool, kTabs> claude{};
    std::array<std::uint64_t, 2> epoch{};         // per AI: /restart commands the person has given
    std::vector<std::unique_ptr<Proc>> procs;     // every process ever spawned; never erased
    std::map<int, int> mail_writes;               // message number -> times its body was written to a driver
    // This step's counts, reset by the walk before each step.
    std::array<int, kTabs> spawned{};
    std::array<int, kTabs> gave{};                // message bodies written for the first time
    std::array<int, kTabs> again{};               // message bodies written a second time or more
    int pre = 0;                                  // of gave: written before this step's person prompt was
    std::string person_token;                     // this step's person prompt, when the step is one
    int person_tab = -1;
    bool person_written = false;
    bool fault_oldalive = false;
    bool fault_deadready = false;
    std::array<bool, kTabs> next_spawn_ghost{};
    std::array<int, kTabs> beside{};              // this step's spawns while an older driver of the tab still ran

    dr::Status spawn(const dr::HarnessLaunchSpec& spec, const std::vector<int>&,
                     std::unique_ptr<dr::ProcessHandle>& out) override {
        int tab = -1;
        for (int t = 0; t < kTabs; ++t) {
            if (!tab_dir[t].empty() && spec.cwd.find(tab_dir[t]) != std::string::npos) tab = t;
        }
        if (tab < 0) return dr::Status::failed("restart walk: spawn outside its tabs: " + spec.cwd);
        auto p = std::make_unique<Proc>();
        p->pid = static_cast<std::int64_t>(1000 + procs.size());
        p->tab = tab;
        p->epoch = epoch[kTabAi[tab]];
        p->unkillable = fault_oldalive;
        if (next_spawn_ghost[tab]) {
            next_spawn_ghost[tab] = false;
            p->ghost = true;
            p->dead = true;
            p->status = 1;
            // A line it wrote before it died: whatever "seen alive" asks of a fresh driver, this one gave it.
            p->out.push_back(codex[tab] ? std::string(R"({"method":"walk/started","params":{}})")
                             : claude[tab] ? claude_init_line(tab) : hello_line());
        }
        ++spawned[tab];
        for (const auto& old : procs) {
            if (old->tab == tab && !old->dead) ++beside[tab];
        }
        out = std::make_unique<Handle>(*this, *p);
        procs.push_back(std::move(p));
        return dr::Status::ok();
    }

    Proc* by_pid(std::int64_t pid) {
        for (auto& p : procs) {
            if (p->pid == pid) return p.get();
        }
        return nullptr;
    }

    // Live processes of the tab that were spawned before its AI's latest /restart.
    int stale(int tab) const {
        int n = 0;
        for (const auto& p : procs) {
            if (p->tab == tab && !p->dead && p->epoch < epoch[kTabAi[tab]]) ++n;
        }
        return n;
    }

    // Live processes of the tab other than the one the manager holds.
    int strays(int tab, std::int64_t held_pid) const {
        int n = 0;
        for (const auto& p : procs) {
            if (p->tab == tab && !p->dead && p->pid != held_pid) ++n;
        }
        return n;
    }

private:
    void wrote(Proc& p, std::string_view line) {
        const int tab = p.tab;
        if (!person_token.empty() && tab == person_tab && line.find(person_token) != std::string_view::npos)
            person_written = true;
        for (int k : mail_tokens(line)) {
            if (++mail_writes[k] == 1) {
                ++gave[tab];
                if (tab == person_tab && !person_written) ++pre;
            } else {
                ++again[tab];
            }
        }
        if (codex[tab]) {
            if (line.find("\"method\":\"initialize\"") != std::string_view::npos) {
                p.boot_kind = 1;
                p.boot_id = json_id(line).value_or(0);
            } else if (line.find("\"method\":\"account/read\"") != std::string_view::npos) {
                // Between the two it reads its account (models/CodexBoot.tla has that step): signed in, and answered at
                // once, so a bootok goes from initialize to the thread as the model has it.
                p.out.push_back("{\"id\":" + std::to_string(json_id(line).value_or(0)) +
                                R"(,"result":{"account":{"type":"chatgpt","email":"person@example.com","planType":"plus"},"requiresOpenaiAuth":true}})");
            } else if (line.find("\"method\":\"thread/start\"") != std::string_view::npos ||
                       line.find("\"method\":\"thread/resume\"") != std::string_view::npos) {
                p.boot_kind = 2;
                p.boot_id = json_id(line).value_or(0);
            } else if (line.find("\"method\":\"turn/start\"") != std::string_view::npos) {
                ++p.turns;
                p.turn_open = true;
                p.turn_started = false;
                p.stop_written = false;
                // The restart model's open turn is ready for mail. Acknowledge the
                // turn/start request with its ID here. Out and Done still own the
                // notifications. The driver tests cover mail before this answer.
                p.out.push_back(R"({"id":)" + std::to_string(json_id(line).value_or(0)) +
                                R"(,"result":{"turn":{"id":"vt-)" + std::to_string(p.turns) + R"("}}})");
                p.steer_calls.clear();
            } else if (line.find("\"method\":\"turn/steer\"") != std::string_view::npos) {
                p.steer_calls.push_back(json_id(line).value_or(0));
            } else if (line.find("\"method\":\"turn/interrupt\"") != std::string_view::npos) {
                p.stop_written = true;
            }
            return;
        }
        if (claude[tab]) {
            if (line.find("\"subtype\":\"interrupt\"") != std::string_view::npos) {
                p.stop_written = true;
            } else if (line.find("\"type\":\"user\"") != std::string_view::npos) {
                // A steer carries a uuid; the turn's own prompt does not (adapters.cpp encode_steer, encode_turn_start).
                const std::string uuid = json_str(line, "uuid");
                if (!uuid.empty()) {
                    p.steer_uuids.push_back(uuid);
                } else {
                    ++p.turns;
                    p.turn_open = true;
                    p.stop_written = false;
                    p.steer_uuids.clear();
                }
            }
            return;
        }
        proto::ServerMessage msg;
        if (!proto::decode_server_message(line, msg).is_ok()) return;
        if (const auto* send = std::get_if<proto::Send>(&msg)) {
            ++p.turns;
            p.turn = send->turn;
            p.turn_open = true;
            p.stop_written = false;
        } else if (std::get_if<proto::Stop>(&msg)) {
            p.stop_written = true;
        }
    }

    class Handle final : public dr::ProcessHandle {
    public:
        Handle(WalkHost& host, Proc& p) : host_(host), p_(p) {}
        // The POSIX handle's destructor kills and reaps a child that still runs (process_posix.cpp).
        ~Handle() override {
            if (!p_.dead && !p_.unkillable) {
                p_.dead = true;
                p_.signal = 9;
            }
        }
        dr::Status write_line(std::string_view line) override {
            return write_line_with_evidence(line).status;
        }
        dr::ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            if (p_.ghost) return {dr::Status::ok()};
            if (p_.dead || p_.wr == Wr::Closed) return {dr::Status::failed("driver stdin closed"), true};
            if (p_.wr == Wr::Full) return {dr::Status::refused("driver stdin queue full"), true};
            host_.wrote(p_, line);
            return {dr::Status::ok()};
        }
        dr::Status close_stdin() override {
            if (!p_.dead && !p_.ghost && !p_.unkillable) p_.dead = true;  // a harness ends with its input
            return dr::Status::ok();
        }
        dr::Status read_lines(int, std::vector<std::string>& lines, bool& eof) override {
            lines.clear();
            while (!p_.out.empty()) {
                lines.push_back(std::move(p_.out.front()));
                p_.out.pop_front();
            }
            if (!lines.empty()) p_.said = true;
            eof = p_.dead && !p_.ghost;
            return dr::Status::ok();
        }
        dr::ProcessExit poll_exit() override {
            if (!p_.dead && p_.term_polls >= 0 && p_.term_polls-- == 0) {
                p_.dead = true;
                p_.signal = 15;
            }
            if (p_.ghost || !p_.dead) return dr::ProcessExit{};
            dr::ProcessExit ex;
            ex.exited = true;
            if (p_.signal) ex.signal = p_.signal;
            else ex.status = p_.status;
            return ex;
        }
        dr::Status terminate(bool force) override {
            if (p_.unkillable) return dr::Status::ok();
            if (!p_.dead && force) {
                p_.dead = true;
                p_.signal = 9;
            } else if (!p_.dead && p_.term_polls < 0) {
                p_.term_polls = 3;  // it takes a moment to go, as a real one does
            }
            return dr::Status::ok();
        }
        std::int64_t pid() const override { return p_.pid; }

    private:
        WalkHost& host_;
        Proc& p_;
    };
};

enum class Op {
    Prompt, Enter, Stop, Restart, Mail, Out, Done, Exit, BootOk, BootErr, Timeout, StdinClose, QueueFull, QueueDrain,
    Arrive, Refuse
};

const char* op_name(Op op) {
    switch (op) {
    case Op::Prompt: return "prompt";
    case Op::Enter: return "enter";
    case Op::Stop: return "stop";
    case Op::Restart: return "restart";
    case Op::Mail: return "mail";
    case Op::Out: return "out";
    case Op::Done: return "done";
    case Op::Exit: return "exit";
    case Op::BootOk: return "bootok";
    case Op::BootErr: return "booterr";
    case Op::Timeout: return "timeout";
    case Op::StdinClose: return "stdinclose";
    case Op::QueueFull: return "queuefull";
    case Op::QueueDrain: return "queuedrain";
    case Op::Arrive: return "arrive";
    case Op::Refuse: return "refuse";
    }
    return "?";
}

// What the code holds of one tab, and what the host saw of its processes.
struct TabState {
    bool live = false;       // the process the manager holds is running (the host's word)
    bool alive = false;      // the manager's own belief (SessionSnapshot::driver_alive)
    std::string need = "none";   // what the start of a tab with no driver waits for: "def", "login" (start_waits)
    std::string boot = "ready";  // a Codex driver: its boot request not yet answered (the host's word)
    std::string turn = "none";
    std::string intr = "no";     // "sent": a stop line was written into the open turn (the host's word)
    std::vector<std::set<int>> queue;  // each queued prompt's messages; {} a prompt of the person's
    bool stopped = false;
    bool down = false;
    std::string wr = "ok";
    int stale = 0;
    int strays = 0;          // drivers beside the one it holds, now or when one was started in this step
    bool said = false;
    std::set<int> held;      // the bus: messages for the tab it holds (MessageStage::Held)
    std::set<int> waiting;   // the bus: messages for the tab not yet taken by a driver (Queued, WakeFailed, TakenPending)
    std::set<int> written;   // of those held, waiting or queued: written to a driver of the tab at least once
    std::uint32_t failed_starts = 0;  // SessionSnapshot::failed_starts and starts_held
    bool starts_held = false;
    int steers = 0;          // messages of other AIs accepted as steers and not yet written
    std::set<int> live_ids() const {
        std::set<int> all = held;
        all.insert(waiting.begin(), waiting.end());
        for (const auto& q : queue) all.insert(q.begin(), q.end());
        return all;
    }
};

struct State {
    std::array<TabState, kTabs> tab;
    std::array<bool, 2> bus_stop{};
    std::array<bool, 2> cur_stop{};

    std::string text() const;
};

std::string tla_str(const std::string& s) { return "\"" + s + "\""; }

std::string tla_set(const std::set<int>& ids) {
    std::string out = "{";
    for (int i : ids) out += (out.size() > 1 ? ", " : "") + std::to_string(i);
    return out + "}";
}

std::string State::text() const {
    std::string out = "s |-> [";
    for (int t = 0; t < kTabs; ++t) {
        const TabState& x = tab[t];
        std::string q = "<<";
        for (std::size_t i = 0; i < x.queue.size(); ++i) q += (i ? ", " : "") + tla_set(x.queue[i]);
        q += ">>";
        out += std::string(t ? ", " : "") + kTabLabel[t] + " |-> [proc |-> " + tla_str(x.live ? "live" : "none") +
               ", alive |-> " + walk::boolean(x.alive) + ", need |-> " + tla_str(x.need) + ", boot |-> " + tla_str(x.boot) + ", turn |-> " +
               tla_str(x.turn) + ", intr |-> " + tla_str(x.intr) + ", q |-> " + q + ", stopped |-> " +
               walk::boolean(x.stopped) + ", down |-> " + walk::boolean(x.down) + ", wr |-> " + tla_str(x.wr) +
               ", stale |-> " + std::to_string(x.stale) + ", strays |-> " + std::to_string(x.strays) +
               ", said |-> " + walk::boolean(x.said) + ", bh |-> " + tla_set(x.held) + ", bq |-> " +
               tla_set(x.waiting) + ", w |-> " + tla_set(x.written) + ", fs |-> " + std::to_string(x.failed_starts) + ", sh |-> " +
               walk::boolean(x.starts_held) + ", steers |-> " + std::to_string(x.steers) +
               "]";
    }
    out += "], busStop |-> [";
    for (int a = 0; a < 2; ++a) out += std::string(a ? ", " : "") + kAiLabel[a] + " |-> " + walk::boolean(bus_stop[a]);
    out += "], curStop |-> [";
    for (int a = 0; a < 2; ++a) out += std::string(a ? ", " : "") + kAiLabel[a] + " |-> " + walk::boolean(cur_stop[a]);
    out += "]";
    return out;
}

// An odd seed: the AI with two tabs has the Codex harness. An even one: the AI with one tab has it.
int codex_ai_of(std::uint32_t seed) { return (seed % 2 == 1) ? 0 : 1; }
// The other AI's harness: Mock for seeds 0, 1, 4, 5, ... and Claude for 2, 3, 6, 7, ...
bool plain_is_claude_of(std::uint32_t seed) { return (seed / 2) % 2 == 1; }
// Whether the AI's starts wait for its definition and login.
bool waits_of(std::uint32_t seed, int ai) {
    const bool mock = ai != codex_ai_of(seed) && !plain_is_claude_of(seed);
    return !mock && ((((seed + 7) / 8 - 1) >> ai) & 1U) != 0;
}

struct Walk {
    std::filesystem::path dir;
    bus::ManualClock clock;
    WalkHost host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::uint64_t cmd_seq = 0;
    std::array<std::string, kTabs> sid;
    std::array<std::uint64_t, kTabs> bus_sid{};
    int next_mail = 1;
    int next_person = 1;
    // What the login gate says of each tab's account when it is asked next; once said, it waits again.
    std::array<dr::DriverSessionManager::StartAnswer, kTabs> login{};
    std::string fault;
    bool forgot_cut_recovery = false;

    ~Walk() {
        if (eng) eng->close();
        eng.reset();
        std::error_code ec;
        if (!dir.empty()) std::filesystem::remove_all(dir, ec);
    }

    bool open(std::uint32_t seed, const std::string& faulty) {
        fault = faulty;
        host.fault_oldalive = faulty == "oldalive";
        host.fault_deadready = faulty == "deadready";
        // The engine's state directory is a fresh one under the temporary directory, as the engine's own tests make
        // theirs (engine_bus_delivery_test.cpp, make_temp_dir), and is removed at the end. Not the working directory:
        // the engine's store syncs every write, and on a build directory's disk those syncs made a step cost a second
        // and more (100 steps past the 2-minute cap of a check); on CI's and the benches' tmpfs /tmp, milliseconds.
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
        if (ec) return false;
        const std::string name = "nexus-restart-walk-" + std::to_string(seed) + (faulty.empty() ? "" : "-" + faulty);
#if !defined(_WIN32)
        std::string tmpl = (base / (name + "-XXXXXX")).string();
        if (::mkdtemp(tmpl.data()) == nullptr) return false;
        dir = tmpl;
#else
        dir = base / (name + "-" + std::to_string(::_getpid()));
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        if (ec) return false;
#endif
        const int codex_ai = codex_ai_of(seed);
        const bool plain_is_claude = plain_is_claude_of(seed);
        engine::EngineConfig cfg;
        cfg.state_dir = dir.string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000000a11e5";
        cfg.game_dir = NEXUS_TEST_REPO_ROOT;
        cfg.repo_root = NEXUS_TEST_REPO_ROOT;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        if (!eng->open().ok()) return false;
        // A Claude starts only with a login (claude_token.h): a made-up one, for the walk's answering host.
        eng->drivers().set_claude_token_source([](const dr::SessionConfig&, int& fd) {
            return engine::claude_token_pipe("made-up-sign-in-not-real", fd);
        });
        for (int a = 0; a < 2; ++a) {
            vault::PqIdentity id;
            if (!eng->vault().create_seat_identity(kAiName[a], kAiName[a], vault::Owner{"made-up-owner"}, id, true, false).ok())
                return false;
            if (!eng->bus().add_ai(kAiName[a]).ok) return false;
        }
        login.fill(dr::DriverSessionManager::StartAnswer::Waits);
        eng->drivers().set_definition_required([seed](const std::string& ai) {
            return waits_of(seed, ai == kAiName[0] ? 0 : 1);
        });
        if (waits_of(seed, 0) || waits_of(seed, 1)) eng->drivers().set_login_gate([this, seed](const dr::SessionConfig& c, std::string& why) {
            for (int t = 0; t < kTabs; ++t) {
                if (c.account != kTabLabel[t]) continue;
                if (!waits_of(seed, kTabAi[t]) || fault == "nologin") return dr::DriverSessionManager::StartAnswer::Ready;
                why = "made up";
                return std::exchange(login[static_cast<std::size_t>(t)], dr::DriverSessionManager::StartAnswer::Waits);
            }
            why = "not an account of the walk's";
            return dr::DriverSessionManager::StartAnswer::Refused;
        });
        const std::array<const char*, kTabs> slug = {"main", "side", "main"};
        for (int t = 0; t < kTabs; ++t) {
            const int a = kTabAi[t];
            std::uint64_t id = 0;
            if (!eng->bus().open_session(kAiName[a], id, slug[t], "local", true).ok) return false;
            bus_sid[t] = id;
            sid[t] = std::to_string(id);
            dr::SessionConfig c;
            c.session_id = sid[t];
            c.ai_name = kAiName[a];
            c.binary = "/bin/walk-driver";
            c.account = kTabLabel[t];  // one each, so that one tab's login is answered at a time
            c.project_dir = (dir / (std::string("proj-") + kTabLabel[t])).string();
            std::filesystem::create_directories(c.project_dir, ec);
            host.tab_dir[t] = c.project_dir;
            host.codex[t] = a == codex_ai;
            host.claude[t] = !host.codex[t] && plain_is_claude;
            if (host.codex[t]) {
                c.harness = dr::Harness::Codex;
                c.account_home = c.project_dir;
                c.include_project_tools = false;
            } else if (host.claude[t]) {
                c.harness = dr::Harness::Claude;
            } else {
                c.harness = dr::Harness::Mock;
            }
            if (!eng->drivers().create_or_update_session(c).is_ok()) return false;
            if (const auto started = eng->drivers().start_driver(c.session_id); !started.is_ok()) {
                std::fprintf(stderr, "restart walk: %s did not start: %s\n", c.ai_name.c_str(), started.message().c_str());
                return false;
            }
        }
        settle();
        return true;
    }

    Proc* held(int t) {
        const std::int64_t pid = eng->drivers().driver_pid(sid[t]);
        return pid < 0 ? nullptr : host.by_pid(pid);
    }

    // The id of each message of another AI, per tab: MAIL-<k> -> its id (1..kMailMax).
    std::array<std::map<int, int>, kTabs> mail_id;

    std::set<int> ids_of(int t, std::string_view text) const {
        std::set<int> ids;
        for (int k : mail_tokens(text)) {
            const auto it = mail_id[t].find(k);
            ids.insert(it == mail_id[t].end() ? 0 : it->second);  // 0: a message the walk never sent to this tab
        }
        return ids;
    }

    State observe() {
        State st;
        const bus::BusState bs = eng->bus().snapshot();
        for (int t = 0; t < kTabs; ++t) {
            TabState& x = st.tab[t];
            const dr::SessionSnapshot* snap = eng->drivers().session(sid[t]);
            const Proc* p = held(t);
            x.live = p != nullptr && !p->dead;
            x.alive = snap->driver_alive;
            const auto read = eng->drivers().definition_wait(sid[t]);
            using Read = dr::DriverSessionManager::DefinitionWait;
            x.need = !eng->drivers().start_waits(sid[t])                 ? "none"
                     : read == Read::Wanted || read == Read::Loading ? "def"
                                                                      : "login";
            // A Codex driver boots: initialize (boot_kind 1), then thread open (2); the request it has not answered
            // is its boot step. Every other harness, and a Codex driver whose thread is open, is ready.
            x.boot = !x.live || !host.codex[t]   ? "ready"
                     : p->boot_kind == 1         ? "init"
                     : p->boot_kind == 2 && p->boot_id != 0 ? "thread"
                                                            : "ready";
            x.turn = snap->open_turn == 0 ? "none" : snap->open_turn_is_peer ? "peer" : "person";
            x.intr = snap->open_turn != 0 && x.live && p->turn_open && p->stop_written ? "sent" : "no";
            for (const auto& q : snap->queue) {
                if (!q.is_peer) {
                    x.queue.emplace_back();
                } else {
                    x.queue.push_back(ids_of(t, q.text));
                }
            }
            x.stopped = snap->stopped_by_person;
            x.down = snap->driver_down;
            x.failed_starts = snap->failed_starts;
            x.starts_held = snap->starts_held;
            x.wr = !x.live ? "ok" : p->wr == Wr::Ok ? "ok" : p->wr == Wr::Closed ? "closed" : "full";
            x.stale = host.stale(t);
            x.strays = host.strays(t, p != nullptr ? p->pid : -1) + host.beside[t];
            x.said = x.live && p->said;
            for (const auto& ps : snap->pending_steers) {
                if (!ps.person) x.steers += static_cast<int>(mail_tokens(ps.text).size());
            }
            for (const auto& m : bs.messages) {
                if (m.to_session != bus_sid[t]) continue;
                if (m.stage == bus::MessageStage::Held) {
                    const auto ids = ids_of(t, m.body);
                    x.held.insert(ids.begin(), ids.end());
                }
                if (m.stage == bus::MessageStage::Queued || m.stage == bus::MessageStage::WakeFailed ||
                    m.stage == bus::MessageStage::TakenPending) {
                    const auto ids = ids_of(t, m.body);
                    x.waiting.insert(ids.begin(), ids.end());
                }
            }
            // Written at least once, of the messages still held, waiting or queued: the host's count of each one's
            // body written to a driver.
            std::set<int> live_tokens;
            for (const auto& q : snap->queue) {
                if (q.is_peer) for (int k : mail_tokens(q.text)) live_tokens.insert(k);
            }
            for (const auto& m : bs.messages) {
                if (m.to_session != bus_sid[t]) continue;
                if (m.stage == bus::MessageStage::Held || m.stage == bus::MessageStage::Queued ||
                    m.stage == bus::MessageStage::WakeFailed || m.stage == bus::MessageStage::TakenPending) {
                    for (int k : mail_tokens(m.body)) live_tokens.insert(k);
                }
            }
            for (int k : live_tokens) {
                const auto wrote = host.mail_writes.find(k);
                if (wrote != host.mail_writes.end() && wrote->second > 0) {
                    const auto ids = ids_of(t, "MAIL-" + std::to_string(k) + ".");
                    x.written.insert(ids.begin(), ids.end());
                }
            }
        }
        for (int a = 0; a < 2; ++a) {
            st.bus_stop[a] = eng->bus().stopped(kAiName[a]);
            st.cur_stop[a] = eng->cursor_engine().stopped(kAiName[a]);
        }
        return st;
    }

    // The engine's own tick, until the state it holds has stood still for three ticks. The clock does not move.
    void settle() {
        std::string last;
        int same = 0;
        for (int i = 0; i < kSettleTicks && same < 3; ++i) {
            (void)eng->tick_bus();
            (void)eng->drivers().take_wanted_definitions();  // the reads go out; the walk answers them (arrive, refuse)
            const std::string now = observe().text();
            same = now == last ? same + 1 : 0;
            last = now;
        }
    }

    // The person types text in the tab: the window's prompt outbox, then the engine's dispatch.
    bool window_prompt(int t, const std::string& text) {
        sync::SyncCommand command;
        command.client_id = "walk";
        command.client_epoch = 1;
        command.cmd_seq = ++cmd_seq;
        command.name = sync::kCmdSessionSubmitPrompt;
        std::string id;
        return eng->store().transact([&](store::Transaction& tx) {
            return sync::enqueue_prompt_in_tx(tx, command, {sid[t], text}, id);
        }).is_ok();
    }

    // The person's empty Enter in the tab, as the window sends it.
    bool window_enter(int t) {
        sync::SyncCommand command;
        command.client_id = "walk";
        command.client_epoch = 1;
        command.cmd_seq = ++cmd_seq;
        command.name = sync::kCmdSessionTakeQueue;
        std::string id;
        return eng->store().transact([&](store::Transaction& tx) {
            return sync::enqueue_action_in_tx(tx, command, sid[t], {}, id);
        }).is_ok();
    }

    // The answer a /restart gave the person in the tab: the last notice it added to the transcript.
    std::string restart_answer(int t, std::size_t from) {
        const dr::SessionSnapshot* snap = eng->drivers().session(sid[t]);
        std::string answer;
        for (std::size_t i = from; i < snap->transcript.size(); ++i) {
            const auto& item = snap->transcript[i];
            if (item.kind == dr::SessionSnapshot::TranscriptItem::Kind::Notice && item.text.rfind("Restarting ", 0) == 0)
                answer = item.text;
        }
        if (answer.empty()) return "none";
        if (answer.find("the start failed") != std::string::npos) return "failed";
        if (answer.find("It is ready for your next prompt.") != std::string::npos) return "ready";
        if (answer.find("has not been seen alive yet") != std::string::npos) return "starting";
        if (answer.find("waiting for open turns to stop") != std::string::npos) return "waiting";
        if (answer.find("it ends now and starts again") != std::string::npos ||
            answer.find("it starts now") != std::string::npos)
            return "started";
        if (answer.find("could not be ended") != std::string::npos) return "stuck";
        return "other";
    }

    bool enabled(Op op, int t, const State& st) {
        const TabState& x = st.tab[t];
        Proc* p = held(t);
        const bool running = x.live && p != nullptr && !p->ghost;
        switch (op) {
        case Op::Prompt: return x.queue.size() < kQueueMax;
        case Op::Enter: {
            const auto* snap = eng->drivers().session(sid[t]);
            if (!snap->stopped_by_person && !snap->await_person) return false;
            return std::none_of(snap->queue.begin(), snap->queue.end(),
                                [](const auto& q) { return !q.is_peer && !q.is_wake; });
        }
        case Op::Stop:
        case Op::Restart: return true;
        case Op::Mail: return x.queue.size() < kQueueMax && x.live_ids().size() < static_cast<std::size_t>(kMailMax);
        case Op::Out: return running && x.boot == "ready";
        case Op::Done: return running && x.boot == "ready" && x.turn != "none" && p->turn_open;
        case Op::Exit: return running;
        case Op::BootOk:
        case Op::BootErr: return running && x.boot != "ready" && p->boot_id != 0 &&
                                 p->boot_kind == (x.boot == "init" ? 1 : 2);
        case Op::Timeout: {
            // A boot to time out, a driver that has said nothing yet (a restart may wait on it), or one older than its
            // AI's latest /restart.
            for (int u = 0; u < kTabs; ++u) {
                if ((st.tab[u].live && (st.tab[u].boot != "ready" || !st.tab[u].said)) || st.tab[u].stale > 0) return true;
            }
            return false;
        }
        case Op::StdinClose: return running && x.wr != "closed";
        case Op::QueueFull: return running && x.wr == "ok";
        case Op::QueueDrain: return running && x.wr == "full";
        case Op::Arrive:
        case Op::Refuse: return x.need != "none";
        }
        return false;
    }

    void emit(Proc& p, std::string line) { p.out.push_back(std::move(line)); }

    std::string thread_id(int t) const { return std::string("th-") + kTabLabel[t]; }

    // These are observations after the operation and its polls. The model derives them from its old state.
    std::string scheduler_fields(int forget_cut = -1) {
        const auto now = clock.now_ms();
        std::string recovery = "[";
        std::string dispatch = "[";
        for (int u = 0; u < kTabs; ++u) {
            auto rec = dr::DriverRecoveryWalkProbe::read(eng->drivers(), sid[u]).recovery;
            if (u == forget_cut && rec.owed && rec.work) {
                rec.settle();
                forgot_cut_recovery = true;
            }
            const auto left = rec.at_ms > now && rec.owed ? rec.at_ms - now : 0;
            const auto window = rec.forget_ms > now ? rec.forget_ms - now : 0;
            recovery += std::string(u ? ", " : "") + kTabLabel[u] + " |-> [kind |-> " +
                tla_str(!rec.owed ? "none" : rec.work ? "work" : "quiet") +
                ", left |-> " + std::to_string(left) + ", runs |-> " + std::to_string(rec.run) +
                ", window |-> " + std::to_string(window) + "]";
            dispatch += std::string(u ? ", " : "") + kTabLabel[u] + " |-> [retryHeld |-> " +
                walk::boolean(bus::BusRetryWalkProbe::held(eng->bus(), bus_sid[u], now)) +
                ", refused |-> " + walk::boolean(eng->drivers().start_is_refused(sid[u])) + "]";
        }
        return "recovery |-> " + recovery + "], dispatch |-> " + dispatch + "]";
    }

    // One step. Returns the record's fields that are of the step itself (the rest is the state after it).
    std::string apply(Op op, int t, const State& before) {
        const int a = kTabAi[t];
        host.spawned = {};
        host.beside = {};
        host.gave = {};
        host.again = {};
        host.pre = 0;
        host.person_token.clear();
        host.person_tab = -1;
        host.person_written = false;
        const auto began = clock.now_ms();
        clock.advance(1);
        std::string answer = "none";
        Proc* p = held(t);
        switch (op) {
        case Op::Prompt: {
            host.person_token = "PERSON-" + std::to_string(next_person++) + ".";
            host.person_tab = t;
            (void)window_prompt(t, host.person_token);
            break;
        }
        case Op::Enter:
            (void)window_enter(t);
            break;
        case Op::Stop:
            (void)window_prompt(t, "/stop");
            break;
        case Op::Restart: {
            ++host.epoch[a];
            if (host.fault_deadready) {
                // Of the AI whose harness does not boot: its /restart answers at once that the fresh driver is up.
                for (int u = 0; u < kTabs; ++u) host.next_spawn_ghost[u] = kTabAi[u] == a && !host.codex[u];
            }
            const std::size_t from = eng->drivers().session(sid[t])->transcript.size();
            (void)window_prompt(t, "/restart");
            settle();
            answer = restart_answer(t, from);
            host.next_spawn_ghost = {};
            if (fault == "earlymail") {
                // The wrong thing: the /restart ends the hold as the person's prompt does (engine.cpp, the is_prompt
                // branch of dispatch_window_prompts), so what was held for the AI is given to its fresh driver.
                std::size_t held_mail = 0;
                const State now = observe();
                for (int u = 0; u < kTabs; ++u) {
                    if (kTabAi[u] == a) held_mail += now.tab[u].live_ids().size();
                }
                if (held_mail > 0 && answer != "failed") {
                    for (int u = 0; u < kTabs; ++u) {
                        if (kTabAi[u] == a) (void)eng->drivers().end_stop_by_person(sid[u], clock.now_ms());
                    }
                    (void)eng->bus().prompted_by_person(kAiName[a]);
                }
            }
            break;
        }
        case Op::Mail: {
            const int from_ai = 1 - a;
            // Its id: the least one the tab has free (AppRestart.tla NewId).
            const std::set<int> used = before.tab[t].live_ids();
            int id = 1;
            while (used.count(id) != 0) ++id;
            mail_id[t][next_mail] = id;
            const std::string body = "MAIL-" + std::to_string(next_mail++) + ".";
            const std::string to = std::string(kAiName[a]) + "." + sid[t];
            (void)eng->handle_rpc(kAiName[from_ai], std::string(R"({"op":"bus.send","to":")") + to +
                                                        R"(","subject":"walk","body":")" + body + R"("})");
            break;
        }
        case Op::Out:
            if (host.codex[t]) {
                if (p->turn_open && !p->turn_started) {
                    p->turn_started = true;
                    emit(*p, R"({"method":"turn/started","params":{"threadId":")" + thread_id(t) +
                                 R"(","turn":{"id":"vt-)" + std::to_string(p->turns) + R"("}}})");
                } else if (p->turn_open) {
                    emit(*p, R"({"method":"item/agentMessage/delta","params":{"threadId":")" + thread_id(t) +
                                 R"(","turnId":"vt-)" + std::to_string(p->turns) + R"(","delta":"x"}})");
                } else {
                    emit(*p, R"({"method":"walk/idle","params":{}})");
                }
            } else if (host.claude[t]) {
                if (p->turn_open) {
                    emit(*p, R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,)"
                             R"("delta":{"type":"text_delta","text":"x"}}})");
                } else {
                    emit(*p, claude_init_line(t));
                }
            } else if (p->turn_open) {
                emit(*p, proto::encode_driver_message(proto::Text{p->turn, "x"}));
            } else {
                emit(*p, hello_line());
            }
            break;
        case Op::Done:
            if (host.codex[t]) {
                if (!p->turn_started) {
                    emit(*p, R"({"method":"turn/started","params":{"threadId":")" + thread_id(t) +
                                 R"(","turn":{"id":"vt-)" + std::to_string(p->turns) + R"("}}})");
                }
                // Codex answers each steer it took; nexus's turn ends when all are answered (models/HarnessSteers.tla).
                for (const std::uint64_t id : p->steer_calls)
                    emit(*p, "{\"id\":" + std::to_string(id) + R"(,"result":{"turnId":"vt-)" + std::to_string(p->turns) +
                                 R"("}})");
                p->steer_calls.clear();
                emit(*p, R"({"method":"turn/completed","params":{"threadId":")" + thread_id(t) +
                             R"(","turn":{"id":"vt-)" + std::to_string(p->turns) + R"(","status":")" +
                             (p->stop_written ? "interrupted" : "completed") + R"("}}})");
            } else if (host.claude[t]) {
                // The turn's result, naming every steer written into the turn as taken.
                std::string uuids;
                for (const auto& u : p->steer_uuids) uuids += std::string(uuids.empty() ? "" : ",") + "\"" + u + "\"";
                emit(*p, R"({"type":"result","is_error":false,"result":"x","user_message_uuids":[)" + uuids + "]}");
                p->steer_uuids.clear();
            } else {
                proto::Done done;
                done.turn = p->turn;
                done.outcome = p->stop_written ? proto::Outcome::Stopped : proto::Outcome::Ok;
                emit(*p, proto::encode_driver_message(done));
            }
            p->turn_open = false;
            p->stop_written = false;
            break;
        case Op::Exit:
            p->dead = true;
            p->status = (before.tab[t].turn != "none") ? 1 : 0;
            break;
        case Op::BootOk:
            if (p->boot_kind == 1) {
                emit(*p, "{\"id\":" + std::to_string(p->boot_id) + R"(,"result":{"userAgent":"walk"}})");
            } else {
                emit(*p, "{\"id\":" + std::to_string(p->boot_id) + R"(,"result":{"thread":{"id":")" + thread_id(t) +
                             R"("}}})");
            }
            p->boot_id = 0;
            break;
        case Op::BootErr:
            emit(*p, "{\"id\":" + std::to_string(p->boot_id) + R"(,"error":{"code":-32000,"message":"walk"}})");
            p->boot_id = 0;
            break;
        case Op::Timeout:
            clock.advance(dr::DriverSessionManager::kCodexBootStepTimeoutMs);
            break;
        case Op::StdinClose:
            p->wr = Wr::Closed;
            break;
        case Op::QueueFull:
            p->wr = Wr::Full;
            break;
        case Op::QueueDrain:
            p->wr = Wr::Ok;
            break;
        case Op::Arrive:
        case Op::Refuse:
            // Refused, a start answers with its reason, not ok: what it did is what the record shows.
            if (before.tab[t].need == "def") {
                dr::CommittedInstructionsResult read;
                read.prompt_text = "You are a made-up AI.";
                read.commit_sha = std::string(40, 'a');
                (void)eng->drivers().definition_landed(
                    sid[t], op == Op::Arrive ? dr::Status::ok() : dr::Status::refused("made up"), read, clock.now_ms());
            } else {
                login[static_cast<std::size_t>(t)] = op == Op::Arrive ? dr::DriverSessionManager::StartAnswer::Ready
                                                                      : dr::DriverSessionManager::StartAnswer::Refused;
                (void)eng->drivers().login_answered(kTabLabel[t], clock.now_ms());
            }
            break;
        }
        settle();
        // The person's prompt of this step was accepted: it was written to the tab's driver, or it waits in its queue.
        bool took = host.person_written;
        if (op == Op::Enter) {
            const auto* snap = eng->drivers().session(sid[t]);
            took = !snap->stopped_by_person && !snap->await_person;
        }
        if (op == Op::Prompt && !took) {
            for (const auto& q : eng->drivers().session(sid[t])->queue) {
                if (!q.is_peer && q.text.find(host.person_token) != std::string::npos) took = true;
            }
        }
        std::string step = std::string("op |-> ") + tla_str(op_name(op)) + ", tab |-> " + tla_str(kTabLabel[t]) +
                           ", answer |-> " + tla_str(answer) + ", pre |-> " + std::to_string(host.pre) +
                           ", took |-> " + walk::boolean(took) + ", wrote |-> " + walk::boolean(host.person_written) +
                           ", spawned |-> [";
        for (int u = 0; u < kTabs; ++u)
            step += std::string(u ? ", " : "") + kTabLabel[u] + " |-> " + std::to_string(host.spawned[u]);
        step += "], gave |-> [";
        for (int u = 0; u < kTabs; ++u)
            step += std::string(u ? ", " : "") + kTabLabel[u] + " |-> " + std::to_string(host.gave[u]);
        step += "], again |-> [";
        for (int u = 0; u < kTabs; ++u)
            step += std::string(u ? ", " : "") + kTabLabel[u] + " |-> " + std::to_string(host.again[u]);
        step += "], elapsed |-> " + std::to_string(clock.now_ms() - began) + ", " +
                scheduler_fields(fault == "forget-cut-recovery" && op == Op::Exit ? t : -1);
        return step;
    }
};

struct Choice {
    Op op;
    unsigned weight;
    bool per_tab;
};

// By weight; an operation that is not possible in the state is drawn again. Done and BootOk are the heaviest, so that
// turns end and boots finish often enough for mail to flow between the stops and restarts.
constexpr std::array<Choice, 16> kChoices = {{
    {Op::Prompt, 8, true},   {Op::Stop, 3, true},      {Op::Restart, 5, true},    {Op::Mail, 8, true},
    {Op::Out, 3, true},      {Op::Done, 20, true},     {Op::Exit, 2, true},       {Op::BootOk, 16, true},
    {Op::BootErr, 1, true},  {Op::Timeout, 1, false},  {Op::StdinClose, 1, true}, {Op::QueueFull, 2, true},
    {Op::QueueDrain, 4, true}, {Op::Arrive, 24, true},   {Op::Refuse, 2, true},  {Op::Enter, 3, true},
}};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "earlymail" && args.faulty != "deadready" &&
        args.faulty != "oldalive" && args.faulty != "nologin" && args.faulty != "forget-cut-recovery") {
        std::fprintf(stderr, "restart walk: unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    // A script instead of the seeded choice: "op:tab,op:tab,..." (for one finding's shortest sequence).
    std::vector<std::pair<Op, int>> script;
    if (args.faulty == "forget-cut-recovery") script = {{Op::Prompt, 2}, {Op::Exit, 2}};
    for (int i = 4; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg.rfind("--script=", 0) != 0) continue;
        std::string_view rest = arg.substr(9);
        while (!rest.empty()) {
            const auto comma = rest.find(',');
            const std::string_view item = rest.substr(0, comma);
            rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            const auto colon = item.find(':');
            const std::string_view name = item.substr(0, colon);
            const std::string_view tab =
                colon == std::string_view::npos ? std::string_view{"a1"} : item.substr(colon + 1);
            int t = -1;
            for (int u = 0; u < kTabs; ++u) {
                if (tab == kTabLabel[u]) t = u;
            }
            bool found = false;
            for (const auto& c : kChoices) {
                if (name == op_name(c.op) && t >= 0) {
                    script.emplace_back(c.op, t);
                    found = true;
                }
            }
            if (!found) {
                std::fprintf(stderr, "restart walk: unknown script step %.*s\n", static_cast<int>(item.size()),
                             item.data());
                return 2;
            }
        }
    }

    Walk w;
    if (!w.open(args.seed, args.faulty)) {
        std::fprintf(stderr, "restart walk: the engine did not open\n");
        return 1;
    }
    walk::Random rng(args.seed);
    std::vector<std::string> records;
    State st = w.observe();
    records.push_back(std::string("[op |-> \"init\", tab |-> \"a1\", answer |-> \"none\", pre |-> 0, took |-> FALSE, ") +
                      "wrote |-> FALSE, " +
                      "spawned |-> [a1 |-> 0, a2 |-> 0, b1 |-> 0], gave |-> [a1 |-> 0, a2 |-> 0, b1 |-> 0], " +
                      "again |-> [a1 |-> 0, a2 |-> 0, b1 |-> 0], elapsed |-> 0, " + w.scheduler_fields() + ", " + st.text() + "]");
    unsigned total = 0;
    for (const auto& c : kChoices) total += c.weight;
    const int steps = script.empty() ? args.steps : static_cast<int>(script.size());
    for (int i = 0; i < steps; ++i) {
        Op op = Op::Prompt;
        int t = 0;
        if (!script.empty()) {
            op = script[static_cast<std::size_t>(i)].first;
            t = script[static_cast<std::size_t>(i)].second;
            if (!w.enabled(op, t, st)) {
                std::fprintf(stderr, "restart walk: script step %d (%s:%s) is not possible here\n", i + 1, op_name(op),
                             kTabLabel[t]);
                return 1;
            }
        } else {
            // The seeded choice: an operation by weight, a tab, again until one is possible in this state.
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
                t = chosen->per_tab ? static_cast<int>(rng.below(kTabs)) : 0;
                if (w.enabled(op, t, st)) break;
            }
        }
        const std::string step = w.apply(op, t, st);
        st = w.observe();
        records.push_back("[" + step + ", " + st.text() + "]");
    }
    if (args.faulty == "forget-cut-recovery" && !w.forgot_cut_recovery) {
        std::fprintf(stderr, "restart walk: the interrupted turn did not owe a recovery\n");
        return 1;
    }
    const int codex_ai = codex_ai_of(args.seed);
    const std::string defs = "(* app/tests/restart_walk.cpp, seed " + std::to_string(args.seed) +
                             (args.faulty.empty() ? "" : ", faulty " + args.faulty) + ": AI " + kAiLabel[codex_ai] +
                             " has the Codex harness, AI " + kAiLabel[1 - codex_ai] + " has " +
                             (plain_is_claude_of(args.seed) ? "Claude" : "Mock") + " *)\nCodexAI == \"" +
                             kAiLabel[codex_ai] + "\"\nNeedsAIs == {" + (waits_of(args.seed, 0) ? "\"a\"" : "") +
                             (waits_of(args.seed, 0) && waits_of(args.seed, 1) ? ", " : "") +
                             (waits_of(args.seed, 1) ? "\"b\"" : "") + "}";
    if (!walk::write(args.out, "AppRestartTraceData", records, defs)) return 1;
    return 0;
}
