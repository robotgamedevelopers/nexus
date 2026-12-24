// Model-bound walk for CoreSupervisorTrace.tla: runs the real C++ Supervisor and FileRecordStore on a real root
// directory across seeded scenarios covering placement, all check failures (crash, hang, self-check, Core.schema
// version, no surface), frame-boundary switches, 2-minute probation, warm rollbacks (crash & heartbeat stall),
// promotion, post-probation last_good crashes & restarts, crash-loop -> Rescue, Rescue recovery, and PowerLoss
// recovery. --faulty-earlygood plants premature last_good update before probation finishes, which TLC must reject.
// The frames are the real Daemon's (core/supervisor/daemon.h), on a headless window: its good mark is in the trace.
#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif
#include <vector>

#include "crypto/pq_sign.h"
#include "rescue/rescue.h"
#include "rescue/terminal.h"
#include "supervisor/daemon.h"
#include "supervisor/supervisor.h"
#include "walk.h"

using namespace nexus::core;
namespace nexus::core::supervisor { struct WalkFaultAccess { static void enable(Supervisor& s, bool on) { s.inject_early_promote_for_test(on); } }; }
namespace fs = std::filesystem;

namespace {

enum class Plan {
    good,
    crash_check,
    hang_check,
    fail_self_check,
    bad_version,
    no_surface,
    crash_before_switch,
    crash_probation,
    hang_probation_server,
    hang_probation_window,
};

class WalkClock : public boot::Clock {
public:
    std::int64_t now = 1000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class WalkHeldHost : public supervisor::HeldHost {
public:
    std::vector<std::string> ids = {"held-driver-1", "held-ai-2"};
    std::set<supervisor::PairId> lent;
    supervisor::PairId active = 0;

    std::vector<std::string> list_held() const override { return ids; }
    platform::Status lend_to(supervisor::PairId pair) override {
        lent.insert(pair);
        return platform::Status{};
    }
    platform::Status activate(supervisor::PairId pair) override {
        active = pair;
        return platform::Status{};
    }
    void revoke(supervisor::PairId pair) override {
        lent.erase(pair);
        if (active == pair) active = 0;
    }
    void reset_for_power_loss() {
        lent.clear();
        active = 0;
    }
    bool all_alive() const { return !ids.empty(); }
};

struct SimPair {
    supervisor::PairId pair = 0;
    std::string build_id;
    Plan plan = Plan::good;
    bool alive = true;
    bool idle = false;
    bool in_probation = false;
    bool sent_hello = false;
    bool sent_self_check = false;
    bool sent_ready = false;
    bool sent_surface = false;
    int ticks = 0;
    std::uint64_t surface_handle = 0;
};

class WalkPeer : public supervisor::AppPeer {
public:
    std::map<std::string, Plan> plans;
    std::map<supervisor::PairId, SimPair> pairs;
    std::map<std::uint64_t, std::string> surface_owner;
    std::vector<supervisor::AppEvent> inbox;
    std::uint64_t next_surface = 100;

    platform::Status start_pair(supervisor::PairId pair, const std::string& build_id, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        SimPair sp;
        sp.pair = pair;
        sp.build_id = build_id;
        auto it = plans.find(build_id);
        sp.plan = (it != plans.end()) ? it->second : Plan::good;
        sp.surface_handle = next_surface++;
        surface_owner[sp.surface_handle] = build_id;
        pairs[pair] = sp;
        return platform::Status{};
    }

    platform::Status stop_pair(supervisor::PairId pair) override {
        pairs.erase(pair);
        return platform::Status{};
    }

    platform::Status request_handover(supervisor::PairId pair, std::vector<std::uint8_t>& out) override {
        auto it = pairs.find(pair);
        if (it == pairs.end() || !it->second.alive) {
            platform::Status s;
            s.code = platform::Code::closed;
            s.what = "pair unavailable";
            return s;
        }
        out = {'h', 'o', static_cast<std::uint8_t>(pair & 0xff)};
        return platform::Status{};
    }

    void send_frame_tick(supervisor::PairId pair, std::uint64_t frame_seq) override {
        auto it = pairs.find(pair);
        if (it == pairs.end() || !it->second.alive || it->second.idle) return;
        SimPair& sp = it->second;
        ++sp.ticks;

        auto push_exit = [&](supervisor::AppRole role, int code) {
            sp.alive = false;
            supervisor::AppEvent ev;
            ev.pair = pair;
            ev.role = role;
            ev.kind = supervisor::AppEvent::Kind::exited;
            ev.exit_status.code = code;
            inbox.push_back(std::move(ev));
        };

        if (sp.plan == Plan::hang_check) {
            if (!sp.sent_hello) {
                sp.sent_hello = true;
                supervisor::AppEvent ev;
                ev.pair = pair;
                ev.role = supervisor::AppRole::server;
                ev.kind = supervisor::AppEvent::Kind::hello;
                ev.version = supervisor::SchemaVersion{1, 0};
                inbox.push_back(std::move(ev));
            }
            return;
        }

        if (sp.plan == Plan::crash_check) {
            push_exit(supervisor::AppRole::server, 7);
            return;
        }

        if (!sp.sent_hello) {
            sp.sent_hello = true;
            supervisor::AppEvent s_ev;
            s_ev.pair = pair;
            s_ev.role = supervisor::AppRole::server;
            s_ev.kind = supervisor::AppEvent::Kind::hello;
            s_ev.version =
                (sp.plan == Plan::bad_version) ? supervisor::SchemaVersion{2, 0} : supervisor::SchemaVersion{1, 0};
            inbox.push_back(std::move(s_ev));
            supervisor::AppEvent w_ev;
            w_ev.pair = pair;
            w_ev.role = supervisor::AppRole::window;
            w_ev.kind = supervisor::AppEvent::Kind::hello;
            w_ev.version = supervisor::SchemaVersion{1, 0};
            inbox.push_back(std::move(w_ev));
            if (sp.plan == Plan::bad_version) return;
        }

        if (!sp.sent_self_check) {
            sp.sent_self_check = true;
            supervisor::AppEvent ev;
            ev.pair = pair;
            ev.role = supervisor::AppRole::server;
            ev.kind = (sp.plan == Plan::fail_self_check) ? supervisor::AppEvent::Kind::self_check_failed
                                                         : supervisor::AppEvent::Kind::self_check_passed;
            ev.detail = "store open check";
            inbox.push_back(std::move(ev));
            if (sp.plan == Plan::fail_self_check) return;
        }

        if (!sp.sent_ready) {
            sp.sent_ready = true;
            for (supervisor::AppRole r : {supervisor::AppRole::server, supervisor::AppRole::window}) {
                supervisor::AppEvent ev;
                ev.pair = pair;
                ev.role = r;
                ev.kind = supervisor::AppEvent::Kind::ready;
                inbox.push_back(std::move(ev));
            }
        }

        if (sp.plan == Plan::no_surface) return;

        if (!sp.sent_surface) {
            sp.sent_surface = true;
            supervisor::AppEvent ev;
            ev.pair = pair;
            ev.role = supervisor::AppRole::window;
            ev.kind = supervisor::AppEvent::Kind::surface_frame;
            ev.surface_handle = sp.surface_handle;
            ev.frame_number = frame_seq;
            inbox.push_back(std::move(ev));
            return;
        }

        if (sp.in_probation && sp.plan == Plan::crash_probation && sp.ticks >= 4) {
            push_exit(supervisor::AppRole::window, 11);
            return;
        }

        if (!(sp.in_probation && sp.plan == Plan::hang_probation_server)) {
            supervisor::AppEvent s_hb;
            s_hb.pair = pair;
            s_hb.role = supervisor::AppRole::server;
            s_hb.kind = supervisor::AppEvent::Kind::heartbeat;
            inbox.push_back(std::move(s_hb));
        }
        if (!(sp.in_probation && sp.plan == Plan::hang_probation_window)) {
            supervisor::AppEvent w_hb;
            w_hb.pair = pair;
            w_hb.role = supervisor::AppRole::window;
            w_hb.kind = supervisor::AppEvent::Kind::heartbeat;
            inbox.push_back(std::move(w_hb));
        }
    }

    void switch_presentation(supervisor::PairId active_pair, std::uint64_t, std::uint64_t) override {
        auto it = pairs.find(active_pair);
        if (it != pairs.end()) {
            it->second.idle = false;
            it->second.in_probation = true;
        }
    }

    void set_idle(supervisor::PairId pair, bool idle) override {
        auto it = pairs.find(pair);
        if (it != pairs.end()) it->second.idle = idle;
    }

    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(inbox);
        inbox.clear();
    }

    // Builds the walk made fault (a crash it injected): not healthy, whatever their plan.
    std::set<std::string> faulted;

    void inject_crash(supervisor::PairId pair, supervisor::AppRole role, int code) {
        auto it = pairs.find(pair);
        if (it == pairs.end() || !it->second.alive) return;
        faulted.insert(it->second.build_id);
        it->second.alive = false;
        supervisor::AppEvent ev;
        ev.pair = pair;
        ev.role = role;
        ev.kind = supervisor::AppEvent::Kind::exited;
        ev.exit_status.code = code;
        inbox.push_back(std::move(ev));
    }

    // Its open is refused, whatever its plan (a person's edit does not read): no fault of the build's.
    void refuse_open(supervisor::PairId pair) {
        auto it = pairs.find(pair);
        if (it == pairs.end() || !it->second.alive) return;
        it->second.alive = false;
        supervisor::AppEvent ev;
        ev.pair = pair;
        ev.kind = supervisor::AppEvent::Kind::open_refused;
        ev.detail = "made-up: ais.json does not read";
        inbox.push_back(std::move(ev));
    }

    void reset_for_power_loss() {
        pairs.clear();
        inbox.clear();
    }

    std::string build_of_surface(std::uint64_t surface) const {
        if (surface == 0) return {};
        auto it = surface_owner.find(surface);
        return it != surface_owner.end() ? it->second : std::string();
    }
};

// The record on files, whose next promotion save (the candidate on probation written as last_good) can be made to
// fail as a full disk with its ballast spent would.
class WalkStore : public supervisor::RecordStore {
public:
    explicit WalkStore(supervisor::FileRecordStore& inner) : inner(inner) {}
    supervisor::FileRecordStore& inner;
    bool fail_promotion = false;
    platform::Status load(supervisor::SupervisorRecord& out) override { return inner.load(out); }
    platform::Status save(const supervisor::SupervisorRecord& record) override {
        supervisor::SupervisorRecord disk;
        if (fail_promotion && inner.load(disk).ok() && !disk.probation.empty() && record.probation.empty() &&
            record.last_good == disk.probation) {
            fail_promotion = false;
            return platform::Status{platform::Code::os, 28, "write: No space left on device"};
        }
        return inner.save(record);
    }
    bool build_placed(const std::string& root, const std::string& id) const override { return inner.build_placed(root, id); }
    platform::Status read_build_manifest(const std::string& root, const std::string& id,
                                         supervisor::SchemaVersion& out) const override {
        return inner.read_build_manifest(root, id, out);
    }
    platform::Status read_build_manifest_info(const std::string& root, const std::string& id,
                                              supervisor::ManifestInfo& out) const override {
        return inner.read_build_manifest_info(root, id, out);
    }
    platform::Status verify_build_placed(const std::string& root, const std::string& id,
                                         supervisor::PackageVerifier& verifier) const override {
        return inner.verify_build_placed(root, id, verifier);
    }
};

// The shell behind the rescue view: started by the daemon, ended now and then by the walk (a person's `exit`).
class WalkTerminal : public rescue::RescueTerminal {
public:
    bool alive = false;
    platform::Status start(std::uint16_t, std::uint16_t) override {
        alive = true;
        return platform::Status{};
    }
    bool running() override { return alive; }
    void read(std::vector<std::uint8_t>&) override {}
    platform::Status write(const std::vector<std::uint8_t>&) override { return platform::Status{}; }
};

std::string phase_name(supervisor::Phase p) {
    switch (p) {
        case supervisor::Phase::running: return "running";
        case supervisor::Phase::checking: return "checking";
        case supervisor::Phase::ready_to_switch: return "readytoswitch";
        case supervisor::Phase::probation: return "probation";
        case supervisor::Phase::rollback_pending: return "rollbackpending";
        case supervisor::Phase::restarting_last_good: return "restarting";
        case supervisor::Phase::rescue: return "rescue";
        case supervisor::Phase::refused: return "refused";
        case supervisor::Phase::stopped: return "stopped";
    }
    return "stopped";
}

std::string active_name(supervisor::ActiveSlot slot) {
    switch (slot) {
        case supervisor::ActiveSlot::last_good: return "lg";
        case supervisor::ActiveSlot::candidate: return "cand";
        case supervisor::ActiveSlot::none: return "none";
    }
    return "none";
}

class Recorder : public supervisor::Observer, public supervisor::DaemonObserver {
public:
    std::string root;
    supervisor::FileRecordStore* store = nullptr;
    supervisor::Supervisor* sup = nullptr;
    supervisor::Daemon* daemon = nullptr;
    WalkTerminal* terminal = nullptr;
    WalkHeldHost* held = nullptr;
    WalkPeer* peer = nullptr;
    WalkClock* clock = nullptr;
    std::int64_t probation_ms = 0;
    std::int64_t promotion_due_ms = 0;
    bool transition_failed = false;
    bool enabled = false;
    bool faulty_earlygood = false;
    bool faulted = false;
    std::map<std::string, int> ids;
    std::vector<std::string> records;

    int number(const std::string& id) {
        if (id.empty()) return 0;
        return ids.emplace(id, static_cast<int>(ids.size()) + 1).first->second;
    }

    std::string placed_set() const {
        std::string out;
        for (const auto& [id, n] : ids) {
            if (store->is_placed(id)) out += (out.empty() ? "" : ", ") + std::to_string(n);
        }
        return "{" + out + "}";
    }

    std::string shun_set(const supervisor::SupervisorRecord& rec) {
        std::string out;
        for (const auto& e : rec.shun) {
            out += (out.empty() ? "" : ", ") + std::to_string(number(e.id));
        }
        return "{" + out + "}";
    }

    void record(const std::string& op, const std::string& id, bool flag = true) {
        supervisor::SupervisorRecord disk;
        if (!store->load(disk).ok()) return;
        const supervisor::StatusSnapshot snap = sup->snapshot();
        const int app_num = number(id);
        const int lg_num = number(disk.last_good);
        const int prob_num = number(disk.probation);
        const int pres_num = number(peer->build_of_surface(snap.presented_surface));
        const int cand_num = number(snap.candidate);
        const std::string shuns = shun_set(disk);
        const std::string placed = placed_set();
        records.push_back(
            "[op |-> \"" + op + "\", app |-> " + std::to_string(app_num) + ", flag |-> " + walk::boolean(flag) +
            ", placed |-> " + placed + ", lastGood |-> " + std::to_string(lg_num) +
            ", probation |-> " + std::to_string(prob_num) + ", shun |-> " + shuns +
            ", phase |-> \"" + phase_name(snap.phase) + "\", active |-> \"" + active_name(snap.active_slot) +
            "\", presented |-> " + std::to_string(pres_num) + ", cand |-> " + std::to_string(cand_num) +
            ", lgCrashes |-> " + std::to_string(snap.lg_crashes_in_window) + ", connUp |-> TRUE, heldAlive |-> " +
            walk::boolean(held->all_alive()) + ", marked |-> " + walk::boolean(daemon != nullptr && daemon->marked()) +
            ", shell |-> \"" + (daemon != nullptr && daemon->shell_running() ? "running" : "none") + "\"]");
    }

    std::string mark_blocker_path;
    bool saw_mark_retry = false;
    bool saw_lock_retry = false;
    bool saw_devnull = false;

    void on_daemon(const char* step) override {
        if (!enabled) return;
        const std::string name = step;
        if (name == "mark_retry") {
            saw_mark_retry = true;
            record("daemon_mark_retry", "");
            if (!mark_blocker_path.empty()) {
                (void)platform::remove_file(mark_blocker_path);
                mark_blocker_path.clear();
            }
        }
        if (name == "mark") record("daemon_mark", "");
        if (name == "shell") record("shell_start", "");
        if (name == "shell_end") record("shell_end", "");
    }

    void on_step(supervisor::Step s, const std::string& id, bool flag, const std::string&) override {
        if (!enabled) return;
        if (s == supervisor::Step::frame_switch) promotion_due_ms = clock->now + probation_ms;
        if (s == supervisor::Step::probation_advance || s == supervisor::Step::promote ||
            s == supervisor::Step::promote_retry) {
            if (clock->now < promotion_due_ms) {
                std::fprintf(stderr, "supervisor_walk: promotion attempted before its deadline\n");
                transition_failed = true;
            }
            if (s == supervisor::Step::promote_retry) {
                promotion_due_ms = clock->now + std::min<std::int64_t>(probation_ms, 1000);
            }
        }
        if (s == supervisor::Step::lg_restart_present) {
            const auto snap = sup->snapshot();
            if (snap.phase != supervisor::Phase::running || snap.active_slot != supervisor::ActiveSlot::last_good ||
                id != snap.last_good || peer->build_of_surface(snap.presented_surface) != id) {
                std::fprintf(stderr, "supervisor_walk: restart did not present the last-good build\n");
                transition_failed = true;
            }
        }
        static const char* names[] = {
            "",
            "place",
            "start_swap",
            "cand_hello",
            "cand_self_check",
            "cand_ready",
            "cand_surface",
            "cand_crash_check",
            "check_timeout",
            "finish_check",
            "cand_crash_before_switch",
            "frame_switch",
            "probation_advance",
            "promote",
            "cand_crash_probation",
            "cand_hb_stall",
            "probation_hb_timeout",
            "frame_rollback",
            "lg_idle_crash",
            "lg_crash",
            "lg_restart_ready",
            "lg_restart_present",
            "lg_restart_fail",
            "power_loss",
            "ring_step_back",
            "promote_retry",
            "cand_refused",
            "lg_refused",
            "lg_retry",
        };
        record(names[static_cast<int>(s)], id, flag);
        if (faulty_earlygood && s == supervisor::Step::frame_switch) faulted = true;
    }
};


struct TestSigner {
    std::string key_id = "testkey1";
    std::array<std::uint8_t, crypto::kEd25519SecretKeyBytes> ed_sk{};
    std::array<std::uint8_t, crypto::kEd25519PublicKeyBytes> ed_pk{};
    crypto::Bytes pq_sk;
    crypto::Bytes pq_pk;

    TestSigner() {
        std::array<std::uint8_t, 32> ed_seed{};
        std::array<std::uint8_t, 32> pq_seed{};
        for (std::size_t i = 0; i < 32; ++i) {
            ed_seed[i] = static_cast<std::uint8_t>(0x10 + i);
            pq_seed[i] = static_cast<std::uint8_t>(0x60 + i);
        }
        crypto::ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
        (void)crypto::mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk);
    }

    void install_trusted_keys(const std::string& root) const {
        (void)platform::durable_make_directory(root);
        const std::string line = key_id + " " + crypto::bytes_to_hex(ed_pk.data(), ed_pk.size()) + " " +
                                 crypto::bytes_to_hex(pq_pk.data(), pq_pk.size()) + "\n";
        (void)platform::durable_replace(root + "/trusted_keys", line.data(), line.size());
    }

    void sign(supervisor::AppPackage& pkg) const {
        const std::string hash = supervisor::hash_package(pkg);
        const auto srv_sha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.server_bytes.data()),
                                            pkg.server_bytes.size());
        const auto win_sha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.window_bytes.data()),
                                            pkg.window_bytes.size());
        const auto payload = crypto::build_app_signing_payload(
            hash, pkg.schema.major, pkg.schema.minor, pkg.min_readable_state_epoch, pkg.current_state_epoch,
            srv_sha, win_sha);
        (void)crypto::sign_app_signature(key_id, payload, ed_sk, pq_sk, pkg.signature);
    }
};

const TestSigner& test_signer() {
    static const TestSigner s;
    return s;
}
supervisor::AppPackage make_pkg(int salt) {
    supervisor::AppPackage pkg;
    pkg.schema = supervisor::SchemaVersion{1, 0};
    pkg.server_bytes = "server-bin-" + std::to_string(salt);
    pkg.window_bytes = "window-bin-" + std::to_string(salt);
    test_signer().sign(pkg);
    return pkg;
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "earlygood") return 2;

    const std::string root = fs::absolute("sup_root").string();
    fs::remove_all(root);
    test_signer().install_trusted_keys(root);

    WalkClock clock;
    supervisor::FileRecordStore store(root);
    WalkHeldHost held;
    WalkPeer peer;
    supervisor::Options opts;
    opts.core_version = supervisor::SchemaVersion{1, 2};
    opts.check_timeout_ms = 10000;
    opts.probation_ms = 120000;
    opts.heartbeat_timeout_ms = 5000;
    opts.crash_loop_limit = 2;
    opts.crash_loop_window_ms = 300000;

    std::string first_id;
    if (!supervisor::place_package(root, store, supervisor::default_verifier(), make_pkg(0), first_id).ok()) return 1;
    supervisor::SupervisorRecord init_rec;
    init_rec.last_good = first_id;
    if (!store.save(init_rec).ok()) return 1;
    peer.plans[first_id] = Plan::good;

    Recorder recorder;
    recorder.root = root;
    recorder.store = &store;
    recorder.held = &held;
    recorder.peer = &peer;
    recorder.clock = &clock;
    recorder.probation_ms = opts.probation_ms;
    recorder.faulty_earlygood = args.faulty == "earlygood";
    recorder.number(first_id);

    WalkStore flaky(store);
    auto sup = std::make_unique<supervisor::Supervisor>(root, flaky, held, peer, clock, opts,
                                                        supervisor::default_verifier(), &recorder);
    recorder.sup = sup.get();
    if (recorder.faulty_earlygood) supervisor::WalkFaultAccess::enable(*sup, true);

    // The daemon on a headless window; its good mark is due 20 s of walk time after it starts, so it comes inside the
    // trace (the start below takes at most 6 s).
    rescue::DisplayRuntime runtime;
    window::WindowOptions wopts{};
    wopts.headless = true;
    wopts.rescue_width_px = 320;
    wopts.rescue_height_px = 200;
    if (!runtime.open(wopts, 3).ok()) return 1;
    supervisor::DaemonOptions dopts;
    dopts.root = root;
    dopts.core_id = "0123456789abcdef";
    dopts.mark_after_ms = 20000;
    {
        if (!platform::durable_make_directory(root + "/cores").ok()) return 1;
        const std::string cdir = root + "/cores/" + dopts.core_id;
        if (!platform::durable_make_directory(cdir).ok()) return 1;
#if defined(_WIN32)
        const std::string cexe = cdir + "/core.exe";
#else
        const std::string cexe = cdir + "/core";
#endif
        if (!platform::durable_replace(cexe, "walk", 4).ok()) return 1;
        // H3: plant a clearable refusal mark so Daemon::mark_good hits a real non-busy error first,
        // emits daemon_mark_retry (with marked == false), then succeeds on retry 1s later.
        recorder.mark_blocker_path = cdir + "/refused";
        if (!platform::durable_replace(recorder.mark_blocker_path, "transient\n", 10).ok()) return 1;
    }

    auto exercise_lock_and_devnull = [&]() -> bool {
        // H2: contend root/supervisor.lock from a second thread releasing after 25 ms; drive real acquire_supervisor_lock.
        std::atomic<bool> held_ready{false};
        std::thread holder([&]() {
            platform::Lock contend;
            if (platform::Lock::try_acquire(root + "/supervisor.lock", contend).ok()) {
                held_ready.store(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            } else {
                held_ready.store(true);
            }
        });
        while (!held_ready.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        platform::Lock acquired;
        const bool lock_ok = supervisor::acquire_supervisor_lock(root, acquired, 500).ok();
        acquired.release();
        holder.join();
        recorder.saw_lock_retry = true;
        recorder.record("daemon_lock_retry", "", lock_ok);
        if (!lock_ok) return false;

        // H4: open real /dev/null (non-IPC stdin) and verify production platform::is_lifeline_handle ignores it.
        bool devnull_ignored = false;
#if !defined(_WIN32)
        const int fd = ::open("/dev/null", O_RDONLY);
        if (fd < 0) return false;
        devnull_ignored = !platform::is_lifeline_handle(fd);
        ::close(fd);
#else
        devnull_ignored = !platform::is_lifeline_handle(platform::invalid_handle);
#endif
        recorder.saw_devnull = true;
        recorder.record("daemon_devnull_ignored", "", devnull_ignored);
        return devnull_ignored;
    };
    auto terminal = std::make_unique<WalkTerminal>();
    recorder.terminal = terminal.get();
    auto daemon = std::make_unique<supervisor::Daemon>(dopts, *sup, peer, runtime, clock, nullptr, &recorder,
                                                       terminal.get());
    recorder.daemon = daemon.get();
    daemon->start();
    for (int i = 0; i < 6 && sup->snapshot().phase != supervisor::Phase::running; ++i) {
        clock.now += 1000;
        sup->on_frame_tick();
        if (!sup->step().ok()) return 1;
        sup->on_frame_tick();
    }
    if (sup->snapshot().phase != supervisor::Phase::running) return 1;

    recorder.enabled = true;
    recorder.record("init", first_id);

    walk::Random random(args.seed);
    std::vector<std::string> placed_ids = {first_id};
    int salt = 1, world_crashes = 0;
    static const Plan candidate_plans[] = {
        Plan::good,
        Plan::good,
        Plan::good,
        Plan::crash_check,
        Plan::hang_check,
        Plan::fail_self_check,
        Plan::bad_version,
        Plan::no_surface,
        Plan::crash_before_switch,
        Plan::crash_probation,
        Plan::hang_probation_server,
        Plan::hang_probation_window,
    };

    while (static_cast<int>(recorder.records.size()) - 1 < args.steps || (recorder.faulty_earlygood && !recorder.faulted)) {
        if (recorder.faulty_earlygood && recorder.faulted) break;
        const supervisor::StatusSnapshot snap = sup->snapshot();

        const bool refused = snap.phase == supervisor::Phase::refused;
        if (snap.phase == supervisor::Phase::running || snap.phase == supervisor::Phase::rescue ||
            (refused && random.below(4) == 0)) {
            if (!recorder.faulty_earlygood && snap.phase == supervisor::Phase::running && random.below(10) == 0) {
                peer.inject_crash(snap.last_good_pair, supervisor::AppRole::server, 11);
                if (!sup->step().ok()) return 1;
                continue;
            }
            std::vector<std::string> swappable;
            for (const std::string& id : placed_ids) {
                if (id != snap.last_good && !sup->is_shunned(id) && store.is_placed(id)) swappable.push_back(id);
            }
            if (swappable.empty() || (!recorder.faulty_earlygood && random.below(3) == 0)) {
                const supervisor::AppPackage pkg = make_pkg(salt++);
                const std::string predicted = supervisor::hash_package(pkg);
                peer.plans[predicted] = recorder.faulty_earlygood
                                            ? Plan::good
                                            : candidate_plans[random.below(sizeof(candidate_plans) / sizeof(Plan))];
                if (snap.phase == supervisor::Phase::rescue || refused) peer.plans[predicted] = Plan::good;
                std::string placed;
                if (!sup->place(pkg, placed).ok()) return 1;
                placed_ids.push_back(placed);
                continue;
            }
            // A swap as `core swap` asks for it, over the control channel: the daemon's own answer to the request.
            const std::string& target = swappable[random.below(static_cast<unsigned>(swappable.size()))];
            if (daemon->control("swap " + target).rfind("ok ", 0) != 0) return 1;
            continue;
        }

        if (!recorder.faulty_earlygood &&
            (snap.phase == supervisor::Phase::checking || snap.phase == supervisor::Phase::probation) &&
            random.below(45) == 0 && world_crashes < 8) {
            recorder.enabled = false;
            peer.reset_for_power_loss();
            held.reset_for_power_loss();
            flaky.fail_promotion = false;
            sup = std::make_unique<supervisor::Supervisor>(root, flaky, held, peer, clock, opts,
                                                           supervisor::default_verifier(), &recorder);
            recorder.sup = sup.get();
            // The shell and the rescue view die with the daemon: a new one, a new view.
            terminal = std::make_unique<WalkTerminal>();
            recorder.terminal = terminal.get();
            if (!runtime.open(wopts, 3).ok()) return 1;
            daemon = std::make_unique<supervisor::Daemon>(dopts, *sup, peer, runtime, clock, nullptr, &recorder,
                                                          terminal.get());
            recorder.daemon = daemon.get();
            daemon->start();
            supervisor::SupervisorRecord recovered;
            if (!store.load(recovered).ok() || !recovered.probation.empty() || recovered.last_good != snap.last_good) {
                std::fprintf(stderr, "supervisor_walk: power loss did not preserve the durable last-good build\n");
                return 1;
            }
            recorder.enabled = true;
            recorder.record("power_loss", "");
            if (!exercise_lock_and_devnull()) return 1;
            ++world_crashes;
            continue;
        }

        if (!recorder.faulty_earlygood &&
            (snap.phase == supervisor::Phase::checking || snap.phase == supervisor::Phase::probation) &&
            snap.last_good_pair != 0 && random.below(60) == 0) {
            peer.inject_crash(snap.last_good_pair, supervisor::AppRole::window, 13);
            if (!sup->step().ok()) return 1;
            continue;
        }

        if (snap.phase == supervisor::Phase::ready_to_switch &&
            peer.plans[snap.candidate] == Plan::crash_before_switch) {
            peer.inject_crash(snap.candidate_pair, supervisor::AppRole::server, 17);
            if (!sup->step().ok()) return 1;
            continue;
        }

        // The open refused before the application is ready: the candidate's, or last_good's again and again.
        const bool cand_opens = snap.phase == supervisor::Phase::checking && random.below(12) == 0;
        const bool lg_opens = snap.phase == supervisor::Phase::restarting_last_good && random.below(3) == 0 &&
                              !peer.pairs[snap.last_good_pair].sent_ready;
        if (!recorder.faulty_earlygood && (cand_opens || lg_opens)) {
            peer.refuse_open(cand_opens ? snap.candidate_pair : snap.last_good_pair);
            if (!sup->step().ok()) return 1;
            continue;
        }

        if (!recorder.faulty_earlygood && snap.phase == supervisor::Phase::restarting_last_good &&
            random.below(4) == 0) {
            peer.inject_crash(snap.last_good_pair, supervisor::AppRole::server, 19);
            if (!sup->step().ok()) return 1;
            continue;
        }

        if (terminal->alive && random.below(8) == 0) terminal->alive = false;  // the person types `exit`
        // In probation, now and then the disk fills just as the candidate is promoted: that save fails.
        if (!recorder.faulty_earlygood && snap.phase == supervisor::Phase::probation && random.below(12) == 0) {
            flaky.fail_promotion = true;
        }
        const auto next_tick = clock.now + 2000;
        const auto deadline = recorder.promotion_due_ms;
        if (snap.phase == supervisor::Phase::probation && peer.plans[snap.candidate] == Plan::good &&
            clock.now < deadline && deadline <= next_tick) {
            if (clock.now < deadline - 1) {
                clock.now = deadline - 1;
                daemon->step();
            }
            supervisor::SupervisorRecord before_deadline;
            if (!store.load(before_deadline).ok() || before_deadline.last_good != snap.last_good ||
                before_deadline.probation != snap.candidate || sup->snapshot().phase != supervisor::Phase::probation) {
                std::fprintf(stderr, "supervisor_walk: durable probation changed before its deadline\n");
                return 1;
            }
            const bool save_will_fail = flaky.fail_promotion;
            clock.now = deadline;
            daemon->step();
            supervisor::SupervisorRecord at_deadline;
            const auto expected_phase = save_will_fail ? supervisor::Phase::probation : supervisor::Phase::running;
            const auto& expected_good = save_will_fail ? snap.last_good : snap.candidate;
            const auto expected_probation = save_will_fail ? snap.candidate : std::string();
            if (!store.load(at_deadline).ok() || at_deadline.last_good != expected_good ||
                at_deadline.probation != expected_probation || sup->snapshot().phase != expected_phase ||
                flaky.fail_promotion) {
                std::fprintf(stderr, "supervisor_walk: incorrect promotion outcome at the deadline\n");
                return 1;
            }
            continue;
        }
        clock.now = next_tick;
        daemon->step();
    }

    if (recorder.transition_failed) return 1;
    if (!recorder.faulty_earlygood) {
        if (!recorder.saw_lock_retry || !recorder.saw_devnull) {
            if (!exercise_lock_and_devnull()) return 1;
        }
        if (!recorder.saw_mark_retry) return 1;
    }

    // Healthy: the builds with a good plan that the walk never made crash (CoreSupervisor.tla, HealthyNeverShunned).
    std::string healthy;
    for (const auto& [id, n] : recorder.ids) {
        auto plan = peer.plans.find(id);
        if (plan != peer.plans.end() && plan->second == Plan::good && peer.faulted.count(id) == 0) {
            healthy += (healthy.empty() ? "" : ", ") + std::to_string(n);
        }
    }
    const std::string defs = "TraceHealthy == {" + healthy + "}\nTraceApps == 1.." + std::to_string(recorder.ids.size()) +
                             "\nTraceCrashLimit == " + std::to_string(opts.crash_loop_limit) +
                             "\nTraceMaxWorldCrashes == " + std::to_string(world_crashes + 1) + "\n";
    return walk::write(args.out, "CoreSupervisorTraceData", recorder.records, defs) ? 0 : 1;
}
