// Deterministic unit tests of core layer 7 (core/supervisor): content-addressed placement, signature verification,
// Core.schema major.minor refusals, frame-boundary presentation switching, 2-minute probation, warm rollback, held
// process & connection preservation, handover transfer, power-loss recovery, crash-loop -> Rescue + recovery out of
// Rescue, and ALL 7 acceptance failure modes from docs/design/nexus-2.md. Zero real time, sockets, or child processes.
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "crypto/pq_sign.h"
#include "supervisor/supervisor.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

using namespace nexus::core;
using platform::Code;
namespace fs = std::filesystem;

namespace {

class FakeClock : public boot::Clock {
public:
    std::int64_t now = 10000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class FakeHeldHost : public supervisor::HeldHost {
public:
    std::vector<std::string> ids = {"held-claude", "held-pty"};
    std::set<supervisor::PairId> lent;
    supervisor::PairId active = 0;
    int drops = 0;
    std::set<supervisor::PairId> fail_activate;
    bool fail_next_lend = false;

    std::vector<std::string> list_held() const override { return ids; }
    platform::Status lend_to(supervisor::PairId pair) override {
        if (fail_next_lend) {
            fail_next_lend = false;
            return platform::Status{Code::os, 0, "injected lend failure"};
        }
        lent.insert(pair);
        return platform::Status{};
    }
    platform::Status activate(supervisor::PairId pair) override {
        if (lent.count(pair) == 0) ++drops;
        active = pair;
        if (fail_activate.count(pair) != 0) {
            return platform::Status{Code::os, 0, "injected activate refusal"};
        }
        return platform::Status{};
    }
    void revoke(supervisor::PairId pair) override {
        lent.erase(pair);
        if (active == pair) active = 0;
    }
};

struct StartedPair {
    supervisor::PairId pair = 0;
    std::string build_id;
    std::string app_dir;
    std::vector<std::uint8_t> handover;
    std::vector<std::uint8_t> window_handover;
    bool alive = true;
    bool idle = false;
    int frame_ticks = 0;
};

class FakePeer : public supervisor::AppPeer {
public:
    std::map<supervisor::PairId, StartedPair> live;
    std::vector<supervisor::PairId> stopped_history;
    std::vector<supervisor::AppEvent> inbox;
    std::vector<std::uint8_t> next_handover = {'d', 'r', 'a', 'f', 't', 1};
    std::vector<std::uint8_t> next_window_handover;
    platform::Status drain_result{};
    int drain_requests = 0;
    bool terminal = false;
    bool fail_next_start = false;
    std::function<void()> on_stop;
    bool terminal_handover(supervisor::PairId) const override { return terminal; }
    supervisor::PairId presented_pair = 0;
    std::uint64_t presented_surface = 0;
    int switch_count = 0;

    platform::Status start_pair(supervisor::PairId pair, const std::string& build_id, const std::string& app_dir,
                                const std::vector<std::uint8_t>& handover) override {
        if (fail_next_start) {
            fail_next_start = false;
            return platform::Status{Code::os, 0, "injected start failure"};
        }
        StartedPair sp;
        sp.pair = pair;
        sp.build_id = build_id;
        sp.app_dir = app_dir;
        sp.handover = handover;
        live[pair] = sp;
        return platform::Status{};
    }

    platform::Status start_pair_with_window_handover(
        supervisor::PairId pair, const std::string& build_id, const std::string& app_dir,
        const std::vector<std::uint8_t>& server, const std::vector<std::uint8_t>& window,
        const platform::ResourceLimits&) override {
        const auto st = start_pair(pair, build_id, app_dir, server);
        if (st.ok()) live.at(pair).window_handover = window;
        return st;
    }

    platform::Status request_pair_handover(supervisor::PairId pair, std::vector<std::uint8_t>& server,
                                           std::vector<std::uint8_t>& window) override {
        ++drain_requests;
        const auto st = request_handover(pair, server);
        if (!st.ok()) return st;
        window = next_window_handover;
        // Simulate a partial result. Neither output is usable on failure.
        return drain_result;
    }

    platform::Status stop_pair(supervisor::PairId pair) override {
        stopped_history.push_back(pair);
        live.erase(pair);
        if (on_stop) on_stop();
        return platform::Status{};
    }

    platform::Status request_handover(supervisor::PairId pair, std::vector<std::uint8_t>& out) override {
        auto it = live.find(pair);
        if (it == live.end() || !it->second.alive) {
            platform::Status s;
            s.code = Code::closed;
            s.what = "not alive";
            return s;
        }
        out = next_handover;
        return platform::Status{};
    }

    void send_frame_tick(supervisor::PairId pair, std::uint64_t) override {
        auto it = live.find(pair);
        if (it != live.end()) ++it->second.frame_ticks;
    }

    void switch_presentation(supervisor::PairId active_pair, std::uint64_t surface_handle, std::uint64_t) override {
        presented_pair = active_pair;
        presented_surface = surface_handle;
        ++switch_count;
    }

    void set_idle(supervisor::PairId pair, bool idle) override {
        auto it = live.find(pair);
        if (it != live.end()) it->second.idle = idle;
    }

    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(inbox);
        inbox.clear();
    }

    bool pair_alive(supervisor::PairId pair) const override {
        auto it = live.find(pair);
        return it != live.end() && it->second.alive;
    }

    void push(supervisor::PairId pair, supervisor::AppRole role, supervisor::AppEvent::Kind kind,
              supervisor::SchemaVersion ver = {1, 0}, std::uint64_t surf = 0, std::string detail = {}) {
        supervisor::AppEvent ev;
        ev.pair = pair;
        ev.role = role;
        ev.kind = kind;
        ev.version = ver;
        ev.surface_handle = surf;
        ev.detail = std::move(detail);
        inbox.push_back(std::move(ev));
    }

    void pass_check(supervisor::PairId pair, std::uint64_t surf, supervisor::SchemaVersion sver = {1, 0},
                    supervisor::SchemaVersion wver = {1, 0}) {
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, sver);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, wver);
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::ready);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::ready);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, {1, 0}, surf);
    }

    void send_heartbeats(supervisor::PairId pair) {
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::heartbeat);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::heartbeat);
    }
};

class RejectSigVerifier : public supervisor::PackageVerifier {
public:
    platform::Status verify(const std::string&, const supervisor::AppPackage& pkg) override {
        if (pkg.signature != "valid-sig") {
            platform::Status s;
            s.code = Code::invalid;
            s.what = "bad signature";
            return s;
        }
        return platform::Status{};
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
supervisor::AppPackage make_pkg(const std::string& tag, supervisor::SchemaVersion ver = {1, 0},
                                const std::string& sig = "AUTO") {
    supervisor::AppPackage pkg;
    pkg.schema = ver;
    pkg.server_bytes = "server-" + tag;
    pkg.window_bytes = "window-" + tag;
    if (sig == "AUTO") test_signer().sign(pkg);
    else pkg.signature = sig;
    return pkg;
}

struct Env {
    std::string root;
    FakeClock clock;
    supervisor::FileRecordStore store;
    FakeHeldHost held;
    FakePeer peer;
    supervisor::Options opts;
    supervisor::Supervisor sup;
    std::string base_id;

    explicit Env(const std::string& dir)
        : root(fs::absolute(dir).string()),
          store(root),
          sup(root, store, held, peer, clock, opts_default(), supervisor::default_verifier()) {
        fs::remove_all(root);
        test_signer().install_trusted_keys(root);
        opts = opts_default();
        const supervisor::AppPackage p0 = make_pkg("v0");
        CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), p0, base_id));
        supervisor::SupervisorRecord rec;
        rec.last_good = base_id;
        CHECK_OK(store.save(rec));
        CHECK_OK(sup.start());
        const supervisor::PairId lg = sup.snapshot().last_good_pair;
        peer.pass_check(lg, 100);
        CHECK_OK(sup.step());
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::running);
        CHECK(sup.snapshot().presented_surface == 100);
        CHECK(held.active == lg);
    }

    static supervisor::Options opts_default() {
        supervisor::Options o;
        o.core_version = supervisor::SchemaVersion{1, 2};
        o.check_timeout_ms = 10000;
        o.probation_ms = 120000;
        o.heartbeat_timeout_ms = 5000;
        o.crash_loop_limit = 3;
        o.crash_loop_window_ms = 300000;
        return o;
    }
};

void test_place_and_refusals() {
    std::printf("-- place, verifier seam, manifest version & refusals\n");
    Env e("t_place");

    // Custom verifier refuses unsigned package without touching disk.
    RejectSigVerifier strict;
    const supervisor::AppPackage bad_sig = make_pkg("unsigned", {1, 0}, "wrong");
    const std::string bad_hash = supervisor::hash_package(bad_sig);
    std::string out_id;
    CHECK_REFUSED(supervisor::place_package(e.root, e.store, strict, bad_sig, out_id), Code::invalid);
    CHECK(!e.store.is_placed(bad_hash));

    // Empty / bad schema refused.
    supervisor::AppPackage empty_srv = make_pkg("empty");
    empty_srv.server_bytes.clear();
    CHECK_REFUSED(e.sup.place(empty_srv, out_id), Code::invalid);
    supervisor::AppPackage major0 = make_pkg("maj0", {0, 1});
    CHECK_REFUSED(e.sup.place(major0, out_id), Code::invalid);

    // Valid placement writes durable tree under apps/<hash>/ without starting or touching last_good.
    const supervisor::AppPackage p1 = make_pkg("placed_only");
    const int before_switches = e.peer.switch_count;
    CHECK_OK(e.sup.place(p1, out_id));
    CHECK(supervisor::valid_build_id(out_id));
    CHECK(e.store.is_placed(out_id));
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
    CHECK(e.sup.snapshot().last_good == e.base_id);
    CHECK(e.peer.live.size() == 1);
    CHECK(e.peer.switch_count == before_switches);
#if !defined(_WIN32)
    struct stat st{};
    CHECK(::stat((e.root + "/apps/" + out_id + "/server").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(::stat((e.root + "/apps/" + out_id + "/window").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
#endif

    // Queued and claimed builds survive GC until their swap files are cleared.
    {
        const std::string queued_line = out_id + "\n";
        CHECK_OK(platform::durable_replace(e.root + "/swap.next", queued_line.data(), queued_line.size()));
        std::string other_id;
        CHECK_OK(e.sup.place(make_pkg("placed_second"), other_id));
        CHECK(other_id != out_id);
        CHECK(e.store.is_placed(out_id));
        CHECK(e.store.is_placed(other_id));
        CHECK_OK(platform::durable_replace(e.root + "/swap.inflight", queued_line.data(), queued_line.size()));
        const std::string pending_line = other_id + "\n";
        CHECK_OK(platform::durable_replace(e.root + "/swap.next", pending_line.data(), pending_line.size()));
        std::string third_id;
        CHECK_OK(e.sup.place(make_pkg("placed_third"), third_id));
        CHECK(e.store.is_placed(out_id));
        CHECK(e.store.is_placed(other_id));
        CHECK(e.store.is_placed(third_id));

        CHECK_OK(platform::remove_file(e.root + "/swap.next"));
        CHECK_OK(platform::remove_file(e.root + "/swap.inflight"));
        std::string fourth_id;
        CHECK_OK(e.sup.place(make_pkg("placed_fourth"), fourth_id));
        CHECK(!e.store.is_placed(out_id));
        CHECK(!e.store.is_placed(other_id));
        CHECK(e.store.is_placed(fourth_id));
    }

    // Duplicate swap of current last_good & missing build refusals.
    CHECK_REFUSED(e.sup.swap(e.base_id), Code::exists);
    CHECK_REFUSED(e.sup.swap("0000000000000000"), Code::not_found);
    CHECK_REFUSED(e.sup.swap("not-hex"), Code::invalid);

    // Manifest Core.schema incompatible major & newer minor refused BEFORE spawn, naming both versions.
    std::string maj2_id, min3_id;
    CHECK_OK(e.sup.place(make_pkg("maj2", {2, 0}), maj2_id));
    platform::Status s_maj = e.sup.swap(maj2_id);
    CHECK_REFUSED(s_maj, Code::invalid);
    CHECK(s_maj.what.find("1.2") != std::string::npos && s_maj.what.find("2.0") != std::string::npos);

    CHECK_OK(e.sup.place(make_pkg("min3", {1, 3}), min3_id));
    platform::Status s_min = e.sup.swap(min3_id);
    CHECK_REFUSED(s_min, Code::invalid);
    CHECK(s_min.what.find("1.2") != std::string::npos && s_min.what.find("1.3") != std::string::npos);
    CHECK(e.peer.live.size() == 1);
    CHECK(e.sup.snapshot().last_good == e.base_id);
}

void test_acceptance_failure_modes() {
    std::printf("-- all 7 acceptance failure modes -> return to last_good, zero reload, held kept\n");
    Env e("t_accept7");
    const supervisor::PairId lg = e.sup.snapshot().last_good_pair;
    const std::uint64_t lg_surface = e.sup.snapshot().presented_surface;
    const int initial_switches = e.peer.switch_count;

    // 1) Crashes at start (server exit & window exit).
    {
        std::string b1, b1w;
        CHECK_OK(e.sup.place(make_pkg("crash_srv"), b1));
        CHECK_OK(e.sup.swap(b1));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        CHECK(e.peer.live.count(lg) == 1 && e.peer.live.count(cid) == 1);
        CHECK_REFUSED(e.sup.swap(b1), Code::busy);  // swap in progress refused
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(e.sup.is_shunned(b1));
        CHECK(e.peer.live.count(cid) == 0 && e.held.lent.count(cid) == 0);
        CHECK(e.peer.presented_surface == lg_surface && e.held.active == lg && e.held.drops == 0);
        // Re-placing & swapping a shunned hash is refused naming shun.
        std::string unused;
        CHECK_REFUSED(e.sup.place(make_pkg("crash_srv"), unused), Code::invalid);
        CHECK_REFUSED(e.sup.swap(b1), Code::invalid);

        CHECK_OK(e.sup.place(make_pkg("crash_win"), b1w));
        CHECK_OK(e.sup.swap(b1w));
        const supervisor::PairId cid2 = e.sup.snapshot().candidate_pair;
        e.peer.push(cid2, supervisor::AppRole::window, supervisor::AppEvent::Kind::exited);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.is_shunned(b1w));
        CHECK(e.sup.snapshot().last_good == e.base_id && e.peer.switch_count == initial_switches);
    }

    // 2) Hangs at start (heartbeats without ready/surface still respect check_timeout_ms!).
    {
        std::string b2;
        CHECK_OK(e.sup.place(make_pkg("hang_start"), b2));
        CHECK_OK(e.sup.swap(b2));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {1, 0});
        e.clock.now += 5000;
        e.peer.send_heartbeats(cid);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::checking);
        e.clock.now += 5000;  // reaches check_timeout_ms = 10000
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(e.sup.is_shunned(b2));
        CHECK(e.peer.live.count(cid) == 0);  // killed & reaped before shun completion
        CHECK(e.peer.presented_surface == lg_surface && e.peer.switch_count == initial_switches);
    }

    // 3) Fails its self-check (store / held driver adoption fails).
    {
        std::string b3;
        CHECK_OK(e.sup.place(make_pkg("fail_check"), b3));
        CHECK_OK(e.sup.swap(b3));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {1, 0});
        e.peer.push(cid, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, {1, 0});
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_failed, {}, 0,
                    "store open refused");
        CHECK_OK(e.sup.step());
        std::string reason;
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(e.sup.is_shunned(b3, &reason) && reason.find("store open refused") != std::string::npos);
        CHECK(e.peer.presented_surface == lg_surface && e.peer.switch_count == initial_switches);
    }

    // 4) Wrong Core.schema interface version in hello (server major mismatch & window minor newer).
    {
        std::string b4a, b4b;
        CHECK_OK(e.sup.place(make_pkg("bad_hello_maj"), b4a));
        CHECK_OK(e.sup.swap(b4a));
        const supervisor::PairId cid1 = e.sup.snapshot().candidate_pair;
        e.peer.push(cid1, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {2, 0});
        CHECK_OK(e.sup.step());
        std::string reason;
        CHECK(e.sup.is_shunned(b4a, &reason));
        CHECK(reason.find("1.2") != std::string::npos && reason.find("2.0") != std::string::npos);

        CHECK_OK(e.sup.place(make_pkg("bad_hello_min"), b4b));
        CHECK_OK(e.sup.swap(b4b));
        const supervisor::PairId cid2 = e.sup.snapshot().candidate_pair;
        e.peer.push(cid2, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {1, 2});
        e.peer.push(cid2, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, {1, 4});
        CHECK_OK(e.sup.step());
        CHECK(e.sup.is_shunned(b4b, &reason));
        CHECK(reason.find("1.2") != std::string::npos && reason.find("1.4") != std::string::npos);
        CHECK(e.peer.presented_surface == lg_surface && e.peer.switch_count == initial_switches);
    }

    // 7) Presents no surface (hello, self_check, ready ALL pass, but surface_handle == 0 / missing!).
    {
        std::string b7;
        CHECK_OK(e.sup.place(make_pkg("no_surface"), b7));
        CHECK_OK(e.sup.swap(b7));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {1, 1});
        e.peer.push(cid, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, {1, 1});
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::ready);
        e.peer.push(cid, supervisor::AppRole::window, supervisor::AppEvent::Kind::ready);
        e.peer.push(cid, supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, {1, 0}, 0);
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
        CHECK(e.sup.snapshot().phase == supervisor::Phase::checking);
        CHECK(e.peer.presented_surface == lg_surface && e.peer.switch_count == initial_switches);
        e.clock.now += 10000;
        CHECK_OK(e.sup.step());
        std::string reason;
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(e.sup.is_shunned(b7, &reason) && reason.find("surface") != std::string::npos);
        CHECK(e.peer.switch_count == initial_switches);
    }

    // 5) Crashes after one minute (mid 2-minute probation -> frame-boundary warm rollback).
    {
        std::string b5;
        CHECK_OK(e.sup.place(make_pkg("crash_1m"), b5));
        CHECK_OK(e.sup.swap(b5));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        e.peer.pass_check(cid, 501);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::ready_to_switch);
        CHECK(e.peer.presented_surface == lg_surface);  // NOT presented before frame tick!
        e.sup.on_frame_tick();
        CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);
        CHECK(e.peer.presented_surface == 501 && e.peer.live[lg].idle && e.held.active == cid);

        for (int t = 0; t < 60000; t += 2000) {
            e.clock.now += 2000;
            e.peer.send_heartbeats(cid);
            CHECK_OK(e.sup.step());
            e.sup.on_frame_tick();
            CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);
        }

        // Crash at t = 60,000 ms!
        e.peer.push(cid, supervisor::AppRole::window, supervisor::AppEvent::Kind::exited);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::rollback_pending);
        CHECK(e.peer.presented_surface == 501);  // keeps last surface until frame boundary!
        e.sup.on_frame_tick();                   // frame-boundary switch back to warm idle last_good!
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(e.sup.is_shunned(b5));
        CHECK(e.sup.snapshot().last_good == e.base_id);
        CHECK(e.peer.presented_surface == lg_surface && e.peer.presented_pair == lg);
        CHECK(!e.peer.live[lg].idle && e.held.active == lg && e.held.drops == 0);
    }

    // 6) Hangs after one minute (heartbeat stall during probation -> server & window each tested).
    for (bool stall_server : {true, false}) {
        std::string b6;
        CHECK_OK(e.sup.place(make_pkg(stall_server ? "hang_1m_srv" : "hang_1m_win"), b6));
        CHECK_OK(e.sup.swap(b6));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        e.peer.pass_check(cid, stall_server ? 601 : 602);
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
        CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);

        for (int t = 0; t < 60000; t += 2000) {
            e.clock.now += 2000;
            e.peer.send_heartbeats(cid);
            CHECK_OK(e.sup.step());
        }
        // Only the OTHER peer keeps beating; the stalled peer misses heartbeat_timeout_ms (5000 ms).
        for (int t = 0; t < 6000; t += 2000) {
            e.clock.now += 2000;
            e.peer.push(cid, stall_server ? supervisor::AppRole::window : supervisor::AppRole::server,
                        supervisor::AppEvent::Kind::heartbeat);
            CHECK_OK(e.sup.step());
            if (e.sup.snapshot().phase == supervisor::Phase::rollback_pending) break;
        }
        CHECK(e.sup.snapshot().phase == supervisor::Phase::rollback_pending);
        CHECK(e.peer.live.count(cid) == 0);  // hung candidate killed & reaped!
        e.sup.on_frame_tick();
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        std::string reason;
        CHECK(e.sup.is_shunned(b6, &reason) && reason.find("heartbeat stalled") != std::string::npos);
        CHECK(e.peer.presented_surface == lg_surface && e.held.active == lg && e.held.drops == 0);
    }
}

void test_failed_drain_blocks_swap() {
    std::printf("-- drain refusal keeps the running pair, failed transfer never launches a candidate\n");
    Env e("t_drain_refusal");
    const auto lg = e.sup.snapshot().last_good_pair;
    std::string build;
    CHECK_OK(e.sup.place(make_pkg("retry_drain"), build));
    e.peer.next_window_handover = {'x'};
    for (Code code : {Code::busy, Code::closed, Code::os}) {
        e.peer.drain_result = {code, 0, "injected drain failure"};
        const auto result = e.sup.swap(build);
        CHECK(result.code == code && result.what == e.peer.drain_result.what);
        const auto snap = e.sup.snapshot();
        CHECK(snap.phase == supervisor::Phase::running && snap.last_good_pair == lg && snap.candidate_pair == 0);
        CHECK(e.peer.live.size() == 1 && e.peer.pair_alive(lg) && e.peer.stopped_history.empty());
        CHECK(e.peer.presented_pair == lg && e.held.active == lg && e.held.drops == 0);
        CHECK(!e.sup.is_shunned(build) && e.sup.record().probation.empty() && e.sup.record().handover.empty());
        supervisor::SupervisorRecord disk;
        CHECK_OK(e.store.load(disk));
        CHECK(disk.last_good == e.base_id && disk.probation.empty() && disk.handover.empty());
    }
    e.peer.drain_result = {};
    CHECK_OK(e.sup.swap(build));
    CHECK(e.peer.drain_requests == 4 && e.sup.snapshot().candidate_pair != 0);

    Env rescue("t_drain_rescue");
    CHECK_OK(rescue.sup.place(make_pkg("rescue_swap"), build));
    CHECK_OK(rescue.sup.enter_rescue("no running pair"));
    rescue.peer.drain_result = {Code::closed, 0, "no peer"};
    CHECK_OK(rescue.sup.swap(build));
    CHECK(rescue.peer.drain_requests == 0 && rescue.sup.snapshot().candidate_pair != 0);
}

void test_promotion_and_handover() {
    std::printf("-- 2-minute probation boundary & promotion with handover\n");
    Env e("t_promote");
    const supervisor::PairId old_lg = e.sup.snapshot().last_good_pair;
    e.peer.next_handover = {'s', 'e', 's', 's', 42};
    e.peer.next_window_handover = {'d', 'r', 'a', 'f', 't'};

    std::string b_good;
    CHECK_OK(e.sup.place(make_pkg("good_v1", {1, 1}), b_good));
    CHECK_OK(e.sup.swap(b_good));
    const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
    CHECK(e.peer.live[cid].handover == e.peer.next_handover);
    CHECK(e.peer.live[cid].window_handover == e.peer.next_window_handover);

    // Verify RecordStore wrote probation BEFORE completion.
    supervisor::SupervisorRecord mid;
    CHECK_OK(e.store.load(mid));
    CHECK(mid.last_good == e.base_id && mid.probation == b_good && mid.handover == e.peer.next_handover);

    e.peer.pass_check(cid, 700, {1, 1}, {1, 2});
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);

    // Tick up to 119,999 ms (probation starts at now = 10000 -> 129,999): MUST NOT promote early!
    for (int t = 0; t < 118000; t += 2000) {
        e.clock.now += 2000;
        e.peer.send_heartbeats(cid);
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
        CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);
        CHECK(e.sup.record().last_good == e.base_id);
        CHECK(e.peer.live.count(old_lg) == 1);
    }
    e.clock.now += 1999;
    e.peer.send_heartbeats(cid);
    CHECK_OK(e.sup.step());
    CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);

    // Cross 120,000 ms -> promotes atomically to last_good and stops old pair!
    e.clock.now += 1;
    e.peer.send_heartbeats(cid);
    CHECK_OK(e.sup.step());
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
    CHECK(e.sup.snapshot().last_good == b_good);
    CHECK(e.sup.snapshot().last_good_pair == cid);
    CHECK(e.peer.live.count(old_lg) == 0);
    CHECK(e.held.active == cid && e.held.lent.count(old_lg) == 0 && e.held.drops == 0);

    supervisor::SupervisorRecord done;
    CHECK_OK(e.store.load(done));
    CHECK(done.last_good == b_good && done.probation.empty());
}

// A direct swap has an immediate answer. The daemon exercises its separate
// on-disk queue in test_queued_swap_survives_restart.
void test_two_updates_across_a_terminal_drain() {
    using supervisor::Phase;
    enum class Outcome { promoted, cannot_start, dies_after_switch };
    for (auto outcome : {Outcome::promoted, Outcome::cannot_start, Outcome::dies_after_switch}) {
        Env e("t_two_updates");
        e.peer.terminal = true;
        e.peer.next_handover = {'A'};
        e.peer.next_window_handover = {'a'};
        std::string first, second;
        CHECK_OK(e.sup.place(make_pkg("day1"), first));
        auto busy = [&](Phase phase) {
            const auto before = e.sup.snapshot();
            CHECK(before.phase == phase);
            const auto answer = e.sup.swap(second);
            CHECK_REFUSED(answer, Code::busy);
            CHECK(answer.what.find(second) != std::string::npos);
            CHECK(answer.what.find("not idle") != std::string::npos);
            const auto after = e.sup.snapshot();
            CHECK(after.phase == phase && after.candidate_pair == before.candidate_pair);
            CHECK(after.last_good_pair == before.last_good_pair && after.active_pair == before.active_pair);
            CHECK(e.peer.drain_requests == 1 && !e.sup.is_shunned(second));
        };
        auto promote = [&](supervisor::PairId pair, const std::string& build) {
            CHECK(e.sup.snapshot().phase == Phase::probation);
            for (int t = 0; t < e.opts.probation_ms; t += 2000) {
                e.clock.now += 2000;
                e.peer.send_heartbeats(pair);
                CHECK_OK(e.sup.step());
                e.sup.on_frame_tick();
            }
            CHECK(e.sup.snapshot().phase == Phase::running && e.sup.snapshot().last_good == build);
            CHECK(e.peer.presented_pair == pair && e.held.active == pair && e.held.drops == 0);
        };
        if (outcome == Outcome::cannot_start) {
            e.peer.fail_next_start = true;
            const auto failure = e.sup.swap(first);
            CHECK_REFUSED(failure, Code::os);
            CHECK_OK(e.sup.place(make_pkg("day2"), second));
            CHECK(failure.what.find("injected start failure") != std::string::npos);
        } else {
            CHECK_OK(e.sup.swap(first));
            const auto pair = e.sup.snapshot().candidate_pair;
            CHECK_OK(e.sup.place(make_pkg("day2"), second));
            busy(Phase::checking);
            e.peer.pass_check(pair, 200);
            CHECK_OK(e.sup.step());
            busy(Phase::ready_to_switch);
            e.sup.on_frame_tick();
            busy(Phase::probation);
            if (outcome == Outcome::promoted) {
                promote(pair, first);
            } else {
                e.peer.push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::exited);
                CHECK_OK(e.sup.step());
                busy(Phase::rollback_pending);
                e.sup.on_frame_tick();
            }
        }
        if (outcome != Outcome::promoted) {
            busy(Phase::restarting_last_good);
            const auto restored = e.sup.snapshot().last_good_pair;
            CHECK(e.peer.live.at(restored).build_id == e.base_id);
            CHECK(e.peer.live.at(restored).handover == e.peer.next_handover);
            CHECK(e.peer.live.at(restored).window_handover == e.peer.next_window_handover);
            e.peer.pass_check(restored, 300);
            CHECK_OK(e.sup.step());
            e.sup.on_frame_tick();
            CHECK(e.sup.snapshot().phase == Phase::running && e.held.active == restored);
            supervisor::SupervisorRecord disk;
            CHECK_OK(e.store.load(disk));
            CHECK(disk.last_good == e.base_id && disk.probation.empty());
            CHECK(disk.shun.size() == 1 && disk.shun.front().id == first);
            const auto why = outcome == Outcome::cannot_start ? "failed to start" : "exited during probation";
            CHECK(!disk.shun.empty() && disk.shun.front().reason.find(why) != std::string::npos);
            // The diagnostic in the record is distinct from an on-screen notice.
            std::printf("rollback after %s, rescue text [%s]\n", why, e.sup.snapshot().rescue_reason.c_str());
        }
        // The person typed more after the first swap settled. Retry the second
        // update and require a fresh transfer of both halves.
        e.peer.next_handover = {'B'};
        e.peer.next_window_handover = {'a', 'b'};
        CHECK_OK(e.sup.swap(second));
        const auto pair = e.sup.snapshot().candidate_pair;
        CHECK(e.peer.drain_requests == 2 && e.peer.live.size() == 1);
        CHECK(e.peer.live.at(pair).handover == e.peer.next_handover);
        CHECK(e.peer.live.at(pair).window_handover == e.peer.next_window_handover);
        e.peer.pass_check(pair, 400);
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
        promote(pair, second);
        supervisor::SupervisorRecord disk;
        CHECK_OK(e.store.load(disk));
        CHECK(disk.last_good == second && disk.probation.empty() && disk.held_ids == e.held.ids);
        CHECK(disk.handover == e.peer.next_handover);
    }
}

void test_power_loss_and_rescue() {
    std::printf("-- mid-swap power-loss recovery, last_good restart, crash-loop -> Rescue & recovery\n");
    Env e("t_rescue");
    std::string b_int;
    CHECK_OK(e.sup.place(make_pkg("interrupted"), b_int));
    CHECK_OK(e.sup.swap(b_int));

    // Simulate abrupt Core reboot / power loss mid-swap: construct fresh Supervisor on same root.
    e.peer.live.clear();
    e.peer.inbox.clear();
    e.held.lent.clear();
    e.held.active = 0;
    supervisor::Supervisor sup2(e.root, e.store, e.held, e.peer, e.clock, e.opts, supervisor::default_verifier());
    CHECK_OK(sup2.start());
    // The interrupted swap is cleared, not shunned: a power loss is not the candidate's fault, and it can be swapped
    // in again (CoreSupervisor.tla, HealthyNeverShunned; it used to be shunned as "interrupted").
    CHECK(!sup2.is_shunned(b_int));
    CHECK(sup2.record().probation.empty());
    CHECK(sup2.snapshot().last_good == e.base_id);
    CHECK(sup2.snapshot().phase == supervisor::Phase::restarting_last_good);
    e.peer.pass_check(sup2.snapshot().last_good_pair, 800);
    CHECK_OK(sup2.step());
    sup2.on_frame_tick();
    CHECK(sup2.snapshot().phase == supervisor::Phase::running);
    CHECK(e.peer.presented_surface == 800);

    // Post-probation crash #1 & #2 restart cleanly; crash #3 reaches crash_loop_limit -> Rescue!
    for (int crash = 1; crash <= 2; ++crash) {
        const supervisor::PairId lg = sup2.snapshot().last_good_pair;
        e.peer.push(lg, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
        CHECK_OK(sup2.step());
        CHECK(sup2.snapshot().phase == supervisor::Phase::restarting_last_good);
        e.peer.pass_check(sup2.snapshot().last_good_pair, static_cast<std::uint64_t>(800 + crash));
        CHECK_OK(sup2.step());
        sup2.on_frame_tick();
        CHECK(sup2.snapshot().phase == supervisor::Phase::running);
        CHECK(e.held.drops == 0);
    }
    e.peer.push(sup2.snapshot().last_good_pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::exited);
    CHECK_OK(sup2.step());
    CHECK(sup2.snapshot().phase == supervisor::Phase::rescue);
    CHECK(sup2.snapshot().rescue_build == e.base_id);
    CHECK(!sup2.snapshot().rescue_reason.empty());
    CHECK(e.peer.presented_surface == 0);

    // Recover out of Rescue by placing + swapping a fixed build through probation -> running!
    std::string b_fix;
    CHECK_OK(sup2.place(make_pkg("fixed_build"), b_fix));
    CHECK_OK(sup2.swap(b_fix));
    const supervisor::PairId fix_pair = sup2.snapshot().candidate_pair;
    e.peer.pass_check(fix_pair, 900);
    CHECK_OK(sup2.step());
    sup2.on_frame_tick();
    CHECK(sup2.snapshot().phase == supervisor::Phase::probation);
    for (int t = 0; t < 120000; t += 2000) {
        e.clock.now += 2000;
        e.peer.send_heartbeats(fix_pair);
        CHECK_OK(sup2.step());
        sup2.on_frame_tick();
    }
    CHECK(sup2.snapshot().phase == supervisor::Phase::running);
    CHECK(sup2.snapshot().last_good == b_fix);
    CHECK(sup2.snapshot().rescue_reason.empty());

    // Operator rescue chord + rollback_to also restores cleanly!
    CHECK_OK(sup2.enter_rescue("operator rescue chord"));
    CHECK(sup2.snapshot().phase == supervisor::Phase::rescue);
    CHECK_OK(sup2.rollback_to(b_fix));
    CHECK(sup2.snapshot().phase == supervisor::Phase::restarting_last_good);
    e.peer.pass_check(sup2.snapshot().last_good_pair, 901);
    CHECK_OK(sup2.step());
    sup2.on_frame_tick();
    CHECK(sup2.snapshot().phase == supervisor::Phase::running);

    // Empty root (no runnable build) starts straight in Rescue naming reason.
    const std::string empty_root = fs::absolute("t_empty_rescue").string();
    fs::remove_all(empty_root);
    supervisor::FileRecordStore empty_store(empty_root);
    FakeHeldHost empty_held;
    FakePeer empty_peer;
    supervisor::Supervisor empty_sup(empty_root, empty_store, empty_held, empty_peer, e.clock, e.opts);
    CHECK_OK(empty_sup.start());
    CHECK(empty_sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(!empty_sup.snapshot().rescue_reason.empty());
}

// Row 3.8 (ENG-4, BUS-9): the server fails stop when its store fails, and core restarts it. When the fault persists
// (the reopened store fails again, or its open does), every start exits: core must step the good ring back and then
// enter rescue, within a bounded number of starts, never restart for ever.
void test_persistent_store_fault_steps_back_then_rescues() {
    std::printf("-- a server that fails stop on every start (its store fault persists): ring step-back, then rescue, bounded\n");
    Env e("t_store_fault");
    std::string b1;
    CHECK_OK(e.sup.place(make_pkg("store_fault_v1"), b1));
    CHECK_OK(e.sup.swap(b1));
    const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
    e.peer.pass_check(cid, 300);
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    for (int t = 0; t <= 120000; t += 2000) {
        e.clock.now += 2000;
        e.peer.send_heartbeats(cid);
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
    }
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running && e.sup.snapshot().last_good == b1);
    CHECK(e.sup.snapshot().good_ring == std::vector<std::string>({b1, e.base_id}));

    // Every start from here exits as a failed-stop server does (nexus-engine exits 1 after run_unified_l6_side's
    // Code::os), whether it got as far as running or not. Each build is allowed crash_loop_limit exits, so two builds
    // reach rescue within 2 * crash_loop_limit exits.
    const int bound = 2 * e.opts.crash_loop_limit;
    int exits = 0;
    bool stepped_back = false;
    while (e.sup.snapshot().phase != supervisor::Phase::rescue && exits < bound + 2) {
        const supervisor::PairId lg = e.sup.snapshot().last_good_pair;
        CHECK(lg != 0);
        if (lg == 0) break;
        e.peer.push(lg, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited, {1, 0}, 0, "store_uncertain");
        e.clock.now += 1000;
        CHECK_OK(e.sup.step());
        ++exits;
        if (e.sup.snapshot().last_good == e.base_id) stepped_back = true;
    }
    CHECK(stepped_back);
    CHECK(e.sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(exits <= bound);
    CHECK(!e.sup.snapshot().rescue_reason.empty());
    CHECK(e.sup.is_shunned(b1) && e.sup.is_shunned(e.base_id));
    CHECK(e.peer.presented_surface == 0);
}

// An open refused by a person's edit or a held lock is no build's fault: nothing is shunned or counted however often it
// is refused, the reason is shown, and the same build runs once its open is let through.
void test_refused_open_never_shuns() {
    std::printf("-- a refused open never shuns a build\n");
    Env e("t_refused_open");
    std::string b1;
    CHECK_OK(e.sup.place(make_pkg("refused_v1"), b1));

    // A swap whose candidate refuses: rolled back to the running build, not shunned, and it can be asked for again.
    CHECK_OK(e.sup.swap(b1));
    e.peer.push(e.sup.snapshot().candidate_pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::open_refused, {0, 0}, 0,
                "ais.json does not read");
    CHECK_OK(e.sup.step());
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running && e.sup.snapshot().last_good == e.base_id);
    CHECK(!e.sup.is_shunned(b1) && e.sup.snapshot().shun_count == 0);
    CHECK_OK(e.sup.swap(b1));
    e.peer.pass_check(e.sup.snapshot().candidate_pair, 300);
    const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    for (int t = 0; t <= 120000; t += 2000) {
        e.clock.now += 2000;
        e.peer.send_heartbeats(cid);
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
    }
    CHECK(e.sup.snapshot().last_good == b1);
    const std::vector<std::string> ring = e.sup.snapshot().good_ring;

    // The server ends (a reboot, say) and the edit is still there: twenty refusals.
    e.peer.push(e.sup.snapshot().last_good_pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited, {1, 0}, 0, "");
    CHECK_OK(e.sup.step());
    for (int n = 0; n < 20; ++n) {
        CHECK(e.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
        e.peer.push(e.sup.snapshot().last_good_pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::open_refused, {0, 0},
                    0, "ais.json does not read");
        e.clock.now += 1000;
        CHECK_OK(e.sup.step());
        const auto snap = e.sup.snapshot();
        CHECK(snap.phase == supervisor::Phase::refused && snap.last_good == b1 && snap.good_ring == ring);
        CHECK(snap.shun_count == 0 && snap.lg_crashes_in_window == 0);
        CHECK(snap.rescue_reason.find("ais.json does not read") != std::string::npos);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::refused);  // not at once: after its wait
        e.clock.now += e.opts.refused_retry_ms;
        CHECK_OK(e.sup.step());
        // On a busy machine every other try does not even come up: that is counted, and forgotten at the next refusal.
        if (n % 2 == 0) {
            e.peer.push(e.sup.snapshot().last_good_pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited, {1, 0}, 0, "");
            CHECK_OK(e.sup.step());
            CHECK(e.sup.snapshot().lg_crashes_in_window == 1);
        }
    }
    // Another build is tried meanwhile, and crashes in its check or in its probation: it is shunned, and last_good is
    // what is tried again, as before; it does not end in rescue.
    for (const bool in_probation : {false, true}) {
        std::string b2;
        CHECK_OK(e.sup.place(make_pkg(in_probation ? "refused_try2" : "refused_try1"), b2));
        e.peer.push(e.sup.snapshot().last_good_pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::open_refused, {0, 0}, 0,
                    "ais.json does not read");
        CHECK_OK(e.sup.step());
        CHECK_OK(e.sup.swap(b2));
        const auto tried = e.sup.snapshot().candidate_pair;
        if (in_probation) {
            e.peer.pass_check(tried, 600);
            CHECK_OK(e.sup.step());
            e.sup.on_frame_tick();
            CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);
        }
        e.peer.push(tried, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited, {1, 0}, 0, "");
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
        const auto snap = e.sup.snapshot();
        CHECK(e.sup.is_shunned(b2) && snap.phase == supervisor::Phase::refused && snap.last_good == b1);
        CHECK(snap.rescue_reason.find("ais.json does not read") != std::string::npos);
        e.clock.now += e.opts.refused_retry_ms;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    }
    // The person mends it: the same build runs.
    e.peer.pass_check(e.sup.snapshot().last_good_pair, 400);
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running && e.sup.snapshot().last_good == b1);
    CHECK(e.sup.snapshot().shun_count == 2);
}

// A server that says it opens its store has the time for the check from when it said so last: however long it opens, it is
// neither restarted nor shunned, and the wait is told. One that falls silent has that time once, and is judged.
// A pair that is stopped may be waited for, while its server saves a login: nobody is heard meanwhile, and that is held
// against no other pair.
void test_a_long_stop_is_no_silence_of_the_other_pair() {
    std::printf("-- a long stop of one pair is no silence of the other\n");
    Env e("sup_long_stop");
    const auto lg = e.sup.snapshot().last_good_pair;
    std::string bad;
    CHECK_OK(e.sup.place(make_pkg("fails_slowly"), bad));
    CHECK_OK(e.sup.swap(bad));
    e.peer.on_stop = [&] { e.clock.sleep_ms(20000); };
    e.peer.push(e.sup.snapshot().candidate_pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_failed);
    CHECK_OK(e.sup.step());
    e.peer.on_stop = nullptr;
    CHECK(e.sup.is_shunned(bad));
    CHECK_OK(e.sup.step());
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running && e.sup.snapshot().last_good_pair == lg && e.peer.pair_alive(lg));
    e.clock.sleep_ms(5000);     // but its own silence is
    CHECK_OK(e.sup.step());
    CHECK(!e.peer.pair_alive(lg));
}

// Nor in the time a restart has: a pair started after a long stop has all of its own.
void test_a_long_stop_takes_nothing_from_the_next_start() {
    std::printf("-- a long stop takes nothing from the next start\n");
    Env e("sup_long_stop_restart");
    using Kind = supervisor::AppEvent::Kind;
    for (int n = 0; n < 2; ++n) {       // the running pair fails, then its restart does
        const auto failed = e.sup.snapshot().last_good_pair;
        e.peer.on_stop = [&] { e.clock.sleep_ms(40000); };
        e.peer.push(failed, supervisor::AppRole::window, Kind::exited);
        CHECK_OK(e.sup.step());
        e.peer.on_stop = nullptr;
        const auto next = e.sup.snapshot().last_good_pair;
        CHECK(next != failed && e.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
        e.clock.sleep_ms(static_cast<int>(e.opts.check_timeout_ms - 1));
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().last_good_pair == next && e.peer.pair_alive(next));
    }
}

void test_slow_open_is_waited_for() {
    std::printf("-- a store that opens slowly is waited for\n");
    using Kind = supervisor::AppEvent::Kind;
    const auto server = supervisor::AppRole::server;
    Env e("t_slow_open");
    std::string b1;
    CHECK_OK(e.sup.place(make_pkg("slow_v1"), b1));
    CHECK_OK(e.sup.swap(b1));
    const auto cand = [&] { return e.sup.snapshot().candidate_pair; };
    e.peer.push(cand(), server, Kind::hello, {1, 0});
    for (int s = 0; s < 600; ++s) {
        e.peer.push(cand(), server, Kind::opening);
        e.clock.now += 1000;
        CHECK_OK(e.sup.step());
    }
    CHECK(e.sup.snapshot().phase == supervisor::Phase::checking && !e.sup.is_shunned(b1));
    CHECK(e.sup.snapshot().opening_ms == 0);  // the running build is what is shown
    e.clock.now += e.opts.check_timeout_ms;
    CHECK_OK(e.sup.step());
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running && e.sup.is_shunned(b1));

    // last_good's own start.
    e.peer.push(e.sup.snapshot().last_good_pair, server, Kind::exited, {1, 0}, 0, "");
    CHECK_OK(e.sup.step());
    CHECK(e.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    const auto lg = e.sup.snapshot().last_good_pair;
    for (int s = 0; s < 600; ++s) {
        e.peer.push(lg, server, Kind::opening);
        e.clock.now += 1000;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().last_good_pair == lg && e.sup.snapshot().opening_ms == s * 1000);
    }
    CHECK(e.sup.snapshot().lg_crashes_in_window <= 1 && e.sup.snapshot().shun_count == 1);
    e.peer.pass_check(lg, 500);
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running && e.sup.snapshot().opening_ms == 0);
}

void test_unreadable_record_not_clobbered() {
    std::printf("-- unreadable record enters rescue in memory only without clobbering disk\n");
    const std::string root = fs::absolute("t_noclobber_rescue").string();
    fs::remove_all(root);

    FakeClock clock;
    test_signer().install_trusted_keys(root);
    supervisor::FileRecordStore store(root);
    FakeHeldHost held;
    FakePeer peer;
    supervisor::Options opts = Env::opts_default();

    std::string b0, b1;
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), make_pkg("nc_v0"), b0));
    supervisor::SupervisorRecord rec;
    rec.last_good = b0;
    CHECK_OK(store.save(rec));
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), make_pkg("nc_v1"), b1));

    rec.shun.push_back(supervisor::ShunEntry{b1, "crashed in check", 12345});
    rec.held_ids = {"held-claude", "held-pty"};
    CHECK_OK(store.save(rec));

    const std::string rec_path = root + "/record";
    std::string valid_disk;
    CHECK_OK(platform::read_file(rec_path, std::size_t(1) << 20, valid_disk));

    const std::string corrupt_bytes = "CORRUPT_HEADER_DO_NOT_CLOBBER\nforensic-last-good=" + b0 + "\n";
    CHECK_OK(platform::durable_replace(rec_path, corrupt_bytes.data(), corrupt_bytes.size()));

    supervisor::Supervisor sup(root, store, held, peer, clock, opts);
    CHECK_REFUSED(sup.start(), Code::invalid);
    CHECK(sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(sup.snapshot().rescue_reason.find("failed to load") != std::string::npos);

    std::string disk_after_start;
    CHECK_OK(platform::read_file(rec_path, std::size_t(1) << 20, disk_after_start));
    CHECK(disk_after_start == corrupt_bytes);

    // Implicit mutations must refuse & leave corrupt on-disk bytes untouched.
    std::string b2;
    CHECK_REFUSED(sup.place(make_pkg("nc_v2"), b2), Code::invalid);
    CHECK_REFUSED(sup.swap(b0), Code::invalid);
    CHECK_REFUSED(sup.rollback_to(b0), Code::invalid);
    CHECK_REFUSED(sup.unshun(b1), Code::not_found);
    CHECK_OK(sup.enter_rescue("operator still inspecting corrupt record"));
    CHECK(sup.snapshot().phase == supervisor::Phase::rescue);

    std::string disk_after_ops;
    CHECK_OK(platform::read_file(rec_path, std::size_t(1) << 20, disk_after_ops));
    CHECK(disk_after_ops == corrupt_bytes);

    // Recovery Path A: operator repairs on-disk record and restarts -> state & shun preserved.
    CHECK_OK(platform::durable_replace(rec_path, valid_disk.data(), valid_disk.size()));
    CHECK_OK(sup.start());
    CHECK(sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    CHECK(sup.snapshot().last_good == b0);
    CHECK(sup.is_shunned(b1));

    // Recovery Path B: corrupt again -> enters Rescue preserving disk until operator repairs/removes record.
    CHECK_OK(platform::durable_replace(rec_path, corrupt_bytes.data(), corrupt_bytes.size()));
    CHECK_REFUSED(sup.start(), Code::invalid);
    CHECK(sup.snapshot().phase == supervisor::Phase::rescue);
    std::string disk_before_clean;
    CHECK_OK(platform::read_file(rec_path, std::size_t(1) << 20, disk_before_clean));
    CHECK(disk_before_clean == corrupt_bytes);
    fs::remove_all(root);
}

void test_large_handover_round_trip() {
    std::printf("-- 2 MiB handover record round-trip and overflow preservation\n");
    const std::string root = fs::absolute("t_large_handover").string();
    fs::remove_all(root);

    test_signer().install_trusted_keys(root);
    FakeClock clock;
    supervisor::FileRecordStore store(root);
    FakeHeldHost held;
    FakePeer peer;
    supervisor::Options opts = Env::opts_default();

    std::string b0, b_shun;
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), make_pkg("ho_v0"), b0));
    supervisor::SupervisorRecord rec0;
    rec0.last_good = b0;
    CHECK_OK(store.save(rec0));
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), make_pkg("ho_shun"), b_shun));

    constexpr std::size_t kTwoMiB = std::size_t(2) << 20;
    supervisor::SupervisorRecord rec;
    rec.last_good = b0;
    rec.shun.push_back(supervisor::ShunEntry{b_shun, "prior handover regression check", 424242});
    rec.held_ids = {"held-claude", "held-pty", "held-ssh"};
    rec.handover.resize(kTwoMiB);
    for (std::size_t i = 0; i < kTwoMiB; ++i) {
        rec.handover[i] = static_cast<std::uint8_t>((i * 131 + 7) & 0xff);
    }

    CHECK_OK(store.save(rec));

    // Confirm raw serialized CoreRecord file preserves full 2 MiB payload cleanly.
    std::string raw_file;
    CHECK_OK(platform::read_file(root + "/record", std::size_t(8) << 20, raw_file));
    CHECK(raw_file.size() > kTwoMiB);

    supervisor::SupervisorRecord loaded;
    CHECK_OK(store.load(loaded));
    CHECK(loaded.last_good == b0);
    CHECK(loaded.shun.size() == 1 && loaded.shun[0].id == b_shun &&
          loaded.shun[0].reason == "prior handover regression check");
    CHECK(loaded.held_ids == rec.held_ids);
    CHECK(loaded.handover == rec.handover);

    supervisor::Supervisor sup(root, store, held, peer, clock, opts);
    CHECK_OK(sup.start());
    CHECK(sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    const supervisor::PairId lg = sup.snapshot().last_good_pair;
    CHECK(peer.live.count(lg) == 1 && peer.live[lg].handover == rec.handover);

    // kMaxHandoverBytes + 1 must fail before touching prior record on disk.
    supervisor::SupervisorRecord over_ho = rec;
    over_ho.handover.push_back(0x55);
    CHECK_REFUSED(store.save(over_ho), Code::too_long);

    // 2 MiB handover + >1 MiB metadata must also fail against pre-allocated slot limit.
    supervisor::FileRecordStore slot_store(root, {0, record::default_slot_bytes}, true);
    CHECK_OK(slot_store.init_survival());
    supervisor::SupervisorRecord over_meta = rec;
    const std::string big_held(16384, 'h');
    for (int i = 0; i < 90; ++i) over_meta.held_ids.push_back(big_held + "_" + std::to_string(i));
    CHECK_REFUSED(slot_store.save(over_meta), Code::too_long);

    // Prior valid 2 MiB record on disk remains untouched and loadable.
    supervisor::SupervisorRecord intact;
    CHECK_OK(store.load(intact));
    CHECK(intact.last_good == b0);
    CHECK(intact.handover == rec.handover);
    fs::remove_all(root);
}

}  // namespace

void test_headless_and_asleep_frame_fallback() {
    std::printf("-- headless / asleep-display switch & rollback fallback without VSync\n");
    // 1) Windowed display asleep (has_window = true, max_frame_wait_ms = 32): zero on_frame_tick() calls.
    {
        Env e("t_asleep_fallback");
        const supervisor::PairId lg = e.sup.snapshot().last_good_pair;
        const std::uint64_t lg_surf = e.sup.snapshot().presented_surface;

        std::string b_asleep;
        CHECK_OK(e.sup.place(make_pkg("asleep_v1"), b_asleep));
        CHECK_OK(e.sup.swap(b_asleep));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        e.peer.pass_check(cid, 910);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::ready_to_switch);

        e.clock.now += 10;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::ready_to_switch);
        CHECK(e.peer.presented_surface == lg_surf);

        e.clock.now += 22;  // 32 ms frame-wait fallback triggers switch in step() without on_frame_tick()!
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);
        CHECK(e.peer.presented_surface == 910 && e.peer.live[lg].idle && e.held.active == cid);

        // Candidate dies during probation; rollback advances cleanly via 32 ms fallback without on_frame_tick()!
        e.peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::rollback_pending);
        e.clock.now += 15;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::rollback_pending);
        e.clock.now += 17;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(e.sup.is_shunned(b_asleep));
        CHECK(e.peer.presented_surface == lg_surf && !e.peer.live[lg].idle && e.held.active == lg && e.held.drops == 0);
    }

    // 2) lg_pair exit during Phase::rollback_pending must not route to dead lg_pair; self_check_failed in ready_to_switch aborts.
    {
        Env e("t_rb_lg_exit");
        std::string b_sc;
        CHECK_OK(e.sup.place(make_pkg("rts_self_fail"), b_sc));
        CHECK_OK(e.sup.swap(b_sc));
        const supervisor::PairId cid_sc = e.sup.snapshot().candidate_pair;
        e.peer.pass_check(cid_sc, 915);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::ready_to_switch);
        e.peer.push(cid_sc, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_failed, {}, 0, "late failure");
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(e.sup.is_shunned(b_sc) && e.peer.presented_surface == 100);

        const supervisor::PairId old_lg = e.sup.snapshot().last_good_pair;
        std::string b_rb;
        CHECK_OK(e.sup.place(make_pkg("rb_lg_die"), b_rb));
        CHECK_OK(e.sup.swap(b_rb));
        const supervisor::PairId cid = e.sup.snapshot().candidate_pair;
        e.peer.pass_check(cid, 920);
        CHECK_OK(e.sup.step());
        e.clock.now += 32;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);

        e.peer.push(cid, supervisor::AppRole::window, supervisor::AppEvent::Kind::exited);
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::rollback_pending);

        // Old idle lg exits BEFORE rollback completes!
        e.peer.push(old_lg, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
        e.clock.now += 32;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
        const supervisor::PairId new_lg = e.sup.snapshot().last_good_pair;
        CHECK(new_lg != 0 && new_lg != old_lg && e.peer.presented_pair != old_lg);

        e.peer.pass_check(new_lg, 925);
        CHECK_OK(e.sup.step());
        e.clock.now += 32;
        CHECK_OK(e.sup.step());
        CHECK(e.sup.snapshot().phase == supervisor::Phase::running && e.peer.presented_surface == 925);
    }

    // 3) Headless mode (has_window = false): switches and rolls back in step() with 0 ms wait and 0 on_frame_tick().
    {
        const std::string root = fs::absolute("t_headless_sup").string();
        fs::remove_all(root);
        test_signer().install_trusted_keys(root);
        FakeClock clock;
        supervisor::FileRecordStore store(root);
        FakeHeldHost held;
        FakePeer peer;
        supervisor::Options opts = Env::opts_default();
        opts.headless = true;

        std::string b0, b1;
        CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), make_pkg("hl_v0"), b0));
        supervisor::SupervisorRecord rec;
        rec.last_good = b0;
        CHECK_OK(store.save(rec));

        supervisor::Supervisor sup(root, store, held, peer, clock, opts);
        CHECK_OK(sup.start());
        const supervisor::PairId lg = sup.snapshot().last_good_pair;
        peer.pass_check(lg, 930);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::running);

        CHECK_OK(sup.place(make_pkg("hl_v1"), b1));
        CHECK_OK(sup.swap(b1));
        const supervisor::PairId cid = sup.snapshot().candidate_pair;
        peer.pass_check(cid, 931);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::probation);
        CHECK(peer.presented_surface == 931);

        peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::running);
        CHECK(sup.is_shunned(b1) && peer.presented_surface == 930);
        fs::remove_all(root);
    }
}

void test_candidate_handover_isolated_until_promotion() {
    std::printf("-- unpromoted candidate handover stays staged and never poisons last_good\n");
    Env e("t_handover_iso");
    const std::vector<std::uint8_t> lg_ho = {'l', 'g', '-', 'c', 'l', 'e', 'a', 'n'};
    const std::vector<std::uint8_t> poison_ho = {'p', 'o', 'i', 's', 'o', 'n', 99};
    const std::vector<std::uint8_t> v2_ho = {'v', '2', '-', 'g', 'o', 'o', 'd'};
    e.peer.next_handover = lg_ho;
    const std::vector<std::uint8_t> lg_window_ho = {'d', 'r', 'a', 'f', 't'};
    e.peer.next_window_handover = lg_window_ho;

    std::string b_bad;
    CHECK_OK(e.sup.place(make_pkg("bad_ho"), b_bad));
    CHECK_OK(e.sup.swap(b_bad));
    const supervisor::PairId cid_bad = e.sup.snapshot().candidate_pair;
    const supervisor::PairId old_lg = e.sup.snapshot().last_good_pair;
    CHECK(e.peer.live[cid_bad].handover == lg_ho);

    // Push handover bytes from unpromoted candidate during checking and probation.
    supervisor::AppEvent ho_ev1;
    ho_ev1.pair = cid_bad;
    ho_ev1.role = supervisor::AppRole::server;
    ho_ev1.kind = supervisor::AppEvent::Kind::handover;
    ho_ev1.bytes = poison_ho;
    e.peer.inbox.push_back(ho_ev1);
    e.peer.pass_check(cid_bad, 950);
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);

    supervisor::AppEvent ho_ev2 = ho_ev1;
    ho_ev2.bytes = {'p', 'o', 'i', 's', 'o', 'n', 100};
    e.peer.inbox.push_back(ho_ev2);
    CHECK_OK(e.sup.step());

    // last_good handover in memory and on disk must remain unpoisoned!
    CHECK(e.sup.record().handover == lg_ho);
    supervisor::SupervisorRecord mid_disk;
    CHECK_OK(e.store.load(mid_disk));
    CHECK(mid_disk.handover == lg_ho);

    // Idle last_good dies and candidate dies -> restarted last_good receives clean lg_ho!
    e.peer.push(old_lg, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
    e.peer.push(cid_bad, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    CHECK(e.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    const supervisor::PairId restarted_lg = e.sup.snapshot().last_good_pair;
    CHECK(e.peer.live[restarted_lg].handover == lg_ho);
    CHECK(e.peer.live[restarted_lg].window_handover == lg_window_ho);

    e.peer.pass_check(restarted_lg, 951);
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running);

    // Now promote a healthy candidate carrying v2_ho -> promoted handover persists ONLY on promotion!
    std::string b_good;
    CHECK_OK(e.sup.place(make_pkg("good_ho"), b_good));
    CHECK_OK(e.sup.swap(b_good));
    const supervisor::PairId cid_good = e.sup.snapshot().candidate_pair;
    e.peer.pass_check(cid_good, 960);
    CHECK_OK(e.sup.step());
    e.sup.on_frame_tick();
    CHECK(e.sup.snapshot().phase == supervisor::Phase::probation);

    supervisor::AppEvent good_ev;
    good_ev.pair = cid_good;
    good_ev.role = supervisor::AppRole::server;
    good_ev.kind = supervisor::AppEvent::Kind::handover;
    good_ev.bytes = v2_ho;
    e.peer.inbox.push_back(good_ev);
    CHECK_OK(e.sup.step());
    CHECK(e.sup.record().handover == lg_ho);

    for (int t = 0; t < 120000; t += 2000) {
        e.clock.now += 2000;
        e.peer.send_heartbeats(cid_good);
        CHECK_OK(e.sup.step());
        e.sup.on_frame_tick();
    }
    CHECK(e.sup.snapshot().phase == supervisor::Phase::running);
    CHECK(e.sup.snapshot().last_good == b_good);
    CHECK(e.sup.record().handover == v2_ho);
    supervisor::SupervisorRecord done_disk;
    CHECK_OK(e.store.load(done_disk));
    CHECK(done_disk.handover == v2_ho);
}

void test_failed_held_activation_enters_rescue_when_restore_fails() {
    Env e("t_held_activation_restore_failure");
    const supervisor::PairId last_good = e.sup.snapshot().last_good_pair;
    std::string candidate_id;
    CHECK_OK(e.sup.place(make_pkg("held_activation_restore_failure"), candidate_id));
    CHECK_OK(e.sup.swap(candidate_id));
    const supervisor::PairId candidate = e.sup.snapshot().candidate_pair;
    e.peer.pass_check(candidate, 200);
    CHECK_OK(e.sup.step());
    CHECK(e.sup.snapshot().phase == supervisor::Phase::ready_to_switch);

    e.held.fail_activate = {candidate, last_good};
    const int switches_before = e.peer.switch_count;
    e.sup.on_frame_tick();

    const auto snapshot = e.sup.snapshot();
    CHECK(snapshot.phase == supervisor::Phase::rescue);
    CHECK(!snapshot.rescue_reason.empty());
    CHECK(snapshot.active_pair == 0);
    CHECK(e.held.active == 0);
    CHECK(e.held.lent.empty());
    CHECK(e.peer.live.empty());
    CHECK(e.peer.switch_count == switches_before + 1);
    CHECK(e.peer.presented_pair == 0);
    CHECK(e.peer.presented_surface == 0);
}

int main() {
    test_place_and_refusals();
    test_acceptance_failure_modes();
    test_failed_drain_blocks_swap();
    test_promotion_and_handover();
    test_two_updates_across_a_terminal_drain();
    test_power_loss_and_rescue();
    test_persistent_store_fault_steps_back_then_rescues();
    test_refused_open_never_shuns();
    test_a_long_stop_is_no_silence_of_the_other_pair();
    test_a_long_stop_takes_nothing_from_the_next_start();
    test_slow_open_is_waited_for();
    test_unreadable_record_not_clobbered();
    test_large_handover_round_trip();
    test_headless_and_asleep_frame_fallback();
    test_candidate_handover_isolated_until_promotion();
    test_failed_held_activation_enters_rescue_when_restore_fails();

    // Checked-Status bug fixes:
    // 1) rollback_to returns save failure and preserves rescue state;
    // 2) held_.activate failure at ready_to_switch refuses swap BEFORE switching presentation;
    // 3) fail_checking_candidate save failure enters Rescue instead of leaving stale probation on disk.
    {
        struct FaultyStore : public supervisor::RecordStore {
            supervisor::FileRecordStore inner;
            bool fail_next_save = false;
            explicit FaultyStore(const std::string& root) : inner(root) {}
            platform::Status load(supervisor::SupervisorRecord& out) override { return inner.load(out); }
            platform::Status save(const supervisor::SupervisorRecord& rec) override {
                if (fail_next_save) { fail_next_save = false; return platform::Status{Code::os, 0, "injected save failure"}; }
                return inner.save(rec);
            }
            bool build_placed(const std::string& r, const std::string& b) const override { return inner.build_placed(r, b); }
            platform::Status read_build_manifest(const std::string& r, const std::string& b, supervisor::SchemaVersion& o) const override { return inner.read_build_manifest(r, b, o); }
            platform::Status read_build_manifest_info(const std::string& r, const std::string& b, supervisor::ManifestInfo& o) const override { return inner.read_build_manifest_info(r, b, o); }
            platform::Status verify_build_placed(const std::string& r, const std::string& b, supervisor::PackageVerifier& v) const override { return inner.verify_build_placed(r, b, v); }
        };

        const std::string root = fs::absolute("t_nodiscard_fixes").string();
        fs::remove_all(root);
        test_signer().install_trusted_keys(root);
        FakeClock clk;
        FaultyStore fstore(root);
        FakeHeldHost fheld;
        FakePeer fpeer;
        supervisor::Options opts;
        supervisor::Supervisor s_init(root, fstore, fheld, fpeer, clk, opts);
        std::string b_base, b_bad;
        CHECK_OK(s_init.place(make_pkg("nd_base"), b_base));
        supervisor::SupervisorRecord init_rec;
        init_rec.last_good = b_base;
        CHECK_OK(fstore.save(init_rec));
        CHECK_OK(s_init.place(make_pkg("nd_bad"), b_bad));

        supervisor::Supervisor sup(root, fstore, fheld, fpeer, clk, opts);
        CHECK_OK(sup.start());
        const supervisor::PairId lgp = sup.snapshot().last_good_pair;
        fpeer.pass_check(lgp, 100);
        CHECK_OK(sup.step());
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::running);

        // A failed activation can change the owner before returning. Keep last_good presented and restore its ownership.
        CHECK_OK(sup.swap(b_bad));
        const supervisor::PairId cpair = sup.snapshot().candidate_pair;
        fpeer.pass_check(cpair, 200);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::ready_to_switch);
        const int switches_before = fpeer.switch_count;
        fheld.fail_activate.insert(cpair);
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::running);
        CHECK(fpeer.switch_count == switches_before);
        CHECK(fpeer.presented_surface == 100);
        CHECK(fheld.active == lgp);
        CHECK(fheld.lent == std::set<supervisor::PairId>{lgp});
        CHECK(fpeer.pair_alive(lgp));
        CHECK(!fpeer.pair_alive(cpair));
        CHECK(sup.is_shunned(b_bad));

        // rollback_to save failure must fail transactionally without clearing rescue_reason.
        CHECK_OK(sup.enter_rescue("rescue before rollback save fail"));
        CHECK(sup.snapshot().phase == supervisor::Phase::rescue);
        fstore.fail_next_save = true;
        CHECK_REFUSED(sup.rollback_to(b_base), Code::os);
        CHECK(sup.snapshot().phase == supervisor::Phase::rescue);
        CHECK(!sup.snapshot().rescue_reason.empty());
    }

    // A stale supervisor save keeps current managed rows and the requested placeholders.
    {
        const std::string root = fs::absolute("sup_stale_held_save").string();
        fs::remove_all(root);
        supervisor::FileRecordStore store(root);
        supervisor::RecordHeldTable table(root);

        supervisor::SupervisorRecord initial;
        initial.held_ids = {"held-pty", "10"};
        CHECK_OK(store.save(initial));

        held::HeldRecord managed;
        managed.id = 2;
        managed.pid = 424242;
        managed.core_epoch = 4;
        managed.token = "old-token";
        CHECK_OK(table.upsert(managed));
        managed.id = 3;
        CHECK_OK(table.upsert(managed));

        supervisor::SupervisorRecord stale;
        CHECK_OK(store.load(stale));
        CHECK_OK(table.remove(2));
        managed.pid = 12345;
        managed.token = "new-token";
        CHECK_OK(table.upsert(managed));

        // This row carries only packed state and did not exist in the stale snapshot.
        held::HeldRecord added;
        added.id = 4;
        added.state = held::State::lost;
        CHECK_OK(table.upsert(added));

        for (const std::uint64_t seq : {2, 3}) {
            stale.next_frame_seq = seq;
            CHECK_OK(store.save(stale));
            supervisor::SupervisorRecord saved;
            CHECK_OK(store.load(saved));
            CHECK(saved.next_frame_seq == seq);
            CHECK(saved.held_ids == std::vector<std::string>({"held-pty", "10", "3", "4"}));
            CHECK(saved.held_processes.size() == 4);
            if (saved.held_processes.size() == 4) {
                CHECK(saved.held_processes[0].start_token == 0 && saved.held_processes[1].start_token == 0);
                CHECK(saved.held_processes[2].pid == 12345 && saved.held_processes[2].tag == "new-token");
                CHECK(saved.held_processes[3].start_token == static_cast<std::uint64_t>(held::State::lost));
            }
        }

        FakeClock clock;
        FakeHeldHost held_host;
        FakePeer peer;
        supervisor::Supervisor sup(root, store, held_host, peer, clock);
        CHECK_OK(sup.start());
        CHECK_OK(table.remove(3));
        CHECK_OK(sup.shun("aaaaaaaaaaaaaaaa", "first save after retirement"));
        CHECK_OK(sup.shun("bbbbbbbbbbbbbbbb", "second save after retirement"));
        supervisor::SupervisorRecord saved;
        CHECK_OK(store.load(saved));
        CHECK(saved.held_ids == std::vector<std::string>({"held-pty", "10", "4"}));
    }

    // Slice 1 Aurora hardening regressions (Instruments 3a, 4, 5, 6):
    {
        const std::string sroot = fs::absolute("sup_slice1_hardening").string();
        fs::remove_all(sroot);
        test_signer().install_trusted_keys(sroot);

        // Base RecordStore trait defaults MUST fail closed (Instrument 5).
        struct BareRecordStore : supervisor::RecordStore {
            platform::Status load(supervisor::SupervisorRecord&) override { return platform::Status{}; }
            platform::Status save(const supervisor::SupervisorRecord&) override { return platform::Status{}; }
        } bare_store;
        supervisor::SchemaVersion sv_out;
        supervisor::ManifestInfo mi_out;
        CHECK(!bare_store.build_placed(sroot, "any"));
        CHECK(!bare_store.read_build_manifest(sroot, "any", sv_out).ok());
        CHECK(!bare_store.read_build_manifest_info(sroot, "any", mi_out).ok());
        CHECK(!bare_store.verify_build_placed(sroot, "any", supervisor::default_verifier()).ok());

        // Instrument 3a: RecordHeldTable + FileRecordStore::save preserves pid, generation, adopt_token (tag).
        supervisor::FileRecordStore fstore(sroot);
        supervisor::RecordHeldTable htable(sroot);
        CHECK_OK(htable.save_meta(7, 4));
        held::HeldRecord hrec;
        hrec.id = 2;
        hrec.core_epoch = 4;
        hrec.token = "adopt_tok_99887766554433221100aabbccdd";
        hrec.pid = 424242;
        hrec.kind = "pty-driver";
        hrec.argv = {"/bin/sh", "-i"};
        hrec.state = held::State::running;
        CHECK_OK(htable.upsert(hrec));

        FakeClock clk;
        FakeHeldHost fheld;
        FakePeer fpeer;
        supervisor::Options bad_opts;
        bad_opts.max_frame_wait_ms = 0;
        {
            supervisor::Supervisor bad_sup(sroot, fstore, fheld, fpeer, clk, bad_opts);
            // Instrument 5: max_frame_wait_ms == 0 MUST be rejected in validate_options().
            CHECK_REFUSED(bad_sup.start(), Code::invalid);
        }

        {
            supervisor::SupervisorRecord srec;
            CHECK_OK(fstore.load(srec));
            CHECK(srec.held_processes.size() == 1);
            CHECK(srec.held_processes[0].pid == 424242);
            CHECK(srec.held_processes[0].generation == 4);
            CHECK(srec.held_processes[0].tag == "adopt_tok_99887766554433221100aabbccdd");

            std::string b_v1;
            CHECK_OK(supervisor::place_package(sroot, fstore, supervisor::default_verifier(), make_pkg("s1_v1"), b_v1));
            srec.last_good = b_v1;
            CHECK_OK(fstore.save(srec));

            // Re-load layer 3 CoreRecord directly to verify FileRecordStore::save preserved real pid/gen/tag!
            record::CoreRecord raw_rec;
            CHECK_OK(record::load(sroot, raw_rec));
            CHECK(raw_rec.held_processes.size() == 1);
            CHECK(raw_rec.held_processes[0].pid == 424242);
            CHECK(raw_rec.held_processes[0].generation == 4);
            CHECK(raw_rec.held_processes[0].tag == "adopt_tok_99887766554433221100aabbccdd");
            CHECK(raw_rec.held_processes[0].kind == "pty-driver");

            held::HeldSnapshot hsnap;
            CHECK_OK(htable.load(hsnap));
            CHECK(hsnap.next_id == 7 && hsnap.last_core_epoch == 4);
            CHECK(hsnap.records.size() == 1 && hsnap.records[0].pid == 424242 && hsnap.records[0].token == hrec.token);
        }

        // Instrument 4: ManagerHeldHost over real held::Manager stages candidate without Code::busy and hands off at activate().
        held::Manager hmgr;
        CHECK_OK(hmgr.open(&htable));
        supervisor::ManagerHeldHost mhost(hmgr);
        supervisor::Options opts;
        opts.max_frame_wait_ms = 25;
        supervisor::Supervisor sup(sroot, fstore, mhost, fpeer, clk, opts);
        CHECK_OK(sup.start());
        const supervisor::PairId lg1 = sup.snapshot().last_good_pair;
        // Instrument 5: start() re-entry revokes/stops previous pairs cleanly instead of leaking them!
        CHECK_OK(sup.start());
        const supervisor::PairId lg2 = sup.snapshot().last_good_pair;
        CHECK(lg2 != lg1 && fpeer.live.count(lg1) == 0);
        fpeer.pass_check(lg2, 101);
        CHECK_OK(sup.step());
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::running);
        CHECK(mhost.active_pair() == lg2 && hmgr.app_connected());
        const held::Epoch ep_lg = hmgr.app_epoch();

        // Beside-swap: lend_to(cand) stages cand without rotating epoch or revoking lg2!
        std::string b_v2, b_v3, b_shun;
        CHECK_OK(sup.place(make_pkg("s1_v2"), b_v2));
        CHECK_OK(sup.swap(b_v2));
        const supervisor::PairId cp2 = sup.snapshot().candidate_pair;
        CHECK(sup.snapshot().phase == supervisor::Phase::checking);
        CHECK(mhost.is_staged(cp2) && mhost.active_pair() == lg2 && hmgr.app_epoch() == ep_lg);
        fpeer.pass_check(cp2, 202);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::ready_to_switch);
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::probation);
        CHECK(mhost.active_pair() == cp2 && hmgr.app_epoch() == ep_lg + 1);

        // Instrument 5: Warm-idle last_good dies silently (!pair_alive(lg2)) before probation rollback ->
        // MUST NOT resurrect dead lg2 into running; must cold-restart last_good cleanly!
        fpeer.live[lg2].alive = false;
        fpeer.push(cp2, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
        CHECK_OK(sup.step());
        if (sup.snapshot().phase == supervisor::Phase::rollback_pending) sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::restarting_last_good);
        const supervisor::PairId lg3 = sup.snapshot().last_good_pair;
        CHECK(lg3 != lg2 && fpeer.live.count(lg3) == 1);
        fpeer.pass_check(lg3, 303);
        CHECK_OK(sup.step());
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::running);
        CHECK(mhost.active_pair() == lg3);

        // Instrument 6: Concurrent CLI `core shun` under record.lock MUST NOT be overwritten by live Supervisor!
        CHECK_OK(supervisor::place_package(sroot, fstore, supervisor::default_verifier(), make_pkg("s1_shun"), b_shun));
        CHECK_OK(supervisor::place_package(sroot, fstore, supervisor::default_verifier(), make_pkg("s1_v3"), b_v3));
        CHECK(supervisor::recovery_verb({"shun", sroot, b_shun, "operator-concurrent-shun"}, stderr, stderr) == 0);
        CHECK_REFUSED(sup.swap(b_shun), Code::invalid);
        CHECK(sup.is_shunned(b_shun));
        CHECK_OK(sup.swap(b_v3));
        supervisor::SupervisorRecord verify_shun_rec;
        CHECK_OK(fstore.load(verify_shun_rec));
        bool found_cli_shun = false;
        for (const auto& se : verify_shun_rec.shun) if (se.id == b_shun) found_cli_shun = true;
        CHECK(found_cli_shun);

        // Instrument 5: Handover preserved on failed save + 1000ms promotion ENOSPC retry backoff.
        struct CountingFaultyStore : public supervisor::RecordStore {
            supervisor::FileRecordStore inner;
            bool fail_next_save = false;
            int save_attempts = 0;
            explicit CountingFaultyStore(const std::string& r) : inner(r) {}
            platform::Status load(supervisor::SupervisorRecord& out) override { return inner.load(out); }
            platform::Status save(const supervisor::SupervisorRecord& rec) override {
                ++save_attempts;
                if (fail_next_save) { fail_next_save = false; return platform::Status{Code::os, 28, "ENOSPC"}; }
                return inner.save(rec);
            }
            bool build_placed(const std::string& r, const std::string& b) const override { return inner.build_placed(r, b); }
            platform::Status read_build_manifest(const std::string& r, const std::string& b, supervisor::SchemaVersion& o) const override { return inner.read_build_manifest(r, b, o); }
            platform::Status read_build_manifest_info(const std::string& r, const std::string& b, supervisor::ManifestInfo& o) const override { return inner.read_build_manifest_info(r, b, o); }
            platform::Status verify_build_placed(const std::string& r, const std::string& b, supervisor::PackageVerifier& v) const override { return inner.verify_build_placed(r, b, v); }
        };
        // Terminal L6 drains need a fresh last-good pair even if probation
        // cannot be recorded, launched or lent the held processes.
        enum class Failure { save, spawn, lend, probation, window };
        for (Failure failure : {Failure::save, Failure::spawn, Failure::lend, Failure::probation, Failure::window}) {
            const std::string dir = fs::absolute("sup_terminal_drain").string();
            fs::remove_all(dir);
            test_signer().install_trusted_keys(dir);
            CountingFaultyStore store(dir);
            FakePeer peer;
            FakeHeldHost held;
            FakeClock clock;
            supervisor::Supervisor terminal_sup(dir, store, held, peer, clock);
            std::string base, candidate;
            CHECK_OK(terminal_sup.place(make_pkg("terminal_base"), base));
            // Placement collects unreferenced builds. Pin the incumbent in the
            // boot record before placing a second build, or startup enters rescue.
            supervisor::SupervisorRecord rec;
            rec.last_good = base;
            rec.handover = {'o'};
            CHECK_OK(store.save(rec));
            CHECK_OK(terminal_sup.start());
            const char* const fault = failure == Failure::save ? "save" : failure == Failure::spawn ? "spawn" :
                                      failure == Failure::lend ? "lend" : failure == Failure::probation ? "probation" : "window";
            auto diagnostic = [&](const supervisor::StatusSnapshot& snapshot) {
                return std::string("terminal drain fault=") + fault + " phase=" +
                       std::to_string(static_cast<int>(snapshot.phase)) + " last_good_pair=" +
                       std::to_string(snapshot.last_good_pair) + " candidate_pair=" +
                       std::to_string(snapshot.candidate_pair) + " live=" + std::to_string(peer.live.size()) +
                       " rescue=" + snapshot.rescue_reason;
            };
            const auto startup = terminal_sup.snapshot();
            const auto old = startup.last_good_pair;
            const bool booting = startup.phase == supervisor::Phase::restarting_last_good && old != 0 &&
                                 peer.pair_alive(old);
            check::report(booting, "incumbent started", __FILE__, __LINE__, diagnostic(startup));
            if (!booting) continue;
            peer.pass_check(old, 10);
            CHECK_OK(terminal_sup.step());
            terminal_sup.on_frame_tick();
            const auto running = terminal_sup.snapshot();
            const bool ready = running.phase == supervisor::Phase::running && running.active_pair == old;
            check::report(ready, "incumbent running before fault injection", __FILE__, __LINE__, diagnostic(running));
            if (!ready) continue;
            CHECK_OK(terminal_sup.place(make_pkg("terminal_candidate"), candidate));
            peer.terminal = true;
            peer.next_handover = {'s'};
            if (failure == Failure::window) peer.drain_result = {Code::os, 0, "window drain failed"};
            else peer.next_window_handover = {'w'};
            store.fail_next_save = failure == Failure::save;
            peer.fail_next_start = failure == Failure::spawn;
            held.fail_next_lend = failure == Failure::lend;
            if (failure == Failure::probation) {
                CHECK_OK(terminal_sup.swap(candidate));
                const auto cid = terminal_sup.snapshot().candidate_pair;
                peer.pass_check(cid, 20);
                CHECK_OK(terminal_sup.step());
                terminal_sup.on_frame_tick();
                CHECK(terminal_sup.snapshot().phase == supervisor::Phase::probation);
                peer.push(cid, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
                CHECK_OK(terminal_sup.step());
                terminal_sup.on_frame_tick();
            } else {
                CHECK_REFUSED(terminal_sup.swap(candidate), Code::os);
            }
            const auto state = terminal_sup.snapshot();
            const auto restarted = state.last_good_pair;
            const auto incumbent = peer.live.find(restarted);
            const bool recovered = state.phase == supervisor::Phase::restarting_last_good &&
                                   state.candidate_pair == 0 && state.lg_crashes_in_window == 0 &&
                                   restarted != 0 && restarted != old && peer.live.size() == 1 &&
                                   incumbent != peer.live.end();
            check::report(recovered, "fresh last-good pair after terminal drain failure", __FILE__, __LINE__,
                          diagnostic(state) + " old=" + std::to_string(old) +
                          " crashes=" + std::to_string(state.lg_crashes_in_window));
            if (!recovered) continue;
            CHECK(incumbent->second.build_id == base);
            CHECK(incumbent->second.handover == peer.next_handover);
            CHECK(incumbent->second.window_handover == peer.next_window_handover);
            CHECK_OK(store.load(rec));
            CHECK(rec.last_good == base && rec.probation.empty());
            if (failure == Failure::save || failure == Failure::window) {
                CHECK(!terminal_sup.is_shunned(candidate) && rec.handover == std::vector<std::uint8_t>{'o'});
            }
            peer.pass_check(restarted, 30);
            CHECK_OK(terminal_sup.step());
            terminal_sup.on_frame_tick();
            CHECK(terminal_sup.snapshot().phase == supervisor::Phase::running && held.active == restarted);
        }
        for (const bool candidate_crashes : {false, true}) {
            const std::string froot = fs::absolute("sup_slice1_faulty").string();
            fs::remove_all(froot);
            test_signer().install_trusted_keys(froot);
            CountingFaultyStore flt(froot);
            FakeHeldHost fh2;
            FakePeer fp2;
            FakeClock fc2;
            std::string fb1, fb2;
            CHECK_OK(supervisor::place_package(froot, flt, supervisor::default_verifier(), make_pkg("flt1"), fb1));
            supervisor::SupervisorRecord frec;
            frec.last_good = fb1;
            frec.handover = {'k', 'e', 'e', 'p'};
            CHECK_OK(flt.save(frec));

            supervisor::Supervisor fsup(froot, flt, fh2, fp2, fc2);
            CHECK_OK(fsup.start());
            const supervisor::PairId flg = fsup.snapshot().last_good_pair;
            fp2.pass_check(flg, 10);
            CHECK_OK(fsup.step());
            fsup.on_frame_tick();
            CHECK(fsup.record().handover == std::vector<std::uint8_t>({'k', 'e', 'e', 'p'}));

            CHECK_OK(fsup.place(make_pkg("flt2"), fb2));
            fp2.next_handover = {'n', 'e', 'w'};
            flt.fail_next_save = true;
            CHECK_REFUSED(fsup.swap(fb2), Code::os);
            CHECK(fsup.record().handover == std::vector<std::uint8_t>({'k', 'e', 'e', 'p'}));
            CHECK_OK(fsup.swap(fb2));
            const auto last_good_handover = fsup.record().handover;
            const supervisor::PairId fcp = fsup.snapshot().candidate_pair;
            fp2.pass_check(fcp, 20);
            CHECK_OK(fsup.step());
            fsup.on_frame_tick();
            CHECK(fsup.snapshot().phase == supervisor::Phase::probation);

            fc2.now += supervisor::kProbationMs + 10;
            fp2.send_heartbeats(fcp);
            flt.fail_next_save = true;
            const int saves_before = flt.save_attempts;
            CHECK_REFUSED(fsup.step(), Code::os);
            CHECK(fsup.snapshot().phase == supervisor::Phase::probation);
            CHECK(flt.save_attempts == saves_before + 1);
            CHECK(fh2.active == fcp && fp2.presented_pair == fcp && fp2.live.at(flg).idle);
            CHECK_OK(flt.load(frec));
            CHECK(frec.last_good == fb1 && frec.probation == fb2 && frec.handover == last_good_handover);

            if (candidate_crashes) {
                fp2.push(fcp, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
                CHECK_OK(fsup.step());
                CHECK(fsup.snapshot().phase == supervisor::Phase::rollback_pending);
                CHECK(fh2.active == 0 && fp2.live.count(fcp) == 0 && fp2.live.at(flg).idle);

                fp2.push(flg, supervisor::AppRole::server, supervisor::AppEvent::Kind::handover);
                fp2.inbox.back().bytes = {'i', 'd', 'l', 'e'};
                CHECK_OK(fsup.step());
                CHECK(fsup.record().handover == last_good_handover);
                CHECK(flt.save_attempts == saves_before + 1);

                fsup.on_frame_tick();
                CHECK(fsup.snapshot().phase == supervisor::Phase::running);
                CHECK(fsup.snapshot().last_good_pair == flg && fh2.active == flg);
                CHECK(fp2.presented_pair == flg && !fp2.live.at(flg).idle);
                CHECK_OK(flt.load(frec));
                CHECK(frec.last_good == fb1 && frec.probation.empty() && frec.handover == last_good_handover);
                CHECK(fsup.is_shunned(fb2));
                continue;
            }
            fc2.now += 100;
            fp2.send_heartbeats(fcp);
            CHECK_OK(fsup.step());
            CHECK(flt.save_attempts == saves_before + 1);
            fc2.now += 1000;
            fp2.send_heartbeats(fcp);
            CHECK_OK(fsup.step());
            CHECK(fsup.snapshot().phase == supervisor::Phase::running);
            CHECK(fsup.snapshot().last_good == fb2);
            CHECK(fh2.active == fcp && fp2.live.count(flg) == 0);
        }
    }
    return check::finish("core_supervisor_test");
}
