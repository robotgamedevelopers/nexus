// The roster kind: v1's nexus-config/accounts.json and ais.json, into <to>/nexus-config/ (importer.h).
#include "importer.h"

#include "v1_json.h"
#include "v1_parsers.h"

namespace nexus::app::migration {

namespace {

constexpr const char* kAccountsRel = "nexus-config/accounts.json";
constexpr const char* kAisRel = "nexus-config/ais.json";
// ais.json's name before the friend names became AI (v1.0.80 src/server/config_repo.h:47 kOldAIsFile): a server
// directory not started since keeps its AIs there, under the old "friends" key, until v1's next start moves it
// (config_repo.cpp moveOldAIsFile). Read in its place, and written as ais.json, which is where v2 reads it.
constexpr const char* kOldAisRel = "nexus-config/friends.json";

class RosterKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "roster"; }

    Status read(V1Source& v1) override {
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
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_roster_kind() { return std::make_unique<RosterKind>(); }

}  // namespace nexus::app::migration
