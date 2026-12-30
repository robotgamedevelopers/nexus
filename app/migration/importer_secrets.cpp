// The secrets kind: v1's three stores of secrets, into v2's vault (docs/design/import-decisions.md kinds 1, 2 and 4).
// Carried only while the run holds v1's store lock (V1Source::stopped): a value both servers change, or a sign-in both
// renew, must not be in two places.
//
// Where v1 keeps them (v1.0.80), and what maps to what:
//   the login's store     <home>/.config/nova-secrets/: store/<seat>.yaml and <seat>.grants.yaml (sops), opened with
//                         <seat>.key. v1 reads two seats of it: this machine's (its short host name, tools/secrets/main.go
//                         ownSeat) for nexus_secrets exec, and "nexus-server" for its own calls (discord_call.cpp,
//                         bsky_call.cpp, mail_call.cpp, ssh_call.cpp). Into the admin AI's seat, the machine's value
//                         winning; into the "server" seat, where v2's server looks for what it uses itself (the fleet's
//                         registry password, a GitHub login's token), nexus-server's value winning.
//   an AI's own service   the bot, mailbox or account nexus-config/credentials.json gives it (ais.<ai>.discord, mail, bsky)
//                         names a secret of that store: v1's server read it for the AI's calls, v2's reads it in the AI's
//                         own seat (app/engine/outbound_tools.cpp). Into that seat, under its name.
//   an AI's vault         <v1>/vault/<ai>/<account>/.config/nova-secrets/: store/owner.yaml (and owner.grants.yaml), opened
//                         with owner.key (tools/secrets/popup.go lockedSlot): what /secrets set wrote. Into that AI's seat.
//                         v1 has one vault for each account of an AI and v2 one seat for the AI: the first account it has
//                         in ais.json wins a name that two hold with different values. In the admin's seat the login's
//                         store wins, as in v1's exec (store_exec.go). Each such name is a notice.
//   Claude's sign-in      <v1>/accounts/<account>/verified-claude.json for an account with an email, oauth-token for one
//                         without: v1 reads no other (src/accounts/registry.h requiresVerifiedEmail). Into the "server"
//                         seat, never an AI's (v1 keeps accounts/ from every tool, and an AI's seat is what its own
//                         nexus_secrets exec reads), under canonical_vault_secret_name; the file as it is. A verified one's
//                         renewal journal (.verified-claude-renew/source.json, src/server/nexus-claude-auth) is there at
//                         rest too, its phase "guard". Any other phase is a renewal whose outcome v1 does not know, so
//                         the grant may be spent: not carried, a notice says what to do.
// The other vendors' logins are files in their homes: importer_roster.cpp.
//
// No value is in a string, a log, a receipt, a message, an argument or a temporary file: files are read into wiped memory
// (read_secret), opened in process (nexus/vault/compat.h), and written by the vault itself, sealed, with its seat keys
// wrapped under a key in <to>-vault-wrap (nexus/vault/wrap.h): the one thing a run writes outside --to, beside it, because
// the wrapping key must never be inside. Names are not secret: v1 lists them to the AI.
#include "importer.h"
#include "importer_domain.h"
#include "importer_v1_state.h"

#include "v1_json.h"
#include "v1_parsers.h"

#include "nexus/vault/compat.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"

#include <algorithm>
#include <filesystem>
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
constexpr const char* kServerSeat = "server";          // v2's
constexpr const char* kV1ServerSeat = "nexus-server";  // v1's, in the login's store

using Values = std::map<std::string, vlt::SecretBytes>;

std::string lowered(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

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
// `too_long`: the names that are there with a value too long to carry.
Status open_store(V1Source& in, const std::string& dir, const std::string& seat, Values& out,
                  std::vector<std::string>& notices, std::set<std::string>* too_long = nullptr) {
    out.clear();
    const std::string key_rel = dir + "/" + seat + ".key";
    vlt::SecretBytes key;
    bool exists = false;
    if (const Status st = in.read_secret(key_rel, kMaxKeyFile, key, exists); !st.ok()) return st;
    bool any = false;
    for (const char* tail : {".yaml", ".grants.yaml"}) {
        const std::string rel = dir + "/store/" + seat + tail;
        vlt::SecretBytes doc;
        bool there = false;
        if (const Status st = in.read_secret(rel, kMaxStoreFile, doc, there); !st.ok()) return st;
        if (!there) continue;
        any = true;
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
            if (!fits && !value.empty() && too_long != nullptr) too_long->insert(name);
            if (!fits || !out.emplace(name, std::move(value)).second) {
                notices.push_back(rel + ": " + name + (fits ? " is in the seat's own file too: that one is carried"
                                                            : " is empty or over 64 KiB: not carried"));
            }
        }
    }
    if (exists && !any) notices.push_back(key_rel + " has no store/" + seat + ".yaml to open: nothing carried from it");
    return Status::Ok();
}

class SecretsKind final : public ImportKind {
public:
    // `names_only`: read() as far as what credentials.json names, with v1 running or not.
    explicit SecretsKind(bool names_only = false) : names_only_(names_only) {}
    const std::vector<std::string>& name_notices() const noexcept { return name_notices_; }

    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        seats_.clear();
        ais_.clear();
        owner_.clear();
        mas_owner_.clear();
        machine_.clear();
        server_.clear();
        has_server_key_ = false;
        kept_from_.clear();
        notices_.clear();
        name_notices_.clear();
        names_.clear();
        too_long_.clear();
        if (!v1.stopped() && !names_only_) {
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
        if (!names_only_) {
            if (const Status st = read_owner(v1); !st.ok()) return st;
            // In this order: of two values for one name in a seat, the first stays.
            if (const Status st = read_claude(v1, reg); !st.ok()) return st;
        }
        if (const Status st = read_login_store(v1, reg); !st.ok()) return st;
        if (const Status st = read_services(v1); !st.ok()) return st;
        if (const Status st = read_vaults(v1, reg); !st.ok()) return st;
        machine_.clear();
        server_.clear();
        const Status there = credential_names_there(names_, [&](const std::string& seat, const std::string& name) {
            const auto s = seats_.find(seat);
            return s != seats_.end() && s->second.count(name) != 0;
        }, name_notices_);
        if (!there.ok()) return there;
        if (names_only_) {
            seats_.clear();
            return Status::Ok();
        }
        notices_.insert(notices_.end(), name_notices_.begin(), name_notices_.end());
        return check_writable(v1);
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
        notices_.push_back("the vault's wrapping key is in " + wrap->directory() + ": keep the two together, and remove both "
                           "before v1 is started again, whose walls do not keep its AIs out of them");
        vlt::VaultStore store(v2.root() + "/vault", wrap, mas_owner_);
        if (const auto vs = store.load(); !vs.ok()) return failed("the vault does not open", vs);
        // Every seat the engine makes at its first open (engine.cpp), as it makes them.
        std::map<std::string, vlt::PqIdentity> keys;
        const auto seat = [&](const std::string& name, bool admin, bool server) {
            return store.create_seat_identity(name, name, vlt::parse_owner(owner_), keys[name], admin, server);
        };
        if (const auto cs = seat(kServerSeat, false, true); !cs.ok()) return failed("the server's seat", cs);
        for (const auto& [ai, admin] : ais_) {
            if (const auto cs = seat(ai, admin, false); !cs.ok()) return failed("the seat of " + ai, cs);
        }
        std::set<std::pair<std::string, std::string>> read_back;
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
                read_back.insert({who, name});
            }
            values.clear();
        }
        std::vector<std::string> said;  // in read()
        if (const Status st = credential_names_there(names_, [&](const std::string& seat, const std::string& name) {
                return read_back.count({seat, name}) != 0;
            }, said);
            !st.ok()) {
            return st;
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

    // The server's owner, whom the engine gives every seat, and who holds the mas domain: as the roster kind has them.
    Status read_owner(V1Source& v1) {
        V2Domain domain;
        if (const Status st = read_v2_domain(v1, domain); !st.ok()) return st;
        owner_ = domain.owner;
        mas_owner_ = domain.mas_owner;
        return Status::Ok();
    }

    // What the vault would refuse only once --to is half written, found before it is made.
    Status check_writable(const V1Source& v1) const {
        if (std::all_of(seats_.begin(), seats_.end(), [](const auto& s) { return s.second.empty(); })) return Status::Ok();
        std::set<std::string> taken{kServerSeat};
        for (const auto& [ai, admin] : ais_) {
            if (!vlt::is_valid_seat_name(ai) || !taken.insert(lowered(ai)).second) {
                return Status::Refused("import: secrets: the AI " + ai + " cannot have a seat in v2's vault: a seat's name is "
                                       "letters, digits, '-' and '_', is not \"server\" or \"recovery\", and differs from "
                                       "every other's by more than case",
                                       "rename the AI in v1's ais.json (its \"name\")");
            }
        }
        vlt::WrapLocation where;
        if (const auto ws = vlt::server_wrap_location(v1.to(), where); !ws.ok()) {
            return Status::Refused("import: secrets: the vault's wrapping key: " + ws.message, ws.fix);
        }
        if (where.kind != vlt::WrapLocation::Kind::file) {
            return Status::Refused("import: secrets: NEXUS_VAULT_WRAP asks for the keychain, which the import cannot reach",
                                   "unset NEXUS_VAULT_WRAP");
        }
        for (const V1Source* from : {&v1, static_cast<const V1Source*>(v1.client())}) {
            if (from == nullptr) continue;
            std::error_code ec;
            const std::string real = std::filesystem::weakly_canonical(where.dir, ec).string();
            if (ec || path_within_root(from->root(), real)) {
                return Status::Refused("import: secrets: the vault's wrapping key would be written in v1's directory (" +
                                           where.dir + ")",
                                       "unset NEXUS_VAULT_WRAP_DIR, or name a directory outside v1's");
            }
        }
        return Status::Ok();
    }

    // Puts `values` into a seat; a name the seat has already, with another value, stays as it is and is a notice.
    void put(const std::string& who, const Values& values, const std::string& from) {
        Values& seat = seats_[who];
        for (const auto& [name, value] : values) {
            const auto [at, added] = seat.emplace(name, vlt::SecretBytes());
            if (added) {
                at->second = value;
                kept_from_[{who, name}] = from;
            } else if (!same(at->second, value)) {
                const auto kept = kept_from_.find({who, name});
                notices_.push_back(name + " for " + who + " has two values: the one of " +
                                   (kept == kept_from_.end() ? std::string("its Claude sign-in") : kept->second) +
                                   " is carried, the one of " + from + " is not; set it again on v2 if that was the right one");
            }
        }
    }

    Status read_login_store(V1Source& v1, const V1Registry& reg) {
        if (v1.home() == nullptr) {
            notices_.push_back("no --home was given, so the login's own secret store is not carried");
            return Status::Ok();
        }
        std::vector<V1DirEntry> files;
        bool exists = false;
        if (const Status st = v1.home()->list_dir_kept(kLoginDir, files, exists); !st.ok()) return st;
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
        // This machine's seat (the one there is, or the host's of several), and v1's server's own.
        const auto own = std::find(seats.begin(), seats.end(), kV1ServerSeat);
        const bool has_own = own != seats.end();
        has_server_key_ = has_own;
        if (has_own) seats.erase(own);
        const std::string host = short_host_name();
        const bool by_host = std::find(seats.begin(), seats.end(), host) != seats.end();
        if (seats.size() > 1 && !by_host) {
            return Status::Refused("import: secrets: the login's store has the keys of " + std::to_string(seats.size()) +
                                       " seats, and none is this machine's (" + host + ")",
                                   "leave this machine's seat key alone in ~/.config/nova-secrets");
        }
        if (!seats.empty()) {
            const std::string mine = by_host ? host : seats.front();
            for (const std::string& other : seats) {
                if (other != mine) notices_.push_back("the login's key of the seat " + other + " is not this machine's: not used");
            }
            if (const Status st = open_store(*v1.home(), kLoginDir, mine, machine_, notices_, &too_long_); !st.ok()) return st;
        }
        if (has_own) {
            if (const Status st = open_store(*v1.home(), kLoginDir, kV1ServerSeat, server_, notices_, &too_long_); !st.ok()) return st;
        }
        const std::string first = "the login's store", second = first + "'s seat " + kV1ServerSeat;
        bool any = false;
        for (const V1Ai& ai : reg.ais) {
            if (!ai.admin) continue;
            any = true;
            put(ai.name, machine_, first);
            put(ai.name, server_, second);
        }
        if (!any) notices_.push_back("no AI is admin: the login's own secret store is the server's alone, and no AI has it");
        put(kServerSeat, server_, second);
        put(kServerSeat, machine_, first);
        return Status::Ok();
    }

    // credentials.json is checked by v2's own policy at each call (scripts/policy/credentials_services.star); here it only
    // says which name goes to whom.
    Status read_services(V1Source& v1) {
        std::string text;
        bool exists = false;
        if (const Status st = v1.read_file("nexus-config/credentials.json", text, exists); !st.ok()) return st;
        if (!exists) return Status::Ok();
        // Read and in the receipt all the same, so that the release still finds it as it was. v1 takes none of what such a file
        // says (tools/capabilities ReadOwned), so nobody is given a secret by it.
        std::string why;
        if (const Status st = v1_others_can_write(v1, "nexus-config/credentials.json", why); !st.ok()) return st;
        if (why.empty() && text.size() > (1u << 20)) why = "it is over 1 MiB, which v1 does not read";
        if (!why.empty()) {
            notices_.push_back("nexus-config/credentials.json is not used, so no AI is given its bot, mailbox or account: " + why);
            return Status::Ok();
        }
        JsonValue doc;
        const bool parsed = parse_json(text, doc, /*reject_duplicate_keys=*/true).ok();
        const JsonValue* ais = parsed ? doc.find("ais") : nullptr;
        if (!parsed || !doc.is_object() || (ais != nullptr && !ais->is_object())) {
            return Status::Refused("import: secrets: nexus-config/credentials.json does not parse, so nobody knows which secret each AI uses",
                                   "mend the file in v1");
        }
        const auto text_of = [](const JsonValue* v) { return v != nullptr && v->is_string() ? v->s : std::string(); };
        read_logins(doc, ais);
        if (ais == nullptr) return Status::Ok();
        for (const auto& [ai, entry] : ais->obj) {
            const std::string& who = ai;
            if (std::none_of(ais_.begin(), ais_.end(), [&](const auto& a) { return a.first == who; })) continue;
            for (const auto& [service, prefix] : {std::pair<const char*, const char*>{"discord", "DISCORD_"},
                                                  {"mail", "MOX_"}, {"bsky", "BSKY_"}}) {
                const std::string named = text_of(entry.find(service));
                const JsonValue* all = doc.find(service);
                const JsonValue* one = named.empty() || all == nullptr ? nullptr : all->find(named);
                const std::string secret = one == nullptr ? std::string() : text_of(one->find("secret"));
                if (secret.empty()) continue;
                // Only a name v1 would have taken (policy/rules/server/credentials_services.star), only from the seat its
                // server reads, or for Discord this machine's when nexus-server has no key (discord_call.cpp:541): the admin's token named here by mistake is not handed to another AI. The text is not
                // repeated: it may be the secret itself, put in the wrong field.
                const Values& from = !has_server_key_ && std::string_view(service) == "discord" ? machine_ : server_;
                const auto at = from.find(secret);
                const bool long_one = secret.rfind(prefix, 0) == 0 && at == from.end() && too_long_.count(secret) != 0;
                if (long_one || (secret.rfind(prefix, 0) == 0 && at != from.end())) names_.push_back({who, std::string("its ") + service + " entry", secret, who, true});
                if (long_one) continue;
                if (secret.rfind(prefix, 0) != 0 || at == from.end()) {
                    name_notices_.push_back(who + "'s " + service + " entry names no secret of that kind (" + prefix +
                                       "...) in the seat v1's server reads of the login's store: not carried");
                    continue;
                }
                Values single;
                single.emplace(secret, at->second);
                put(who, single, std::string("its ") + service + " entry");
            }
        }
        return Status::Ok();
    }

    // The secrets of the GitHub login and the ssh identities each AI has: its own entry's, or the default's (v1.0.80
    // policy/rules/server/credentials.star). v2's server reads them in its own seat (app/broker/ssh_github.cpp).
    void read_logins(const JsonValue& doc, const JsonValue* ais) {
        const auto under = [](const JsonValue* at, const std::string& key) { return at != nullptr && at->is_object() ? at->find(key) : nullptr; };
        const JsonValue* defaults = doc.find("default");
        for (const auto& [ai, admin] : ais_) {
            const JsonValue* own = under(ais, ai);
            const auto names = [&, &ai = ai](const char* table, const char* what, const JsonValue* entry) {
                if (entry == nullptr || !entry->is_string()) return;
                const JsonValue* secret = under(under(doc.find(table), entry->s), "secret");
                const std::string name = secret != nullptr && secret->is_string() ? secret->s : std::string();
                names_.push_back({ai, what + (" " + entry->s), name, kServerSeat,
                                  machine_.count(name) + server_.count(name) + too_long_.count(name) != 0});
            };
            const JsonValue* login = under(own, "github");
            names("logins", "GitHub login", login != nullptr ? login : under(defaults, "github"));
            for (const JsonValue* entry : {own, defaults}) {
                const JsonValue* identities = under(entry, "ssh");
                if (identities == nullptr || !identities->is_array()) continue;
                for (const JsonValue& identity : identities->arr) names("identities", "ssh identity", &identity);
            }
        }
    }

    Status read_vaults(V1Source& v1, const V1Registry& reg) {
        std::vector<V1DirEntry> ais;
        bool exists = false;
        if (const Status st = v1.list_dir_kept("vault", ais, exists); !st.ok()) return st;
        for (const V1DirEntry& dir : ais) {
            const auto ai = std::find_if(reg.ais.begin(), reg.ais.end(), [&](const V1Ai& a) { return a.name == dir.name; });
            if (dir.type != V1DirEntry::Type::Dir || ai == reg.ais.end()) {
                notices_.push_back("vault/" + dir.name + " is no vault of an AI in the roster: not carried");
                continue;
            }
            std::vector<V1DirEntry> slots;
            if (const Status st = v1.list_dir_kept("vault/" + dir.name, slots, exists); !st.ok()) return st;
            const auto rank = [&](const std::string& account) {
                return std::find(ai->accounts.begin(), ai->accounts.end(), account) - ai->accounts.begin();
            };
            std::stable_sort(slots.begin(), slots.end(), [&](const V1DirEntry& a, const V1DirEntry& b) {
                return rank(a.name) < rank(b.name);
            });
            for (const V1DirEntry& slot : slots) {
                const std::string rel = "vault/" + dir.name + "/" + slot.name;
                if (slot.type != V1DirEntry::Type::Dir || !is_v1_name(slot.name)) continue;
                Values got;
                if (const Status st = open_store(v1, rel + "/.config/nova-secrets", "owner", got, notices_); !st.ok()) {
                    if (st.code != StatusCode::Refused) return st;
                    // v1 opens it for nobody either: that AI's secrets of this account are to be entered again.
                    notices_.push_back(kCameWithout + ai->name + "'s secrets for " + slot.name + ", which v1 cannot open either (" + st.message +
                                       "): enter them again on v2 with /secrets set");
                    continue;
                }
                put(ai->name, got, rel);
            }
        }
        return Status::Ok();
    }

    // Whether v1 knows the stored grant to be good (nexus-claude-auth journal_state, renew): no journal, or one cut before
    // its record (no request had left), or a guard. A record it could not read is no answer, so not good. (v1 also takes a
    // grant stored after the journal was written; that one, a server cut between two writes, is asked for again here.)
    Status grant_is_good(V1Source& v1, const std::string& dir, bool& good) {
        good = false;
        vlt::SecretBytes raw;  // the record binds the grant by a hash: read as a secret, so none of it is in the receipt
        bool exists = false;
        if (const Status st = v1.read_secret(dir + "/.verified-claude-renew/source.json", kMaxKeyFile, raw, exists); !st.ok()) {
            return st.code == StatusCode::Refused ? Status::Ok() : st;
        }
        JsonValue doc;
        const JsonValue* phase =
            exists && parse_json(raw.view_utf8(), doc, /*reject_duplicate_keys=*/true).ok() ? doc.find("phase") : nullptr;
        good = !exists || (phase != nullptr && phase->is_string() && phase->s == "guard");
        return Status::Ok();
    }

    Status read_claude(V1Source& v1, const V1Registry& reg) {
        for (const V1Account& acc : reg.accounts) {
            if (acc.provider != "claude") continue;
            const std::string dir = "accounts/" + acc.name;
            const bool verified = !acc.email.empty();
            const char* what = verified ? "verified-claude.json" : "oauth-token";
            const char* other = verified ? "oauth-token" : "verified-claude.json";
            std::vector<V1DirEntry> files;
            bool exists = false;
            if (const Status st = v1.list_dir(dir, files, exists); !st.ok()) return st;
            if (std::any_of(files.begin(), files.end(), [&](const V1DirEntry& f) { return f.name == other; })) {
                notices_.push_back("account " + acc.name + ": v1 does not use its " + other + " (the account " +
                                   (verified ? "has" : "has no") + " email): not carried");
            }
            vlt::SecretBytes raw;
            if (const Status st = v1.read_secret(dir + "/" + what, kMaxKeyFile, raw, exists); !st.ok()) return st;
            std::string_view text = raw.view_utf8();
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.remove_suffix(1);
            if (text.empty()) {
                notices_.push_back("account " + acc.name + " is not signed in to Claude in v1: sign in on v2");
                continue;
            }
            if (verified) {
                bool good = false;
                if (const Status st = grant_is_good(v1, dir, good); !st.ok()) return st;
                if (!good) {
                    notices_.push_back("account " + acc.name + ": a renewal of its Claude sign-in did not finish in v1, so it may "
                                       "be spent: not carried; sign in on v2, or remove this import and its wrapping key, start "
                                       "v1 until it has renewed it, and import again");
                    continue;
                }
            }
            const std::string name = canonical_vault_secret_name(acc.name, what);
            if (!seats_[kServerSeat].emplace(name, vlt::SecretBytes(text)).second) {
                return Status::Refused("import: secrets: two accounts' sign-ins would both be " + name,
                                       "rename one of the two accounts in v1's accounts.json, and in ais.json where it is listed: the names differ only "
                                       "in case or in . _ -");
            }
        }
        return Status::Ok();
    }

    std::vector<std::pair<std::string, bool>> ais_;  // in the roster's order; admin
    std::string owner_, mas_owner_;
    Values machine_, server_;  // the login's store, while read() runs
    bool has_server_key_ = false;
    std::map<std::pair<std::string, std::string>, std::string> kept_from_;  // (seat, name) -> where its value is from
    std::map<std::string, Values> seats_;
    std::vector<std::string> notices_, name_notices_;
    std::vector<CredentialName> names_;
    std::set<std::string> too_long_;
    KindTally tally_;
    bool names_only_;
};

}  // namespace

std::unique_ptr<ImportKind> make_secrets_kind() { return std::make_unique<SecretsKind>(); }

Status credential_names_there(const std::vector<CredentialName>& names,
                              const std::function<bool(const std::string&, const std::string&)>& held, std::vector<std::string>& notices) {
    // Said once for all the AIs that have it by the same entry.
    std::map<std::pair<std::string, std::string>, std::pair<std::string, bool>> missing;
    for (const CredentialName& n : names) {
        if (!n.name.empty() && held(n.seat, n.name)) continue;
        const bool a_name = n.name.find('_') != std::string::npos && n.name.size() <= 128 &&
                            n.name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
        auto& [ais, in_v1] = missing[{n.what, a_name ? n.name : std::string("what stands there for a secret's name (not repeated)")}];
        if ((", " + ais + ",").find(", " + n.ai + ",") == std::string::npos) ais += (ais.empty() ? "" : ", ") + n.ai;
        in_v1 = in_v1 || n.in_v1;
    }
    std::string lost;
    for (const auto& [which, whose] : missing) {
        const std::string said = which.second + " for " + whose.first + " (" + which.first + ")";
        if (whose.second) lost += (lost.empty() ? "" : "; ") + said;
        else notices.push_back("nexus-config/credentials.json names " + said + ", which no store of v1's server has: v1 already refuses what needs it");
    }
    if (lost.empty()) return Status::Ok();
    return Status::Refused("import: secrets: v2's vault would be without what nexus-config/credentials.json names, and v1 has: " + lost);
}

Status check_secret_names(const std::string& v1_dir, const std::string& home_dir, std::vector<std::string>& notices) {
    std::unique_ptr<V1Source> v1, home;
    if (const Status st = V1Source::open(v1_dir, v1); !st.ok()) return st;
    if (const Status st = V1Source::open(home_dir, home); !st.ok()) return st;
    v1->set_run(nullptr, std::move(home), /*stopped=*/false, std::string());
    SecretsKind kind(/*names_only=*/true);
    const Status st = kind.read(*v1);
    notices = kind.name_notices();
    return st;
}

}  // namespace nexus::app::migration
