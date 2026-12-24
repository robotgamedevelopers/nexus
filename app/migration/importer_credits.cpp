// The credits kind (row 5.3): v1's credits book, <v1>/credits (v1.0.80 src/server/credits_book.h: "<account>\t<when its
// credits come back, Unix seconds>" a line; a line that does not read is skipped, as v1 skips it), into v2's (app/drivers/
// credits.h CreditsBook). An entry whose time has passed is carried as well: v2 drops it itself, as v1 does, and the import
// needs no clock.
#include "importer.h"
#include "importer_v1_state.h"

#include "../drivers/credits.h"

#include "v1_parsers.h"

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "credits";

class CreditsKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        out_.clear();
        std::string text;
        bool exists = false;
        if (const Status st = v1.read_file("credits", text, exists); !st.ok() || !exists) return st;
        return parse_v1_credits(text, 0, out_);
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "<account>\t<seconds>\n" for each, in the accounts' order. Count: the accounts.
        std::string summed;
        if (!out_.empty()) {
            std::unique_ptr<store::Store> st;
            if (const Status os = open_v2_store(v2, kKind, st); !os.ok()) return os;
            const auto done = st->transact([&](store::Transaction& tx) {
                for (const V1CreditEntry& e : out_) {
                    if (auto s = drivers::CreditsBook::stage_out(tx, e.account, e.reset_at_unix_s); !s.is_ok()) return s;
                }
                return store::Status::ok();
            });
            if (!done.is_ok()) return Status::IoError("import: credits: " + done.message());
        }
        for (const V1CreditEntry& e : out_) summed += e.account + "\t" + std::to_string(e.reset_at_unix_s) + "\n";
        tally_ = KindTally{out_.size(), sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }

private:
    std::vector<V1CreditEntry> out_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_credits_kind() { return std::make_unique<CreditsKind>(); }

}  // namespace nexus::app::migration
