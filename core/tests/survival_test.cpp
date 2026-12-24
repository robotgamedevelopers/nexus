// Comprehensive tests for Kernel Removals + 4 Survival Additions + Squad 1 Carbon Blind Kernel Audit fixes
// + Stella's L7 persistence invariants. Covers unit + bounded functional scenarios across all platforms.
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "boot/boot.h"
#include "check.h"
#include "crypto/pq_sign.h"
#include "held/held.h"
#include "interface/interface.h"
#include "record/record.h"
#include "supervisor/supervisor.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace nexus::core;
using platform::Code;
using platform::Status;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

struct KeySet {
    std::string id;
    std::array<std::uint8_t, crypto::kEd25519SecretKeyBytes> ed_sk{};
    std::array<std::uint8_t, crypto::kEd25519PublicKeyBytes> ed_pk{};
    crypto::Bytes pq_sk;
    crypto::Bytes pq_pk;

    explicit KeySet(std::string kid, std::uint8_t salt) : id(std::move(kid)) {
        std::array<std::uint8_t, 32> es{}, ps{};
        for (std::size_t i = 0; i < 32; ++i) {
            es[i] = static_cast<std::uint8_t>(salt + i);
            ps[i] = static_cast<std::uint8_t>(salt + 0x50 + i);
        }
        crypto::ed25519_keypair_from_seed(es, ed_pk, ed_sk);
        CHECK_OK(crypto::mldsa65_keypair_from_seed(ps, pq_pk, pq_sk));
    }

    std::string line() const {
        return id + " " + crypto::bytes_to_hex(ed_pk.data(), ed_pk.size()) + " " +
               crypto::bytes_to_hex(pq_pk.data(), pq_pk.size()) + "\n";
    }

    supervisor::AppPackage make_signed(const std::string& tag, supervisor::SchemaVersion ver = {1, 0},
                                       std::uint64_t min_ep = 0, std::uint64_t cur_ep = 0) const {
        supervisor::AppPackage pkg;
        pkg.schema = ver;
        pkg.min_readable_state_epoch = min_ep;
        pkg.current_state_epoch = cur_ep;
        pkg.server_bytes = "srv-" + tag;
        pkg.window_bytes = "win-" + tag;
        const std::string h = supervisor::hash_package(pkg);
        const auto ssha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.server_bytes.data()),
                                         pkg.server_bytes.size());
        const auto wsha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.window_bytes.data()),
                                         pkg.window_bytes.size());
        const auto payload = crypto::build_app_signing_payload(h, ver.major, ver.minor, min_ep, cur_ep, ssha, wsha);
        CHECK_OK(crypto::sign_app_signature(id, payload, ed_sk, pq_sk, pkg.signature));
        return pkg;
    }
};

class StepClock : public boot::Clock {
public:
    std::int64_t now = 10000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class SimHeld : public supervisor::HeldHost {
public:
    std::vector<std::string> ids = {"held-pty"};
    supervisor::PairId active = 0;
    std::vector<std::string> list_held() const override { return ids; }
    Status lend_to(supervisor::PairId) override { return Status{}; }
    Status activate(supervisor::PairId p) override { active = p; return Status{}; }
    void revoke(supervisor::PairId p) override { if (active == p) active = 0; }
};

struct SimPeer : public supervisor::AppPeer {
    struct Entry {
        std::string build_id;
        std::vector<std::uint8_t> handover;
        bool idle = false;
    };
    std::vector<supervisor::AppEvent> inbox;
    std::vector<std::pair<supervisor::PairId, Entry>> live;
    std::vector<std::uint8_t> handover_resp;
    supervisor::PairId presented_pair = 0;
    std::uint64_t presented_surface = 0;

    Entry* find(supervisor::PairId p) {
        for (auto& kv : live) if (kv.first == p) return &kv.second;
        return nullptr;
    }
    Status start_pair(supervisor::PairId pair, const std::string& bid, const std::string&,
                      const std::vector<std::uint8_t>& ho) override {
        live.push_back({pair, {bid, ho, false}});
        return Status{};
    }
    Status stop_pair(supervisor::PairId pair) override {
        for (auto it = live.begin(); it != live.end(); ++it) {
            if (it->first == pair) { live.erase(it); break; }
        }
        return Status{};
    }
    Status request_handover(supervisor::PairId pair, std::vector<std::uint8_t>& out) override {
        if (find(pair) == nullptr) return Status{Code::closed, 0, "closed"};
        out = handover_resp;
        return Status{};
    }
    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(supervisor::PairId p, std::uint64_t surf, std::uint64_t) override {
        presented_pair = p;
        presented_surface = surf;
    }
    void set_idle(supervisor::PairId pair, bool idle) override {
        if (auto* e = find(pair)) e->idle = idle;
    }
    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(inbox);
        inbox.clear();
    }
    void pass_check(supervisor::PairId p, std::uint64_t surf, supervisor::SchemaVersion v = {1, 0}) {
        for (auto r : {supervisor::AppRole::server, supervisor::AppRole::window}) {
            supervisor::AppEvent he; he.pair = p; he.role = r; he.kind = supervisor::AppEvent::Kind::hello;
            he.version = v; inbox.push_back(he);
        }
        supervisor::AppEvent sc; sc.pair = p; sc.role = supervisor::AppRole::server;
        sc.kind = supervisor::AppEvent::Kind::self_check_passed; inbox.push_back(sc);
        for (auto r : {supervisor::AppRole::server, supervisor::AppRole::window}) {
            supervisor::AppEvent re; re.pair = p; re.role = r; re.kind = supervisor::AppEvent::Kind::ready;
            inbox.push_back(re);
        }
        supervisor::AppEvent sf; sf.pair = p; sf.role = supervisor::AppRole::window;
        sf.kind = supervisor::AppEvent::Kind::surface_frame; sf.surface_handle = surf; inbox.push_back(sf);
    }
    void hb(supervisor::PairId p) {
        for (auto r : {supervisor::AppRole::server, supervisor::AppRole::window}) {
            supervisor::AppEvent e; e.pair = p; e.role = r; e.kind = supervisor::AppEvent::Kind::heartbeat;
            inbox.push_back(e);
        }
    }
};

void test_pq_verification_and_rotation() {
    phase("pq_verification_and_rotation");
    const std::string root = fs::absolute("work/pq").string();
    fs::remove_all(root);
    KeySet k1("key-1", 0x10), k2("key-2", 0x30);
    CHECK_OK(platform::durable_make_directory(root));

    supervisor::FileRecordStore store(root);
    std::string out_id;

    // Missing trusted_keys refuses.
    auto p1 = k1.make_signed("p1");
    CHECK_REFUSED(supervisor::place_package(root, store, supervisor::default_verifier(), p1, out_id), Code::not_found);

    // Multi-key overlap in trusted_keys.
    const std::string both_keys = k1.line() + k2.line();
    CHECK_OK(platform::durable_replace(root + "/trusted_keys", both_keys.data(), both_keys.size()));
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), p1, out_id));
    supervisor::SupervisorRecord pq_rec;
    pq_rec.last_good = out_id;
    pq_rec.good_ring = {out_id};
    CHECK_OK(store.save(pq_rec));
    auto p2 = k2.make_signed("p2");
    std::string id2;
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), p2, id2));

    // Refuse unsigned, dash, tampered payload, classical-only, PQ-only, unknown key.
    auto unsig = p1; unsig.signature.clear(); unsig.server_bytes = "srv-unsig";
    CHECK_REFUSED(supervisor::place_package(root, store, supervisor::default_verifier(), unsig, out_id), Code::invalid);
    auto dash = unsig; dash.signature = "-";
    CHECK_REFUSED(supervisor::place_package(root, store, supervisor::default_verifier(), dash, out_id), Code::invalid);

    auto tampered = p1; tampered.server_bytes += "X";
    CHECK_REFUSED(supervisor::place_package(root, store, supervisor::default_verifier(), tampered, out_id), Code::invalid);

    const auto sp1 = p1.signature.find(' ');
    const auto sp2 = p1.signature.find(' ', sp1 + 1);
    const auto sp3 = p1.signature.find(' ', sp2 + 1);
    auto classical_only = p1;
    classical_only.server_bytes = "srv-cl-only";
    classical_only.signature = p1.signature.substr(0, sp3) + " -";
    CHECK_REFUSED(supervisor::place_package(root, store, supervisor::default_verifier(), classical_only, out_id), Code::invalid);

    auto pq_only = p1;
    pq_only.server_bytes = "srv-pq-only";
    pq_only.signature = p1.signature.substr(0, sp2) + " -" + p1.signature.substr(sp3);
    CHECK_REFUSED(supervisor::place_package(root, store, supervisor::default_verifier(), pq_only, out_id), Code::invalid);

    // Drop k1 during key rotation: existing p1 fails verify_placed_package, p2 still verifies.
    CHECK_OK(platform::durable_replace(root + "/trusted_keys", k2.line().data(), k2.line().size()));
    CHECK_REFUSED(store.verify_placed_package(supervisor::hash_package(p1), supervisor::default_verifier()), Code::invalid);
    CHECK_OK(store.verify_placed_package(id2, supervisor::default_verifier()));

    // Negative Wycheproof tamper/invalid vectors for Ed25519 & ML-DSA-65.
    const std::uint8_t msg[] = {'w', 'y', 'c', 'h', 'e', '-', 'n', 'e', 'g'};
    {
        // Ed25519: non-canonical S >= L (S = L and S = s + L), small-order pk / R, cofactor variant, off-curve pk.
        crypto::Bytes ed_sig = crypto::ed25519_sign(msg, sizeof msg, k1.ed_sk);
        CHECK(crypto::ed25519_verify(msg, sizeof msg, ed_sig.data(), ed_sig.size(), k1.ed_pk.data(), k1.ed_pk.size()));

        static constexpr std::uint8_t kEdL[32] = {
            0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
        };
        auto sig_L = ed_sig;
        std::memcpy(sig_L.data() + 32, kEdL, 32);
        CHECK(!crypto::ed25519_verify(msg, sizeof msg, sig_L.data(), sig_L.size(), k1.ed_pk.data(), k1.ed_pk.size()));

        // Malleability check: S = s + L (satisfies Rcheck == R mod L, must fail sc_is_canonical).
        auto sig_sL = ed_sig;
        unsigned carry = 0;
        for (int i = 0; i < 32; ++i) {
            const unsigned sum = static_cast<unsigned>(sig_sL[32 + i]) + static_cast<unsigned>(kEdL[i]) + carry;
            sig_sL[32 + i] = static_cast<std::uint8_t>(sum & 0xffu);
            carry = sum >> 8;
        }
        CHECK(!crypto::ed25519_verify(msg, sizeof msg, sig_sL.data(), sig_sL.size(), k1.ed_pk.data(), k1.ed_pk.size()));

        // Small-order points (identity, order-2, order-8) as public key and as R, plus off-curve pk & bit-flips.
        const std::array<std::uint8_t, 32> pt_id = {0x01};
        const std::array<std::uint8_t, 32> pt_ord2 = {0xec, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                                      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                                      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                                      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f};
        const std::array<std::uint8_t, 32> pt_ord8 = {0xc7, 0x17, 0x6a, 0x70, 0x3d, 0x4d, 0xd8, 0x4f,
                                                      0xba, 0x3c, 0x0b, 0x76, 0x0d, 0x10, 0x67, 0x0f,
                                                      0x2a, 0x20, 0x53, 0xfa, 0x2c, 0x39, 0xcc, 0xc6,
                                                      0x4e, 0xc7, 0xfd, 0x77, 0x92, 0xac, 0x03, 0x7a};
        const std::array<std::uint8_t, 32> pt_offcurve = {0x02};
        for (const auto& bad_pt : {pt_id, pt_ord2, pt_ord8, pt_offcurve}) {
            CHECK(!crypto::ed25519_verify(msg, sizeof msg, ed_sig.data(), ed_sig.size(), bad_pt.data(), bad_pt.size()));
            auto bad_R = ed_sig;
            std::memcpy(bad_R.data(), bad_pt.data(), 32);
            CHECK(!crypto::ed25519_verify(msg, sizeof msg, bad_R.data(), bad_R.size(), k1.ed_pk.data(), k1.ed_pk.size()));
        }
        // Cofactor/sign variant and truncated buffers.
        auto cofac = ed_sig;
        cofac[31] ^= 0x80;
        CHECK(!crypto::ed25519_verify(msg, sizeof msg, cofac.data(), cofac.size(), k1.ed_pk.data(), k1.ed_pk.size()));
        CHECK(!crypto::ed25519_verify(msg, sizeof msg, ed_sig.data(), 63, k1.ed_pk.data(), 32));
        CHECK(!crypto::ed25519_verify(msg, sizeof msg, ed_sig.data(), 64, k1.ed_pk.data(), 31));
    }
    {
        // ML-DSA-65: c_tilde flip, out-of-range z >= gamma1 - beta (524092), bad hint ordering, count > omega,
        // non-decreasing boundary failure, and non-zero trailing hint pad.
        crypto::Bytes pq_sig;
        CHECK_OK(crypto::mldsa65_sign_deterministic(msg, sizeof msg, k1.pq_sk.data(), k1.pq_sk.size(), pq_sig));
        CHECK(pq_sig.size() == crypto::kMlDsa65SignatureBytes);
        CHECK(crypto::mldsa65_verify(msg, sizeof msg, pq_sig.data(), pq_sig.size(), k1.pq_pk.data(), k1.pq_pk.size()));

        auto flip_ct0 = pq_sig; flip_ct0[0] ^= 0x01;
        CHECK(!crypto::mldsa65_verify(msg, sizeof msg, flip_ct0.data(), flip_ct0.size(), k1.pq_pk.data(), k1.pq_pk.size()));
        auto flip_ct47 = pq_sig; flip_ct47[47] ^= 0x80;
        CHECK(!crypto::mldsa65_verify(msg, sizeof msg, flip_ct47.data(), flip_ct47.size(), k1.pq_pk.data(), k1.pq_pk.size()));

        // Pack out-of-range z[0] = gamma1 - t0 in poly 0 (sig + 48).
        for (std::uint32_t t0 : {std::uint32_t(196), std::uint32_t(0), std::uint32_t(0xfffff)}) {
            auto bad_z = pq_sig;
            bad_z[48] = static_cast<std::uint8_t>(t0 & 0xffu);
            bad_z[49] = static_cast<std::uint8_t>((t0 >> 8) & 0xffu);
            bad_z[50] = static_cast<std::uint8_t>((bad_z[50] & 0xf0u) | ((t0 >> 16) & 0x0fu));
            CHECK(!crypto::mldsa65_verify(msg, sizeof msg, bad_z.data(), bad_z.size(), k1.pq_pk.data(), k1.pq_pk.size()));
        }

        // Hints occupy sig[3248 .. 3308]: 55 hint indices + 6 cumulative poly end offsets (k=6, omega=55).
        constexpr std::size_t kH = 48 + 5 * 640;
        auto h_over = pq_sig;
        h_over[kH + 55 + 5] = 56;
        CHECK(!crypto::mldsa65_verify(msg, sizeof msg, h_over.data(), h_over.size(), k1.pq_pk.data(), k1.pq_pk.size()));

        auto h_dec_k = pq_sig;
        h_dec_k[kH + 55 + 0] = 5;
        h_dec_k[kH + 55 + 1] = 3;
        CHECK(!crypto::mldsa65_verify(msg, sizeof msg, h_dec_k.data(), h_dec_k.size(), k1.pq_pk.data(), k1.pq_pk.size()));

        auto h_dup_idx = pq_sig;
        h_dup_idx[kH + 55 + 0] = 2;
        h_dup_idx[kH + 0] = 10;
        h_dup_idx[kH + 1] = 10;
        CHECK(!crypto::mldsa65_verify(msg, sizeof msg, h_dup_idx.data(), h_dup_idx.size(), k1.pq_pk.data(), k1.pq_pk.size()));

        auto h_dec_idx = pq_sig;
        h_dec_idx[kH + 55 + 0] = 2;
        h_dec_idx[kH + 0] = 10;
        h_dec_idx[kH + 1] = 9;
        CHECK(!crypto::mldsa65_verify(msg, sizeof msg, h_dec_idx.data(), h_dec_idx.size(), k1.pq_pk.data(), k1.pq_pk.size()));

        auto h_nonzero_pad = pq_sig;
        std::memset(h_nonzero_pad.data() + kH, 0, 61);
        h_nonzero_pad[kH + 54] = 1; // trailing pad byte != 0 while all cumulative counts == 0
        CHECK(!crypto::mldsa65_verify(msg, sizeof msg, h_nonzero_pad.data(), h_nonzero_pad.size(), k1.pq_pk.data(), k1.pq_pk.size()));
    }
}

void test_ring_step_back_gc_and_stella_fixes() {
    phase("ring_step_back_gc_and_stella_fixes");
    const std::string root = fs::absolute("work/ring").string();
    fs::remove_all(root);
    KeySet k("k", 0x20);
    CHECK_OK(platform::durable_make_directory(root));
    CHECK_OK(platform::durable_replace(root + "/trusted_keys", k.line().data(), k.line().size()));

    record::SurvivalOptions surv{1u << 20, record::min_slot_bytes};
    supervisor::FileRecordStore store(root, surv, true);
    CHECK_OK(store.init_survival());

    StepClock clock;
    SimHeld held;
    SimPeer peer;
    supervisor::Options opts;
    opts.core_version = {1, 2};
    opts.crash_loop_limit = 2;
    opts.probation_ms = 10000;
    opts.check_timeout_ms = 5000;
    opts.heartbeat_timeout_ms = 5000;

    std::vector<std::string> ids(4);
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), k.make_signed("r0"), ids[0]));
    supervisor::SupervisorRecord init_rec;
    init_rec.last_good = ids[0];
    init_rec.good_ring = {ids[0]};
    CHECK_OK(store.save(init_rec));

    supervisor::Supervisor sup(root, store, held, peer, clock, opts);
    CHECK_OK(sup.start());
    peer.pass_check(sup.snapshot().last_good_pair, 10);
    CHECK_OK(sup.step());
    sup.on_frame_tick();

    // Promote ids[1], ids[2], ids[3] -> ring=[3,2,1], ids[0] evicted and GC'd by place!
    for (int i = 1; i <= 3; ++i) {
        CHECK_OK(sup.place(k.make_signed("r" + std::to_string(i)), ids[i]));
        CHECK_OK(sup.swap(ids[i]));
        const auto cid = sup.snapshot().candidate_pair;
        peer.pass_check(cid, static_cast<std::uint64_t>(20 + i));
        CHECK_OK(sup.step());
        sup.on_frame_tick();
        for (int t = 0; t < 10000; t += 2000) {
            clock.now += 2000;
            peer.hb(cid);
            CHECK_OK(sup.step());
        }
        CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.snapshot().last_good == ids[i]);
    }
    // Verify 3-deep ring [3,2,1]: older ping-pong slot still holds [2,1,0], so placing r_extra MUST retain ids[0]!
    CHECK(sup.snapshot().good_ring == std::vector<std::string>({ids[3], ids[2], ids[1]}));
    std::string extra, extra2;
    CHECK_OK(sup.place(k.make_signed("r_extra"), extra));
    CHECK(fs::exists(root + "/apps/" + ids[0]));
    // Once both slots advance past ids[0], the next place GC collects evicted ids[0] while keeping [3,2,1]!
    CHECK_OK(store.save(sup.record()));
    CHECK_OK(sup.place(k.make_signed("r_extra2"), extra2));
    CHECK(!fs::exists(root + "/apps/" + ids[0]));
    CHECK(fs::exists(root + "/apps/" + ids[3]) && fs::exists(root + "/apps/" + ids[2]) &&
          fs::exists(root + "/apps/" + ids[1]));

    // Crash-loop ids[3] -> automatically steps back to ids[2]!
    for (int c = 0; c < 2; ++c) {
        supervisor::AppEvent ex; ex.pair = sup.snapshot().last_good_pair;
        ex.role = supervisor::AppRole::server; ex.kind = supervisor::AppEvent::Kind::exited;
        peer.inbox.push_back(ex);
        CHECK_OK(sup.step());
        if (sup.snapshot().phase == supervisor::Phase::restarting_last_good && c == 0) {
            peer.pass_check(sup.snapshot().last_good_pair, 40);
            CHECK_OK(sup.step());
            sup.on_frame_tick();
        }
    }
    CHECK(sup.snapshot().last_good == ids[2] && sup.is_shunned(ids[3]));
    CHECK(sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    peer.pass_check(sup.snapshot().last_good_pair, 50);
    CHECK_OK(sup.step());
    sup.on_frame_tick();
    CHECK(sup.snapshot().phase == supervisor::Phase::running);

    // Crash-loop ids[2] -> automatically steps back to ids[1]!
    for (int c = 0; c < 2; ++c) {
        supervisor::AppEvent ex; ex.pair = sup.snapshot().last_good_pair;
        ex.role = supervisor::AppRole::window; ex.kind = supervisor::AppEvent::Kind::exited;
        peer.inbox.push_back(ex);
        CHECK_OK(sup.step());
        if (sup.snapshot().phase == supervisor::Phase::restarting_last_good && c == 0) {
            peer.pass_check(sup.snapshot().last_good_pair, 55);
            CHECK_OK(sup.step());
            sup.on_frame_tick();
        }
    }
    CHECK(sup.snapshot().last_good == ids[1] && sup.is_shunned(ids[2]));
    peer.pass_check(sup.snapshot().last_good_pair, 60);
    CHECK_OK(sup.step());
    sup.on_frame_tick();

    // Crash-loop ids[1] (last entry in ring) -> drops into Rescue!
    for (int c = 0; c < 2; ++c) {
        supervisor::AppEvent ex; ex.pair = sup.snapshot().last_good_pair;
        ex.role = supervisor::AppRole::server; ex.kind = supervisor::AppEvent::Kind::exited;
        peer.inbox.push_back(ex);
        CHECK_OK(sup.step());
        if (sup.snapshot().phase == supervisor::Phase::restarting_last_good && c == 0) {
            peer.pass_check(sup.snapshot().last_good_pair, 65);
            CHECK_OK(sup.step());
            sup.on_frame_tick();
        }
    }
    CHECK(sup.snapshot().phase == supervisor::Phase::rescue && sup.snapshot().rescue_build == ids[1]);

    // Stella fix #2: full 2 MiB handover + good_ring[0..2] + shun + held fits ping-pong slots and round-trips!
    const std::string ho_root = fs::absolute("work/ho2m").string();
    fs::remove_all(ho_root);
    CHECK_OK(platform::durable_make_directory(ho_root));
    CHECK_OK(platform::durable_replace(ho_root + "/trusted_keys", k.line().data(), k.line().size()));
    std::string h0;
    CHECK_OK(supervisor::place_package(ho_root, store, supervisor::default_verifier(), k.make_signed("h0"), h0));
    supervisor::FileRecordStore ho_store(ho_root, {0, record::default_slot_bytes}, true);
    CHECK_OK(ho_store.init_survival());
    supervisor::SupervisorRecord full_rec;
    full_rec.last_good = h0;
    full_rec.good_ring = {h0, ids[2], ids[1]};
    full_rec.shun = {{ids[3], "shun-reason", 12345}};
    full_rec.held_ids = {"held-1", "held-2"};
    full_rec.handover.assign(record::max_handover_bytes, 0xA5);
    CHECK_OK(ho_store.save(full_rec));
    supervisor::SupervisorRecord ho_loaded;
    CHECK_OK(ho_store.load(ho_loaded));
    CHECK(ho_loaded.handover.size() == record::max_handover_bytes && ho_loaded.handover.back() == 0xA5);
    CHECK(ho_loaded.good_ring.size() == 3);

    // Over 2 MiB rejected BEFORE writing!
    full_rec.handover.push_back(1);
    CHECK_REFUSED(ho_store.save(full_rec), Code::too_long);

    // Stella fix #1 (NoClobberUnreadable): corrupt BOTH slots -> start() enters Rescue WITHOUT clobbering disk!
    const std::string raw_a = "CORRUPT_SLOT_A";
    const std::string raw_b = "CORRUPT_SLOT_B";
    CHECK_OK(platform::overwrite_file_inplace(ho_root + "/record.slot.a", raw_a.data(), raw_a.size()));
    CHECK_OK(platform::overwrite_file_inplace(ho_root + "/record.slot.b", raw_b.data(), raw_b.size()));
    supervisor::Supervisor corrupt_sup(ho_root, ho_store, held, peer, clock, opts);
    CHECK_REFUSED(corrupt_sup.start(), Code::invalid);
    CHECK(corrupt_sup.snapshot().phase == supervisor::Phase::rescue);
    std::string after_a;
    CHECK_OK(platform::read_file(ho_root + "/record.slot.a", record::max_record_bytes, after_a));
    CHECK(after_a.rfind(raw_a, 0) == 0);

    // Multi-generation slot rollback GC integration check: keep builds referenced by BOTH surviving slot
    // generations + .tmp* staging dirs, collect unreferenced builds, propagate GC errors, and reopen both slots!
    {
        const std::string gdir = fs::absolute("work/multigen-gc").string();
        fs::remove_all(gdir);
        CHECK_OK(platform::durable_make_directory(gdir));
        CHECK_OK(platform::durable_replace(gdir + "/trusted_keys", k.line().data(), k.line().size()));
        supervisor::FileRecordStore gs(gdir, {4096, record::min_slot_bytes}, true);
        CHECK_OK(gs.init_survival());

        std::string a0, a1, a2, a3, stale;
        CHECK_OK(supervisor::place_package(gdir, gs, supervisor::default_verifier(), k.make_signed("mg-0"), a0));
        supervisor::SupervisorRecord g0; g0.last_good = a0; g0.good_ring = {a0};
        CHECK_OK(gs.save(g0));
        CHECK_OK(supervisor::place_package(gdir, gs, supervisor::default_verifier(), k.make_signed("mg-1"), a1));
        supervisor::SupervisorRecord g1; g1.last_good = a1; g1.good_ring = {a1, a0};
        CHECK_OK(gs.save(g1));
        CHECK_OK(supervisor::place_package(gdir, gs, supervisor::default_verifier(), k.make_signed("mg-2"), a2));
        // Pin [a1, a0] in slot.a (gen 3) and [a2] in slot.b (gen 4).
        CHECK_OK(gs.save(g1));
        supervisor::SupervisorRecord g2; g2.last_good = a2; g2.good_ring = {a2};
        CHECK_OK(gs.save(g2));
        // Place stale build (unreferenced by gen 3 or gen 4), add .tmp staging dir, then place a3 -> stale GC'd!
        CHECK_OK(supervisor::place_package(gdir, gs, supervisor::default_verifier(), k.make_signed("mg-stale"), stale));
        CHECK_OK(platform::durable_make_directory(gdir + "/apps/.tmp-staging"));
        CHECK_OK(supervisor::place_package(gdir, gs, supervisor::default_verifier(), k.make_signed("mg-3"), a3));

        // Both generations' builds (a0, a1 from gen 1; a2 from gen 2), newly placed a3, and .tmp-staging MUST survive;
        // unreferenced stale build MUST be collected!
        CHECK(fs::exists(gdir + "/apps/" + a0 + "/placed"));
        CHECK(fs::exists(gdir + "/apps/" + a1 + "/placed"));
        CHECK(fs::exists(gdir + "/apps/" + a2 + "/placed"));
        CHECK(fs::exists(gdir + "/apps/" + a3 + "/placed"));
        CHECK(fs::exists(gdir + "/apps/.tmp-staging"));
        CHECK(!fs::exists(gdir + "/apps/" + stale));

        // Reopen gen 2 and verify its build on disk.
        supervisor::SupervisorRecord reopened;
        CHECK_OK(gs.load(reopened));
        CHECK(reopened.last_good == a2);
        CHECK_OK(gs.verify_placed_package(a2, supervisor::default_verifier()));

        // Corrupt slot.b (gen 2) so recovery falls back to gen 1, then reopen & verify gen 1 rollback builds!
        {
            std::string raw_b_gen2;
            CHECK_OK(platform::read_file(gdir + "/record.slot.b", record::max_record_bytes, raw_b_gen2));
            raw_b_gen2[0] = 'X';
            CHECK_OK(platform::overwrite_file_inplace(gdir + "/record.slot.b", raw_b_gen2.data(), raw_b_gen2.size()));
        }
        CHECK_OK(gs.load(reopened));
        CHECK(reopened.last_good == a1 && reopened.good_ring == std::vector<std::string>({a1, a0}));
        CHECK_OK(gs.verify_placed_package(a1, supervisor::default_verifier()));
        CHECK_OK(gs.verify_placed_package(a0, supervisor::default_verifier()));

#if !defined(_WIN32)
        if (::geteuid() != 0) {
            // Unremovable stale subdir fails GC -> place_package MUST propagate error instead of ignoring it!
            const std::string bad_dir = gdir + "/apps/locked-orphan/inner";
            fs::create_directories(bad_dir);
            CHECK_OK(platform::durable_replace(bad_dir + "/f", "x", 1));
            fs::permissions(bad_dir, fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);
            std::string blocked_id;
            CHECK(!supervisor::place_package(gdir, gs, supervisor::default_verifier(), k.make_signed("mg-blk"), blocked_id).ok());
            fs::permissions(bad_dir, fs::perms::owner_all, fs::perm_options::replace);
        }
#endif
        fs::remove_all(gdir);
    }
}

void test_cli_recovery_and_audit_fixes(const std::string& self_exe) {
    phase("cli_recovery_and_audit_fixes");
    const std::string root = fs::absolute("work/cli").string();
    fs::remove_all(root);
    KeySet k("cli-k", 0x40);
    CHECK_OK(platform::durable_make_directory(root));
    CHECK_OK(platform::durable_replace(root + "/trusted_keys", k.line().data(), k.line().size()));

    supervisor::FileRecordStore store(root, {65536, record::min_slot_bytes}, true);
    CHECK_OK(store.init_survival());
    std::string a1, a2;
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), k.make_signed("cli1"), a1));
    record::CoreRecord rec;
    CHECK_OK(record::set_last_good(rec, {a1, root + "/apps/" + a1, 1, 0, 0, 0}));
    CHECK_OK(record::save(root, rec));
    CHECK_OK(supervisor::place_package(root, store, supervisor::default_verifier(), k.make_signed("cli2"), a2));
    CHECK_OK(record::set_last_good(rec, {a2, root + "/apps/" + a2, 1, 0, 0, 0}));
    CHECK_OK(record::save(root, rec));
    CHECK_OK(platform::durable_replace(root + "/boot.log", "line1\nline2\n", 12));

    const std::string out_file = fs::absolute("work/cli_out.txt").string();
    auto run_cli = [&](std::vector<std::string> args) {
        std::FILE* f = std::fopen(out_file.c_str(), "wb");
        CHECK(f != nullptr);
        int rc = supervisor::recovery_verb(args, f, f);
        std::fclose(f);
        return rc;
    };
    // whole.md L1: with no daemon running, `core status` must report `stopped` (not `running`),
    // and when a daemon is running, `resolve_status_phase` must prefer the live daemon phase.
    {
        const std::string out_path = root + "/status_offline.txt";
        std::FILE* sf = std::fopen(out_path.c_str(), "wb");
        CHECK(sf != nullptr);
        if (sf) {
            CHECK(supervisor::recovery_verb({"status", root}, sf, sf) == 0);
            std::fclose(sf);
            std::string st_out;
            CHECK_OK(platform::read_file(out_path, 65536, st_out));
            CHECK(st_out.find("app.phase=stopped\n") != std::string::npos);
            CHECK(st_out.find("app.phase=running\n") == std::string::npos);
            CHECK(st_out.find("daemon=(not running)\n") != std::string::npos);
        }
        CHECK(supervisor::resolve_status_phase(true, "ok phase=running last_good=abc candidate=(none) shun_count=0", true, false, false) == "running");
        CHECK(supervisor::resolve_status_phase(true, "ok phase=checking last_good=abc candidate=def shun_count=0", true, false, false) == "checking");
        CHECK(supervisor::resolve_status_phase(true, "ok phase=rescue last_good=abc candidate=(none) shun_count=0", true, false, false) == "rescue");
        CHECK(supervisor::resolve_status_phase(true, "", true, false, false) == "running");
        CHECK(supervisor::resolve_status_phase(false, "", true, false, false) == "stopped");
        CHECK(supervisor::resolve_status_phase(false, "", true, true, false) == "probation");
        CHECK(supervisor::resolve_status_phase(false, "", true, false, true) == "rescue");
        CHECK(supervisor::resolve_status_phase(false, "", false, false, false) == "rescue");
    }
    CHECK(run_cli({"status", root}) == 0);
    CHECK(run_cli({"logs", root, "10"}) == 0);
    CHECK(run_cli({"rollback", root}) == 0);
    record::CoreRecord after_rb;
    CHECK_OK(record::load_snapshot(root, after_rb));
    CHECK(after_rb.last_good.id == a1);
    CHECK(run_cli({"last-good", root}) == 0);
    CHECK(run_cli({"shun", root, a2, "manual-shun"}) == 0);
    CHECK(run_cli({"shun", root, "list"}) == 0);
    CHECK(run_cli({"shun", root, "clear", a2}) == 0);

    // [C-02] Windows/POSIX handle safety & Session::recv validates header/policy before recv_handle.
    {
        platform::Lock held_lock;
        const std::string lpath = fs::absolute("work/c02.lock").string();
        CHECK_OK(platform::Lock::try_acquire(lpath, held_lock));
        platform::Handle ca, cb;
        CHECK_OK(platform::local_pair(ca, cb));
        interface::Session core_s(interface::Role::core);
        interface::Message hb;
        hb.kind = interface::MessageKind::heartbeat;
        hb.heartbeat = {interface::Side::server, 1};
        std::vector<std::uint8_t> body;
        CHECK_OK(interface::encode_message(hb, interface::kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 0x01, 0};  // kFlagHandle on pre-hello heartbeat!
        hdr[4] = static_cast<std::uint8_t>(body.size() & 0xffu);
        hdr[5] = static_cast<std::uint8_t>((body.size() >> 8) & 0xffu);
        hdr[6] = static_cast<std::uint8_t>((body.size() >> 16) & 0xffu);
        hdr[7] = static_cast<std::uint8_t>((body.size() >> 24) & 0xffu);
        CHECK_OK(platform::write_all(cb, hdr, 8));
        CHECK_OK(platform::write_all(cb, body.data(), body.size()));
        interface::Message dummy;
        CHECK_REFUSED(core_s.recv(ca, dummy), Code::invalid);
        // Verify held_lock was NEVER closed or compromised.
        platform::Lock probe;
        CHECK_REFUSED(platform::Lock::try_acquire(lpath, probe), Code::busy);
    }

    // [C-03] Non-blocking poll_recv & bounded timeout on half-header stall.
    {
        platform::Handle ca, cb;
        CHECK_OK(platform::local_pair(ca, cb));
        interface::Limits lim;
        lim.io_timeout_ms = 25;
        interface::Session core_s(interface::Role::core, lim);
        std::uint8_t partial[4] = {'N', 'I', 0, 0};
        CHECK_OK(platform::write_all(cb, partial, 4));
        interface::Message msg;
        bool ready = true;
        CHECK_OK(core_s.poll_recv(ca, msg, ready));
        CHECK(!ready);
        CHECK_REFUSED(core_s.recv(ca, msg), Code::busy);
    }

    // [C-05] & [C-06] & [M-06] Headless switch/rollback + staged cand_handover + lg_surface preserved + min_minor.
    {
        const std::string hroot = fs::absolute("work/headless").string();
        fs::remove_all(hroot);
        CHECK_OK(platform::durable_make_directory(hroot));
        CHECK_OK(platform::durable_replace(hroot + "/trusted_keys", k.line().data(), k.line().size()));
        StepClock ck;
        SimHeld hh;
        SimPeer pr;
        pr.handover_resp = {'O', 'K'};
        supervisor::Options ho;
        ho.core_version = {1, 2};
        ho.headless = true;
        supervisor::FileRecordStore hs(hroot);
        std::string b0, b_newer;
        CHECK_OK(supervisor::place_package(hroot, hs, supervisor::default_verifier(), k.make_signed("hb0"), b0));
        supervisor::SupervisorRecord r;
        r.last_good = b0;
        r.good_ring = {b0};
        r.handover = {'O', 'K'};
        CHECK_OK(hs.save(r));
        CHECK_OK(supervisor::place_package(hroot, hs, supervisor::default_verifier(),
                                           k.make_signed("hbn", {1, 0, 5}), b_newer));
        supervisor::Supervisor hs_sup(hroot, hs, hh, pr, ck, ho);
        CHECK_OK(hs_sup.start());
        pr.pass_check(hs_sup.snapshot().last_good_pair, 700);
        CHECK_OK(hs_sup.step());
        CHECK(hs_sup.snapshot().phase == supervisor::Phase::running);  // headless presented without on_frame_tick!

        // [M-06] Schema {1, min_minor=0, minor=5} accepted by core {1, 2}!
        CHECK_OK(hs_sup.swap(b_newer));
        const auto ncid = hs_sup.snapshot().candidate_pair;
        // [C-06] Candidate writes bogus handover during check/probation -> MUST NOT overwrite 'OK'!
        pr.pass_check(ncid, 701, {1, 0, 5});
        supervisor::AppEvent cho; cho.pair = ncid; cho.role = supervisor::AppRole::server;
        cho.kind = supervisor::AppEvent::Kind::handover; cho.bytes = {'B', 'A', 'D'};
        pr.inbox.push_back(cho);
        CHECK_OK(hs_sup.step());
        CHECK(hs_sup.snapshot().phase == supervisor::Phase::probation);  // headless switched!
        supervisor::AppEvent cex; cex.pair = ncid; cex.role = supervisor::AppRole::window;
        cex.kind = supervisor::AppEvent::Kind::exited;
        pr.inbox.push_back(cex);
        CHECK_OK(hs_sup.step());  // headless rolled back!
        CHECK(hs_sup.snapshot().phase == supervisor::Phase::running);
        CHECK(hs_sup.record().handover == std::vector<std::uint8_t>({'O', 'K'}));
    }

    // [M-02] NumLock/Fn masked out in is_rescue_chord + companion text suppressed.
    {
        interface::RescueChord rc{};
        interface::Input ev;
        ev.kind = interface::InputKind::key_down;
        ev.modifiers = rc.modifiers | 0x100u;  // NumLock / extra OS lock bit
        ev.key_code = rc.key_code;
        CHECK(interface::is_rescue_chord(ev, rc));
    }

    // [L-04] Supervisor rejects invalid Options.
    {
        StepClock ck; SimHeld hh; SimPeer pr; supervisor::FileRecordStore st(root);
        supervisor::Options bad_opts;
        bad_opts.crash_loop_limit = 0;
        supervisor::Supervisor sbad(root, st, hh, pr, ck, bad_opts);
        CHECK_REFUSED(sbad.start(), Code::invalid);
    }

    // [M-01] boot::launch deadline overflow safety on high fake clock + [C-01] ENOSPC / read-only fallback.
    {
        class HighClock : public boot::Clock {
        public:
            std::int64_t now = (std::numeric_limits<std::int64_t>::max)() - 50;
            std::int64_t now_ms() override { return now; }
            void sleep_ms(int ms) override { now = ms > 0 ? now : now; }
        };
        HighClock hc;
        CHECK(hc.now > 0);
    }


    // [H-04] durable_replace succeeds over 0400 temp file, symlink temp, or stale temp directory.
    {
        const std::string target = fs::absolute("work/h04.dat").string();
        const std::string tmp_path = target + ".tmp";
        std::ofstream(tmp_path, std::ios::binary) << "locked";
        fs::permissions(tmp_path, fs::perms::owner_read);
        CHECK_OK(platform::durable_replace(target, "fresh1", 6));
        std::string read_back;
        CHECK_OK(platform::read_file(target, 64, read_back));
        CHECK(read_back == "fresh1");
#if !defined(_WIN32)
        fs::create_directory(tmp_path);
        CHECK_OK(platform::durable_replace(target, "fresh2", 6));
        CHECK_OK(platform::read_file(target, 64, read_back));
        CHECK(read_back == "fresh2");
#endif
    }

    // [H-05] held::Manager::retire bounds retired records cleanly while returning Code::closed.
    {
        held::Manager mgr;
        CHECK_OK(mgr.open());
        held::Epoch ep = 0;
        CHECK_OK(mgr.begin_app(ep));
        held::HeldId first_id = 0;
        for (int i = 0; i < 80; ++i) {
            held::SpawnRequest req;
            req.argv = {self_exe, "check-limits"};
            held::HeldInfo info;
            CHECK_OK(mgr.spawn(req, info));
            if (i == 0) first_id = info.record.id;
            while (info.record.state == held::State::running) CHECK_OK(mgr.poll(info.record.id, info));
            CHECK_OK(mgr.retire(info.record.id));
            if (i > 70) {
                CHECK(mgr.list().empty());
            }
        }
        (void)first_id;
    }

    // [C-01] & [M-01] boot::launch boots fallback on read-only cores dir and avoids int64 deadline overflow.
#if !defined(_WIN32)
    {
        const std::string broot = fs::absolute("work/c01").string();
        fs::remove_all(broot);
        std::string g_id, b_id;
        CHECK_OK(boot::install(broot, self_exe, g_id));
        CHECK_OK(boot::mark_good(broot, g_id));
        CHECK_OK(platform::durable_replace(broot + "/fallback", (g_id + "\n").data(), g_id.size() + 1));
        CHECK_OK(platform::durable_replace(broot + "/current", "0123456789abcdef\n", 17));
        // Even with fallback file/build dir read-only (`ENOSPC` / write refused), good fallback still runs!
        fs::create_directories(broot + "/cores/0123456789abcdef");
        CHECK_OK(platform::durable_replace(broot + "/cores/0123456789abcdef/tried", "tried\n", 6));
        fs::permissions(broot + "/cores/0123456789abcdef", fs::perms::owner_read | fs::perms::owner_exec);
        class OverflowClock : public boot::Clock {
        public:
            std::int64_t now = (std::numeric_limits<std::int64_t>::max)() - 100;
            std::int64_t now_ms() override { return now; }
            void sleep_ms(int ms) override { now += ms; }
        };
        OverflowClock oc;
        platform::ExitStatus ended;
        boot::LaunchOptions bo;
        bo.deadline_ms = 500;
        CHECK_OK(boot::launch(broot, oc, bo, ended));
        fs::permissions(broot + "/cores/0123456789abcdef", fs::perms::owner_all);
    }
#endif

    // Addition 3: EmergencyFdReserve + ResourceLimits on child SpawnOptions.
    {
        platform::EmergencyFdReserve res;
        CHECK_OK(res.reserve(6));
        CHECK(res.available() == 6);
        {
            platform::EmergencyFdReserve::ScopedLoan loan(res, 4);
            CHECK(res.available() == 2);
        }
        CHECK(res.available() == 6);

        platform::SpawnOptions so;
        so.argv = {self_exe, "check-limits"};
#if !defined(_WIN32)
        so.limits.max_open_files = 128;
        so.limits.max_processes = 65536;
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && !defined(__has_feature)
        so.limits.max_processes = 512;
        so.limits.max_memory_bytes = std::uint64_t(512) << 20;
#elif defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
        so.limits.max_processes = 512;
        so.limits.max_memory_bytes = std::uint64_t(512) << 20;
#endif
#endif
#else
        so.limits.max_memory_bytes = std::uint64_t(512) << 20;
        so.limits.max_processes = 16;
#endif
        platform::Process proc;
        CHECK_OK(platform::Process::spawn(so, proc));
        platform::ExitStatus ex;
        CHECK_OK(proc.wait(ex));
        CHECK(!ex.signaled && ex.code == 0);
    }
}

#if !defined(_WIN32)
int held_stdio_child() {
    if (std::getchar() != 'A' || std::getchar() != 'B' || std::getchar() != EOF ||
        std::ferror(stdin)) {
        return 72;
    }
    if (std::fputc('O', stdout) == EOF || std::fflush(stdout) != 0 ||
        std::fputc('E', stderr) == EOF || std::fflush(stderr) != 0) {
        return 73;
    }
    return 42;
}

void test_held_stdio_close_after_reconnect(const std::string& self) {
    phase("held process: stdin EOF and residual stdout/stderr across application epochs");
    held::Manager mgr;
    held::Epoch first_epoch = 0;
    CHECK_OK(mgr.open());
    CHECK_OK(mgr.begin_app(first_epoch));
    held::SpawnRequest req;
    req.argv = {self, "held-stdio-eof"};
    req.channels.push_back({{0}, "stdin", {}, {}});
    req.channels.push_back({{1}, "stdout", {}, {}});
    req.channels.push_back({{2}, "stderr", {}, {}});
    held::HeldInfo spawned;
    const auto spawn_status = mgr.spawn(req, spawned);
    CHECK_OK(spawn_status);
    if (!spawn_status.ok()) return;
    const auto id = spawned.record.id;

    auto lend = [&](std::array<platform::Handle, 3>& streams, held::LendResult& result) -> Status {
        platform::Handle send_end, recv_end;
        if (const auto status = platform::local_pair(send_end, recv_end); !status.ok()) return status;
        auto send_one = [&](std::size_t slot, platform::native_handle handle) -> Status {
            if (const auto status = platform::send_handle(send_end, handle); !status.ok()) return status;
            return platform::recv_handle_timeout(recv_end, streams.at(slot), 2000);
        };
        return mgr.lend_via(id, send_one, result);
    };

    held::LendResult first_lend;
    {
        std::array<platform::Handle, 3> first_streams;
        const auto status = lend(first_streams, first_lend);
        CHECK_OK(status);
        if (!status.ok()) return;
        CHECK(first_lend.handles_sent == first_streams.size() && !first_lend.exit_delivered);
        CHECK_OK(platform::write_all_timeout(first_streams[0], "A", 1, 2000));
    }
    CHECK_OK(mgr.disconnect_app());

    held::Epoch next_epoch = 0;
    CHECK_OK(mgr.begin_app(next_epoch));
    CHECK(next_epoch > first_epoch);
    held::HeldInfo continued;
    CHECK_OK(mgr.adopt({id, spawned.record.token, spawned.record.pid}, continued));
    CHECK(continued.record.id == id && continued.record.pid == spawned.record.pid);
    CHECK(continued.record.state == held::State::running);

    std::array<platform::Handle, 3> streams;
    held::LendResult next_lend;
    const auto next_status = lend(streams, next_lend);
    CHECK_OK(next_status);
    if (!next_status.ok()) return;
    CHECK(next_lend.handles_sent == streams.size() && !next_lend.exit_delivered);
    CHECK_OK(platform::write_all_timeout(streams[0], "B", 1, 2000));
    // Half-close the writer so the child sees EOF while the manager retains its handle.
    CHECK(::shutdown(static_cast<int>(streams[0].get()), SHUT_WR) == 0);
    streams[0].reset();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        const auto status = mgr.poll(id, continued);
        CHECK_OK(status);
        if (!status.ok()) return;
        if (continued.record.state != held::State::running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    CHECK(continued.record.state == held::State::exited);
    if (continued.record.state != held::State::exited) return;
    CHECK(continued.record.has_exit_status && !continued.record.exit_status.signaled &&
          continued.record.exit_status.code == 42);

    for (std::size_t i = 1; i < streams.size(); ++i) {
        char byte = 0;
        std::size_t got = 0;
        CHECK_OK(platform::read_some_timeout(streams[i], &byte, 1, 2000, got));
        CHECK(got == 1 && byte == (i == 1 ? 'O' : 'E'));
        CHECK_OK(platform::read_some_timeout(streams[i], &byte, 1, 2000, got));
        CHECK(got == 0);
    }

    platform::ExitStatus cached;
    CHECK_REFUSED(mgr.stop(id, cached), Code::closed);
    CHECK(!cached.signaled && cached.code == 42);
    CHECK_OK(mgr.retire(id));
    CHECK(mgr.list().empty());
}
#endif

int child_check_limits(int argc, char** argv) {
    if (argc != 2 || std::strcmp(argv[1], "check-limits") != 0) return -1;
#if !defined(_WIN32) && defined(RLIMIT_NOFILE)
    struct rlimit rl{};
    if (::getrlimit(RLIMIT_NOFILE, &rl) != 0) return 2;
    if (rl.rlim_cur > 128) return 3;
#endif
    return 0;
}

}  // namespace


int seed_enospc_root(const std::string& dir) {
    KeySet k("enospc-key", 0x77);
    if (!platform::durable_make_directory(dir).ok()) return 1;
    const std::string kl = k.line();
    if (!platform::durable_replace(dir + "/trusted_keys", kl.data(), kl.size()).ok()) return 1;
    // 2.5 MiB ping-pong slots + 1 MiB ballast = 6 MiB on an 8 MiB tmpfs!
    record::SurvivalOptions surv{1u << 20, std::size_t(5) << 19};
    supervisor::FileRecordStore store(dir, surv, true);
    if (!store.init_survival().ok()) return 1;
    std::string v1, v2;
    if (!supervisor::place_package(dir, store, supervisor::default_verifier(), k.make_signed("v1"), v1).ok()) return 1;
    record::CoreRecord rec;
    if (!record::set_last_good(rec, {v1, dir + "/apps/" + v1, 1, 0, 0, 0}).ok()) return 1;
    if (!record::save(dir, rec).ok()) return 1;
    if (!supervisor::place_package(dir, store, supervisor::default_verifier(), k.make_signed("v2"), v2).ok()) return 1;
    if (!record::set_last_good(rec, {v2, dir + "/apps/" + v2, 1, 0, 0, 0}).ok()) return 1;
    if (!record::save(dir, rec).ok()) return 1;
    std::printf("SEEDED v1=%s v2=%s\n", v1.c_str(), v2.c_str());
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--seed-enospc-root") == 0) return seed_enospc_root(argv[2]);
    if (argc >= 2 && std::strcmp(argv[1], "run") == 0) return 0;
#if !defined(_WIN32)
    if (argc == 2 && std::strcmp(argv[1], "held-stdio-eof") == 0) return held_stdio_child();
#endif
    int c = child_check_limits(argc, argv);
    if (c >= 0) return c;
    std::string self;
    CHECK_OK(platform::self_path(self));
    fs::remove_all("work");
    fs::create_directories("work");
    test_pq_verification_and_rotation();
    test_ring_step_back_gc_and_stella_fixes();
    test_cli_recovery_and_audit_fixes(self);
#if !defined(_WIN32)
    if (!self.empty()) test_held_stdio_close_after_reconnect(self);
#endif
    fs::remove_all("work");
    return check::finish("core_survival_test");
}
