// Functional tests of core layer 7 (core/supervisor): spawns real paired OS child processes (server + window) via
// platform::Process and local_pair lifelines across start crash, start hang (verifying kill_group + wait reaping),
// probation hang/crash warm rollback, and healthy swap promotion keeping the original OS processes idle then reaped.
// A held child also serves requests over the same channel across activation, rollback, and promotion.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "children.h"
#include "crypto/pq_sign.h"
#include "supervisor/supervisor.h"

using namespace nexus::core;
using platform::Code;
namespace fs = std::filesystem;

namespace {

int held_child_main(int argc, char** argv) {
    if (argc != 2 || std::strcmp(argv[1], "held-counter") != 0) return -1;
    int response = '0';
    for (int request = std::getchar(); request != EOF; request = std::getchar()) {
        if (request != '?' || std::putchar(++response) == EOF || std::fflush(stdout) != 0) return 12;
    }
    return std::ferror(stdin) ? 13 : 0;
}

int app_child_main(int argc, char** argv) {
    if (argc != 6 || std::strcmp(argv[1], "app-child") != 0) return -1;
    const std::string role = argv[2];
    const std::string plan = argv[3];
    const std::string dir = argv[4];
    const std::string pid_str = argv[5];

    if (plan == "crash_start") return 7;
    auto mark = [&](const std::string& name) {
        const std::string ok = "ok\n";
        if (!platform::durable_replace(dir + "/" + pid_str + "." + role + "." + name, ok.data(), ok.size()).ok()) {
            std::_Exit(8);
        }
    };
    mark("hello");
    if (plan == "hang_start") {
        children::sleep_forever();
        return 0;
    }
    if (role == "server") mark("self_check");
    mark("ready");
    if (role == "window") mark("surface");

    if (plan == "crash_probation" && role == "window") {
        // Wait until the parent creates `.switched` (entering probation), then crash as the real OS process!
        for (int i = 0; i < 5000 && !fs::exists(dir + "/" + pid_str + ".switched"); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return 11;
    }
    children::drain_input();
    return 0;
}

class FuncClock : public boot::Clock {
public:
    std::int64_t now = 10000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class FuncHeldHost : public supervisor::HeldHost {
public:
    std::set<supervisor::PairId> lent;
    supervisor::PairId active = 0;
    std::vector<std::string> list_held() const override { return {"held-real-ai"}; }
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
};

struct LivePair {
    supervisor::PairId pair = 0;
    std::string ipc_dir;
    std::string plan;
    platform::Process server;
    platform::Process window;
    platform::Handle srv_life;
    platform::Handle win_life;
    bool srv_dead = false;
    bool win_dead = false;
    bool sent_hello_s = false;
    bool sent_hello_w = false;
    bool sent_self = false;
    bool sent_ready_s = false;
    bool sent_ready_w = false;
    bool sent_surf = false;
    bool idle = false;
};

class ProcessAppPeer : public supervisor::AppPeer {
public:
    std::string self_exe;
    std::string ipc_root;
    std::map<std::string, std::string> plans;
    std::map<supervisor::PairId, LivePair> pairs;
    supervisor::PairId presented_pair = 0;
    std::uint64_t presented_surface = 0;
    int reaped_count = 0;

    platform::Status start_pair(supervisor::PairId pair, const std::string& build_id, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        LivePair lp;
        lp.pair = pair;
        lp.ipc_dir = ipc_root + "/pair_" + std::to_string(pair);
        platform::Status s = platform::durable_make_directory(ipc_root);
        if (!s.ok()) return s;
        s = platform::durable_make_directory(lp.ipc_dir);
        if (!s.ok()) return s;
        auto pit = plans.find(build_id);
        lp.plan = (pit != plans.end()) ? pit->second : "good";

        auto spawn_role = [&](const char* role, platform::Process& proc, platform::Handle& life) {
            platform::Handle theirs;
            platform::Status r = platform::local_pair(life, theirs);
            if (!r.ok()) return r;
            platform::SpawnOptions o;
            o.argv = {self_exe, "app-child", role, lp.plan, lp.ipc_dir, std::to_string(pair)};
            o.handles = {{0, theirs.get()}};
            for (int fd : {1, 2}) {
                if (platform::standard_handle(fd) != platform::invalid_handle) {
                    o.handles.push_back({fd, platform::standard_handle(fd)});
                }
            }
            return platform::Process::spawn(o, proc);
        };
        s = spawn_role("server", lp.server, lp.srv_life);
        if (!s.ok()) return s;
        s = spawn_role("window", lp.window, lp.win_life);
        if (!s.ok()) {
            lp.srv_life.reset();
            (void)lp.server.kill_group();  // best-effort teardown after partial start_pair failure
            platform::ExitStatus st;
            (void)lp.server.wait(st);
            return s;
        }
        pairs.emplace(pair, std::move(lp));
        return platform::Status{};
    }

    platform::Status stop_pair(supervisor::PairId pair) override {
        auto it = pairs.find(pair);
        if (it == pairs.end()) return platform::Status{};
        LivePair& lp = it->second;
        lp.srv_life.reset();
        lp.win_life.reset();
        platform::ExitStatus st;
        if (lp.server.running()) {
            (void)lp.server.kill_group();  // best-effort teardown; child may have already exited
            (void)lp.server.wait(st);
            ++reaped_count;
        }
        if (lp.window.running()) {
            (void)lp.window.kill_group();  // best-effort teardown; child may have already exited
            (void)lp.window.wait(st);
            ++reaped_count;
        }
        pairs.erase(it);
        return platform::Status{};
    }

    platform::Status request_handover(supervisor::PairId, std::vector<std::uint8_t>& out) override {
        out = {'f', 'u', 'n', 'c'};
        return platform::Status{};
    }

    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}

    void switch_presentation(supervisor::PairId active_pair, std::uint64_t surface_handle, std::uint64_t) override {
        presented_pair = active_pair;
        presented_surface = surface_handle;
        auto it = pairs.find(active_pair);
        if (it != pairs.end()) {
            const std::string ok = "ok\n";
            CHECK_OK(platform::durable_replace(it->second.ipc_dir + "/" + std::to_string(active_pair) + ".switched",
                                               ok.data(), ok.size()));
        }
    }

    void set_idle(supervisor::PairId pair, bool idle) override {
        auto it = pairs.find(pair);
        if (it != pairs.end()) it->second.idle = idle;
    }

    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        for (auto& kv : pairs) {
            const supervisor::PairId pid = kv.first;
            LivePair& lp = kv.second;
            auto check_exit = [&](supervisor::AppRole role, platform::Process& proc, bool& dead) {
                if (dead || !proc.running()) return;
                bool done = false;
                platform::ExitStatus es;
                if (proc.poll(done, es).ok() && done) {
                    dead = true;
                    supervisor::AppEvent ev;
                    ev.pair = pid;
                    ev.role = role;
                    ev.kind = supervisor::AppEvent::Kind::exited;
                    ev.exit_status = es;
                    out.push_back(std::move(ev));
                }
            };
            check_exit(supervisor::AppRole::server, lp.server, lp.srv_dead);
            check_exit(supervisor::AppRole::window, lp.window, lp.win_dead);

            auto has = [&](const char* role, const char* step) {
                return fs::exists(lp.ipc_dir + "/" + std::to_string(pid) + "." + role + "." + step);
            };
            auto emit = [&](supervisor::AppRole role, supervisor::AppEvent::Kind kind, std::uint64_t surf = 0) {
                supervisor::AppEvent ev;
                ev.pair = pid;
                ev.role = role;
                ev.kind = kind;
                ev.version = supervisor::SchemaVersion{1, 0};
                ev.surface_handle = surf;
                out.push_back(std::move(ev));
            };
            if (!lp.sent_hello_s && has("server", "hello")) {
                lp.sent_hello_s = true;
                emit(supervisor::AppRole::server, supervisor::AppEvent::Kind::hello);
            }
            if (!lp.sent_hello_w && has("window", "hello")) {
                lp.sent_hello_w = true;
                emit(supervisor::AppRole::window, supervisor::AppEvent::Kind::hello);
            }
            if (!lp.sent_self && has("server", "self_check")) {
                lp.sent_self = true;
                emit(supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
            }
            if (!lp.sent_ready_s && has("server", "ready")) {
                lp.sent_ready_s = true;
                emit(supervisor::AppRole::server, supervisor::AppEvent::Kind::ready);
            }
            if (!lp.sent_ready_w && has("window", "ready")) {
                lp.sent_ready_w = true;
                emit(supervisor::AppRole::window, supervisor::AppEvent::Kind::ready);
            }
            if (!lp.sent_surf && has("window", "surface")) {
                lp.sent_surf = true;
                emit(supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, 1000 + pid);
            }
            if (lp.plan == "good" && lp.sent_surf && !lp.idle && !lp.srv_dead && !lp.win_dead) {
                emit(supervisor::AppRole::server, supervisor::AppEvent::Kind::heartbeat);
                emit(supervisor::AppRole::window, supervisor::AppEvent::Kind::heartbeat);
            }
        }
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
        CHECK_OK(crypto::mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk));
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
supervisor::AppPackage pkg_with(const std::string& tag) {
    supervisor::AppPackage p;
    p.schema = supervisor::SchemaVersion{1, 0};
    p.server_bytes = "srv-" + tag;
    p.window_bytes = "win-" + tag;
    test_signer().sign(p);
    return p;
}

bool wait_until(supervisor::Supervisor& sup, supervisor::Phase target, int max_iters = 5000) {
    for (int i = 0; i < max_iters; ++i) {
        if (sup.snapshot().phase == target) return true;
        if (!sup.step().ok()) return false;
        sup.on_frame_tick();
        if (sup.snapshot().phase == target) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return sup.snapshot().phase == target;
}

}  // namespace

int main(int argc, char** argv) {
    const int ch_helper = children::run(argc, argv);
    if (ch_helper >= 0) return ch_helper;
    const int child = app_child_main(argc, argv);
    if (child >= 0) return child;
    const int held_child = held_child_main(argc, argv);
    if (held_child >= 0) return held_child;

    const std::string root = fs::absolute("sup_func_root").string();
    fs::remove_all(root);
    test_signer().install_trusted_keys(root);

    std::string exe;
    CHECK_OK(platform::self_path(exe));
    FuncClock clock;
    supervisor::FileRecordStore store(root);
    FuncHeldHost held;
    ProcessAppPeer peer;
    peer.self_exe = exe;
    peer.ipc_root = fs::absolute("sup_func_ipc").string();
    fs::remove_all(peer.ipc_root);

    std::string base_id;
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), pkg_with("base"), base_id));
    supervisor::SupervisorRecord init_rec;
    init_rec.last_good = base_id;
    CHECK_OK(store.save(init_rec));
    peer.plans[base_id] = "good";

    supervisor::Options opts;
    opts.check_timeout_ms = 10000;
    opts.probation_ms = 120000;
    opts.heartbeat_timeout_ms = 5000;

    supervisor::Supervisor sup(root, store, held, peer, clock, opts);
    CHECK_OK(sup.start());
    CHECK(wait_until(sup, supervisor::Phase::running));
    const supervisor::PairId base_pair = sup.snapshot().last_good_pair;
    const std::uint64_t base_surf = sup.snapshot().presented_surface;
    CHECK(peer.pairs[base_pair].server.running() && peer.pairs[base_pair].window.running());

    // 1) Real child OS crash at start -> shunned, original pair never stopped.
    std::string crash_id;
    CHECK_OK(sup.place(pkg_with("crash_start"), crash_id));
    peer.plans[crash_id] = "crash_start";
    CHECK_OK(sup.swap(crash_id));
    CHECK(wait_until(sup, supervisor::Phase::running));
    CHECK(sup.is_shunned(crash_id));
    CHECK(peer.pairs.size() == 1 && peer.pairs[base_pair].server.running() && peer.pairs[base_pair].window.running());
    CHECK(peer.presented_surface == base_surf && held.active == base_pair);

    // 2) Real child OS hang at start -> deadline kills process groups and reaps children.
    std::string hang_id;
    CHECK_OK(sup.place(pkg_with("hang_start"), hang_id));
    peer.plans[hang_id] = "hang_start";
    CHECK_OK(sup.swap(hang_id));
    for (int i = 0; i < 5000; ++i) {
        CHECK_OK(sup.step());
        if (sup.snapshot().phase == supervisor::Phase::checking) {
            auto it = peer.pairs.find(sup.snapshot().candidate_pair);
            if (it != peer.pairs.end() && it->second.sent_hello_s) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    clock.now += opts.check_timeout_ms;
    CHECK_OK(sup.step());
    CHECK(sup.snapshot().phase == supervisor::Phase::running);
    CHECK(sup.is_shunned(hang_id));
    CHECK(peer.pairs.size() == 1 && peer.reaped_count >= 2);
    CHECK(peer.presented_surface == base_surf && held.active == base_pair);

    // 3) Real child OS crash during probation -> frame-boundary rollback to live idle base pair.
    std::string prob_crash_id;
    CHECK_OK(sup.place(pkg_with("crash_prob"), prob_crash_id));
    peer.plans[prob_crash_id] = "crash_probation";
    CHECK_OK(sup.swap(prob_crash_id));
    CHECK(wait_until(sup, supervisor::Phase::probation));
    CHECK(wait_until(sup, supervisor::Phase::running));
    CHECK(sup.is_shunned(prob_crash_id));
    CHECK(peer.pairs.size() == 1 && !peer.pairs[base_pair].idle);
    CHECK(peer.presented_surface == base_surf && held.active == base_pair);

    // 4) Healthy replacement OS pair passes probation -> promotes & reaps old base pair.
    std::string v2_id;
    CHECK_OK(sup.place(pkg_with("good_v2"), v2_id));
    peer.plans[v2_id] = "good";
    CHECK_OK(sup.swap(v2_id));
    CHECK(wait_until(sup, supervisor::Phase::probation));
    const supervisor::PairId v2_pair = sup.snapshot().candidate_pair;
    for (int t = 0; t < 120000; t += 2000) {
        clock.now += 2000;
        CHECK_OK(sup.step());
        sup.on_frame_tick();
    }
    CHECK(sup.snapshot().phase == supervisor::Phase::running);
    CHECK(sup.snapshot().last_good == v2_id && sup.snapshot().last_good_pair == v2_pair);
    CHECK(peer.pairs.size() == 1 && peer.pairs.count(base_pair) == 0 && peer.pairs[v2_pair].server.running());
    CHECK(held.active == v2_pair);

    CHECK_OK(peer.stop_pair(v2_pair));

    // 5) A held child's channel and in-memory state survive application replacement.
    {
        const std::string hroot = fs::absolute("sup_func_held_root").string();
        fs::remove_all(hroot);
        test_signer().install_trusted_keys(hroot);
        supervisor::FileRecordStore hstore(hroot);
        supervisor::RecordHeldTable htable(hroot);
        held::Manager hmgr;
        CHECK_OK(hmgr.open(&htable));
        supervisor::ManagerHeldHost mhost(hmgr);
        ProcessAppPeer hpeer;
        hpeer.self_exe = exe;
        hpeer.ipc_root = hroot + "_ipc";
        fs::remove_all(hpeer.ipc_root);
        FuncClock hclock;
        supervisor::Options hopts;
        supervisor::Supervisor hsup(hroot, hstore, mhost, hpeer, hclock, hopts);

        std::string hb1, hb_crash;
        CHECK_OK(supervisor::place_package(hroot, hstore, supervisor::default_verifier(), pkg_with("h_base"), hb1));
        supervisor::SupervisorRecord hinit;
        hinit.last_good = hb1;
        CHECK_OK(hstore.save(hinit));
        hpeer.plans[hb1] = "good";

        CHECK_OK(hsup.start());
        const supervisor::PairId lg_p = hsup.snapshot().last_good_pair;
        platform::Handle lg_srv_ch, lg_cli_ch;
        CHECK_OK(platform::local_pair(lg_srv_ch, lg_cli_ch));
        CHECK(wait_until(hsup, supervisor::Phase::running));

        held::SpawnRequest sreq;
        sreq.kind = "counter";
        sreq.argv = {exe, "held-counter"};
        sreq.channels.push_back({{0, 1}, "counter", {}, {}});
        held::HeldInfo hinfo;
        CHECK_OK(hmgr.spawn(sreq, hinfo));
        CHECK(hinfo.record.pid > 0);
        auto read_counter = [&](const platform::Handle& channel, char expected) {
            char response = '\0';
            std::size_t got = 0;
            CHECK_OK(platform::read_some_timeout(channel, &response, 1, 1000, got));
            CHECK(got == 1 && response == expected);
            CHECK_REFUSED(platform::read_some_timeout(channel, &response, 1, 0, got), Code::busy);

            held::HeldInfo current;
            CHECK_OK(hmgr.poll(hinfo.record.id, current));
            CHECK(current.record.state == held::State::running && current.record.pid == hinfo.record.pid);
        };
        auto check_counter = [&](const platform::Handle& channel, char expected) {
            CHECK_OK(platform::write_all_timeout(channel, "?", 1, 1000));
            read_counter(channel, expected);
        };
        // The active application receives the channel for the child it just spawned.
        held::LendResult initial_lend;
        CHECK_OK(hmgr.lend(hinfo.record.id, lg_srv_ch, initial_lend));
        platform::Handle lg_lent_fd;
        CHECK_OK(platform::recv_handle_timeout(lg_cli_ch, lg_lent_fd, 1000));
        check_counter(lg_lent_fd, '1');
        lg_lent_fd.reset();
        mhost.bind_pair_channel(lg_p, std::move(lg_srv_ch));

        // The candidate gets the channel only after activation.
        CHECK_OK(hsup.place(pkg_with("h_crash"), hb_crash));
        hpeer.plans[hb_crash] = "crash_probation";
        CHECK_OK(hsup.swap(hb_crash));
        const supervisor::PairId cand_p = hsup.snapshot().candidate_pair;
        platform::Handle cand_srv_ch, cand_cli_ch;
        CHECK_OK(platform::local_pair(cand_srv_ch, cand_cli_ch));
        mhost.bind_pair_channel(cand_p, std::move(cand_srv_ch));
        platform::Handle maybe_fd;
        CHECK_REFUSED(platform::recv_handle_timeout(cand_cli_ch, maybe_fd, 0), Code::busy);

        CHECK(wait_until(hsup, supervisor::Phase::probation));
        platform::Handle cand_lent_fd;
        CHECK_OK(platform::recv_handle_timeout(cand_cli_ch, cand_lent_fd, 1000));
        CHECK_REFUSED(platform::recv_handle_timeout(cand_cli_ch, maybe_fd, 0), Code::busy);
        CHECK_REFUSED(platform::recv_handle_timeout(lg_cli_ch, maybe_fd, 0), Code::busy);
        // Leave a response unread so the rollback must preserve pending output.
        CHECK_OK(platform::write_all_timeout(cand_lent_fd, "?", 1, 1000));
        cand_lent_fd.reset();

        // Rollback returns the channel to the old pair with the candidate's update intact.
        CHECK(wait_until(hsup, supervisor::Phase::running));
        CHECK(hsup.is_shunned(hb_crash) && mhost.active_pair() == lg_p);
        CHECK_OK(platform::recv_handle_timeout(lg_cli_ch, lg_lent_fd, 1000));
        CHECK_REFUSED(platform::recv_handle_timeout(lg_cli_ch, maybe_fd, 0), Code::busy);
        read_counter(lg_lent_fd, '2');
        check_counter(lg_lent_fd, '3');
        lg_lent_fd.reset();

        // A healthy replacement can still use its borrowed channel after promotion.
        std::string hb_good;
        CHECK_OK(hsup.place(pkg_with("h_good"), hb_good));
        CHECK_OK(hsup.swap(hb_good));
        const supervisor::PairId good_p = hsup.snapshot().candidate_pair;
        platform::Handle good_srv_ch, good_cli_ch, good_lent_fd;
        CHECK_OK(platform::local_pair(good_srv_ch, good_cli_ch));
        mhost.bind_pair_channel(good_p, std::move(good_srv_ch));
        CHECK(wait_until(hsup, supervisor::Phase::probation));
        CHECK_OK(platform::recv_handle_timeout(good_cli_ch, good_lent_fd, 1000));
        CHECK_REFUSED(platform::recv_handle_timeout(good_cli_ch, maybe_fd, 0), Code::busy);
        check_counter(good_lent_fd, '4');
        hclock.now += hopts.probation_ms;
        CHECK(wait_until(hsup, supervisor::Phase::running));
        CHECK(hsup.snapshot().last_good_pair == good_p && mhost.active_pair() == good_p);
        CHECK(hpeer.pairs.count(lg_p) == 0);
        CHECK_REFUSED(platform::recv_handle_timeout(good_cli_ch, maybe_fd, 0), Code::busy);
        check_counter(good_lent_fd, '5');

        // Losing the promoted window's lifeline restarts the pair and lends the same child again.
        CHECK_OK(platform::write_all_timeout(good_lent_fd, "?", 1, 1000));
        good_lent_fd.reset();
        hpeer.pairs[good_p].win_life.reset();
        CHECK(wait_until(hsup, supervisor::Phase::restarting_last_good));
        CHECK(mhost.active_pair() == 0 && !hmgr.app_connected());
        const supervisor::PairId restarted_p = hsup.snapshot().last_good_pair;
        CHECK(restarted_p != 0 && restarted_p != good_p);
        platform::Handle restarted_srv_ch, restarted_cli_ch, restarted_lent_fd;
        CHECK_OK(platform::local_pair(restarted_srv_ch, restarted_cli_ch));
        mhost.bind_pair_channel(restarted_p, std::move(restarted_srv_ch));
        CHECK(wait_until(hsup, supervisor::Phase::running));
        CHECK(mhost.active_pair() == restarted_p && hsup.snapshot().last_good == hb_good);
        CHECK_OK(platform::recv_handle_timeout(restarted_cli_ch, restarted_lent_fd, 1000));
        read_counter(restarted_lent_fd, '6');
        check_counter(restarted_lent_fd, '7');

        // An operator can retreat to the previous build from rescue without losing held output.
        CHECK_OK(platform::write_all_timeout(restarted_lent_fd, "?", 1, 1000));
        restarted_lent_fd.reset();
        CHECK_OK(hsup.enter_rescue("exercise emergency rollback"));
        CHECK(hsup.snapshot().phase == supervisor::Phase::rescue && !hmgr.app_connected());
        CHECK_OK(hsup.rollback_to(hb1));
        const supervisor::PairId restored_p = hsup.snapshot().last_good_pair;
        CHECK(restored_p != 0 && restored_p != restarted_p);
        platform::Handle restored_srv_ch, restored_cli_ch, restored_lent_fd;
        CHECK_OK(platform::local_pair(restored_srv_ch, restored_cli_ch));
        mhost.bind_pair_channel(restored_p, std::move(restored_srv_ch));
        CHECK(wait_until(hsup, supervisor::Phase::running));
        CHECK(mhost.active_pair() == restored_p && hsup.snapshot().last_good == hb1);
        CHECK_OK(platform::recv_handle_timeout(restored_cli_ch, restored_lent_fd, 1000));
        CHECK_REFUSED(platform::recv_handle_timeout(restored_cli_ch, maybe_fd, 0), Code::busy);
        read_counter(restored_lent_fd, '8');
        check_counter(restored_lent_fd, '9');
        restored_lent_fd.reset();

        platform::ExitStatus hest{};
        CHECK_OK(hmgr.stop(hinfo.record.id, hest));
        CHECK_OK(hmgr.retire(hinfo.record.id));
        CHECK_OK(hpeer.stop_pair(restored_p));
    }
    return check::finish("core_supervisor_functional_test");
}
