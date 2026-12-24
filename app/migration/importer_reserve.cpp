// The reserve kind (row 5.3; docs/design/import-decisions.md, kind 8): how many build slots this host has, from v1's
// reserve/capacity (v1.0.80 tools/reserve/main.go operate: one number, 1 to 1024; no file is 1) into v2's pool
// (app/engine/jobs_store.h A2ReserveStore). The leases, which last minutes, are dropped by decision.
#include "importer.h"
#include "importer_v1_state.h"

#include "../engine/jobs_store.h"

#include "v1_parsers.h"

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "reserve";

class ReserveKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        capacity_ = 0;
        notices_.clear();
        std::string text;
        bool exists = false;
        if (const Status st = v1.read_file("reserve/capacity", text, exists); !st.ok() || !exists) return st;
        const std::size_t first = text.find_first_not_of(" \t\r\n");
        const std::string digits = first == std::string::npos ? std::string()
                                                              : text.substr(first, text.find_last_not_of(" \t\r\n") + 1 - first);
        if (!digits.empty() && digits.size() <= 4 && digits.find_first_not_of("0123456789") == std::string::npos) {
            capacity_ = std::stoi(digits);
        }
        if (capacity_ < 1 || capacity_ > jobs::kMaxReserveCapacity) {
            capacity_ = 0;
            notices_.push_back("v1's reserve/capacity is not a number from 1 to 1024, as v1 needs it: not carried, and v2 "
                               "has 1 slot");
        } else {
            notices_.push_back("the number of build slots is carried into v2's own pool, but v2's nexus_reserve does not use "
                               "that pool yet: it asks the host's nova-reserve, which has its own number");
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "<capacity>\n". Count: 1 when there is one.
        tally_ = KindTally{0, sha256_hex_str("")};
        if (capacity_ == 0) return Status::Ok();
        std::unique_ptr<store::Store> st;
        if (const Status os = open_v2_store(v2, kKind, st); !os.ok()) return os;
        if (const auto put = engine::A2ReserveStore(*st).save(capacity_, {}); !put.ok()) {
            return Status::IoError("import: reserve: " + put.what);
        }
        tally_ = KindTally{1, sha256_hex_str(std::to_string(capacity_) + "\n")};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    int capacity_ = 0;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_reserve_kind() { return std::make_unique<ReserveKind>(); }

}  // namespace nexus::app::migration
