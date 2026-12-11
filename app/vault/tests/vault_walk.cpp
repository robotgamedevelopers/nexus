#include "nexus/vault/fs.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/vault.h"
#include "walk.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fs_std = std::filesystem;
using namespace nexus::app::vault;

namespace {

std::string tla_set(const std::set<std::string>& items) {
    std::string out = "{";
    bool first = true;
    for (const auto& s : items) {
        if (!first) out += ", ";
        first = false;
        out += "\"" + s + "\"";
    }
    out += "}";
    return out;
}

std::string tla_func(const std::string& a, const std::string& b) {
    return "[admin |-> \"" + a + "\", alice |-> \"" + b + "\"]";
}

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    const bool fault_drop = (args.faulty == "droppedpaste");
    const bool fault_classic = (args.faulty == "classicalrecipient");
    const bool fault_nonadminexec = (args.faulty == "nonadminexec");
    const bool fault_seatleak = (args.faulty == "seatleak");
    if (!args.faulty.empty() && !fault_drop && !fault_classic && !fault_nonadminexec && !fault_seatleak) {
        std::fprintf(stderr, "unknown fault kind: %s\n", args.faulty.c_str());
        return 2;
    }

    const fs_std::path work_root = fs_std::current_path() / "vault-walk-store";
    std::error_code ec;
    fs_std::remove_all(work_root, ec);

    bool disk_ok = true;
    fs::set_fault_hook_for_test([&](fs::FsOp op, const std::string& path) -> Status {
        if (!disk_ok && path.find("/seats/") != std::string::npos &&
            (op == fs::FsOp::write_temp || op == fs::FsOp::sync_temp || op == fs::FsOp::rename_temp)) {
            return Status::fail(ErrorCode::io_error, "simulated disk fault");
        }
        return Status::success();
    });

    VaultStore store(work_root.string());
    if (!store.load().ok()) return 1;

    // Pre-generate real cryptographic PQ identities (mapped to abstract TLA+ ids "pq1", "pq2") and 1 classic key.
    PqIdentity id_admin, id_alice;
    if (!generate_pq_identity(id_admin).ok() || !generate_pq_identity(id_alice).ok()) return 1;
    const std::string rec_classic = "age1qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq5z9j8z";

    std::map<std::string, PqIdentity> pq_ids{{"admin", id_admin}, {"alice", id_alice}};
    std::map<std::string, std::string> val_map{{"v1", "sk-ant-walksecret-alpha-123456"}};

    std::set<std::string> reg_seats;
    bool last_exec_granted = false;
    bool last_refusal_fix = false;
    bool classic_fault_injected = false;
    std::map<std::string, std::string> expected_stored{{"admin", "none"}, {"alice", "none"}};
    std::map<std::string, std::string> expected_pending{{"admin", "none"}, {"alice", "none"}};

    std::vector<std::string> records;
    auto push_record = [&](const std::string& body) { records.push_back("[" + body + "]"); };

    push_record("op |-> \"start\", outcome |-> \"init\", refusalFix |-> FALSE, leak |-> FALSE, diskOk |-> TRUE, "
                "rawSecret |-> FALSE, pemKey |-> FALSE, execGranted |-> FALSE, regSeats |-> {}, stored |-> " +
                tla_func("none", "none") + ", pending |-> " + tla_func("none", "none"));

    auto observe_disk_val = [&](const std::string& seat) -> std::string {
        if (reg_seats.count(seat) == 0) return "none";
        // Inspect disk directly (disable fault hook read isn't hooked anyway; read without pending lookup)
        VaultStore probe(work_root.string());
        if (!probe.load().ok()) return "none";
        SecretBytes out;
        if (probe.unwrap_secret("", seat, "TOKEN", pq_ids.at(seat), out).ok() &&
            out.view_utf8() == val_map.at("v1")) {
            return "v1";
        }
        return "none";
    };

    auto observe_pending_val = [&](const std::string& seat) -> std::string {
        return store.has_pending_for(seat, "TOKEN") ? "v1" : "none";
    };

    auto emit_state = [&](const std::string& op_fields, const std::string& outcome, bool set_refusal,
                          bool refusal_fix, bool leak, bool raw_sec, bool pem_key,
                          const std::string& dropped_pending_seat = "") {
        if (set_refusal) last_refusal_fix = refusal_fix;
        const std::string s_admin = observe_disk_val("admin");
        const std::string s_alice = observe_disk_val("alice");
        const std::string p_admin = (dropped_pending_seat == "admin") ? "none" : observe_pending_val("admin");
        const std::string p_alice = (dropped_pending_seat == "alice") ? "none" : observe_pending_val("alice");
        push_record(op_fields + ", outcome |-> \"" + outcome + "\", refusalFix |-> " + walk::boolean(last_refusal_fix) +
                    ", leak |-> " + walk::boolean(leak) + ", diskOk |-> " + walk::boolean(disk_ok) +
                    ", rawSecret |-> " + walk::boolean(raw_sec) + ", pemKey |-> " + walk::boolean(pem_key) +
                    ", execGranted |-> " + walk::boolean(last_exec_granted) + ", regSeats |-> " + tla_set(reg_seats) +
                    ", stored |-> " + tla_func(s_admin, s_alice) + ", pending |-> " + tla_func(p_admin, p_alice));
    };

    walk::Random rnd(args.seed);
    static constexpr const char* kSeats[2] = {"admin", "alice"};

    for (int step = 0; step < args.steps; ++step) {
        // Pick a valid operation in the current state so trace exercises all transitions deeply.
        const unsigned pick = rnd.below(10);
        if (pick == 0) {
            disk_ok = !disk_ok;
            emit_state("op |-> \"disk\"", "disk", false, false, false, false, false);
        } else if (pick <= 2 && reg_seats.size() < 2) {
            const std::string seat = kSeats[reg_seats.empty() ? rnd.below(2) : (reg_seats.count("admin") ? 1 : 0)];
            const bool try_classic = (rnd.below(4) == 0) || (fault_classic && !classic_fault_injected);
            const std::string owner = (seat == "admin" || rnd.below(2) == 0) ? "glenn" : "patrick";
            const std::string rec_id = try_classic ? "cl1" : (seat == "admin" ? "pq1" : "pq2");
            const std::string rec_str = try_classic ? rec_classic : pq_ids.at(seat).pub.bech32;
            Status s = store.register_seat(seat, seat, parse_owner(owner), rec_str, seat == "admin", false);
            if (try_classic && fault_classic) {
                classic_fault_injected = true;
                // Faulty walk logs accepting a classic recipient while still tracking seat so further steps emit cleanly
                (void)store.register_seat(seat, seat, parse_owner(owner), pq_ids.at(seat).pub.bech32, seat == "admin", false);
                reg_seats.insert(seat);
                emit_state("op |-> \"register\", seat |-> \"" + seat + "\", rec |-> \"" + rec_id +
                               "\", owner |-> \"" + owner + "\"",
                           "ok", true, false, false, false, false);
            } else if (s.ok()) {
                reg_seats.insert(seat);
                emit_state("op |-> \"register\", seat |-> \"" + seat + "\", rec |-> \"" + rec_id +
                               "\", owner |-> \"" + owner + "\"",
                           "ok", true, false, false, false, false);
            } else {
                emit_state("op |-> \"register\", seat |-> \"" + seat + "\", rec |-> \"" + rec_id +
                               "\", owner |-> \"" + owner + "\"",
                           "refused_pq", true, false, false, false, false);
            }
        } else if (pick == 3 && !reg_seats.empty()) {
            const std::string seat = kSeats[reg_seats.count("admin") && (!reg_seats.count("alice") || rnd.below(2) == 0) ? 0 : 1];
            const bool try_128 = (rnd.below(5) == 0);
            const std::size_t bits = try_128 ? 128 : 256;
            if (store.has_pending_for(seat, "TOKEN")) {
                if (disk_ok) {
                    std::size_t flushed = 0;
                    (void)store.flush_pending({{seat, pq_ids.at(seat)}}, &flushed);
                    emit_state("op |-> \"flush\", seat |-> \"" + seat + "\", secret |-> \"TOKEN\"",
                               flushed == 1 ? "flushed" : "held_pending", true, false, false, false, false);
                } else {
                    disk_ok = true;
                    emit_state("op |-> \"disk\"", "disk", false, false, false, false, false);
                }
            } else {
                Status s = store.accept_secret(seat, "TOKEN", SecretBytes(val_map.at("v1")), pq_ids.at(seat), bits);
                if (try_128) {
                    emit_state("op |-> \"accept\", seat |-> \"" + seat +
                                   "\", secret |-> \"TOKEN\", val |-> \"v1\", bits |-> 128",
                               s.ok() ? "ok" : "refused_pq", true, false, false, false, false);
                } else if (s.ok()) {
                    emit_state("op |-> \"accept\", seat |-> \"" + seat +
                                   "\", secret |-> \"TOKEN\", val |-> \"v1\", bits |-> 256",
                               "ok", true, false, false, false, false);
                } else if (s.code == ErrorCode::held_pending_durability) {
                    const std::string outcome = fault_drop ? "refused_disk" : "held_pending";
                    emit_state("op |-> \"accept\", seat |-> \"" + seat +
                                   "\", secret |-> \"TOKEN\", val |-> \"v1\", bits |-> 256",
                               outcome, true, false, false, false, false, fault_drop ? seat : "");
                } else {
                    emit_state("op |-> \"accept\", seat |-> \"" + seat +
                                   "\", secret |-> \"TOKEN\", val |-> \"v1\", bits |-> 256",
                               "refused_disk", true, false, false, false, false);
                }
            }
        } else if (pick == 4 && (store.has_pending_for("admin", "TOKEN") || store.has_pending_for("alice", "TOKEN")) &&
                   disk_ok) {
            const std::string seat = store.has_pending_for("admin", "TOKEN") ? "admin" : "alice";
            std::size_t flushed = 0;
            (void)store.flush_pending({{seat, pq_ids.at(seat)}}, &flushed);
            emit_state("op |-> \"flush\", seat |-> \"" + seat + "\", secret |-> \"TOKEN\"",
                       flushed == 1 ? "flushed" : "held_pending", true, false, false, false, false);
        } else if (pick == 5 && (observe_disk_val("admin") == "v1" || observe_disk_val("alice") == "v1")) {
            const std::string target = observe_disk_val("admin") == "v1" ? "admin" : "alice";
            const std::string caller = (reg_seats.size() == 2 && rnd.below(2) == 0)
                                           ? (target == "admin" ? "alice" : "admin")
                                           : target;
            SecretBytes got;
            Status us = store.unwrap_secret(caller, target, "TOKEN", pq_ids.at(caller), got);
            if (us.ok()) {
                const bool cross_seat_leak = (caller != target);
                emit_state("op |-> \"unwrap\", caller |-> \"" + caller + "\", seat |-> \"" + target +
                               "\", secret |-> \"TOKEN\"",
                           "ok", true, false, cross_seat_leak, false, false);
            } else if (fault_seatleak && caller != target) {
                emit_state("op |-> \"unwrap\", caller |-> \"" + caller + "\", seat |-> \"" + target +
                               "\", secret |-> \"TOKEN\"",
                           "ok", true, false, true, false, false);
            } else {
                const bool has_diag =
                    !us.seat.empty() && !us.expected_recipient.empty() && !us.fix.empty();
                emit_state("op |-> \"unwrap\", caller |-> \"" + caller + "\", seat |-> \"" + target +
                               "\", secret |-> \"TOKEN\"",
                           "refused_seat_mismatch", true, has_diag, false, false, false);
            }
        } else if (pick == 6 && !reg_seats.empty() && disk_ok) {
            const std::string seat = reg_seats.count("admin") && (!reg_seats.count("alice") || rnd.below(2) == 0) ? "admin" : "alice";
            const bool try_classic_alg = (rnd.below(4) == 0);
            const std::string alg = try_classic_alg ? "ed25519" : "ml-dsa-65+ed25519";
            Status ms = store.mint_identity_keys(seat, pq_ids.at(seat), alg);
            emit_state("op |-> \"mint\", seat |-> \"" + seat + "\", alg |-> \"" +
                           (try_classic_alg ? "ed25519_only" : "mldsa65_ed25519") + "\"",
                       ms.ok() ? "minted" : "refused_pq", true, false, false, false, false);
        } else if (pick == 7 && !reg_seats.empty()) {
            const std::string caller = kSeats[rnd.below(2)];
            if (reg_seats.count(caller) == 0) {
                const std::string owner = (caller == "admin") ? "glenn" : "patrick";
                Status rs = store.register_seat(caller, caller, parse_owner(owner), pq_ids.at(caller).pub.bech32,
                                                caller == "admin", false);
                if (rs.ok()) reg_seats.insert(caller);
                emit_state("op |-> \"register\", seat |-> \"" + caller + "\", rec |-> \"" +
                               (caller == "admin" ? "pq1" : "pq2") + "\", owner |-> \"" + owner + "\"",
                           "ok", true, false, false, false, false);
            } else {
                Status es = store.authorize_secrets_exec(caller);
                const bool fake_exec = (fault_nonadminexec && caller != "admin");
                last_exec_granted = es.ok() || fake_exec;
                emit_state("op |-> \"exec\", caller |-> \"" + caller + "\"",
                           last_exec_granted ? "exec_ok" : "refused_exec", true, false, false, false, false);
            }
        } else {
            const bool has_sec = (rnd.below(2) == 0);
            const bool is_pem = (rnd.below(2) == 0);
            Redactor red;
            const std::string raw_secret = val_map.at("v1");
            const std::string pem_sample =
                "-----BEGIN OPENSSH PRIVATE KEY-----\nAAAAfakekeydata==\n-----END OPENSSH PRIVATE KEY-----";
            red.add_secret_view("TOKEN", raw_secret);
            std::string msg = "output: ";
            if (has_sec) msg += raw_secret + " ";
            if (is_pem) msg += pem_sample;
            const std::string scrubbed = red.scrub(msg);
            const bool leaked_sec = (scrubbed.find(raw_secret) != std::string::npos);
            const bool leaked_pem = (scrubbed.find("PRIVATE KEY-----") != std::string::npos);
            emit_state(std::string("op |-> \"redact\", hasSecret |-> ") + walk::boolean(has_sec) +
                           ", isPem |-> " + walk::boolean(is_pem),
                       "emit", true, false, false, leaked_sec, leaked_pem);
        }
    }

    fs::set_fault_hook_for_test({});
    fs_std::remove_all(work_root, ec);

    return walk::write(args.out, "AppVaultTraceData", records) ? 0 : 1;
}
