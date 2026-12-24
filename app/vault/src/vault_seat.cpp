#include "nexus/vault/vault.h"
#include "nexus/vault/fs.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <set>
#include <sstream>


namespace nexus::app::vault {
namespace {

std::string upper_ident(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c >= 'a' && c <= 'z') out.push_back(static_cast<char>(c - 'a' + 'A'));
        else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
        else out.push_back('_');
    }
    return out;
}

bool contains_ctrl_or_tab(std::string_view s) {
    for (unsigned char c : s) {
        if (c == '\t' || c == '\n' || c == '\r' || c == '\0') return true;
    }
    return false;
}

std::string primary_key_name(std::string_view seat_or_ai) {
    return "ID_" + upper_ident(seat_or_ai);
}

std::string mas_key_name(std::string_view seat_or_ai) {
    return "ID_" + upper_ident(seat_or_ai) + "_MAS";
}

bool is_mas_key_name(std::string_view key_name) {
    return key_name.size() > 4 && key_name.substr(key_name.size() - 4) == "_MAS";
}

} // namespace

VaultStore::VaultStore(std::string root_dir) : root_dir_(std::move(root_dir)) {}

std::string VaultStore::seat_file_path(std::string_view seat) const {
    return root_dir_ + "/seats/" + std::string(seat) + ".nv2";
}

std::string VaultStore::key_file_path(std::string_view seat) const {
    return root_dir_ + "/keys/" + std::string(seat) + ".nxkey";
}

std::string VaultStore::registry_path() const { return root_dir_ + "/registry.nvmeta"; }

std::string VaultStore::registry_lock_path() const { return root_dir_ + "/registry.lock"; }

std::string VaultStore::staging_lock_path() const { return root_dir_ + "/staging.lock"; }

std::string VaultStore::intent_file_path(std::string_view seat) const {
    return root_dir_ + "/intents/" + std::string(seat) + ".intent";
}

std::string VaultStore::lock_path(std::string_view seat) const {
    return root_dir_ + "/seats/" + std::string(seat) + ".lock";
}

void VaultStore::record_audit(AuditEvent ev) {
    if (audit_.size() >= 1024) audit_.erase(audit_.begin());
    audit_.push_back(std::move(ev));
}

Status VaultStore::load() {
    Status s = fs::ensure_private_dir(root_dir_);
    if (!s.ok()) return s;
    s = fs::ensure_private_dir(root_dir_ + "/seats");
    if (!s.ok()) return s;
    s = fs::ensure_private_dir(root_dir_ + "/keys");
    if (!s.ok()) return s;

    std::string raw;
    Status rs = fs::secure_read_public_file(registry_path(), 1024u * 1024u, raw);
    if (rs.code == ErrorCode::missing_key) return Status::success();
    if (!rs.ok()) return rs;

    std::map<std::string, SeatRecord, std::less<>> loaded_seats;
    std::string loaded_rec;
    std::set<std::string> seen_ai;
    std::set<std::string> seen_recipients;

    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::size_t start = 0;
        while (start <= line.size()) {
            std::size_t tab = line.find('\t', start);
            if (tab == std::string::npos) {
                f.push_back(line.substr(start));
                break;
            }
            f.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        if (f[0] == "R" && f.size() == 2) {
            if (!f[1].empty()) {
                Status vs = validate_pq_recipient(f[1], nullptr, "recovery");
                if (!vs.ok()) return vs;
                loaded_rec = f[1];
            }
        } else if (f[0] == "S" && f.size() == 7) {
            if (!is_valid_seat_name(f[1]) || f[2].empty()) {
                return Status::fail(ErrorCode::tampered_or_corrupt, "corrupt seat entry in registry");
            }
            Status vs = validate_pq_recipient(f[6], nullptr, f[1]);
            if (!vs.ok()) return vs;
            if (!seen_ai.insert(f[2]).second) {
                return Status::fail(ErrorCode::duplicate_seat, "duplicate AI seat in registry: " + f[2], f[1]);
            }
            if (!seen_recipients.insert(f[6]).second) {
                return Status::fail(ErrorCode::duplicate_recipient, "duplicate PQ recipient in registry", f[1], {},
                                    f[6]);
            }
            SeatRecord rec;
            rec.seat = f[1];
            rec.ai_name = f[2];
            rec.owner = parse_owner(f[3]);
            rec.is_admin = (f[4] == "1");
            rec.is_server = (f[5] == "1");
            rec.pq_recipient = f[6];
            loaded_seats.emplace(rec.seat, std::move(rec));
        } else if (f[0] == "K" && f.size() == 7) {
            auto it = loaded_seats.find(f[1]);
            if (it == loaded_seats.end()) {
                return Status::fail(ErrorCode::tampered_or_corrupt, "minted key references unknown seat " + f[1]);
            }
            MintedKeyPublic mk;
            mk.key_name = f[2];
            mk.scope = (f[3] == "mas") ? KeyScope::mas : KeyScope::primary;
            mk.algorithm = f[4];
            mk.fingerprint = f[5];
            mk.public_line = f[6];
            if (mk.algorithm != crypto::kHybridSshKeyAlg) {
                return Status::fail(ErrorCode::classical_algorithm_refused,
                                    "refusing non-PQ minted key algorithm in registry: " + mk.algorithm, f[1]);
            }
            if (mk.scope == KeyScope::mas && it->second.owner != Owner::glenn) {
                return Status::fail(ErrorCode::owner_scope_denied, "registry contains _MAS key for non-glenn owner",
                                    f[1]);
            }
            it->second.minted_keys.push_back(std::move(mk));
            it->second.has_vault_file = true;
        } else if (f[0] == "V" && f.size() >= 2) {
            auto it = loaded_seats.find(f[1]);
            if (it == loaded_seats.end()) {
                return Status::fail(ErrorCode::tampered_or_corrupt, "vault marker references unknown seat " + f[1]);
            }
            it->second.has_vault_file = true;
        } else {
            return Status::fail(ErrorCode::tampered_or_corrupt, "unrecognized line in vault registry");
        }
    }
    // Also detect existing .nv2 files on disk for registries saved before V markers were recorded.
    std::error_code ec;
    for (auto& [sname, srec] : loaded_seats) {
        if (std::filesystem::is_regular_file(seat_file_path(sname), ec)) {
            srec.has_vault_file = true;
        }
    }
    seats_ = std::move(loaded_seats);
    recovery_recipient_ = std::move(loaded_rec);
    return recover_intents();
}

Status VaultStore::save_registry_unlocked() {
    Status ds = fs::ensure_private_dir(root_dir_);
    if (!ds.ok()) return ds;
    std::ostringstream oss;
    oss << "# nexus-vault-registry-v2\n";
    if (!recovery_recipient_.empty()) oss << "R\t" << recovery_recipient_ << "\n";
    for (const auto& [seat_name, rec] : seats_) {
        oss << "S\t" << rec.seat << "\t" << rec.ai_name << "\t" << owner_name(rec.owner) << "\t"
            << (rec.is_admin ? "1" : "0") << "\t" << (rec.is_server ? "1" : "0") << "\t" << rec.pq_recipient << "\n";
        if (rec.has_vault_file) {
            oss << "V\t" << rec.seat << "\t1\n";
        }
        for (const auto& mk : rec.minted_keys) {
            oss << "K\t" << rec.seat << "\t" << mk.key_name << "\t"
                << (mk.scope == KeyScope::mas ? "mas" : "primary") << "\t" << mk.algorithm << "\t" << mk.fingerprint
                << "\t" << mk.public_line << "\n";
        }
    }
    const std::string body = oss.str();
    return fs::durable_replace(registry_path(), body.data(), body.size());
}

Status VaultStore::save_registry() {
    Status ds = fs::ensure_private_dir(root_dir_);
    if (!ds.ok()) return ds;
    fs::SlotLock reg_lock;
    Status ls = fs::SlotLock::acquire(registry_lock_path(), reg_lock);
    if (!ls.ok()) return ls;
    return save_registry_unlocked();
}

namespace {

// A failure after the commit point of a rekey or mint: the new seat file is live but may not be durable. The intent and
// the staged files are kept, and the next load() (or the next write to the seat) finishes the operation.
Status committed_not_durable(Status err, std::string_view op, std::string_view seat) {
    err.message = std::string(op) + " of seat '" + std::string(seat) +
                  "' is committed but not yet durable: " + err.message;
    err.seat = std::string(seat);
    err.fix = "the intent and staged files are kept; reload the vault to finish the " + std::string(op) +
              " (do not delete " + std::string("intents/") + std::string(seat) + ".intent or the .staged files)";
    return err;
}

} // namespace

Status VaultStore::settle_pending_intent(std::string_view seat) {
    // A write must never read the seat, seal over it or clean up staged files while an earlier rekey or mint of it is
    // pending (a failure after its commit point, or another process that crashed mid-way): finish that one first.
    // Only this seat's intent and staged files are touched: the caller holds this seat's lock and no other.
    if (Status rs = recover_seat_intent(seat); !rs.ok()) return rs;
    std::error_code ec;
    const std::string ip = intent_file_path(seat);
    if (std::filesystem::exists(ip, ec) || ec) {
        return Status::fail(ErrorCode::io_error, "pending intent could not be cleared: " + ip, std::string(seat));
    }
    return Status::success();
}

Status VaultStore::recover_seat_intent(std::string_view seat_name) {
    // Rolls one seat's pending intent forward (both staged files there and whole) or back (one missing or corrupt).
    // The caller holds the seat's lock. Deletes only this seat's staged files and intent.
    namespace fs_std = std::filesystem;
    std::error_code ec;
    const std::string intent_seat(seat_name);
    const fs_std::path ip(intent_file_path(seat_name));
    const bool pending = fs_std::exists(ip, ec);
    if (ec) {
        return Status::fail(ErrorCode::io_error, "cannot check for a pending intent at " + ip.string() + ": " +
                                                     ec.message(),
                            intent_seat, {}, {}, "restore read and search permission on " + root_dir_ + "/intents",
                            ec.value());
    }
    if (!pending) return Status::success();
    std::string raw;
    Status rs = fs::secure_read_public_file(ip.string(), 65536, raw);
    if (!rs.ok()) return rs;

    std::string op, seat, new_rec;
    bool has_key = false;
    std::vector<MintedKeyPublic> minted;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("OP=", 0) == 0) op = line.substr(3);
        else if (line.rfind("SEAT=", 0) == 0) seat = line.substr(5);
        else if (line.rfind("NEW_REC=", 0) == 0) new_rec = line.substr(8);
        else if (line.rfind("HAS_KEY=", 0) == 0) has_key = (line.substr(8) == "1");
        else if (line.rfind("K\t", 0) == 0) {
            std::vector<std::string> f;
            std::size_t start = 0;
            while (start <= line.size()) {
                const std::size_t tab = line.find('\t', start);
                if (tab == std::string::npos) { f.push_back(line.substr(start)); break; }
                f.push_back(line.substr(start, tab - start));
                start = tab + 1;
            }
            if (f.size() == 7) {
                minted.push_back(MintedKeyPublic{
                    f[2], f[4], f[6], f[5], (f[3] == "mas") ? KeyScope::mas : KeyScope::primary});
            }
        }
    }
    if (seat != intent_seat) {
        return Status::fail(ErrorCode::tampered_or_corrupt,
                            "intent " + ip.string() + " names seat '" + seat + "', not '" + intent_seat + "'",
                            intent_seat, {}, {}, "inspect and remove " + ip.string() + " by hand");
    }
    auto sit = seats_.find(seat);
    if (sit == seats_.end()) {
        fs_std::remove(ip, ec);
        return Status::success();
    }
    const std::string staged_nv2 = seat_file_path(seat) + ".staged";
    const std::string staged_key = key_file_path(seat) + ".staged";

    SecretBytes nv2_bytes, key_bytes;
    // A staged file that is there but cannot be read (EACCES, EIO, EMFILE, another owner, not a regular
    // file) is no reason to roll back: once the live seat file is replaced, the staged key is the only copy of
    // the key that opens it. Only a missing file (cleaned up after the operation completed) or one read
    // whole and found corrupt rolls back; any other read failure fails the load closed and keeps every file.
    const Status nv2_read = fs::secure_read_file(staged_nv2, 16u * 1024u * 1024u, nv2_bytes, false);
    if (!nv2_read.ok() && nv2_read.code != ErrorCode::missing_key) return nv2_read;
    const bool nv2_ok = nv2_read.ok() && nv2_bytes.size() >= 40 &&
                        std::string_view(reinterpret_cast<const char*>(nv2_bytes.data()), 8) == "NXVAULT2";
    bool key_ok = true;
    if (op == "rekey" && has_key) {
        const Status key_read = fs::secure_read_file(staged_key, 16384, key_bytes, false);
        if (!key_read.ok() && key_read.code != ErrorCode::missing_key) return key_read;
        key_ok = key_read.ok() && !key_bytes.empty();
    }
    auto clear_intent_files = [&]() {
        for (const std::string& path : {staged_nv2, staged_key, ip.string()}) fs_std::remove(path, ec);
    };
    if (!nv2_ok || !key_ok) {
        clear_intent_files();
        record_audit({"recover_intent_rollback", sit->second.ai_name, seat, owner_name(sit->second.owner),
                      {op}, "rolled_back", "staged payload missing or corrupt"});
        return Status::success();
    }
    if (Status sws = fs::durable_replace(seat_file_path(seat), nv2_bytes.data(), nv2_bytes.size()); !sws.ok()) return sws;
    sit->second.has_vault_file = true;
    if (op == "rekey" && !new_rec.empty()) sit->second.pq_recipient = new_rec;
    else if (op == "mint") sit->second.minted_keys = std::move(minted);
    if (Status rws = save_registry(); !rws.ok()) return rws;
    if (op == "rekey" && has_key) {
        if (Status kws = fs::durable_replace(key_file_path(seat), key_bytes.data(), key_bytes.size()); !kws.ok()) return kws;
    }
    clear_intent_files();
    return Status::success();
}

Status VaultStore::recover_intents() {
    namespace fs_std = std::filesystem;
    std::error_code ec;
    // An intents/ directory that cannot be listed (EACCES, EMFILE, EIO) fails the load before anything is deleted:
    // read as empty, the orphan sweep below would delete a staged key that is the only copy of the key the live seat
    // file is sealed to. The same holds for seats/ and keys/: the sweep deletes only from a complete listing.
    std::vector<std::string> intent_paths;
    if (Status lst = fs::list_dir(root_dir_ + "/intents", intent_paths); !lst.ok()) return lst;
    for (const std::string& intent_path : intent_paths) {
        const fs_std::path ip(intent_path);
        if (ip.extension() != ".intent") continue;
        const std::string seat = ip.stem().string();
        if (!is_valid_seat_name(seat)) {
            return Status::fail(ErrorCode::tampered_or_corrupt, "unexpected file in the vault's intents: " + intent_path,
                                {}, {}, {}, "inspect and remove " + intent_path + " by hand");
        }
        // Each intent is settled under its seat's lock. A seat locked by another store (process) is mid-operation:
        // that store finishes or rolls back its own intent, or the next load does.
        fs::SlotLock seat_lock;
        if (Status ls = fs::SlotLock::acquire(lock_path(seat), seat_lock); !ls.ok()) {
            if (ls.code == ErrorCode::lock_busy) continue;
            return ls;
        }
        if (Status rs = recover_seat_intent(seat); !rs.ok()) return rs;
    }

    // Roll back orphan .staged files left by a crash before an intent was durable. Under the vault-wide staging lock,
    // which rekey and mint hold from staging until their intent is durable, a staged file with no intent is never an
    // in-flight operation's. If another store holds the lock, the sweep waits for a later load.
    fs::SlotLock staging;
    if (Status ls = fs::SlotLock::acquire(staging_lock_path(), staging); !ls.ok()) {
        if (ls.code == ErrorCode::lock_busy) return Status::success();
        return ls;
    }
    std::vector<std::string> sweep;
    for (const auto& [sub, suffix] : {std::pair<const char*, const char*>{"/seats", ".nv2.staged"},
                                      std::pair<const char*, const char*>{"/keys", ".nxkey.staged"}}) {
        std::vector<std::string> entries;
        if (Status lst = fs::list_dir(root_dir_ + sub, entries); !lst.ok()) return lst;
        const std::string sfx(suffix);
        for (std::string& e : entries) {
            if (fs_std::path(e).extension() != ".staged") continue;
            const std::string name = fs_std::path(e).filename().string();
            if (name.size() > sfx.size() && name.compare(name.size() - sfx.size(), sfx.size(), sfx) == 0) {
                // A seat whose intent is still there (its store holds its lock and is finishing) keeps its files.
                const std::string seat = name.substr(0, name.size() - sfx.size());
                const bool has_intent = fs_std::exists(intent_file_path(seat), ec);
                if (ec) {
                    return Status::fail(ErrorCode::io_error, "cannot check for a pending intent of seat '" + seat +
                                                                 "': " + ec.message(),
                                        seat, {}, {}, {}, ec.value());
                }
                if (has_intent) continue;
            }
            sweep.push_back(std::move(e));
        }
    }
    for (const std::string& e : sweep) fs_std::remove(e, ec);
    return Status::success();
}

Status VaultStore::set_recovery_recipient(std::string_view pq_recipient) {
    PqPublicKey pk;
    Status s = validate_pq_recipient(pq_recipient, &pk, "recovery");
    if (!s.ok()) return s;
    for (const auto& [seat, rec] : seats_) {
        if (rec.pq_recipient == pk.bech32) {
            return Status::fail(ErrorCode::duplicate_recipient,
                                "recovery recipient cannot match seat '" + seat + "' recipient", seat,
                                "distinct PQ recovery key", pk.bech32, "generate a separate recovery PQ identity");
        }
    }
    const std::string prev = recovery_recipient_;
    recovery_recipient_ = pk.bech32;
    Status ws = save_registry();
    if (!ws.ok()) {
        recovery_recipient_ = prev;
        return ws;
    }
    return Status::success();
}

Status VaultStore::register_seat(std::string_view seat, std::string_view ai_name, Owner owner,
                                 std::string_view pq_recipient, bool is_admin, bool is_server) {
    if (!is_valid_seat_name(seat) || ai_name.empty() || contains_ctrl_or_tab(ai_name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid seat or AI name", std::string(seat));
    }
    PqPublicKey pk;
    Status vs = validate_pq_recipient(pq_recipient, &pk, seat);
    if (!vs.ok()) return vs;
    if (!recovery_recipient_.empty() && pk.bech32 == recovery_recipient_) {
        return Status::fail(ErrorCode::duplicate_recipient, "seat cannot reuse the recovery PQ recipient",
                            std::string(seat), "unique seat PQ key", pk.bech32,
                            "generate a dedicated PQ identity for seat '" + std::string(seat) + "'");
    }

    if (seats_.find(seat) != seats_.end()) {
        return Status::fail(ErrorCode::duplicate_seat, "seat already registered: " + std::string(seat),
                            std::string(seat));
    }
    for (const auto& [existing_seat, rec] : seats_) {
        if (rec.ai_name == ai_name) {
            return Status::fail(ErrorCode::duplicate_seat,
                                "AI '" + std::string(ai_name) + "' already owns seat '" + existing_seat +
                                    "' (one seat per AI enforced)",
                                std::string(seat), existing_seat, std::string(seat),
                                "use existing seat '" + existing_seat + "' for AI '" + std::string(ai_name) + "'");
        }
        if (rec.pq_recipient == pk.bech32) {
            return Status::fail(ErrorCode::duplicate_recipient,
                                "PQ recipient already belongs to seat '" + existing_seat + "'", std::string(seat),
                                "unique PQ key per seat", pk.bech32,
                                "generate a distinct PQ keypair for seat '" + std::string(seat) + "'");
        }
    }

    SeatRecord rec;
    rec.seat = std::string(seat);
    rec.ai_name = std::string(ai_name);
    rec.owner = owner;
    rec.is_admin = is_admin;
    rec.is_server = is_server;
    rec.pq_recipient = pk.bech32;

    seats_.emplace(rec.seat, rec);
    Status ws = save_registry();
    if (!ws.ok()) {
        seats_.erase(std::string(seat));
        return ws;
    }
    record_audit({"register_seat", std::string(ai_name), rec.seat, owner_name(owner), {pk.bech32}, "ok", ""});
    return Status::success();
}

Status VaultStore::create_seat_identity(std::string_view seat, std::string_view ai_name, Owner owner,
                                        PqIdentity& identity_out, bool is_admin, bool is_server) {
    if (!is_valid_seat_name(seat) || ai_name.empty() || contains_ctrl_or_tab(ai_name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid seat or AI name", std::string(seat));
    }
    if (seats_.find(seat) != seats_.end()) {
        return Status::fail(ErrorCode::duplicate_seat, "seat already registered: " + std::string(seat),
                            std::string(seat));
    }
    for (const auto& [existing_seat, rec] : seats_) {
        if (rec.ai_name == ai_name) {
            return Status::fail(ErrorCode::duplicate_seat,
                                "AI '" + std::string(ai_name) + "' already owns seat '" + existing_seat +
                                    "' (one seat per AI enforced)",
                                std::string(seat), existing_seat, std::string(seat),
                                "use existing seat '" + existing_seat + "' for AI '" + std::string(ai_name) + "'");
        }
    }
    Status ds = fs::ensure_private_dir(root_dir_ + "/keys");
    if (!ds.ok()) return ds;
    ds = fs::ensure_private_dir(root_dir_ + "/seats");
    if (!ds.ok()) return ds;

    PqIdentity id;
    Status gs = generate_pq_identity(id);
    if (!gs.ok()) return gs;

    // Write key and initial empty seat vault durably BEFORE committing registry.nvmeta (C13):
    // a crash at any point before save_registry() leaves the seat unregistered so the next boot
    // recreates it cleanly instead of bricking with missing_key.
    const std::string encoded = encode_private_identity(id);
    Status ws = fs::durable_replace(key_file_path(seat), encoded.data(), encoded.size());
    if (!ws.ok()) return ws;

    VaultPayload empty;
    std::vector<PqPublicKey> recs{id.pub};
    if (!recovery_recipient_.empty()) {
        PqPublicKey rpk;
        if (validate_pq_recipient(recovery_recipient_, &rpk).ok()) recs.push_back(std::move(rpk));
    }
    std::vector<std::uint8_t> blob;
    Status ss = seal_vault_v2(seat, recs, empty, blob, 256);
    if (!ss.ok()) return ss;
    Status sds = fs::durable_replace(seat_file_path(seat), blob.data(), blob.size());
    if (!sds.ok()) return sds;

    SeatRecord rec;
    rec.seat = std::string(seat);
    rec.ai_name = std::string(ai_name);
    rec.owner = owner;
    rec.is_admin = is_admin;
    rec.is_server = is_server;
    rec.pq_recipient = id.pub.bech32;
    rec.has_vault_file = true;
    seats_.emplace(rec.seat, rec);
    Status rs = save_registry();
    if (!rs.ok()) {
        seats_.erase(std::string(seat));
        return rs;
    }
    record_audit({"register_seat", std::string(ai_name), rec.seat, owner_name(owner), {id.pub.bech32}, "ok", ""});
    identity_out = std::move(id);
    return Status::success();
}

Status VaultStore::set_seat_admin(std::string_view seat, bool is_admin) {
    if (!is_valid_seat_name(seat)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid seat name", std::string(seat));
    }
    auto it = seats_.find(std::string(seat));
    if (it == seats_.end()) {
        return Status::fail(ErrorCode::unknown_seat, "unknown vault seat '" + std::string(seat) + "'",
                            std::string(seat));
    }
    if (it->second.is_server && is_admin) {
        return Status::fail(ErrorCode::invalid_argument, "server seat cannot be marked admin", std::string(seat));
    }
    if (it->second.is_admin == is_admin) return Status::success();
    const bool prev = it->second.is_admin;
    it->second.is_admin = is_admin;
    Status rs = save_registry();
    if (!rs.ok()) {
        it->second.is_admin = prev;
        return rs;
    }
    record_audit({"set_seat_admin", it->second.ai_name, it->second.seat, owner_name(it->second.owner),
                  {it->second.pq_recipient}, is_admin ? "admin" : "member", ""});
    return Status::success();
}

Status VaultStore::load_local_identity(std::string_view seat, PqIdentity& identity_out) const {
    if (Status us = check_seat_usable(seat); !us.ok()) return us;
    if (!is_valid_seat_name(seat)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid seat name", std::string(seat));
    }
    const SeatRecord* rec = find_seat(seat);
    if (!rec) {
        return Status::fail(ErrorCode::unknown_seat, "unknown vault seat '" + std::string(seat) + "'",
                            std::string(seat), {}, {}, "register seat '" + std::string(seat) + "' before opening it");
    }
    SecretBytes raw;
    Status rs = fs::secure_read_file(key_file_path(seat), 16384, raw, true);
    if (!rs.ok()) {
        return Status::fail(ErrorCode::missing_key,
                            "missing or unreadable local key for seat '" + std::string(seat) + "': " + rs.message,
                            std::string(seat), rec->pq_recipient, {},
                            "restore 0600 private key at " + key_file_path(seat) +
                                ", or rekey seat '" + std::string(seat) + "' with the recovery key",
                            rs.os_error);
    }
    PqIdentity parsed;
    Status ds = decode_private_identity(raw.view_utf8(), parsed);
    if (!ds.ok()) return ds;
    if (parsed.pub.bech32 != rec->pq_recipient) {
        return Status::fail(ErrorCode::registry_drift,
                            "local key on disk does not match registry recipient for seat '" + std::string(seat) + "'",
                            std::string(seat), rec->pq_recipient, parsed.pub.bech32,
                            "restore key matching " + rec->pq_recipient + " at " + key_file_path(seat) +
                                " or rekey seat '" + std::string(seat) + "' to " + parsed.pub.bech32);
    }
    identity_out = std::move(parsed);
    return Status::success();
}

const SeatRecord* VaultStore::find_seat(std::string_view seat) const noexcept {
    auto it = seats_.find(seat);
    return (it == seats_.end()) ? nullptr : &it->second;
}

std::vector<SeatRecord> VaultStore::list_seats() const {
    std::vector<SeatRecord> out;
    out.reserve(seats_.size());
    for (const auto& [k, v] : seats_) {
        (void)k;
        out.push_back(v);
    }
    return out;
}

void VaultStore::mark_seat_unusable(std::string_view seat, std::string reason) {
    unusable_seats_[std::string(seat)] = reason;
    record_audit({"seat_unusable", std::string(seat), std::string(seat), "", {}, "refused", std::move(reason)});
}

Status VaultStore::check_seat_usable(std::string_view seat) const {
    if (auto uit = unusable_seats_.find(seat); uit != unusable_seats_.end()) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "seat '" + std::string(seat) + "' is unusable: " + uit->second, std::string(seat));
    }
    return Status::success();
}

Status VaultStore::verify_seat_identity(std::string_view caller_ai, std::string_view target_seat,
                                        const PqIdentity& identity, SeatRecord* record_out) const {
    if (Status us = check_seat_usable(target_seat); !us.ok()) return us;
    const SeatRecord* rec = find_seat(target_seat);
    if (!rec) {
        std::string known;
        for (const auto& [s, r] : seats_) {
            (void)r;
            if (!known.empty()) known += ", ";
            known += s;
        }
        return Status::fail(ErrorCode::unknown_seat,
                            "seat '" + std::string(target_seat) + "' is not registered (known seats: " +
                                (known.empty() ? std::string("none") : known) + ")",
                            std::string(target_seat), {}, identity.pub.bech32,
                            "register or select one of the existing vault seats");
    }
    if (!caller_ai.empty() && caller_ai != rec->ai_name) {
        return Status::fail(ErrorCode::seat_mismatch,
                            "caller AI '" + std::string(caller_ai) + "' cannot access vault seat '" +
                                std::string(target_seat) + "' (belongs to AI '" + rec->ai_name + "')",
                            std::string(target_seat), rec->pq_recipient, identity.pub.bech32,
                            "run as AI '" + rec->ai_name + "' with seat '" + std::string(target_seat) + "'");
    }
    if (identity.pub.bech32 != rec->pq_recipient) {
        return Status::fail(ErrorCode::seat_mismatch,
                            "PQ key mismatch for seat '" + std::string(target_seat) + "'",
                            std::string(target_seat), rec->pq_recipient, identity.pub.bech32,
                            "present the PQ identity matching " + rec->pq_recipient + " for seat '" +
                                std::string(target_seat) + "', or rekey the seat using the recovery PQ identity");
    }
    if (record_out) *record_out = *rec;
    return Status::success();
}

Status VaultStore::load_seat_payload(std::string_view caller_ai, std::string_view target_seat,
                                     const PqIdentity& identity, VaultPayload& out,
                                     bool allow_uninitialized_empty) const {
    SeatRecord rec;
    Status vs = verify_seat_identity(caller_ai, target_seat, identity, &rec);
    if (!vs.ok()) return vs;

    SecretBytes raw_blob;
    Status rs = fs::secure_read_file(seat_file_path(target_seat), 16u * 1024u * 1024u, raw_blob, true);
    if (rs.code == ErrorCode::missing_key) {
        if (rec.has_vault_file || !rec.minted_keys.empty()) {
            return Status::fail(ErrorCode::tampered_or_corrupt,
                                "encrypted seat vault file missing for initialized seat '" + std::string(target_seat) + "'",
                                std::string(target_seat), rec.pq_recipient, identity.pub.bech32,
                                "restore seat vault file from backup; refusing silent empty gen-1 reseal");
        }
        if (allow_uninitialized_empty) {
            out = VaultPayload{};
            return Status::success();
        }
        return Status::fail(ErrorCode::missing_key,
                            "vault file not yet initialized for seat '" + std::string(target_seat) + "'",
                            std::string(target_seat), rec.pq_recipient, identity.pub.bech32,
                            "store an initial secret or create seat identity first");
    }
    if (!rs.ok()) return rs;

    std::vector<std::uint8_t> blob(raw_blob.data(), raw_blob.data() + raw_blob.size());
    std::vector<std::string> hdr_recs;
    Status os = open_vault_v2(blob, target_seat, identity, out, &hdr_recs);
    if (!os.ok()) return os;
    if (std::find(hdr_recs.begin(), hdr_recs.end(), rec.pq_recipient) == hdr_recs.end()) {
        return Status::fail(ErrorCode::registry_drift,
                            "vault file recipients for seat '" + std::string(target_seat) +
                                "' drifted from registry recipient",
                            std::string(target_seat), rec.pq_recipient, identity.pub.bech32,
                            "rekey seat '" + std::string(target_seat) + "' to match registry recipient " +
                                rec.pq_recipient);
    }
    return Status::success();
}

Status VaultStore::upsert_seat_payload(std::string_view seat, std::string_view name, const SecretBytes& value,
                                       bool is_key_seed, const PqIdentity& identity, std::size_t symmetric_bits) {
    if (symmetric_bits != 256) {
        return Status::fail(ErrorCode::weak_cipher_refused,
                            "symmetric cipher bit width " + std::to_string(symmetric_bits) +
                                " refused; post-quantum vault requires 256-bit AEAD",
                            std::string(seat), "256-bit AEAD", std::to_string(symmetric_bits) + "-bit",
                            "seal with 256-bit ChaCha20-Poly1305");
    }
    SeatRecord rec;
    Status vs = verify_seat_identity({}, seat, identity, &rec);
    if (!vs.ok()) return vs;

    fs::SlotLock lock;
    Status ls = fs::SlotLock::acquire(lock_path(seat), lock);
    if (!ls.ok()) return ls;

    // Finish a pending rekey or mint before reading the payload, and check the identity against the registry it
    // leaves: sealing a payload read before a rekey's roll-forward to the recipient read before it would overwrite
    // the rekeyed seat file with one the (now replaced) local key no longer opens.
    if (Status ps = settle_pending_intent(seat); !ps.ok()) return ps;
    vs = verify_seat_identity({}, seat, identity, &rec);
    if (!vs.ok()) return vs;

    VaultPayload payload;
    Status load_s = load_seat_payload(rec.ai_name, seat, identity, payload, /*allow_uninitialized_empty=*/true);
    if (!load_s.ok()) return load_s;
    if (is_key_seed) {
        payload.key_seeds[std::string(name)] = value;
    } else {
        payload.secrets[std::string(name)] = value;
    }
    ++payload.generation;

    std::vector<std::string> rec_strs{rec.pq_recipient};
    if (!recovery_recipient_.empty()) rec_strs.push_back(recovery_recipient_);
    std::vector<PqPublicKey> parsed_recs;
    Status rvs = validate_pq_recipients(rec_strs, &parsed_recs, seat);
    if (!rvs.ok()) return rvs;

    std::vector<std::uint8_t> blob;
    Status ss = seal_vault_v2(seat, parsed_recs, payload, blob, symmetric_bits);
    if (!ss.ok()) return ss;

    Status drs = fs::durable_replace(seat_file_path(seat), blob.data(), blob.size());
    if (!drs.ok()) return drs;
    if (auto it = seats_.find(seat); it != seats_.end() && !it->second.has_vault_file) {
        it->second.has_vault_file = true;
        (void)save_registry();
    }
    return Status::success();
}

Status VaultStore::accept_secret(std::string_view seat, std::string_view name, const SecretBytes& value,
                                   const PqIdentity& seat_key, std::size_t symmetric_bits) {
    if (!is_valid_secret_name(name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid secret name", std::string(seat));
    }
    if (value.empty() || value.size() > 65536) {
        return Status::fail(ErrorCode::invalid_argument, "secret value must be non-empty and <= 64 KiB",
                            std::string(seat));
    }
    if (symmetric_bits != 256) {
        return Status::fail(ErrorCode::weak_cipher_refused,
                            "128-bit or non-256-bit symmetric key refused under post-quantum policy",
                            std::string(seat), "256-bit AEAD", std::to_string(symmetric_bits) + "-bit",
                            "use 256-bit encryption");
    }
    SeatRecord rec;
    Status vs = verify_seat_identity({}, seat, seat_key, &rec);
    if (!vs.ok()) return vs;

    Status ws = upsert_seat_payload(seat, name, value, false, seat_key, symmetric_bits);
    if (ws.ok()) {
        // Clear any earlier held entry for same (seat, name)
        pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                      [&](const PendingSecret& p) {
                                          return !p.is_key_seed && p.seat == seat && p.name == name;
                                      }),
                       pending_.end());
        record_audit({"accept_secret", rec.ai_name, rec.seat, owner_name(rec.owner), {std::string(name)}, "stored", ""});
        if (secret_observer_) secret_observer_(name, value);
        return Status::success();
    }
    if (ws.code == ErrorCode::io_error || ws.code == ErrorCode::lock_busy) {
        bool updated = false;
        for (auto& p : pending_) {
            if (!p.is_key_seed && p.seat == seat && p.name == name) {
                p.value = value;
                updated = true;
                break;
            }
        }
        if (!updated) pending_.push_back({std::string(seat), std::string(name), value, false});
        if (secret_observer_) secret_observer_(name, value);
        record_audit({"accept_secret", rec.ai_name, rec.seat, owner_name(rec.owner), {std::string(name)},
                      "held_pending_durability", ws.message});
        return Status::fail(ErrorCode::held_pending_durability,
                            "secret held in memory pending durable write (" + ws.message + ")", std::string(seat), {},
                            {}, "call flush_pending once vault storage recovers", ws.os_error);
    }
    return ws;
}

Status VaultStore::flush_pending(const std::map<std::string, PqIdentity>& seat_keys, std::size_t* flushed_out) {
    if (flushed_out) *flushed_out = 0;
    std::vector<PendingSecret> remaining;
    Status last_err;
    for (auto& item : pending_) {
        auto kit = seat_keys.find(item.seat);
        if (kit == seat_keys.end()) {
            last_err = Status::fail(ErrorCode::missing_key, "no identity provided to flush held secret for seat",
                                    item.seat);
            remaining.push_back(std::move(item));
            continue;
        }
        Status ws = upsert_seat_payload(item.seat, item.name, item.value, item.is_key_seed, kit->second, 256);
        if (ws.ok()) {
            if (flushed_out) ++(*flushed_out);
            if (secret_observer_) secret_observer_(item.name, item.value);
            record_audit({"flush_pending", item.seat, item.seat, "", {item.name}, "flushed", ""});
        } else {
            last_err = ws;
            remaining.push_back(std::move(item));
        }
    }
    pending_ = std::move(remaining);
    if (pending_.empty()) return Status::success();
    if (!last_err.ok()) {
        return Status::fail(ErrorCode::held_pending_durability,
                            "some held secrets still pending durable flush (" + last_err.message + ")",
                            pending_.front().seat, {}, {}, "retry flush_pending once storage is healthy",
                            last_err.os_error);
    }
    return Status::success();
}

bool VaultStore::has_pending_for(std::string_view seat, std::string_view name) const noexcept {
    for (const auto& p : pending_) {
        if (p.seat == seat && p.name == name) return true;
    }
    return false;
}

Status VaultStore::unwrap_secret(std::string_view caller_ai, std::string_view target_seat, std::string_view name,
                                 const PqIdentity& identity, SecretBytes& value_out) {
    value_out.clear();
    if (!is_valid_secret_name(name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid secret name", std::string(target_seat));
    }
    // Check in-memory pending first ONLY after verifying identity & seat isolation!
    SeatRecord rec;
    Status vs = verify_seat_identity(caller_ai, target_seat, identity, &rec);
    if (!vs.ok()) {
        record_audit({"unwrap_secret", std::string(caller_ai), std::string(target_seat), "", {std::string(name)},
                      "refused_seat_mismatch", vs.format()});
        return vs;
    }
    for (const auto& p : pending_) {
        if (!p.is_key_seed && p.seat == target_seat && p.name == name) {
            value_out = p.value;
            return Status::success();
        }
    }
    VaultPayload payload;
    Status ls = load_seat_payload(caller_ai, target_seat, identity, payload, /*allow_uninitialized_empty=*/true);
    if (!ls.ok()) return ls;
    auto it = payload.secrets.find(std::string(name));
    if (it == payload.secrets.end()) {
        return Status::fail(ErrorCode::secret_not_found,
                            "secret '" + std::string(name) + "' not found in seat '" + std::string(target_seat) + "'",
                            std::string(target_seat), {}, {}, "store '" + std::string(name) + "' in seat '" +
                                                                  std::string(target_seat) + "' first");
    }
    value_out = it->second;
    record_audit({"unwrap_secret", rec.ai_name, rec.seat, owner_name(rec.owner), {std::string(name)}, "ok", ""});
    return Status::success();
}

Status VaultStore::list_secret_names(std::string_view caller_ai, std::string_view target_seat,
                                     const PqIdentity& identity, std::vector<std::string>& names_out) {
    names_out.clear();
    VaultPayload payload;
    Status ls = load_seat_payload(caller_ai, target_seat, identity, payload);
    if (!ls.ok()) return ls;
    std::set<std::string> names;
    for (const auto& [k, v] : payload.secrets) {
        (void)v;
        names.insert(k);
    }
    for (const auto& p : pending_) {
        if (!p.is_key_seed && p.seat == target_seat) names.insert(p.name);
    }
    names_out.assign(names.begin(), names.end());
    return Status::success();
}

Status VaultStore::rekey_seat(std::string_view seat, const PqIdentity& old_or_recovery_identity,
                              std::string_view new_pq_recipient, bool update_local_key,
                              const PqIdentity* new_identity) {
    if (Status us = check_seat_usable(seat); !us.ok()) return us;
    const SeatRecord* rec = find_seat(seat);
    if (!rec) {
        return Status::fail(ErrorCode::unknown_seat, "unknown seat for rekey: " + std::string(seat), std::string(seat));
    }
    PqPublicKey new_pk;
    Status nvs = validate_pq_recipient(new_pq_recipient, &new_pk, seat);
    if (!nvs.ok()) return nvs;
    if (!recovery_recipient_.empty() && new_pk.bech32 == recovery_recipient_) {
        return Status::fail(ErrorCode::duplicate_recipient, "seat cannot be rekeyed to the recovery recipient",
                            std::string(seat));
    }
    for (const auto& [other_seat, other] : seats_) {
        if (other_seat != seat && other.pq_recipient == new_pk.bech32) {
            return Status::fail(ErrorCode::duplicate_recipient,
                                "recipient already assigned to seat '" + other_seat + "'", std::string(seat),
                                "unique PQ key", new_pk.bech32);
        }
    }
    if (update_local_key && (!new_identity || new_identity->pub.bech32 != new_pk.bech32)) {
        return Status::fail(ErrorCode::invalid_argument, "update_local_key requires matching new_identity",
                            std::string(seat));
    }

    fs::SlotLock lock;
    Status ls = fs::SlotLock::acquire(lock_path(seat), lock);
    if (!ls.ok()) return ls;
    // A pending rekey of this seat is finished first: cleaning up its staged files below would delete the only copy of
    // a key its committed seat file is sealed to.
    if (Status ps = settle_pending_intent(seat); !ps.ok()) return ps;
    rec = find_seat(seat);
    if (!rec) {
        return Status::fail(ErrorCode::unknown_seat, "unknown seat for rekey: " + std::string(seat), std::string(seat));
    }

    VaultPayload payload;
    SecretBytes raw_blob;
    Status rs = fs::secure_read_file(seat_file_path(seat), 16u * 1024u * 1024u, raw_blob, true);
    if (rs.ok()) {
        std::vector<std::uint8_t> old_blob(raw_blob.data(), raw_blob.data() + raw_blob.size());
        Status os = open_vault_v2(old_blob, seat, old_or_recovery_identity, payload);
        if (!os.ok()) return os;
    } else if (rs.code == ErrorCode::missing_key) {
        if (rec->has_vault_file || !rec->minted_keys.empty()) {
            return Status::fail(ErrorCode::tampered_or_corrupt,
                                "cannot rekey seat '" + std::string(seat) + "': encrypted vault file is missing",
                                std::string(seat), rec->pq_recipient, old_or_recovery_identity.pub.bech32,
                                "restore seat vault file from backup before rekeying");
        }
    } else {
        return rs;
    }
    ++payload.generation;

    std::vector<PqPublicKey> new_recs{new_pk};
    if (!recovery_recipient_.empty()) {
        PqPublicKey rpk;
        Status rvs = validate_pq_recipient(recovery_recipient_, &rpk, "recovery");
        if (!rvs.ok()) return rvs;
        new_recs.push_back(std::move(rpk));
    }
    std::vector<std::uint8_t> new_blob;
    Status ss = seal_vault_v2(seat, new_recs, payload, new_blob, 256);
    if (!ss.ok()) return ss;

    Status ids = fs::ensure_private_dir(root_dir_ + "/intents");
    if (!ids.ok()) return ids;

    const std::string staged_nv2 = seat_file_path(seat) + ".staged";
    const std::string staged_key = key_file_path(seat) + ".staged";
    std::error_code ec;
    auto cleanup_staged = [&]() {
        std::filesystem::remove(staged_nv2, ec);
        std::filesystem::remove(staged_key, ec);
    };

    // The vault-wide staging lock is held from staging until the intent is durable, so load()'s orphan sweep in
    // another store never takes these staged files for a crash's leftovers.
    fs::SlotLock staging_lock;
    if (Status sl = fs::SlotLock::acquire(staging_lock_path(), staging_lock); !sl.ok()) return sl;

    // 1. Stage new vault and (optional) new key beside live files without touching old key, old vault, or registry.
    Status st_nv2 = fs::durable_replace(staged_nv2, new_blob.data(), new_blob.size());
    if (!st_nv2.ok()) { cleanup_staged(); return st_nv2; }

    std::string encoded_key;
    auto abort_rekey = [&](const Status& err, bool drop_intent) {
        if (!encoded_key.empty()) wipe_memory(encoded_key.data(), encoded_key.size());
        if (drop_intent) std::filesystem::remove(intent_file_path(seat), ec);
        cleanup_staged();
        return err;
    };
    if (update_local_key) {
        encoded_key = encode_private_identity(*new_identity);
        if (Status st_k = fs::durable_replace(staged_key, encoded_key.data(), encoded_key.size()); !st_k.ok()) {
            return abort_rekey(st_k, false);
        }
    }

    // 2. Write durable commit-intent record; once durable, load() rolls forward to completion on any crash.
    const std::string intent = "OP=rekey\nSEAT=" + std::string(seat) + "\nNEW_REC=" + new_pk.bech32 +
                               "\nHAS_KEY=" + (update_local_key ? "1" : "0") + "\n";
    if (Status iws = fs::durable_replace(intent_file_path(seat), intent.data(), intent.size()); !iws.ok()) {
        return abort_rekey(iws, false);
    }
    staging_lock.release();

    // 3. Apply vault + registry first; replace local .nxkey LAST so old key is never lost before vault+registry match.
    //    Once the new seat file is renamed into place the rekey is committed: a later failure (the directory fsync)
    //    keeps the intent and the staged key, which are then the only way back to a key that opens the live file,
    //    and the next load() rolls forward. Only a failure before the rename rolls back.
    bool seat_renamed = false;
    if (Status sws = fs::durable_replace(seat_file_path(seat), new_blob.data(), new_blob.size(), &seat_renamed);
        !sws.ok()) {
        if (!seat_renamed) return abort_rekey(sws, true);
        if (!encoded_key.empty()) wipe_memory(encoded_key.data(), encoded_key.size());
        return committed_not_durable(sws, "rekey", seat);
    }
    auto it = seats_.find(seat);
    const std::string prev_rec = it->second.pq_recipient;
    const bool prev_has = it->second.has_vault_file;
    it->second.pq_recipient = new_pk.bech32;
    it->second.has_vault_file = true;
    Status rws = save_registry();
    if (!rws.ok()) {
        if (!encoded_key.empty()) wipe_memory(encoded_key.data(), encoded_key.size());
        it->second.pq_recipient = prev_rec;
        it->second.has_vault_file = prev_has;
        return rws;
    }
    if (update_local_key) {
        Status kws = fs::durable_replace(key_file_path(seat), encoded_key.data(), encoded_key.size());
        wipe_memory(encoded_key.data(), encoded_key.size());
        if (!kws.ok()) return kws;
    }
    cleanup_staged();
    std::filesystem::remove(intent_file_path(seat), ec);
    record_audit({"rekey_seat", rec->ai_name, rec->seat, owner_name(rec->owner), {new_pk.bech32}, "ok", ""});
    if (secret_observer_ && new_identity) {
        secret_observer_(std::string(seat) + ":seed", new_identity->seed);
        secret_observer_(std::string(seat) + ":x25519_sk", new_identity->x25519_sk);
        secret_observer_(std::string(seat) + ":mlkem_dk", new_identity->mlkem_dk);
    }
    return Status::success();
}

Status VaultStore::mint_identity_keys(std::string_view seat, const PqIdentity& identity, std::string_view algorithm) {
    if (algorithm != "ml-dsa-65+ed25519" && algorithm != crypto::kHybridSshKeyAlg) {
        return Status::fail(ErrorCode::classical_algorithm_refused,
                            "classical-only or unsupported signing algorithm '" + std::string(algorithm) +
                                "' refused; minted AI SSH/signing keys require post-quantum hybrid ml-dsa-65+ed25519",
                            std::string(seat), "ml-dsa-65+ed25519", std::string(algorithm),
                            "mint keys using default post-quantum hybrid ml-dsa-65+ed25519");
    }
    SeatRecord rec;
    Status vs = verify_seat_identity({}, seat, identity, &rec);
    if (!vs.ok()) return vs;

    fs::SlotLock lock;
    Status ls = fs::SlotLock::acquire(lock_path(seat), lock);
    if (!ls.ok()) return ls;
    if (Status ps = settle_pending_intent(seat); !ps.ok()) return ps;
    vs = verify_seat_identity({}, seat, identity, &rec);
    if (!vs.ok()) return vs;

    VaultPayload payload;
    Status load_s = load_seat_payload(rec.ai_name, seat, identity, payload, /*allow_uninitialized_empty=*/true);
    if (!load_s.ok()) return load_s;

    std::vector<MintedKeyPublic> minted;
    auto mint_one = [&](const std::string& key_name, KeyScope scope) -> Status {
        SecretBytes seed(crypto::kHybridSigSeedBytes);
        if (!crypto::random_bytes(seed.data(), seed.size())) {
            return Status::fail(ErrorCode::io_error, "CSPRNG failure generating hybrid PQ signing key");
        }
        std::vector<std::uint8_t> pk;
        SecretBytes stored_seed;
        if (!crypto::pq_hybrid_sig_keygen_from_seed(seed.data(), pk, stored_seed)) {
            return Status::fail(ErrorCode::tampered_or_corrupt, "PQ hybrid keygen failed");
        }
        payload.key_seeds[key_name] = std::move(stored_seed);

        MintedKeyPublic mk;
        mk.key_name = key_name;
        mk.scope = scope;
        mk.algorithm = std::string(crypto::kHybridSshKeyAlg);
        const std::string comment =
            "nexus:" + rec.seat + ":" + (scope == KeyScope::mas ? std::string("mas") : std::string("default"));
        mk.public_line = crypto::format_pq_ssh_public_line(pk, comment);
        mk.fingerprint = crypto::sha256_fingerprint(pk.data(), pk.size());
        minted.push_back(std::move(mk));
        return Status::success();
    };

    Status m1 = mint_one(primary_key_name(rec.ai_name), KeyScope::primary);
    if (!m1.ok()) return m1;
    if (rec.owner == Owner::glenn) {
        Status m2 = mint_one(mas_key_name(rec.ai_name), KeyScope::mas);
        if (!m2.ok()) return m2;
    } else {
        payload.key_seeds.erase(mas_key_name(rec.ai_name));
    }

    ++payload.generation;
    std::vector<std::string> rec_strs{rec.pq_recipient};
    if (!recovery_recipient_.empty()) rec_strs.push_back(recovery_recipient_);
    std::vector<PqPublicKey> parsed_recs;
    Status rvs = validate_pq_recipients(rec_strs, &parsed_recs, seat);
    if (!rvs.ok()) return rvs;

    std::vector<std::uint8_t> blob;
    Status ss = seal_vault_v2(seat, parsed_recs, payload, blob, 256);
    if (!ss.ok()) return ss;

    Status ids = fs::ensure_private_dir(root_dir_ + "/intents");
    if (!ids.ok()) return ids;
    const std::string staged_nv2 = seat_file_path(seat) + ".staged";
    std::error_code ec;
    fs::SlotLock staging_lock;  // held from staging until the intent is durable, as in rekey_seat
    if (Status sl = fs::SlotLock::acquire(staging_lock_path(), staging_lock); !sl.ok()) return sl;
    auto abort_mint = [&](const Status& err, bool drop_intent) {
        if (drop_intent) std::filesystem::remove(intent_file_path(seat), ec);
        std::filesystem::remove(staged_nv2, ec);
        return err;
    };
    if (Status st_nv2 = fs::durable_replace(staged_nv2, blob.data(), blob.size()); !st_nv2.ok()) {
        return abort_mint(st_nv2, false);
    }

    std::ostringstream intent_oss;
    intent_oss << "OP=mint\nSEAT=" << seat << "\n";
    for (const auto& mk : minted) {
        intent_oss << "K\t" << seat << "\t" << mk.key_name << "\t"
                   << (mk.scope == KeyScope::mas ? "mas" : "primary") << "\t" << mk.algorithm << "\t"
                   << mk.fingerprint << "\t" << mk.public_line << "\n";
    }
    const std::string intent = intent_oss.str();
    if (Status iws = fs::durable_replace(intent_file_path(seat), intent.data(), intent.size()); !iws.ok()) {
        return abort_mint(iws, false);
    }
    staging_lock.release();
    bool seat_renamed = false;
    if (Status sws = fs::durable_replace(seat_file_path(seat), blob.data(), blob.size(), &seat_renamed); !sws.ok()) {
        // After the rename the minted seeds are live: keep the intent so the next load() records their keys.
        if (!seat_renamed) return abort_mint(sws, true);
        return committed_not_durable(sws, "mint", seat);
    }
    if (secret_observer_) {
        for (const auto& kv : payload.key_seeds) secret_observer_(kv.first, kv.second);
    }

    auto it = seats_.find(seat);
    auto prev_keys = it->second.minted_keys;
    const bool prev_has = it->second.has_vault_file;
    it->second.minted_keys = minted;
    it->second.has_vault_file = true;
    Status rws = save_registry();
    if (!rws.ok()) {
        it->second.minted_keys = std::move(prev_keys);
        it->second.has_vault_file = prev_has;
        return rws;
    }
    std::filesystem::remove(staged_nv2, ec);
    std::filesystem::remove(intent_file_path(seat), ec);

    std::vector<std::string> key_names;
    for (const auto& m : minted) key_names.push_back(m.key_name);
    record_audit({"mint_identity_keys", rec.ai_name, rec.seat, owner_name(rec.owner), std::move(key_names), "ok",
                  std::string(crypto::kHybridSshKeyAlg)});
    return Status::success();
}

std::vector<MintedKeyPublic> VaultStore::public_keys(std::string_view seat) const {
    const SeatRecord* rec = find_seat(seat);
    return rec ? rec->minted_keys : std::vector<MintedKeyPublic>{};
}

Status VaultStore::select_ssh_keys(std::string_view seat, SshKeySelection& out) {
    out = SshKeySelection{};
    const SeatRecord* rec = find_seat(seat);
    if (!rec) {
        return Status::fail(ErrorCode::unknown_seat, "unknown seat for ssh key selection: " + std::string(seat),
                            std::string(seat));
    }
    out.ai_name = rec->ai_name;
    out.owner = rec->owner;
    for (const auto& mk : rec->minted_keys) {
        if (mk.scope == KeyScope::mas && rec->owner != Owner::glenn) continue;
        out.key_names.push_back(mk.key_name);
    }
    out.audit = {"select_ssh_keys", rec->ai_name, rec->seat, owner_name(rec->owner), out.key_names,
                 out.key_names.empty() ? "none_minted" : "ok", ""};
    record_audit(out.audit);
    if (out.key_names.empty()) {
        return Status::fail(ErrorCode::missing_key, "no PQ SSH/signing keys minted yet for seat '" + rec->seat + "'",
                            rec->seat, rec->pq_recipient, {},
                            "mint per-AI PQ keys into seat '" + rec->seat + "' first");
    }
    return Status::success();
}

Status VaultStore::sign_with_minted_key(std::string_view caller_ai, std::string_view target_seat,
                                        std::string_view key_name, const PqIdentity& identity,
                                        const void* msg, std::size_t msg_len, std::string_view context,
                                        std::vector<std::uint8_t>& signature_out) {
    signature_out.clear();
    SeatRecord rec;
    Status vs = verify_seat_identity(caller_ai, target_seat, identity, &rec);
    if (!vs.ok()) return vs;
    if (is_mas_key_name(key_name) && rec.owner != Owner::glenn) {
        record_audit({"sign", std::string(caller_ai), rec.seat, owner_name(rec.owner), {std::string(key_name)},
                      "owner_scope_denied", "non-glenn owner"});
        return Status::fail(ErrorCode::owner_scope_denied,
                            "owner '" + std::string(owner_name(rec.owner)) + "' is forbidden from using _MAS key '" +
                                std::string(key_name) + "'",
                            rec.seat, {}, {}, "only glenn-owned AIs hold and forward ID_<NAME>_MAS");
    }
    VaultPayload payload;
    Status ls = load_seat_payload(caller_ai, target_seat, identity, payload);
    if (!ls.ok()) return ls;
    auto it = payload.key_seeds.find(std::string(key_name));
    if (it == payload.key_seeds.end()) {
        return Status::fail(ErrorCode::missing_key,
                            "minted key '" + std::string(key_name) + "' not found in seat '" + rec.seat + "'",
                            rec.seat);
    }
    if (!crypto::pq_hybrid_sig_sign(it->second, msg, msg_len, context, signature_out)) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "PQ hybrid signing failed", rec.seat);
    }
    record_audit({"sign", rec.ai_name, rec.seat, owner_name(rec.owner), {std::string(key_name)}, "ok", ""});
    return Status::success();
}

bool VaultStore::verify_with_minted_key(std::string_view seat, std::string_view key_name,
                                        const void* msg, std::size_t msg_len, std::string_view context,
                                        const std::vector<std::uint8_t>& signature) const {
    const SeatRecord* rec = find_seat(seat);
    if (!rec) return false;
    if (is_mas_key_name(key_name) && rec->owner != Owner::glenn) return false;
    for (const auto& mk : rec->minted_keys) {
        if (mk.key_name != key_name || mk.algorithm != crypto::kHybridSshKeyAlg) continue;
        // Parse "<alg> <b64> ..."
        const std::size_t sp1 = mk.public_line.find(' ');
        if (sp1 == std::string::npos) return false;
        const std::size_t sp2 = mk.public_line.find(' ', sp1 + 1);
        const std::string_view b64 = (sp2 == std::string::npos)
                                         ? std::string_view(mk.public_line).substr(sp1 + 1)
                                         : std::string_view(mk.public_line).substr(sp1 + 1, sp2 - sp1 - 1);
        std::vector<std::uint8_t> pk;
        if (!crypto::base64_decode(b64, pk)) return false;
        return crypto::pq_hybrid_sig_verify(pk.data(), pk.size(), msg, msg_len, context, signature.data(),
                                            signature.size());
    }
    return false;
}

Status VaultStore::make_secret_ref(std::string_view seat, std::string_view name, const PqIdentity& identity,
                                   SecretRef& ref_out) {
    ref_out = SecretRef{};
    if (!is_valid_secret_name(name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid secret name", std::string(seat));
    }
    VaultPayload payload;
    Status ls = load_seat_payload({}, seat, identity, payload, has_pending_for(seat, name));
    if (!ls.ok()) return ls;
    if (payload.secrets.find(std::string(name)) == payload.secrets.end() && !has_pending_for(seat, name)) {
        return Status::fail(ErrorCode::secret_not_found,
                            "cannot hand off unknown secret '" + std::string(name) + "'", std::string(seat));
    }
    ref_out = SecretRef{std::string(seat), std::string(name), payload.generation};
    return Status::success();
}

Status VaultStore::acquire_broker_lease(std::string_view broker_name, const SecretRef& ref, const PqIdentity& identity,
                                        std::unique_ptr<SecretLease>& lease_out) {
    lease_out.reset();
    if (broker_name.empty() || contains_ctrl_or_tab(broker_name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid broker name", ref.seat);
    }
    if (!is_valid_secret_name(ref.name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid secret name in SecretRef", ref.seat);
    }
    VaultPayload payload;
    const bool pending_ok = has_pending_for(ref.seat, ref.name);
    Status ls = load_seat_payload({}, ref.seat, identity, payload, pending_ok);
    if (!ls.ok()) return ls;
    if (payload.generation != ref.generation) {
        return Status::fail(ErrorCode::registry_drift,
                            "stale or mismatched SecretRef generation for seat '" + ref.seat + "' (ref=" +
                                std::to_string(ref.generation) + ", vault=" + std::to_string(payload.generation) + ")",
                            ref.seat, {}, {}, "mint a fresh SecretRef via make_secret_ref");
    }
    SecretBytes val;
    Status us = unwrap_secret({}, ref.seat, ref.name, identity, val);
    if (!us.ok()) return us;
    lease_out = std::make_unique<SecretLease>(ref, std::move(val));
    record_audit({"broker_lease", std::string(broker_name), ref.seat, "", {ref.name}, "ok", ""});
    return Status::success();
}

Status VaultStore::authorize_secrets_exec(std::string_view caller_seat, AuditEvent* audit_out) {
    const SeatRecord* rec = find_seat(caller_seat);
    const bool ok = (rec != nullptr && rec->is_admin);
    AuditEvent ev{"secrets.exec", rec ? rec->ai_name : std::string(caller_seat), std::string(caller_seat),
                  rec ? owner_name(rec->owner) : "unknown", {}, ok ? "granted" : "refused_non_admin", ""};
    record_audit(ev);
    if (audit_out) *audit_out = ev;
    if (!rec) {
        return Status::fail(ErrorCode::exec_denied,
                            "secrets.exec denied for unknown seat '" + std::string(caller_seat) + "'",
                            std::string(caller_seat), {}, {},
                            "secrets.exec is restricted strictly to verified admin seat only");
    }
    if (!rec->is_admin) {
        return Status::fail(ErrorCode::exec_denied,
                            "secrets.exec is refused for non-admin AI '" + rec->ai_name +
                                "'; per-AI credentials only reach processes spawned directly by the server broker",
                            rec->seat, {}, {},
                            "use a brokered capability (nexus_ssh, nexus_bsky, nexus_mail) or an operator-installed "
                            "vault job instead of secrets.exec");
    }
    return Status::success();
}

namespace {

bool extract_json_string_array(std::string_view doc, std::string_view key, std::vector<std::string>& out) {
    out.clear();
    const std::string needle = "\"" + std::string(key) + "\"";
    const auto kpos = doc.find(needle);
    if (kpos == std::string_view::npos) return false;
    const auto br_open = doc.find('[', kpos + needle.size());
    const auto br_close = doc.find(']', br_open);
    if (br_open == std::string_view::npos || br_close == std::string_view::npos) return false;
    std::string_view body = doc.substr(br_open + 1, br_close - br_open - 1);
    std::size_t pos = 0;
    while (pos < body.size()) {
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == ',' || body[pos] == '\n' || body[pos] == '\r' || body[pos] == '\t')) ++pos;
        if (pos >= body.size()) break;
        if (body[pos] != '"') return false;
        ++pos;
        std::string item;
        while (pos < body.size() && body[pos] != '"') {
            if (body[pos] == '\\' && pos + 1 < body.size()) ++pos;
            item.push_back(body[pos++]);
        }
        if (pos >= body.size() || body[pos] != '"') return false;
        ++pos;
        out.push_back(std::move(item));
    }
    return !out.empty();
}

} // namespace

Status VaultStore::validate_operator_job_file(const std::string& path, VaultJobSpec& out) {
    out = VaultJobSpec{};
    Status cs = fs::check_private_regular_file(path);
    if (!cs.ok()) return cs;
    SecretBytes raw;
    Status rs = fs::secure_read_file(path, 16384, raw, true);
    if (!rs.ok()) return rs;
    const std::string_view doc = raw.view_utf8();
    if (!extract_json_string_array(doc, "argv", out.argv) ||
        !extract_json_string_array(doc, "keys", out.keys)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid operator vault job spec: " + path, {}, {}, {},
                            "job JSON must contain non-empty string arrays argv and keys");
    }
    const auto& exe = out.argv[0];
#if defined(_WIN32)
    const bool has_drive = exe.size() >= 3 &&
                           ((exe[0] >= 'A' && exe[0] <= 'Z') || (exe[0] >= 'a' && exe[0] <= 'z')) &&
                           exe[1] == ':' && (exe[2] == '/' || exe[2] == '\\');
    const bool is_abs = has_drive || (exe.size() >= 2 && exe[0] == '\\' && exe[1] == '\\') ||
                        (!exe.empty() && exe[0] == '/');
#else
    const bool is_abs = !exe.empty() && exe[0] == '/';
#endif
    if (!is_abs) {
        return Status::fail(ErrorCode::invalid_argument, "vault job argv[0] must be an absolute path: " + exe);
    }
    for (const auto& k : out.keys) {
        if (!is_valid_secret_name(k)) {
            return Status::fail(ErrorCode::invalid_argument, "invalid env secret name in vault job: " + k);
        }
    }
    return Status::success();
}

} // namespace nexus::app::vault
