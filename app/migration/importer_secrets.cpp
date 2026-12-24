// The secrets kind: v1's three stores of secrets, into v2's vault (docs/design/import-decisions.md kinds 1, 2 and 4).
// Carried only while the run holds v1's store lock (V1Source::stopped): a value both servers change, or a sign-in both
// renew, must not be in two places.
//
// Where v1 keeps them (v1.0.80), and what maps to what:
//   the login's store     <home>/.config/nova-secrets/: store/<seat>.yaml and <seat>.grants.yaml (sops), opened with
//                         <seat>.key (tools/secrets/main.go), the seat this machine's (its short host name when there are
//                         several). nexus_secrets exec reads it first for the admin. Into the admin AI's seat.
//   an AI's vault         <v1>/vault/<ai>/<account>/.config/nova-secrets/: store/owner.yaml (and owner.grants.yaml), opened
//                         with owner.key (tools/secrets/popup.go lockedSlot): what /secrets set wrote. Into that AI's seat.
//                         v1 has one vault for each account of an AI and v2 one seat for the AI: the first account it has
//                         in ais.json wins a name that two hold with different values. In the admin's seat the login's
//                         store wins, as in v1's exec (store_exec.go). Each such name is a notice.
//   Claude's sign-in      <v1>/accounts/<account>/oauth-token and verified-claude.json (src/server/secret_files.cpp), into
//                         the seat of the first AI that has the account, else the server's, under
//                         canonical_vault_secret_name: where v2's Claude start looks (app/engine/claude_token.h). One whose
//                         renewal was cut (.verified-claude-renew, src/server/nexus-claude-auth JOURNAL) may be spent: not
//                         carried, a notice says to sign in again.
// The other vendors' logins are files in their homes: importer_roster.cpp.
//
// No value is in a string, a log, a receipt, a message, an argument or a temporary file: files are read into wiped memory
// (read_secret), opened in process (nexus/vault/compat.h), and written by the vault itself, sealed, with its seat keys
// wrapped under a key in <to>-vault-wrap (nexus/vault/wrap.h): the one thing a run writes outside --to, beside it, because
// the wrapping key must never be inside. Names are not secret: v1 lists them to the AI.
#include "importer.h"
#include "importer_v1_state.h"

#include "v1_json.h"
#include "v1_parsers.h"

#include "nexus/vault/compat.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <utility>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

namespace vlt = nexus::app::vault;

constexpr std::string_view kKind = "secrets";
constexpr std::size_t kMaxKeyFile = 64u * 1024u;
// A value is at most 64 KiB (main.go maxValue) and a store holds some hundreds.
constexpr std::size_t kMaxStoreFile = 16u * 1024u * 1024u;
constexpr const char* kLoginDir = ".config/nova-secrets";

using Values = std::map<std::string, vlt::SecretBytes>;

bool same(const vlt::SecretBytes& a, const vlt::SecretBytes& b) {
    return a.size() == b.size() && vlt::crypto::ct_equal(a.data(), b.data(), a.size());
}

std::string short_host_name() {
#if defined(_WIN32)
    return {};
#else
    char name[256]{};
    if (::gethostname(name, sizeof(name) - 1) != 0) return {};
    const std::string full(name);
    return full.substr(0, full.find('.'));
#endif
}

// One nova-secrets home (its key, its seat's two files) opened: the two files' names together, as exec sees them.
Status open_store(V1Source& in, const std::string& dir, const std::string& seat, Values& out,
                  std::vector<std::string>& notices) {
    out.clear();
    const std::string key_rel = dir + "/" + seat + ".key";
    vlt::SecretBytes key;
    bool exists = false;
    if (const Status st = in.read_secret(key_rel, kMaxKeyFile, key, exists); !st.ok()) return st;
    for (const char* tail : {".yaml", ".grants.yaml"}) {
        const std::string rel = dir + "/store/" + seat + tail;
        vlt::SecretBytes doc;
        bool there = false;
        if (const Status st = in.read_secret(rel, kMaxStoreFile, doc, there); !st.ok()) return st;
        if (!there) continue;
        if (!exists) return Status::Refused("import: secrets: " + rel + " is there and its key " + key_rel + " is not");
        vlt::Status opened = vlt::Status::fail(vlt::ErrorCode::missing_key, "the key file holds no age identity");
        Values got;
        for (const std::string_view id : vlt::compat::age_identities_of(key)) {
            opened = vlt::compat::import_sops(doc.view_utf8(), id, got);
            if (opened.code != vlt::ErrorCode::auth_failed) break;
        }
        if (!opened.ok()) return Status::Refused("import: secrets: " + rel + " does not open: " + opened.message);
        for (auto& [name, value] : got) {
            const bool fits = !value.empty() && value.size() <= 65536;  // v1's exec refuses an empty one
            if (!fits || !out.emplace(name, std::move(value)).second) {
                notices.push_back(rel + ": " + name + (fits ? " is in the seat's own file too: that one is carried"
                                                            : " is empty or over 64 KiB: not carried"));
            }
        }
    }
    return Status::Ok();
}

class SecretsKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        seats_.clear();
        ais_.clear();
        owner_.clear();
        notices_.clear();
        if (!v1.stopped()) {
            notices_.push_back("v1 is running (or cannot be confirmed stopped), so no secret and no sign-in is carried: they "
                               "move at the switch");
            return Status::Ok();
        }
        V1Registry reg;
        bool present = false;
        if (const Status st = read_v1_roster(v1, kKind, reg, present); !st.ok()) return st;
        if (!present) {
            notices_.push_back("v1 has no roster, so there is no AI to carry a secret for");
            return Status::Ok();
        }
        for (const V1Ai& ai : reg.ais) ais_.emplace_back(ai.name, ai.admin);
        if (const Status st = read_owner(v1); !st.ok()) return st;
        if (const Status st = read_login_store(v1, reg); !st.ok()) return st;
        if (const Status st = read_vaults(v1, reg); !st.ok()) return st;
        return read_claude(v1, reg);
    }

    Status write(V1Source&, ImportSink& v2) override {
        tally_ = KindTally{};
        std::string summed;
        if (std::all_of(seats_.begin(), seats_.end(), [](const auto& s) { return s.second.empty(); })) {
            // Nothing to carry: the engine makes the vault at its first open.
            tally_.sha256 = sha256_hex_str(summed);
            return Status::Ok();
        }
        if (const Status st = v2.still_pinned(); !st.ok()) return st;
        std::shared_ptr<vlt::WrapKeyStore> wrap;
        if (const auto ws = vlt::make_file_server_wrap_key_store(v2.root(), wrap); !ws.ok()) {
            return Status::Refused("import: secrets: the vault's wrapping key: " + ws.message);
        }
        vlt::VaultStore store(v2.root() + "/vault", wrap);
        if (const auto vs = store.load(); !vs.ok()) return failed("the vault does not open", vs);
        // Every seat the engine makes at its first open (engine.cpp), as it makes them.
        std::map<std::string, vlt::PqIdentity> keys;
        const auto seat = [&](const std::string& name, bool admin, bool server) {
            return store.create_seat_identity(name, name, vlt::parse_owner(owner_), keys[name], admin, server);
        };
        if (const auto cs = seat("server", false, true); !cs.ok()) return failed("the server's seat", cs);
        for (const auto& [ai, admin] : ais_) {
            if (const auto cs = seat(ai, admin, false); !cs.ok()) return failed("the seat of " + ai, cs);
        }
        for (auto& [who, values] : seats_) {
            for (const auto& [name, value] : values) {
                if (const auto as = store.accept_secret(who, name, value, keys.at(who)); !as.ok()) {
                    return failed(name + " into the seat of " + who, as);
                }
                summed += who + "\n" + name + "\n";
                ++tally_.count;
            }
            // Read back from the disk, each value compared: a sign-in moved must be there before v1's is given up.
            vlt::VaultPayload back;
            if (const auto ls = store.load_seat_payload({}, who, keys.at(who), back); !ls.ok()) {
                return failed("reading back the seat of " + who, ls);
            }
            for (const auto& [name, value] : values) {
                const auto it = back.secrets.find(name);
                if (it == back.secrets.end() || !same(it->second, value)) {
                    return Status::IoError("import: secrets: " + name + " in the seat of " + who + " did not read back as written");
                }
            }
            values.clear();
        }
        tally_.sha256 = sha256_hex_str(summed);
        return v2.still_pinned();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    static Status failed(const std::string& what, const vlt::Status& st) {
        return Status::IoError("import: secrets: " + what + ": " + st.message);
    }

    // The roster's owner, whom the engine gives every seat (engine.cpp fill_roster_from_config).
    Status read_owner(V1Source& v1) {
        for (const char* rel : {"nexus-config/accounts.json", "nexus-config/ais.json"}) {
            std::string text;
            bool exists = false;
            if (const Status st = v1.read_file(rel, text, exists); !st.ok()) return st;
            JsonValue doc;
            if (!exists || !parse_json(text, doc).ok()) continue;
            if (const JsonValue* o = doc.find("owner"); o != nullptr && o->is_string() && !o->s.empty()) {
                owner_ = o->s;
                break;
            }
        }
        return Status::Ok();
    }

    // Puts `values` into a seat; a name the seat has already, with another value, stays as it is and is a notice.
    void put(const std::string& who, Values values, const std::string& from) {
        Values& seat = seats_[who];
        for (auto& [name, value] : values) {
            const auto [at, added] = seat.emplace(name, vlt::SecretBytes());
            if (added) {
                at->second = std::move(value);
            } else if (!same(at->second, value)) {
                notices_.push_back(name + " for " + who + " has another value in " + from + ": not carried from there");
            }
        }
    }

    Status read_login_store(V1Source& v1, const V1Registry& reg) {
        const auto admin = std::find_if(reg.ais.begin(), reg.ais.end(), [](const V1Ai& a) { return a.admin; });
        if (v1.home() == nullptr) {
            notices_.push_back("no --home was given, so the login's own secret store is not carried");
            return Status::Ok();
        }
        std::vector<V1DirEntry> files;
        bool exists = false;
        if (const Status st = v1.home()->list_dir(kLoginDir, files, exists); !st.ok()) return st;
        std::vector<std::string> seats;
        for (const V1DirEntry& f : files) {
            const std::size_t dot = f.name.rfind(".key");
            if (f.type == V1DirEntry::Type::File && f.name != "recovery.key" && dot != std::string::npos && dot != 0 &&
                dot + 4 == f.name.size()) {
                seats.push_back(f.name.substr(0, dot));
            }
        }
        if (seats.empty()) {
            notices_.push_back("the login has no secret store (~/.config/nova-secrets with a seat's key)");
            return Status::Ok();
        }
        if (admin == reg.ais.end()) {
            notices_.push_back("no AI is admin, so the login's own secret store is not carried");
            return Status::Ok();
        }
        if (seats.size() > 1) {
            const std::string host = short_host_name();
            if (std::find(seats.begin(), seats.end(), host) == seats.end()) {
                return Status::Refused("import: secrets: the login's store has the keys of " + std::to_string(seats.size()) +
                                           " seats, and none is this machine's (" + host + ")",
                                       "leave this machine's seat key alone in ~/.config/nova-secrets");
            }
            seats = {host};
        }
        Values got;
        if (const Status st = open_store(*v1.home(), kLoginDir, seats.front(), got, notices_); !st.ok()) return st;
        put(admin->name, std::move(got), "the login's store");
        return Status::Ok();
    }

    Status read_vaults(V1Source& v1, const V1Registry& reg) {
        std::vector<V1DirEntry> ais;
        bool exists = false;
        if (const Status st = v1.list_dir("vault", ais, exists); !st.ok()) return st;
        for (const V1DirEntry& dir : ais) {
            const auto ai = std::find_if(reg.ais.begin(), reg.ais.end(), [&](const V1Ai& a) { return a.name == dir.name; });
            if (dir.type != V1DirEntry::Type::Dir || ai == reg.ais.end()) {
                notices_.push_back("vault/" + dir.name + " is no vault of an AI in the roster: not carried");
                continue;
            }
            std::vector<V1DirEntry> slots;
            if (const Status st = v1.list_dir("vault/" + dir.name, slots, exists); !st.ok()) return st;
            const auto rank = [&](const std::string& account) {
                return std::find(ai->accounts.begin(), ai->accounts.end(), account) - ai->accounts.begin();
            };
            std::stable_sort(slots.begin(), slots.end(), [&](const V1DirEntry& a, const V1DirEntry& b) {
                return rank(a.name) < rank(b.name);
            });
            for (const V1DirEntry& slot : slots) {
                const std::string rel = "vault/" + dir.name + "/" + slot.name;
                if (slot.type != V1DirEntry::Type::Dir) continue;
                Values got;
                if (const Status st = open_store(v1, rel + "/.config/nova-secrets", "owner", got, notices_); !st.ok()) {
                    return st;
                }
                put(ai->name, std::move(got), rel);
            }
        }
        return Status::Ok();
    }

    Status read_claude(V1Source& v1, const V1Registry& reg) {
        std::set<std::pair<std::string, std::string>> named;
        for (const V1Account& acc : reg.accounts) {
            if (acc.provider != "claude") continue;
            const auto holder = std::find_if(reg.ais.begin(), reg.ais.end(), [&](const V1Ai& a) {
                return std::find(a.accounts.begin(), a.accounts.end(), acc.name) != a.accounts.end();
            });
            const std::string who = holder == reg.ais.end() ? std::string("server") : holder->name;
            const std::string dir = "accounts/" + acc.name;
            std::vector<V1DirEntry> files;
            bool exists = false;
            if (const Status st = v1.list_dir(dir, files, exists); !st.ok()) return st;
            const bool cut = std::any_of(files.begin(), files.end(),
                                         [](const V1DirEntry& f) { return f.name == ".verified-claude-renew"; });
            for (const char* what : {"oauth-token", "verified-claude.json"}) {
                vlt::SecretBytes raw;
                bool there = false;
                if (const Status st = v1.read_secret(dir + "/" + what, kMaxKeyFile, raw, there); !st.ok()) return st;
                if (!there) continue;
                if (cut && std::string_view(what) != "oauth-token") {
                    notices_.push_back("account " + acc.name + ": its Claude sign-in's renewal was cut short in v1, so it may be "
                                       "spent: not carried; sign in again");
                    continue;
                }
                std::string_view text = raw.view_utf8();
                while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.remove_suffix(1);
                if (text.empty()) {
                    notices_.push_back(dir + "/" + what + " is empty: not carried");
                    continue;
                }
                const std::string name = canonical_vault_secret_name(acc.name, what);
                if (!named.insert({who, name}).second || seats_[who].count(name) != 0) {
                    return Status::Refused("import: secrets: two values would be " + name + " for " + who);
                }
                seats_[who].emplace(name, vlt::SecretBytes(text));
            }
        }
        return Status::Ok();
    }

    std::vector<std::pair<std::string, bool>> ais_;  // in the roster's order; admin
    std::string owner_;
    std::map<std::string, Values> seats_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_secrets_kind() { return std::make_unique<SecretsKind>(); }

}  // namespace nexus::app::migration
