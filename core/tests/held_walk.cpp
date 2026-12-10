// Held-process walk for CoreHeldTrace.tla: real processes in three slots with local_pair channels, SCM_RIGHTS /
// DuplicateHandle handle lending across app swaps and disconnects, voluntary and killed exits, once-only reaping,
// stop-after-reap refusal, descriptor retirement, simulated core restarts over a persisted HeldTable reconciling stale
// PIDs safely, and core install origin checks inside and outside held children. --faulty-killreaped records a kill
// after the reap without sending one (which CoreHeldTrace rejects).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "children.h"
#include "held/held.h"
#include "supervisor/peer.h"
#include "walk.h"

#if !defined(_WIN32)
#include <fcntl.h>
#else
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

using namespace nexus::core;
using platform::Code;
using platform::ExitStatus;
using platform::Handle;
using platform::Status;
namespace fs = std::filesystem;

namespace {

class MemoryTable : public held::HeldTable {
public:
    held::HeldSnapshot snap;

    Status load(held::HeldSnapshot& out) override {
        out = snap;
        return Status{};
    }
    Status save_meta(held::HeldId next_id, held::Epoch core_epoch) override {
        snap.next_id = next_id;
        snap.last_core_epoch = core_epoch;
        return Status{};
    }
    Status upsert(const held::HeldRecord& record) override {
        for (held::HeldRecord& r : snap.records) {
            if (r.id == record.id) {
                r = record;
                return Status{};
            }
        }
        snap.records.push_back(record);
        return Status{};
    }
    Status remove(held::HeldId id) override {
        snap.records.erase(std::remove_if(snap.records.begin(), snap.records.end(),
                                          [id](const held::HeldRecord& r) { return r.id == id; }),
                           snap.records.end());
        return Status{};
    }
};

#if defined(_WIN32)
std::string ctl_endpoint() { return "nexus-held-walk-" + std::to_string(GetCurrentProcessId()); }
#else
std::string ctl_endpoint() { return "w/c.s"; }
int open_descriptors() {
    int n = 0;
    for (int fd = 0; fd < 1024; ++fd) n += ::fcntl(fd, F_GETFD) >= 0 ? 1 : 0;
    return n;
}
#endif

int run_walk_child(int argc, char** argv) {
    if (argc < 6 || std::strcmp(argv[1], "walk-child") != 0) return -1;
    const std::string ep = argv[2];
    const int code = std::atoi(argv[3]);
    const std::string root = argv[4];
    const std::string exe = argv[5];
    Handle conn;
    if (!platform::connect_local(ep, conn).ok()) return 12;
    char cmd = 0;
    std::size_t got = 0;
    while (platform::read_some(conn, &cmd, 1, got).ok() && got == 1) {
        if (cmd == 'Q') {
            conn.reset();
            return code;
        }
        if (cmd == 'I') {
            std::string dummy_id;
            Status s = held::install(root, exe, dummy_id);
            const char reply = s.ok() ? 'A' : 'R';
            if (!platform::write_all(conn, &reply, 1).ok()) return 13;
        }
    }
    return code;
}

int run_walk_app(int argc, char** argv) {
    if (argc < 5 || std::strcmp(argv[1], "app") != 0) return -1;
    const interface::Side side =
        std::strcmp(argv[2], "server") == 0 ? interface::Side::server : interface::Side::window;
    const platform::native_handle conn_raw = platform::standard_handle(0);
    const platform::native_handle says_raw = platform::standard_handle(1);
    if (conn_raw == platform::invalid_handle || says_raw == platform::invalid_handle) return 2;
    Handle conn(conn_raw);
    Handle says(says_raw);
    if (!platform::write_all(says, "IFACE\n", 6).ok()) return 3;
    says.reset();
    interface::Limits limits;
    limits.io_timeout_ms = 5000;
    interface::Session session(interface::Role::application, limits);
    interface::Hello hello;
    hello.side = side;
    hello.major = interface::kInterfaceMajor;
    hello.min_minor = 0;
    hello.minor = interface::kInterfaceMinor;
    hello.schema_build = interface::schema_build();
    hello.current_state_epoch = 1;
    interface::HelloReply reply;
    if (!session.client_handshake(conn, hello, &reply).ok() || !reply.accepted) return 4;
    std::vector<Handle> lent_handles;
    interface::Message msg;
    while (session.recv(conn, msg).ok()) {
        if (msg.kind == interface::MessageKind::process_notice &&
            msg.process_notice.op == interface::ProcessNoticeOp::lent && msg.handle.valid()) {
            lent_handles.push_back(std::move(msg.handle));
        }
    }
    return 0;
}

struct Slot {
    held::HeldId id = 0;
    Handle ctl;
    bool signaled_exit = false;
    bool was_exited = false;
    int lives = 0;
    std::vector<Handle> lent_handles;
};

struct WalkObserver : public held::Observer {
    MemoryTable* table = nullptr;
    held::Manager* manager = nullptr;
    Slot* slots = nullptr;
    bool stale[3] = {false, false, false};
    bool in_restart = false;
    std::vector<std::string> records;

    int slot_of(held::HeldId id) const {
        if (id == 0) return -1;
        for (int i = 0; i < 3; ++i) {
            if (slots[i].id == id) return i;
        }
        return -1;
    }

    static std::string tuple3(const std::string (&vals)[3]) {
        return "<<" + vals[0] + ", " + vals[1] + ", " + vals[2] + ">>";
    }

    void emit(const std::string& op, int c, int force_dead_slot = -1, held::Epoch force_dead_lent = 0) {
        std::string ps[3], es[3], ed[3], ch[3], le[3];
        for (int i = 0; i < 3; ++i) {
            if (slots[i].id == 0) {
                ps[i] = "\"none\"";
                es[i] = "\"none\"";
                ed[i] = "FALSE";
                ch[i] = "0";
                le[i] = "0";
                continue;
            }
            if (i == force_dead_slot) {
                ps[i] = "\"dead_unreaped\"";
                es[i] = "\"none\"";
                ed[i] = "FALSE";
                ch[i] = "1";
                le[i] = std::to_string(force_dead_lent);
                continue;
            }
            if (stale[i]) {
                ps[i] = "\"stale\"";
                es[i] = "\"none\"";
                ed[i] = "FALSE";
                ch[i] = "0";
                le[i] = "0";
                continue;
            }
            held::HeldInfo info;
            if (!manager->get(slots[i].id, info).ok()) {
                ps[i] = "\"none\"";
                es[i] = "\"none\"";
                ed[i] = "FALSE";
                ch[i] = "0";
                le[i] = "0";
                continue;
            }
            const held::State st = info.record.state;
            ps[i] = st == held::State::running ? "\"alive\""
                                               : std::string("\"") + held::state_name(st) + "\"";
            es[i] = !info.record.has_exit_status ? "\"none\""
                    : info.record.exit_status.signaled ? "\"killed\""
                                                       : "\"exit\"";
            ed[i] = walk::boolean(info.exit_delivered);
            const bool has_handles = (st != held::State::retired && st != held::State::lost &&
                                      info.record.core_epoch == manager->core_epoch());
            ch[i] = has_handles ? "1" : "0";
            le[i] = std::to_string(info.lent_epoch);
        }
        records.push_back("[op |-> \"" + op + "\", c |-> " + std::to_string(c) +
                          ", coreEpoch |-> " + std::to_string(manager->core_epoch()) +
                          ", appEpoch |-> " + std::to_string(manager->app_epoch()) +
                          ", appConnected |-> " + walk::boolean(manager->app_connected()) +
                          ", procState |-> " + tuple3(ps) +
                          ", exitStatus |-> " + tuple3(es) +
                          ", exitDelivered |-> " + tuple3(ed) +
                          ", coreHandles |-> " + tuple3(ch) +
                          ", lentEpoch |-> " + tuple3(le) + "]");
    }

    void seen(held::Step step, held::HeldId id, const held::HeldInfo*) override {
        if (!in_restart) return;
        if (step == held::Step::open) {
            for (int i = 0; i < 3; ++i) {
                held::HeldInfo tmp;
                if (slots[i].id != 0 && !manager->get(slots[i].id, tmp).ok()) slots[i].id = 0;
            }
            emit("restart", 0);
        } else if (step == held::Step::reconcile) {
            int idx = slot_of(id);
            if (idx >= 0) {
                stale[idx] = false;
                slots[idx].was_exited = true;
                emit("reconcile", idx + 1);
            }
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    int ch = children::run(argc, argv);
    if (ch >= 0) return ch;
    int wc = run_walk_child(argc, argv);
    if (wc >= 0) return wc;
    int wa = run_walk_app(argc, argv);
    if (wa >= 0) return wa;

    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool faulty = args.faulty == "killreaped";
    if (!args.faulty.empty() && !faulty) return 2;

    std::string self;
    if (!platform::self_path(self).ok()) return 1;
    fs::remove_all("w");
    fs::create_directories("w/builds");
    const std::string root = fs::absolute("w/root").string();
    const std::string exe_base = fs::absolute("w/builds/core_0").string();
    {
        std::ofstream(exe_base, std::ios::binary) << "core-build-0";
    }

    auto fail = [](const char* what, const Status& s) {
        std::fprintf(stderr, "held_walk: %s: %s\n", what, s.what.c_str());
        return 1;
    };

#if !defined(_WIN32)
    const int base_fds = open_descriptors();
#endif

    platform::Listener ctl_listener;
    Status ls = platform::Listener::listen(ctl_endpoint(), ctl_listener);
    if (!ls.ok()) return fail("ctl listener", ls);

    MemoryTable table;
    held::Manager manager;
    window::Presenter presenter;
    supervisor::ProcessPeer peer(root, presenter, boot::system_clock());
    peer.set_held(&manager);
    supervisor::PairId active_pair = 0;
    supervisor::PairId next_pair = 1;
    auto stop_active_pair = [&]() {
        if (active_pair != 0) {
            (void)peer.stop_pair(active_pair);
            active_pair = 0;
        }
    };
    Slot slots[3];
    WalkObserver obs;
    obs.table = &table;
    obs.manager = &manager;
    obs.slots = slots;

    if (!(ls = manager.open(&table, &obs)).ok()) return fail("initial open", ls);
    obs.emit("start", 0);

    walk::Random random(args.seed);
    int max_lives = 1;
    held::Epoch max_apps = 1;
    int restarts = 0;
    int build_seq = 0;
    bool faulted = false;

    while (static_cast<int>(obs.records.size()) - 1 < args.steps || (faulty && !faulted)) {
        // Trigger a simulated core restart occasionally once at least one child existed.
        if (restarts < 2 && obs.records.size() > 25 && random.below(45) == 0) {
            held::HeldSnapshot crashed_snap = table.snap;
            for (int i = 0; i < 3; ++i) {
                obs.stale[i] = false;
                if (slots[i].id != 0) {
                    held::HeldInfo info;
                    if (manager.get(slots[i].id, info).ok() && info.record.state == held::State::running) {
                        obs.stale[i] = true;
                    }
                }
                slots[i].ctl.reset();
                slots[i].lent_handles.clear();
            }
            stop_active_pair();
            if (!(ls = manager.shutdown()).ok()) return fail("shutdown for restart", ls);
            table.snap = crashed_snap;
            ++restarts;
            obs.in_restart = true;
            ls = manager.open(&table, &obs);
            obs.in_restart = false;
            if (!ls.ok()) return fail("reopen after restart", ls);
            continue;
        }

        // Application lifecycle transitions or outside install check.
        unsigned global = random.below(14);
        if (global == 0 || !manager.app_connected()) {
            stop_active_pair();
            held::Epoch ep = 0;
            if (!(ls = manager.begin_app(ep)).ok()) return fail("begin_app", ls);
            active_pair = next_pair++;
            if (!(ls = peer.start_pair(active_pair, "walk-" + std::to_string(active_pair), "", {})).ok()) {
                return fail("start_pair", ls);
            }
            max_apps = std::max(max_apps, ep);
            for (Slot& sl : slots) sl.lent_handles.clear();
            obs.emit("app_begin", 0);
            continue;
        }
        if (global == 1 && manager.app_connected()) {
            stop_active_pair();
            if (!(ls = manager.disconnect_app()).ok()) return fail("disconnect_app", ls);
            for (Slot& sl : slots) sl.lent_handles.clear();
            obs.emit("app_disconnect", 0);
            continue;
        }
        if (global == 2) {
            const std::string build_path = fs::absolute("w/builds/core_" + std::to_string(++build_seq)).string();
            {
                std::ofstream(build_path, std::ios::binary) << "core-build-" << build_seq;
            }
            std::string installed_id;
            if (!(ls = held::install(root, build_path, installed_id, &table)).ok()) return fail("outside install", ls);
            obs.emit("install_out", 0);
            continue;
        }

        const int c = static_cast<int>(random.below(3));
        Slot& s = slots[c];
        held::HeldInfo info;
        std::string cur = "none";
        if (s.id != 0 && manager.get(s.id, info).ok()) {
            cur = info.record.state == held::State::running ? "alive" : held::state_name(info.record.state);
        }
        unsigned choice = random.below(8);

        if (cur == "none" || cur == "retired" || cur == "lost") {
            if (choice < 4) {
                held::SpawnRequest req;
                req.kind = "worker";
                req.argv = {self, "walk-child", ctl_endpoint(), std::to_string(10 + c), root, exe_base};
                req.channels.push_back({{0}, "stdin", {}, {}});
                req.channels.push_back({{1}, "stdout", {}, {}});
                if (!(ls = manager.spawn(req, info)).ok()) return fail("spawn", ls);
                Handle ctl_conn;
                if (!(ls = ctl_listener.accept(ctl_conn)).ok()) return fail("ctl accept", ls);
                s.id = info.record.id;
                s.ctl = std::move(ctl_conn);
                s.signaled_exit = false;
                s.was_exited = false;
                s.lent_handles.clear();
                max_lives = std::max(max_lives, ++s.lives);
                obs.emit("spawn", c + 1);
            } else if (cur == "lost" && choice < 6) {
                if (!(ls = manager.retire(s.id)).ok()) return fail("retire lost", ls);
                obs.emit("retire", c + 1);
            } else if (cur == "retired" && choice == 6) {
                ExitStatus st;
                ls = manager.stop(s.id, st);
                if (ls.code != Code::closed) return fail("stop retired not refused", ls);
                if (faulty) {
                    obs.emit("kill_reaped", c + 1);
                    faulted = true;
                    break;
                }
                obs.emit("stop_refused", c + 1);
            } else if (choice == 7 && manager.app_connected()) {
                ls = peer.lend_held_to(active_pair, s.id);
                if (s.id == 0 && ls.code == Code::not_found) continue;
                if (ls.code != Code::closed) return fail("lend non-live not refused", ls);
                obs.emit("lend_refused", c + 1);
            }
            continue;
        }

        if (cur == "alive") {
            if (choice == 0 && !s.signaled_exit) {
                if (!(ls = platform::write_all(s.ctl, "Q", 1)).ok()) return fail("write Q", ls);
                s.ctl.reset();
                s.signaled_exit = true;
            } else if (choice == 1 && !s.signaled_exit) {
                char cmd = 'I', reply = 0;
                std::size_t got = 0;
                if (!(ls = platform::write_all(s.ctl, &cmd, 1)).ok()) return fail("write I", ls);
                if (!(ls = platform::read_some(s.ctl, &reply, 1, got)).ok() || got != 1 || reply != 'R') {
                    return fail("held child install was not refused", ls);
                }
                obs.emit("install_held", c + 1);
            } else if (choice == 2) {
                const held::Epoch pre_lent = info.lent_epoch;
                if (!(ls = manager.poll(s.id, info)).ok()) return fail("poll", ls);
                if (info.record.state == held::State::running) {
                    obs.emit("poll_alive", c + 1);
                } else {
                    if (!s.was_exited) obs.emit("child_exit", c + 1, c, pre_lent);
                    s.was_exited = true;
                    obs.emit("poll_exited", c + 1);
                }
            } else if (choice == 3) {
                const held::Epoch pre_lent = info.lent_epoch;
                ls = peer.lend_held_to(active_pair, s.id);
                if (ls.code == Code::busy) {
                    obs.emit("lend_refused", c + 1);
                } else if (!ls.ok()) {
                    return fail("lend_held_to", ls);
                } else {
                    held::HeldInfo after;
                    if (manager.get(s.id, after).ok() && !s.was_exited &&
                        after.record.state == held::State::exited) {
                        obs.emit("child_exit", c + 1, c, pre_lent);
                        s.was_exited = true;
                    }
                    obs.emit("lend", c + 1);
                }
            } else if (choice == 4 && info.lent_epoch == manager.app_epoch() && info.lent_epoch != 0) {
                if (!(ls = manager.reclaim(s.id)).ok()) return fail("reclaim", ls);
                s.lent_handles.clear();
                obs.emit("reclaim", c + 1);
            } else if (choice >= 5) {
                const held::Epoch pre_lent = info.lent_epoch;
                s.ctl.reset();
                ExitStatus st;
                if (!(ls = manager.stop(s.id, st)).ok()) return fail("stop", ls);
                if (!st.signaled) obs.emit("child_exit", c + 1, c, pre_lent);
                s.was_exited = true;
                obs.emit("stop", c + 1);
            }
            continue;
        }

        // cur == "exited"
        if (choice < 2) {
            ExitStatus st;
            ls = manager.stop(s.id, st);
            if (ls.code != Code::closed) return fail("stop exited not refused", ls);
            if (faulty) {
                obs.emit("kill_reaped", c + 1);
                faulted = true;
                break;
            }
            obs.emit("stop_refused", c + 1);
        } else if (choice < 4) {
            ls = peer.lend_held_to(active_pair, s.id);
            if (ls.code == Code::busy || ls.code == Code::closed) {
                obs.emit("lend_refused", c + 1);
            } else if (!ls.ok()) {
                return fail("lend_held_to exited", ls);
            } else {
                obs.emit("lend", c + 1);
            }
        } else if (choice == 4 && info.lent_epoch == manager.app_epoch() && info.lent_epoch != 0) {
            if (!(ls = manager.reclaim(s.id)).ok()) return fail("reclaim exited", ls);
            s.lent_handles.clear();
            obs.emit("reclaim", c + 1);
        } else {
            s.ctl.reset();
            s.lent_handles.clear();
            if (!(ls = manager.retire(s.id)).ok()) return fail("retire", ls);
            obs.emit("retire", c + 1);
        }
    }

    stop_active_pair();
    for (Slot& sl : slots) {
        sl.ctl.reset();
        sl.lent_handles.clear();
    }
    if (!(ls = manager.shutdown()).ok()) return fail("shutdown", ls);
    ctl_listener.close();
    fs::remove_all("w");
#if !defined(_WIN32)
    if (open_descriptors() != base_fds) {
        std::fprintf(stderr, "held_walk: leaked file descriptors (%d -> %d)\n", base_fds, open_descriptors());
        return 1;
    }
#endif
    const std::string bounds = "TraceMaxApps == " + std::to_string(max_apps) + "\n" +
                               "TraceMaxRestarts == " + std::to_string(std::max(1, restarts)) + "\n" +
                               "TraceMaxLives == " + std::to_string(max_lives) + "\n";
    return walk::write(args.out, "CoreHeldTraceData", obs.records, bounds) ? 0 : 1;
}
