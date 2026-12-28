// Trace walk for models/AppEndedWork.tla: a seeded walk over the real DriverSessionManager, on a store in memory and a
// mock host whose process table the walk keeps. After every step it reads the session's record back from the store and
// writes what the record says of the ended work, and which processes run. AppEndedWorkTrace.tla checks that each record
// is one step of the model and the model's state the recorded one.
//
//   app_drivers_ended_work_walk <seed> <steps> <out.tla> [--faulty-guessed | --faulty-unstored]
//
// The faults mislabel one observation, so that the check must fail: guessed says a process asked to stop is gone;
// unstored says a stop left the mark of a running driver in the store.
#include "sessions.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

const std::array<std::string, 3> kSlots = {"a", "b", "d"};  // two jobs, and a daemon a job starts

struct Walk {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::mt19937 rng;
    std::uint64_t now = 1'000'000;
    std::uint64_t start = 1;
    std::int64_t next_pid = 900'000;
    std::map<std::string, std::int64_t> pid;  // the process each slot now stands for
    bool up = true;
    std::string fault;
    bool fault_done = false;
    std::vector<std::string> records;

    unsigned below(unsigned n) { return static_cast<unsigned>(rng() % n); }

    [[noreturn]] void die(const std::string& why) {
        std::fprintf(stderr, "ended work walk: %s\n", why.c_str());
        std::exit(1);
    }
    void must(const Status& s, const char* what) {
        if (!s.is_ok()) die(std::string(what) + ": " + s.message());
    }

    void open_manager() {
        must(st::Store::open(mem, "walk", st::OpenOptions{}, store), "store open");
        must(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr, {}, now), "manager open");
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_driver_log([](std::string_view) {});
    }
    SessionSnapshot stored() {
        st::Bytes raw;
        if (!store->try_get_bytes(DriverSessionManager::kSessionKind, "1", raw)) die("no stored session");
        SessionSnapshot s;
        must(decode_session_record(st::ByteSpan(raw), s), "stored session");
        return s;
    }
    bool runs(const std::string& slot) const {
        const auto it = pid.find(slot);
        return it != pid.end() && std::any_of(host.table.begin(), host.table.end(),
                                              [&](const JobRow& r) { return r.pid == it->second; });
    }
    std::int64_t root() const { return mgr ? mgr->driver_pid("1") : -1; }

    // What a line says, as the model names it; "-" for a line about none of this slot's processes.
    static std::string says(const std::vector<std::string>& lines, std::int64_t p) {
        const std::string key = "(pid " + std::to_string(p) + "): ";
        std::string out = "-";
        for (const auto& l : lines) {
            const auto at = l.find(key);
            if (at == std::string::npos) continue;
            const std::string rest = l.substr(at + key.size());
            const auto is = [&](const char* w) { return rest.rfind(w, 0) == 0; };
            if (out != "-") return "said twice";
            out = is("nexus asked it to stop at ") ? "asked"
                  : is("ended: nexus asked it")    ? "gone"
                  : is("finished on its own")      ? "finished"
                  : is("unknown: still running")   ? "left"
                                                   : "other";
        }
        return out;
    }

    // Whether the manager follows a process, saw it finish, asked it to stop, or killed it.
    std::array<bool, 4> where(std::int64_t p) const {
        std::array<bool, 4> out{};
        if (!mgr) return out;
        const DriverSessionManager::JobsView v = mgr->jobs_view("1");
        const auto in = [&](const std::vector<std::int64_t>& x) { return std::find(x.begin(), x.end(), p) != x.end(); };
        out = {in(v.tracked), in(v.finished), in(v.asked), in(v.killed)};
        return out;
    }

    SessionSnapshot last_stored;
    void record(const std::string& op, const std::string& job = "none", const std::string& parent = "none") {
        if (store) last_stored = stored();
        const SessionSnapshot& s = last_stored;
        if (mgr && !(mgr->session("1")->ended == s.ended)) die("memory and store differ after " + op);
        std::size_t unknown = 0;
        for (const auto& l : s.ended.lines) unknown += l.rfind("your previous driver, and the background", 0) == 0 ? 1 : 0;
        std::string run, fact, later, tracked, finished, sw;
        for (const auto& slot : kSlots) {
            const std::int64_t p = pid.count(slot) != 0 ? pid.at(slot) : -1;
            if (runs(slot)) run += (run.empty() ? "\"" : ", \"") + slot + "\"";
            std::string f = says(s.ended.lines, p);
            if (fault == "guessed" && !fault_done && f == "asked") {
                f = "gone";
                fault_done = true;
            }
            fact += (fact.empty() ? "" : ", ") + slot + " |-> \"" + f + "\"";
            const std::array<bool, 4> at = where(p);
            if (at[0]) tracked += (tracked.empty() ? "\"" : ", \"") + slot + "\"";
            if (at[1]) finished += (finished.empty() ? "\"" : ", \"") + slot + "\"";
            if (slot != "d") {
                sw += (sw.empty() ? "" : ", ") + slot + " |-> \"" + (at[3] ? "kill" : at[2] ? "term" : "-") + "\"";
            }
            later += (later.empty() ? "" : ", ") + slot + " |-> \"" + says(s.ended.later, p) + "\"";
        }
        bool live = s.durable_live;
        if (fault == "unstored" && !fault_done && op == "stop" && was_running) {
            live = true;
            fault_done = true;
        }
        const auto tf = [](bool b) { return b ? "TRUE" : "FALSE"; };
        records.push_back("[op |-> \"" + op + "\", job |-> \"" + job + "\", parent |-> \"" + parent + "\", up |-> " + tf(up) + ", drv |-> " +
                          tf(root() > 0) + ", live |-> " + tf(live) + ", run |-> {" + run + "}, tracked |-> {" + tracked +
                          "}, finished |-> {" + finished + "}, sw |-> [" + sw + "], fact |-> [" + fact +
                          "], later |-> [" + later + "], unk |-> " + std::to_string(unknown) + ", carried |-> " +
                          tf(s.ended.turn != 0) + "]");
    }
    bool was_running = false;

    // Where a driver's own process is in the table, so that a look finds what descends from it.
    void add_root() { host.table.push_back(JobRow{root(), 1, root(), start++, "harness", false}); }
    void drop(std::int64_t p) {
        host.table.erase(std::remove_if(host.table.begin(), host.table.end(), [&](const JobRow& r) { return r.pid == p; }),
                         host.table.end());
        for (auto& r : host.table) {
            if (r.ppid == p) r.ppid = 1;
        }
    }
    std::uint64_t open_turn() const { return mgr->session("1")->open_turn; }
    void poll() { must(mgr->poll_session("1", 0, now), "poll"); }
    void start_driver() {
        must(mgr->start_driver("1"), "start");
        if (root() <= 0) die("start did not create a driver");
        add_root();
        record("driver");
    }
    void record_send() {
        if (open_turn() == 0) die("send did not open a turn");
        record("send");
    }
    void send_prompt() {
        must(mgr->submit_prompt("1", "go on", nullptr, false, now), "send");
        record_send();
    }
    void resume_restored_turn() {
        if (mgr->session("1")->queue.empty()) return;
        // Record the restart continuation as its own turn before choosing another walk action.
        start_driver();
        must(mgr->admin_start("1", true, now), "start restored continuation");
        record_send();
    }
    void resume_cut_turn(bool was_open) {
        if (!was_open) return;
        // Model the person's explicit retry before the live recovery clock can start one on its own.
        start_driver();
        send_prompt();
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <seed> <steps> <out.tla> [--faulty-guessed | --faulty-unstored]\n", argv[0]);
        return 2;
    }
    Walk w;
    w.rng.seed(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const std::size_t want = static_cast<std::size_t>(std::atoi(argv[2])) + 1;
    if (argc > 4) {
        const std::string f = argv[4];
        if (f == "--faulty-guessed") w.fault = "guessed";
        else if (f == "--faulty-unstored") w.fault = "unstored";
        else return 2;
    }
    // One job in three ignores SIGTERM. What is signalled goes from the table, and its children become init's.
    w.host.on_signal = [&](const MockProcessHost::JobSignal& s) {
        if (!s.group) w.die("a single process was signalled; no group here holds nexus's own program");
        if (!s.force && w.below(3) == 0) return;
        std::vector<std::int64_t> hit;
        for (const auto& r : w.host.table) {
            if (r.pgid == s.id) hit.push_back(r.pid);
        }
        for (const auto p : hit) w.drop(p);
    };
    // The person's own program: always there (an empty table reads as one that could not be read), never to be touched.
    w.host.table.push_back(JobRow{77, 1, 77, 1, "zsh", false});
    w.open_manager();
    SessionConfig cfg;
    cfg.session_id = "1";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Mock;
    cfg.binary = "/drv/mock";
    cfg.project_dir = "/drv/ada";
    w.must(w.mgr->create_or_update_session(cfg), "session");
    w.poll();
    w.record("init");

    for (std::size_t pass = 0; w.records.size() < want && pass < want * 100; ++pass) {
        const unsigned pick = w.below(24);
        const bool drv = w.root() > 0;
        if (!w.up) {
            if (pick == 0) {
                const std::string slot = kSlots[w.below(3)];
                if (!w.runs(slot)) continue;
                w.drop(w.pid.at(slot));
                w.record("exit", slot);
                continue;
            }
            w.open_manager();
            w.up = true;
            w.poll();  // the first look: nothing runs under this manager yet
            w.record("restore");
            w.resume_restored_turn();
            continue;
        }
        if (pick < 4) {
            if (drv) continue;
            w.start_driver();
        } else if (pick < 9) {
            if (!drv) continue;
            const std::string slot = kSlots[w.below(3)];
            const SessionSnapshot s = w.stored();
            // A slot stands for a new process once nothing speaks of the old one: told to the AI, and nothing pending.
            if (w.runs(slot)) continue;
            if (w.pid.count(slot) != 0) {
                const std::int64_t old = w.pid.at(slot);
                if (Walk::says(s.ended.lines, old) != "-" || Walk::says(s.ended.later, old) != "-" ||
                    w.where(old) != std::array<bool, 4>{}) {
                    continue;
                }
            }
            std::int64_t parent = w.root();
            if (slot == "d") {
                std::vector<std::int64_t> under;
                for (const auto& r : w.host.table) {
                    if (r.ppid == w.root()) under.push_back(r.pid);
                }
                if (under.empty()) continue;
                parent = under[w.below(static_cast<unsigned>(under.size()))];
            }
            const std::int64_t p = w.next_pid++;
            w.pid[slot] = p;
            w.host.table.push_back(JobRow{p, parent, p, w.start++, slot == "d" ? "daemon" : "zsh", false});
            std::string under = "none";
            for (const auto& name : kSlots) {
                if (slot == "d" && name != "d" && w.pid.count(name) != 0 && w.pid.at(name) == parent) under = name;
            }
            w.record("job", slot, under);
        } else if (pick < 12) {
            const std::string slot = kSlots[w.below(3)];
            if (!w.runs(slot)) continue;
            w.drop(w.pid.at(slot));
            w.record("exit", slot);
        } else if (pick < 15) {
            w.now += kJobRefreshMs;
            w.poll();
            w.record("tick");
        } else if (pick < 17) {
            if (!drv || w.open_turn() != 0) continue;
            w.send_prompt();
        } else if (pick < 19) {
            const std::uint64_t turn = w.open_turn();
            if (!drv || turn == 0) continue;
            proto::Done done;
            done.turn = turn;
            done.outcome = w.below(2) == 0 ? proto::Outcome::Ok : proto::Outcome::Stopped;
            w.host.enqueue_stdout_all(proto::encode_driver_message(done));
            w.poll();
            if (w.open_turn() != 0) w.die("confirmation left a turn open");
            w.record("confirm");
        } else if (pick == 19) {
            const auto& notice = w.mgr->session("1")->ended;
            if (notice.lines.empty()) continue;
            std::string answer, why;
            const std::size_t lines = notice.lines.size();
            if (!w.mgr->release_ended_work("ada", std::to_string(notice.id), answer, why)) w.die("release: " + why);
            if (static_cast<std::size_t>(std::count(answer.begin(), answer.end(), '\n')) != lines)
                w.die("the release's answer does not carry every line");
            w.record("release");
        } else if (pick == 20) {
            if (!drv) continue;
            const bool was_open = w.open_turn() != 0;
            const std::int64_t root = w.root();
            w.must(w.mgr->handle_driver_crash("1", "ended by the walk"), "end");
            w.drop(root);
            w.record("end");
            w.resume_cut_turn(was_open);
        } else if (pick == 21) {
            if (!drv) continue;
            const bool was_open = w.open_turn() != 0;
            const std::int64_t root = w.root();
            w.drop(root);
            w.host.exit_all(1);
            for (int i = 0; i < 4 && w.root() == root; ++i) w.poll();
            if (w.root() == root) w.die("a driver that exited is still held");
            if (w.root() > 0) w.die("a replacement started before the exit could be recorded");
            w.record("dies");
            w.resume_cut_turn(was_open);
        } else if (pick == 22) {
            const std::int64_t root = w.root();
            w.was_running = drv;
            w.mgr->shutdown();
            if (root > 0) w.drop(root);
            w.last_stored = w.stored();
            w.mgr.reset();
            w.store.reset();
            w.up = false;
            w.record("stop");
        } else {
            std::size_t unknown = 0;
            for (const auto& l : w.stored().ended.lines) unknown += l.rfind("your previous driver, and", 0) == 0 ? 1 : 0;
            if (unknown >= 5) continue;
            const std::int64_t root = w.root();
            // A server that dies signals nothing and reads nothing: its destructor finds no process table.
            w.last_stored = w.stored();
            auto table = std::exchange(w.host.table, {});
            w.mgr.reset();
            w.store.reset();
            w.host.table = std::move(table);
            if (root > 0) w.drop(root);
            w.up = false;
            w.record("crash");
        }
    }
    if (std::none_of(w.host.table.begin(), w.host.table.end(), [](const JobRow& r) { return r.pid == 77; })) {
        w.die("the person's own program was ended");
    }
    if (!w.fault.empty() && !w.fault_done) w.die("the fault was never injected");
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE AppEndedWorkTraceData ----\nTrace == <<\n";
    for (std::size_t i = 0; i < w.records.size(); ++i) out << "  " << w.records[i] << (i + 1 < w.records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) w.die("could not write the trace");
    std::map<std::string, int> ops;
    for (const auto& r : w.records) ++ops[r.substr(8, r.find('"', 8) - 8)];
    std::printf("ended work walk: seed %s, records %zu:", argv[1], w.records.size());
    for (const auto& [op, n] : ops) std::printf(" %s %d", op.c_str(), n);
    std::printf("\n");
    return 0;
}
