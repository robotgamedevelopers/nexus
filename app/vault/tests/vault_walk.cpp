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

std::string tla_minted_func(const std::set<std::string>& a, const std::set<std::string>& b,
                            const std::set<std::string>& c) {
    return "[admin |-> " + tla_set(a) + ", alice |-> " + tla_set(b) + ", bob |-> " + tla_set(c) + "]";
}

std::string tla_bool_func(bool a, bool b, bool c) {
    return "[admin |-> " + walk::boolean(a) + ", alice |-> " + walk::boolean(b) +
           ", bob |-> " + walk::boolean(c) + "]";
}

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    const bool fault_drop = (args.faulty == "droppedpaste");
    const bool fault_classic = (args.faulty == "classicalrecipient");
    const bool fault_missing = (args.faulty == "missingvault");
    if (!args.faulty.empty() && !fault_drop && !fault_classic && !fault_missing) {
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
    std::set<std::string> removed_vault;
    std::map<std::string, std::string> seat_owners;
    std::map<std::string, std::set<std::string>> faulty_minted_override;
    bool last_exec_granted = false;
    bool last_refusal_fix = false;
    bool classic_fault_injected = false;
    bool missing_fault_injected = false;
    bool saw_refused_missing = false;
    bool saw_create_seat = false;
    bool saw_remove_vault = false;

    std::vector<std::string> records;
    auto push_record = [&](const std::string& body) { records.push_back("[" + body + "]"); };

    push_record("op |-> \"start\", outcome |-> \"init\", refusalFix |-> FALSE, leak |-> FALSE, diskOk |-> TRUE, "
                "rawSecret |-> FALSE, pemKey |-> FALSE, execGranted |-> FALSE, regSeats |-> {}, stored |-> " +
                tla_func("none", "none") + ", pending |-> " + tla_func("none", "none") + ", mintedKeys |-> " +
                tla_minted_func({}, {}, {}) + ", vaultDurable |-> " + tla_bool_func(false, false, false));

    auto observe_disk_val_with = [&](VaultStore& probe, const std::string& seat) -> std::string {
        if (reg_seats.count(seat) == 0) return "none";
        SecretBytes out;
        if (probe.unwrap_secret("", seat, "TOKEN", pq_ids.at(seat), out).ok() &&
            out.view_utf8() == val_map.at("v1")) {
            return "v1";
        }
        return "none";
    };

    auto observe_disk_val = [&](const std::string& seat) -> std::string {
        if (reg_seats.count(seat) == 0) return "none";
        VaultStore probe(work_root.string());
        if (!probe.load().ok()) return "none";
        return observe_disk_val_with(probe, seat);
    };

    auto observe_pending_val = [&](const std::string& seat) -> std::string {
        return store.has_pending_for(seat, "TOKEN") ? "v1" : "none";
    };

    auto observe_minted_keys_with = [&](const VaultStore& probe, const std::string& seat) -> std::set<std::string> {
        if (auto it = faulty_minted_override.find(seat); it != faulty_minted_override.end()) {
            return it->second;
        }
        std::set<std::string> keys;
        if (reg_seats.count(seat) == 0) return keys;
        for (const auto& mk : probe.public_keys(seat)) {
            switch (mk.scope) {
            case KeyScope::primary: keys.insert("ID"); break;
            case KeyScope::mas: keys.insert("ID_MAS"); break;
            case KeyScope::signing: keys.insert("SIGN"); break;
            }
        }
        return keys;
    };

    auto observe_minted_keys = [&](const std::string& seat) -> std::set<std::string> {
        if (auto it = faulty_minted_override.find(seat); it != faulty_minted_override.end()) {
            return it->second;
        }
        if (reg_seats.count(seat) == 0) return {};
        VaultStore probe(work_root.string());
        if (!probe.load().ok()) return {};
        return observe_minted_keys_with(probe, seat);
    };

    auto observe_vault_durable = [&](const std::string& seat) -> bool {
        std::error_code file_ec;
        return fs_std::is_regular_file(work_root / "seats" / (seat + ".nv2"), file_ec);
    };

    auto emit_state = [&](const std::string& op_fields, const std::string& outcome, bool set_refusal,
                          bool refusal_fix, bool leak, bool raw_sec, bool pem_key) {
        if (set_refusal) last_refusal_fix = refusal_fix;
        VaultStore probe(work_root.string());
        const bool probe_ok = !reg_seats.empty() && probe.load().ok();
        const std::string s_admin = probe_ok ? observe_disk_val_with(probe, "admin") : "none";
        const std::string s_alice = probe_ok ? observe_disk_val_with(probe, "alice") : "none";
        const std::string p_admin = observe_pending_val("admin");
        const std::string p_alice = observe_pending_val("alice");
        const auto m_admin = probe_ok ? observe_minted_keys_with(probe, "admin") : std::set<std::string>{};
        const auto m_alice = probe_ok ? observe_minted_keys_with(probe, "alice") : std::set<std::string>{};
        const auto m_bob = probe_ok ? observe_minted_keys_with(probe, "bob") : std::set<std::string>{};
        const bool d_admin = observe_vault_durable("admin");
        const bool d_alice = observe_vault_durable("alice");
        const bool d_bob = observe_vault_durable("bob");
        push_record(op_fields + ", outcome |-> \"" + outcome + "\", refusalFix |-> " + walk::boolean(last_refusal_fix) +
                    ", leak |-> " + walk::boolean(leak) + ", diskOk |-> " + walk::boolean(disk_ok) +
                    ", rawSecret |-> " + walk::boolean(raw_sec) + ", pemKey |-> " + walk::boolean(pem_key) +
                    ", execGranted |-> " + walk::boolean(last_exec_granted) + ", regSeats |-> " + tla_set(reg_seats) +
                    ", stored |-> " + tla_func(s_admin, s_alice) + ", pending |-> " + tla_func(p_admin, p_alice) +
                    ", mintedKeys |-> " + tla_minted_func(m_admin, m_alice, m_bob) + ", vaultDurable |-> " +
                    tla_bool_func(d_admin, d_alice, d_bob));
    };

    auto can_remove_vault = [&](const std::string& seat) -> bool {
        return reg_seats.count(seat) > 0 && observe_vault_durable(seat) && observe_minted_keys(seat).empty() &&
               observe_disk_val(seat) == "none" && !store.has_pending_for(seat, "TOKEN");
    };

    auto can_accept_seat = [&](const std::string& seat) -> bool {
        return reg_seats.count(seat) > 0 &&
               (store.has_pending_for(seat, "TOKEN") || removed_vault.count(seat) == 0);
    };

    walk::Random rnd(args.seed);
    static constexpr const char* kSeats[2] = {"admin", "alice"};

    for (int step = 0; step < args.steps; ++step) {
        if (fault_missing && !missing_fault_injected) {
            std::string missing_seat;
            for (const char* s : kSeats) {
                if (reg_seats.count(s) > 0 && !observe_vault_durable(s)) {
                    missing_seat = s;
                    break;
                }
            }
            if (!missing_seat.empty()) {
                Status ms = store.mint_identity_keys(missing_seat, pq_ids.at(missing_seat), "ml-dsa-65+ed25519");
                if (!ms.ok()) {
                    missing_fault_injected = true;
                    std::set<std::string> fake_keys{"ID", "SIGN"};
                    if (seat_owners[missing_seat] == "glenn") fake_keys.insert("ID_MAS");
                    faulty_minted_override[missing_seat] = std::move(fake_keys);
                    emit_state("op |-> \"mint\", seat |-> \"" + missing_seat + "\", alg |-> \"mldsa65_ed25519\"",
                               "minted", true, false, false, false, false);
                    continue;
                }
            }
        }

        // Pick a valid operation in the current state so trace exercises all transitions deeply.
        if (!fault_classic && !fault_drop && !fault_missing) {
            if (saw_create_seat && !saw_remove_vault) {
                for (const char* s : kSeats) {
                    if (can_remove_vault(s)) {
                        std::error_code rem_ec;
                        fs_std::remove(work_root / "seats" / (std::string(s) + ".nv2"), rem_ec);
                        removed_vault.insert(s);
                        saw_remove_vault = true;
                        emit_state(std::string("op |-> \"remove_vault\", seat |-> \"") + s + "\"",
                                   "vault_removed", true, false, false, false, false);
                        continue;
                    }
                }
            }
            if (saw_remove_vault && !saw_refused_missing && disk_ok) {
                for (const char* s : kSeats) {
                    if (reg_seats.count(s) > 0 && !observe_vault_durable(s)) {
                        Status ms = store.mint_identity_keys(s, pq_ids.at(s), "ml-dsa-65+ed25519");
                        if (ms.code == ErrorCode::missing_key || ms.code == ErrorCode::tampered_or_corrupt) {
                            saw_refused_missing = true;
                            emit_state(std::string("op |-> \"mint\", seat |-> \"") + s +
                                           "\", alg |-> \"mldsa65_ed25519\"",
                                       "refused_missing", true, false, false, false, false);
                            continue;
                        }
                    }
                }
            }
        }
        const unsigned pick = rnd.below(11);
        std::string accept_seat;
        if (pick == 3 && !reg_seats.empty()) {
            const std::string first =
                kSeats[reg_seats.count("admin") && (!reg_seats.count("alice") || rnd.below(2) == 0) ? 0 : 1];
            const std::string second = (first == "admin") ? "alice" : "admin";
            if (can_accept_seat(first)) accept_seat = first;
            else if (can_accept_seat(second)) accept_seat = second;
        }
        std::string removable_seat;
        if (pick == 8) {
            for (const char* s : kSeats) {
                if (can_remove_vault(s)) {
                    removable_seat = s;
                    break;
                }
            }
        }

        if (pick == 0) {
            disk_ok = !disk_ok;
            emit_state("op |-> \"disk\"", "disk", false, false, false, false, false);
        } else if (pick <= 2 && reg_seats.size() < 2) {
            const std::string seat = kSeats[reg_seats.empty() ? rnd.below(2) : (reg_seats.count("admin") ? 1 : 0)];
            const std::string owner = (seat == "admin" || rnd.below(2) == 0) ? "glenn" : "patrick";
            const std::string rec_id = (seat == "admin") ? "pq1" : "pq2";
            const bool use_create = disk_ok && !fault_classic && !fault_missing && (!saw_create_seat || rnd.below(2) == 0);
            if (use_create) {
                PqIdentity created_id;
                Status cs =
                    store.create_seat_identity(seat, seat, parse_owner(owner), created_id, seat == "admin", false);
                if (cs.ok()) {
                    pq_ids[seat] = std::move(created_id);
                    reg_seats.insert(seat);
                    seat_owners[seat] = owner;
                    saw_create_seat = true;
                    emit_state("op |-> \"create_seat\", seat |-> \"" + seat + "\", rec |-> \"" + rec_id +
                                   "\", owner |-> \"" + owner + "\"",
                               "ok", true, false, false, false, false);
                    continue;
                }
            }
            const bool try_classic = !fault_missing && ((rnd.below(4) == 0) || (fault_classic && !classic_fault_injected));
            const std::string actual_rec_id = try_classic ? "cl1" : rec_id;
            const std::string rec_str = try_classic ? rec_classic : pq_ids.at(seat).pub.bech32;
            Status s = store.register_seat(seat, seat, parse_owner(owner), rec_str, seat == "admin", false);
            if (try_classic && fault_classic) {
                classic_fault_injected = true;
                // Faulty walk logs accepting a classic recipient while still tracking seat so further steps emit cleanly
                (void)store.register_seat(seat, seat, parse_owner(owner), pq_ids.at(seat).pub.bech32, seat == "admin",
                                          false);
                reg_seats.insert(seat);
                seat_owners[seat] = owner;
                emit_state("op |-> \"register\", seat |-> \"" + seat + "\", rec |-> \"" + actual_rec_id +
                               "\", owner |-> \"" + owner + "\"",
                           "ok", true, false, false, false, false);
            } else if (s.ok()) {
                reg_seats.insert(seat);
                seat_owners[seat] = owner;
                emit_state("op |-> \"register\", seat |-> \"" + seat + "\", rec |-> \"" + actual_rec_id +
                               "\", owner |-> \"" + owner + "\"",
                           "ok", true, false, false, false, false);
            } else {
                emit_state("op |-> \"register\", seat |-> \"" + seat + "\", rec |-> \"" + actual_rec_id +
                               "\", owner |-> \"" + owner + "\"",
                           "refused_pq", true, false, false, false, false);
            }
        } else if (pick == 3 && !accept_seat.empty()) {
            const std::string& seat = accept_seat;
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
                               outcome, true, false, false, false, false);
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
                emit_state("op |-> \"unwrap\", caller |-> \"" + caller + "\", seat |-> \"" + target +
                               "\", secret |-> \"TOKEN\"",
                           "ok", true, false, false, false, false);
            } else {
                const bool has_diag =
                    !us.seat.empty() && !us.expected_recipient.empty() && !us.fix.empty();
                emit_state("op |-> \"unwrap\", caller |-> \"" + caller + "\", seat |-> \"" + target +
                               "\", secret |-> \"TOKEN\"",
                           "refused_seat_mismatch", true, has_diag, false, false, false);
            }
        } else if (pick == 6 && !reg_seats.empty() && disk_ok) {
            std::string seat;
            if (!saw_refused_missing) {
                for (const char* s : kSeats) {
                    if (reg_seats.count(s) > 0 && !observe_vault_durable(s)) {
                        seat = s;
                        break;
                    }
                }
            }
            if (seat.empty()) {
                seat = reg_seats.count("admin") && (!reg_seats.count("alice") || rnd.below(2) == 0) ? "admin" : "alice";
            }
            const bool already_minted = !store.public_keys(seat).empty();
            const bool force_pq_for_missing = (!saw_refused_missing && !observe_vault_durable(seat));
            const bool try_classic_alg = !force_pq_for_missing && (already_minted || rnd.below(4) == 0);
            const std::string alg = try_classic_alg ? "ed25519" : "ml-dsa-65+ed25519";
            Status ms = store.mint_identity_keys(seat, pq_ids.at(seat), alg);
            std::string outcome = "refused_pq";
            if (ms.ok()) {
                outcome = "minted";
            } else if (ms.code == ErrorCode::missing_key || ms.code == ErrorCode::tampered_or_corrupt) {
                outcome = "refused_missing";
                saw_refused_missing = true;
            }
            emit_state("op |-> \"mint\", seat |-> \"" + seat + "\", alg |-> \"" +
                           (try_classic_alg ? "ed25519_only" : "mldsa65_ed25519") + "\"",
                       outcome, true, false, false, false, false);
        } else if (pick == 7 && !reg_seats.empty()) {
            const std::string caller = kSeats[rnd.below(2)];
            if (reg_seats.count(caller) == 0) {
                const std::string owner = (caller == "admin") ? "glenn" : "patrick";
                const std::string rec_id = (caller == "admin") ? "pq1" : "pq2";
                const bool use_create = disk_ok && !fault_classic && !fault_missing && (!saw_create_seat || rnd.below(2) == 0);
                if (use_create) {
                    PqIdentity created_id;
                    Status cs = store.create_seat_identity(caller, caller, parse_owner(owner), created_id,
                                                           caller == "admin", false);
                    if (cs.ok()) {
                        pq_ids[caller] = std::move(created_id);
                        reg_seats.insert(caller);
                        seat_owners[caller] = owner;
                        saw_create_seat = true;
                        emit_state("op |-> \"create_seat\", seat |-> \"" + caller + "\", rec |-> \"" + rec_id +
                                       "\", owner |-> \"" + owner + "\"",
                                   "ok", true, false, false, false, false);
                        continue;
                    }
                }
                Status rs = store.register_seat(caller, caller, parse_owner(owner), pq_ids.at(caller).pub.bech32,
                                                caller == "admin", false);
                if (rs.ok()) {
                    reg_seats.insert(caller);
                    seat_owners[caller] = owner;
                }
                emit_state("op |-> \"register\", seat |-> \"" + caller + "\", rec |-> \"" + rec_id +
                               "\", owner |-> \"" + owner + "\"",
                           "ok", true, false, false, false, false);
            } else {
                Status es = store.authorize_secrets_exec(caller);
                last_exec_granted = es.ok();
                emit_state("op |-> \"exec\", caller |-> \"" + caller + "\"",
                           es.ok() ? "exec_ok" : "refused_exec", true, false, false, false, false);
            }
        } else if (pick == 8 && !removable_seat.empty()) {
            std::error_code rem_ec;
            fs_std::remove(work_root / "seats" / (removable_seat + ".nv2"), rem_ec);
            removed_vault.insert(removable_seat);
            saw_remove_vault = true;
            emit_state("op |-> \"remove_vault\", seat |-> \"" + removable_seat + "\"",
                       "vault_removed", true, false, false, false, false);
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
