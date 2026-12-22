// The roster kind: v1's nexus-config/accounts.json and ais.json into <to>/nexus-config/, plus one-time
// allow-listed vendor login files from v1's shared harness/<provider>/<account> (or accounts/<account>) into
// each assigned AI's per-AI <to>/harness/<provider>/<ai>/ home (importer.h).
#include "importer.h"

#include "v1_json.h"
#include "v1_parsers.h"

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
    std::string ai_name;
    std::string provider;
    std::string dir_rel;
    std::string file_name;
    std::string bytes;
};

class RosterKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "roster"; }

    Status read(V1Source& v1) override {
        seeded_logins_.clear();
        bool has_accounts = false;
        bool has_ais = false;
        if (const Status st = v1.read_file(kAccountsRel, accounts_, has_accounts); !st.ok()) return st;
        if (const Status st = v1.read_file(kAisRel, ais_, has_ais); !st.ok()) return st;
        present_ = has_accounts && has_ais;
        if (!has_accounts && !has_ais) return Status::Ok();
        if (!present_) {
            return Status::Refused("import: roster: v1 has " + std::string(has_accounts ? kAccountsRel : kAisRel) +
                                   " without " + std::string(has_accounts ? kAisRel : kAccountsRel));
        }
        // The parser and the check the v2 engine reads these files with (engine.cpp fill_roster_from_config).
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

        std::map<std::string, std::string> acct_provider;
        for (const V1Account& acc : reg.accounts) {
            acct_provider[acc.name] = acc.provider;
        }

        // Read each referenced non-Claude account's allow-listed vendor login file at most once from v1.
        std::map<std::string, std::string> acct_login_bytes;
        std::set<std::string> probed_accts;
        auto probe_account_login = [&](const std::string& acct_name) -> Status {
            if (!probed_accts.insert(acct_name).second) return Status::Ok();
            const auto pit = acct_provider.find(acct_name);
            if (pit == acct_provider.end()) return Status::Ok();
            const VendorLoginLayout* lay = vendor_login_layout(pit->second);
            if (lay == nullptr) return Status::Ok();
            const std::string rel_tail = std::string(lay->dir_rel) + "/" + lay->file_name;
            for (const std::string& cand_rel :
                 {"harness/" + pit->second + "/" + acct_name + "/" + rel_tail,
                  "accounts/" + acct_name + "/" + rel_tail}) {
                std::string bytes;
                bool exists = false;
                if (const Status st = v1.read_file(cand_rel, bytes, exists); !st.ok()) return st;
                if (!exists) continue;
                if (bytes.empty() || bytes.size() > kMaxVendorLoginBytes) {
                    return Status::Refused("import: roster: vendor login file " + cand_rel +
                                           " is empty or exceeds 1 MiB");
                }
                acct_login_bytes.emplace(acct_name, std::move(bytes));
                break;
            }
            return Status::Ok();
        };

        for (const V1Ai& ai : reg.ais) {
            if (!ai.preferred.empty()) {
                if (const Status st = probe_account_login(ai.preferred); !st.ok()) return st;
            }
            for (const std::string& link : ai.accounts) {
                if (const Status st = probe_account_login(link); !st.ok()) return st;
            }
            for (const auto& lay : kVendorLoginLayouts) {
                std::string chosen_acct;
                if (!ai.preferred.empty() && acct_provider[ai.preferred] == lay.provider &&
                    acct_login_bytes.count(ai.preferred) > 0) {
                    chosen_acct = ai.preferred;
                } else {
                    for (const std::string& link : ai.accounts) {
                        if (acct_provider[link] == lay.provider && acct_login_bytes.count(link) > 0) {
                            chosen_acct = link;
                            break;
                        }
                    }
                }
                if (!chosen_acct.empty()) {
                    seeded_logins_.push_back({ai.name, lay.provider, lay.dir_rel, lay.file_name,
                                              acct_login_bytes.at(chosen_acct)});
                }
            }
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "<rel>\n<length>\n<bytes>" for each file written, in this order.
        std::string summed;
        if (present_) {
            if (const Status st = v2.make_dirs("nexus-config"); !st.ok()) return st;
            for (const auto& [rel, bytes] : {std::pair<const char*, const std::string*>{kAccountsRel, &accounts_},
                                             std::pair<const char*, const std::string*>{kAisRel, &ais_}}) {
                if (const Status st = v2.write_file(rel, *bytes); !st.ok()) return st;
                summed += std::string(rel) + "\n" + std::to_string(bytes->size()) + "\n" + *bytes;
            }
            for (const SeededVendorLogin& sl : seeded_logins_) {
                const std::string home_rel = "harness/" + sl.provider + "/" + sl.ai_name;
                const std::string login_dir_rel = home_rel + "/" + sl.dir_rel;
                const std::string login_file_rel = login_dir_rel + "/" + sl.file_name;
                const std::string state_dir_rel = home_rel + "/.local/state";
                const std::string marker_rel = state_dir_rel + "/.v1-login-seeded";
                static constexpr std::string_view kMarkerBytes = "1\n";
                if (const Status st = v2.make_dirs(login_dir_rel); !st.ok()) return st;
                if (const Status st = v2.write_file(login_file_rel, sl.bytes); !st.ok()) return st;
                summed += login_file_rel + "\n" + std::to_string(sl.bytes.size()) + "\n" + sl.bytes;
                if (const Status st = v2.make_dirs(state_dir_rel); !st.ok()) return st;
                if (const Status st = v2.write_file(marker_rel, kMarkerBytes); !st.ok()) return st;
                summed += marker_rel + "\n" + std::to_string(kMarkerBytes.size()) + "\n" + std::string(kMarkerBytes);
            }
        }
        tally_.count = present_ ? ais_count_ : 0;
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }

private:
    bool present_ = false;
    std::string accounts_;
    std::string ais_;
    std::uint64_t ais_count_ = 0;
    std::vector<SeededVendorLogin> seeded_logins_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_roster_kind() { return std::make_unique<RosterKind>(); }

}  // namespace nexus::app::migration
