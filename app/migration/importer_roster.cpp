// The roster kind: v1's nexus-config/accounts.json and ais.json into <to>/nexus-config/, plus one-time
// allow-listed vendor login files from v1's shared harness/<provider>/<account> (or accounts/<account>) into
// at most one designated AI's per-AI <to>/harness/<provider>/<ai>/ home per account (importer.h).
#include "importer.h"

#include "v1_json.h"
#include "v1_parsers.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::migration {

namespace {

constexpr const char* kAccountsRel = "nexus-config/accounts.json";
constexpr const char* kAisRel = "nexus-config/ais.json";
constexpr std::size_t kMaxVendorLoginBytes = 1024u * 1024u;

std::string ascii_lower_str(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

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
    std::string bytes;
    std::vector<std::string> unseeded_ais;
};

class RosterKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "roster"; }

    Status read(V1Source& v1) override {
        seeded_logins_.clear();
        notes_.clear();
        bool has_accounts = false;
        bool has_ais = false;
        if (const Status st = v1.read_file(kAccountsRel, accounts_, has_accounts); !st.ok()) return st;
        if (const Status st = v1.read_file(kAisRel, ais_, has_ais); !st.ok()) return st;
        if (!has_accounts && !has_ais) {
            present_ = false;
            ais_count_ = 0;
            return Status::Ok();
        }
        if (has_accounts != has_ais) {
            return Status::Refused(
                std::string("import: roster has ") + (has_accounts ? kAccountsRel : kAisRel) + " without " +
                    (has_accounts ? kAisRel : kAccountsRel),
                "both roster files must be there together, or neither");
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

        std::set<std::string> all_ai_lower;
        for (const V1Ai& ai : reg.ais) {
            all_ai_lower.insert(ascii_lower_str(ai.name));
        }

        struct AccountCandidate {
            std::string account_name;
            std::string provider;
            std::string designated_ai;
            std::vector<std::string> unseeded_ais;
            std::string bytes;
        };
        std::map<std::string, AccountCandidate> acct_candidates;

        for (const V1Account& acc : reg.accounts) {
            const VendorLoginLayout* lay = vendor_login_layout(acc.provider);
            if (lay == nullptr) continue;

            std::vector<std::string> assigned;
            for (const V1Ai& ai : reg.ais) {
                const bool has_acc =
                    (ai.preferred == acc.name) ||
                    (std::find(ai.accounts.begin(), ai.accounts.end(), acc.name) != ai.accounts.end());
                if (has_acc) assigned.push_back(ai.name);
            }
            if (assigned.empty()) continue;

            // F2: copy a shared v1 login to at most ONE AI per account:
            // the AI whose name equals the account (case-insensitively) if one exists, else first in roster order.
            const std::string acc_low = ascii_lower_str(acc.name);
            std::string designated = assigned.front();
            for (const std::string& cand_ai : assigned) {
                if (ascii_lower_str(cand_ai) == acc_low) {
                    designated = cand_ai;
                    break;
                }
            }
            std::vector<std::string> unseeded;
            for (const std::string& cand_ai : assigned) {
                if (cand_ai != designated) unseeded.push_back(cand_ai);
            }

            // F1: never read harness/<provider>/<account> if <account> matches another configured AI's name.
            const bool collides_other_ai =
                (all_ai_lower.count(acc_low) > 0) && (ascii_lower_str(designated) != acc_low);
            const std::string rel_tail = std::string(lay->dir_rel) + "/" + lay->file_name;
            std::vector<std::string> probe_rels;
            if (!collides_other_ai) {
                probe_rels.push_back("harness/" + acc.provider + "/" + acc.name + "/" + rel_tail);
            }
            probe_rels.push_back("accounts/" + acc.name + "/" + rel_tail);

            for (const std::string& cand_rel : probe_rels) {
                std::string bytes;
                bool exists = false;
                // Nit 3: stat-bounded 1 MiB check before reading into memory.
                if (const Status st = v1.read_file_bounded(cand_rel, kMaxVendorLoginBytes, bytes, exists); !st.ok()) {
                    return st;
                }
                if (!exists) continue;
                if (bytes.empty()) {
                    return Status::Refused("import: roster: vendor login file " + cand_rel + " is empty");
                }
                acct_candidates.emplace(
                    acc.name,
                    AccountCandidate{acc.name, acc.provider, designated, std::move(unseeded), std::move(bytes)});
                break;
            }
        }

        for (const V1Ai& ai : reg.ais) {
            for (const auto& lay : kVendorLoginLayouts) {
                auto matches_for_ai = [&](const std::string& acct_name) -> const AccountCandidate* {
                    if (acct_name.empty()) return nullptr;
                    const auto it = acct_candidates.find(acct_name);
                    if (it == acct_candidates.end()) return nullptr;
                    if (it->second.provider != lay.provider || it->second.designated_ai != ai.name) return nullptr;
                    return &it->second;
                };
                const AccountCandidate* chosen = matches_for_ai(ai.preferred);
                if (chosen == nullptr) {
                    for (const std::string& link : ai.accounts) {
                        chosen = matches_for_ai(link);
                        if (chosen != nullptr) break;
                    }
                }
                if (chosen != nullptr) {
                    seeded_logins_.push_back({chosen->account_name, ai.name, lay.provider, lay.dir_rel, lay.file_name,
                                              chosen->bytes, chosen->unseeded_ais});
                }
            }
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        tally_ = KindTally{};
        notes_.clear();
        std::string summed;
        if (present_) {
            if (const Status st = v2.make_dirs("nexus-config"); !st.ok()) return st;
            for (const auto& [rel, bytes] :
                 {std::pair{kAccountsRel, &accounts_}, std::pair{kAisRel, &ais_}}) {
                if (const Status st = v2.write_file(rel, *bytes); !st.ok()) return st;
                summed += std::string(rel) + "\n" + std::to_string(bytes->size()) + "\n" + *bytes;
            }
            for (const SeededVendorLogin& sl : seeded_logins_) {
                const std::string home_rel = "harness/" + sl.provider + "/" + sl.ai_name;
                const std::string login_dir_rel = home_rel + "/" + sl.dir_rel;
                const std::string login_file_rel = login_dir_rel + "/" + sl.file_name;
                const std::string marker_dir_rel = "migration/login-seeded";
                const std::string marker_rel = marker_dir_rel + "/" + sl.account_name;
                const std::string marker_bytes = sl.ai_name + "\n";

                if (const Status st = v2.make_dirs(login_dir_rel); !st.ok()) return st;
                if (const Status st = v2.write_file(login_file_rel, sl.bytes); !st.ok()) return st;
                summed += login_file_rel + "\n" + std::to_string(sl.bytes.size()) + "\n" + sl.bytes;

                // F1 & Nit 2: server-held marker outside every AI's wall, written only when a login was seeded.
                if (const Status st = v2.make_dirs(marker_dir_rel); !st.ok()) return st;
                if (const Status st = v2.write_file(marker_rel, marker_bytes); !st.ok()) return st;
                summed += marker_rel + "\n" + std::to_string(marker_bytes.size()) + "\n" + marker_bytes;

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
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notes() const override { return notes_; }

private:
    bool present_ = false;
    std::string accounts_;
    std::string ais_;
    std::uint64_t ais_count_ = 0;
    std::vector<SeededVendorLogin> seeded_logins_;
    std::vector<std::string> notes_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_roster_kind() { return std::make_unique<RosterKind>(); }

}  // namespace nexus::app::migration
