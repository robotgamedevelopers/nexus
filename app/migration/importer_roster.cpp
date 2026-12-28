// The roster kind: v1's nexus-config/accounts.json and ais.json into <to>/nexus-config/, plus one-time
// allow-listed vendor login files from v1's shared harness/<provider>/<account> (or accounts/<account>) into
// at most one designated AI's per-AI <to>/harness/<provider>/<ai>/ home per account (importer.h).
#include "importer.h"
#include "importer_homes.h"
#include "importer_v1_state.h"

#include "importer_domain.h"
#include "v1_json.h"
#include "v1_parsers.h"

#include "../../core/crypto/pq_sign.h"
#include "nexus/vault/types.h"

#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::migration {

namespace {

constexpr const char* kAccountsRel = "nexus-config/accounts.json";
constexpr const char* kAisRel = "nexus-config/ais.json";
// ais.json's name before the friend names became AI (v1.0.80 src/server/config_repo.h:47 kOldAIsFile): a server
// directory not started since keeps its AIs there, under the old "friends" key, until v1's next start moves it
// (config_repo.cpp moveOldAIsFile). Read in its place, and written as ais.json, which is where v2 reads it.
constexpr const char* kOldAisRel = "nexus-config/friends.json";
constexpr std::size_t kMaxVendorLoginBytes = 1024u * 1024u;

struct VendorLoginLayout {
    const char* provider;
    const char* dir_rel;
    const char* file_name;
};

constexpr VendorLoginLayout kVendorLoginLayouts[] = {
    {"codex", ".codex", "auth.json"},
    {"grok", ".grok", "auth.json"},
    {"antigravity", ".gemini/antigravity-cli", "antigravity-oauth-token"},
    {"muse", ".config/muse", "auth.json"},
};

const VendorLoginLayout* vendor_login_layout(std::string_view provider) noexcept {
    for (const auto& l : kVendorLoginLayouts) {
        if (provider == l.provider) return &l;
    }
    return nullptr;
}

struct SeededVendorLogin {
    std::string account_name;
    std::string ai_name;
    std::string provider;
    std::string dir_rel;
    std::string file_name;
    vault::SecretBytes bytes;
    std::vector<std::string> unseeded_ais;
};

class RosterKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "roster"; }

    Status read(V1Source& v1) override {
        seeded_logins_.clear();
        notes_.clear();
        notices_.clear();
        added_.clear();
        logins_wait_ = false;
        bool has_accounts = false;
        bool has_ais = false;
        if (const Status st = v1.read_file(kAccountsRel, accounts_, has_accounts); !st.ok()) return st;
        if (const Status st = v1.read_file(kAisRel, ais_, has_ais); !st.ok()) return st;
        // friends.json is always looked at, so the snapshot holds that it is missing too.
        std::string old_ais;
        bool has_old_ais = false;
        if (const Status st = v1.read_file(kOldAisRel, old_ais, has_old_ais); !st.ok()) return st;
        if (has_ais && has_old_ais) {
            // As v1 refuses to start with both (config_repo.cpp moveOldAIsFile): neither is taken over the other.
            return Status::Refused("import: roster: v1 holds both " + std::string(kOldAisRel) + " and " +
                                       std::string(kAisRel) + ", which v1 itself refuses to start with",
                                   "keep the current one as ais.json and take friends.json out, as v1 asks");
        }
        if (has_old_ais) {
            ais_ = std::move(old_ais);
            has_ais = true;
        }
        if (!has_accounts && !has_ais) {
            present_ = false;
            ais_count_ = 0;
            return Status::Ok();
        }
        if (has_accounts != has_ais) {
            return Status::Refused(
                std::string("import: roster has ") + (has_accounts ? kAccountsRel : kAisRel) + " without " +
                    (has_accounts ? kAisRel : kAccountsRel),
                "roster_files_pair");
        }
        present_ = true;

        V1Registry reg;
        if (const Status st = parse_v1_accounts_json(accounts_, reg); !st.ok()) {
            return Status::Refused("import: roster: " + st.message, st.fix);
        }
        if (const Status st = parse_v1_ais_json(ais_, reg); !st.ok()) {
            return Status::Refused("import: roster: " + st.message, st.fix);
        }
        if (const Status st = validate_v1_registry(reg, ""); !st.ok()) {
            return Status::Refused("import: roster: " + st.message, st.fix);
        }
        ais_count_ = reg.ais.size();
        V2Domain domain;
        if (const Status st = read_v2_domain(v1, domain); !st.ok()) return st;
        added_ = domain.added;
        notices_ = domain.notices;

        std::vector<std::string> roster_ai_names;
        std::vector<std::string> roster_primary_accounts;
        roster_ai_names.reserve(reg.ais.size());
        roster_primary_accounts.reserve(reg.ais.size());
        for (const V1Ai& ai : reg.ais) {
            roster_ai_names.push_back(ai.name);
            const std::string primary =
                !ai.preferred.empty() ? ai.preferred : (!ai.accounts.empty() ? ai.accounts.front() : std::string{});
            roster_primary_accounts.push_back(primary);
        }
        // An AI that goes on in a session runs on that session's account (engine.cpp fill_launch_roster), so that is the
        // login its home gets.
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, name(), store); !st.ok()) return st;
        for (const auto& [ai, id] : continuing_sessions(store, &reg)) {
            const auto at = std::find(roster_ai_names.begin(), roster_ai_names.end(), ai);
            if (at == roster_ai_names.end()) continue;
            const SessionAccount on = session_account(&reg, store.sessions.at(id).info, true);
            if (!on.account.empty()) {
                roster_primary_accounts[static_cast<std::size_t>(at - roster_ai_names.begin())] = on.account;
            }
        }

        struct AccountCandidate {
            std::string account_name;
            std::string provider;
            std::string designated_ai;
            std::vector<std::string> unseeded_ais;
            vault::SecretBytes bytes;
        };
        std::map<std::string, AccountCandidate> acct_candidates;

        for (const V1Account& acc : reg.accounts) {
            const VendorLoginLayout* lay = vendor_login_layout(acc.provider);
            if (lay == nullptr) continue;
            if (!v1.stopped()) {
                // A login both servers renew can stop working in one of them: it moves once, at the switch.
                logins_wait_ = true;
                continue;
            }

            // F2: single shared authority over (ai_names, primary_accounts); no winner = no seed.
            const std::string designated =
                designated_login_seed_recipient(acc.name, roster_ai_names, roster_primary_accounts);
            if (designated.empty()) {
                // No AI starts on it, so no home is its own. Said when it has a login: a conversation held on it asks for one.
                for (const std::string& rel : {"harness/" + acc.provider + "/" + acc.name + "/" + lay->dir_rel + "/" + lay->file_name,
                                               "accounts/" + acc.name + "/" + lay->dir_rel + "/" + lay->file_name}) {
                    std::uint64_t size = 0;
                    std::string stamp;
                    bool exists = false;
                    if (const Status st = v1.stamp_file(rel, size, stamp, exists); !st.ok() || !exists) continue;
                    notices_.push_back("SIGN IN AGAIN: account " + acc.name + " (" + acc.provider + "): no AI starts on it, so its "
                                       "sign-in is not carried; sign in on v2 when a conversation goes on it");
                    break;
                }
                continue;
            }

            std::vector<std::string> unseeded;
            for (std::size_t j = 0; j < reg.ais.size(); ++j) {
                const V1Ai& ai = reg.ais[j];
                if (ai.name == designated) continue;
                const bool references_acc =
                    (roster_primary_accounts[j] == acc.name) ||
                    (std::find(ai.accounts.begin(), ai.accounts.end(), acc.name) != ai.accounts.end());
                if (references_acc) unseeded.push_back(ai.name);
            }

            // In v1.0.80, harness/<provider>/<name> is always keyed by account name (never AI name).
            const std::string rel_tail = std::string(lay->dir_rel) + "/" + lay->file_name;
            const std::vector<std::string> probe_rels = {
                "harness/" + acc.provider + "/" + acc.name + "/" + rel_tail,
                "accounts/" + acc.name + "/" + rel_tail,
            };

            for (const std::string& cand_rel : probe_rels) {
                vault::SecretBytes bytes;
                bool exists = false;
                const Status st = v1.read_secret(cand_rel, kMaxVendorLoginBytes, bytes, exists);
                if ((!st.ok() && st.code != StatusCode::ConcurrentV1Mutation && st.code != StatusCode::Busy) ||
                    (st.ok() && exists && bytes.empty())) {
                    // One odd login file does not stop the import: that account signs in again.
                    notices_.push_back("account " + acc.name + ": its sign-in is not carried, sign in on v2: " +
                                       (st.ok() ? cand_rel + " is empty" : st.message));
                    break;
                }
                if (!st.ok()) return st;
                if (!exists) continue;
                acct_candidates.emplace(
                    acc.name,
                    AccountCandidate{acc.name, acc.provider, designated, std::move(unseeded), std::move(bytes)});
                break;
            }
        }

        for (std::size_t j = 0; j < reg.ais.size(); ++j) {
            const V1Ai& ai = reg.ais[j];
            const std::string& primary_acc = roster_primary_accounts[j];
            if (primary_acc.empty()) continue;
            const auto it = acct_candidates.find(primary_acc);
            if (it == acct_candidates.end() || it->second.designated_ai != ai.name) continue;
            const VendorLoginLayout* lay = vendor_login_layout(it->second.provider);
            if (lay == nullptr) continue;
            if (!it->second.unseeded_ais.empty()) {
                std::string others;
                for (const std::string& name : it->second.unseeded_ais) others += (others.empty() ? "" : ", ") + name;
                notices_.push_back("SIGN IN AGAIN: account " + it->second.account_name + " (" + it->second.provider + "): its sign-in goes "
                                   "to " + ai.name + " alone, for two that renew one login end it; " + others + " signs in on v2");
            }
            seeded_logins_.push_back({it->second.account_name, ai.name, lay->provider, lay->dir_rel, lay->file_name,
                                      it->second.bytes, it->second.unseeded_ais});
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        tally_ = KindTally{};
        notes_.clear();
        nexus::core::crypto::Sha256Stream summed;
        if (present_) {
            if (const Status st = v2.make_dirs("nexus-config"); !st.ok()) return st;
            // v1's bytes, and in accounts.json, before its first key, the two v1 had not (importer_domain.h).
            std::string accounts = accounts_;
            if (!added_.empty()) {
                accounts.insert(accounts.find('{') + 1, added_);
                notes_.push_back("roster_added\t" + added_);
            }
            for (const auto& [rel, bytes] :
                 {std::pair{kAccountsRel, &accounts}, std::pair{kAisRel, &ais_}}) {
                if (const Status st = v2.write_file(rel, *bytes); !st.ok()) return st;
                summed.update(std::string(rel) + "\n" + std::to_string(bytes->size()) + "\n");
                summed.update(*bytes);
            }
            for (const SeededVendorLogin& sl : seeded_logins_) {
                const std::string home_rel = v2_harness_home(sl.provider, sl.ai_name);
                const std::string login_dir_rel = home_rel + "/" + sl.dir_rel;
                const std::string login_file_rel = login_dir_rel + "/" + sl.file_name;
                const std::string marker_dir_rel = "migration/login-seeded";
                const std::string marker_rel = marker_dir_rel + "/" + sl.account_name;
                const std::string marker_bytes = sl.ai_name + "\n";

                if (const Status st = v2.make_dirs(login_dir_rel); !st.ok()) return st;
                if (const Status st = v2.write_file(login_file_rel, sl.bytes.view_utf8()); !st.ok()) return st;
                summed.update(login_file_rel + "\n" + std::to_string(sl.bytes.size()) + "\n");  // never the login itself

                // F1 & Nit 2: server-held marker outside every AI's wall, written only when a login was seeded.
                if (const Status st = v2.make_dirs(marker_dir_rel); !st.ok()) return st;
                if (const Status st = v2.write_file(marker_rel, marker_bytes); !st.ok()) return st;
                summed.update(marker_rel + "\n" + std::to_string(marker_bytes.size()) + "\n" + marker_bytes);

                if (!sl.unseeded_ais.empty()) {
                    std::string joined;
                    for (std::size_t i = 0; i < sl.unseeded_ais.size(); ++i) {
                        if (i > 0) joined += ",";
                        joined += sl.unseeded_ais[i];
                    }
                    notes_.push_back("shared_login\t" + sl.account_name + "\t" + sl.provider + "\tseeded=" +
                                     sl.ai_name + "\tsign_in_required=" + joined);
                }
            }
        }
        tally_.count = present_ ? ais_count_ : 0;
        tally_.sha256 = summed.finish_hex();
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notes() const override { return notes_; }
    std::vector<std::string> notices() const override {
        if (!logins_wait_) return notices_;
        std::vector<std::string> all = notices_;
        all.push_back("v1 is running (or cannot be confirmed stopped), so no vendor sign-in is copied: they move at the switch");
        return all;
    }

private:
    std::string added_;  // what goes into accounts.json that v1's has not
    bool present_ = false;
    std::string accounts_;
    std::string ais_;
    std::uint64_t ais_count_ = 0;
    std::vector<SeededVendorLogin> seeded_logins_;
    std::vector<std::string> notes_;
    bool logins_wait_ = false;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_roster_kind() { return std::make_unique<RosterKind>(); }

}  // namespace nexus::app::migration
