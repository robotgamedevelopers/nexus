// The house kind: v1's rough edges and asked rounds, carried in v1's own format (importer.h make_house_kind).
//
// v1.0.80 (src/server/house.h, house.cpp): <server dir>/house/ holds `edges`, `turns`, `asked/started` and
// `asked/<round>` (a round's id: YYYY-MM-DD, or YYYY-MM-DD-N), each a header line and then one record per line,
// appended and fsynced. A last line without its newline is a write a crash cut, or one not yet finished, and is not a
// record. v1 refuses an `edges` or `asked/<round>` file whose first line does not start with its header's name
// (House::load headed()); `turns` and `asked/started` it reads without that check. Any other name it never reads.
#include "importer.h"

#include "../../core/crypto/pq_sign.h"

#include <string>
#include <vector>

namespace nexus::app::migration {

namespace {

constexpr const char* kHouseDir = "house";

// house.cpp validRound: 2026-12-01 or 2026-12-01-2 (up to 16 characters, never 11).
bool valid_round(const std::string& r) {
    if (r.size() < 10 || r.size() > 16 || r.size() == 11) return false;
    for (std::size_t i = 0; i < r.size(); ++i) {
        const char c = r[i];
        if (i == 4 || i == 7 || i == 10) {
            if (c != '-') return false;
        } else if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

struct HouseFile {
    std::string rel;              // under <v1>/house and <to>/house
    std::string header_prefix;    // what the first line must start with; empty: not checked
    std::uint64_t complete = 0;   // the bytes up to and including the last newline
    std::uint64_t records = 0;    // complete lines after the first
    std::string sha256;           // of those `complete` bytes, as read()
};

class HouseKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "house"; }

    Status read(V1Source& v1) override {
        left_.clear();
        files_.clear();
        std::vector<V1DirEntry> top;
        bool exists = false;
        if (const Status st = v1.list_dir_kept(kHouseDir, top, exists); !st.ok()) {
            if (st.code != StatusCode::Refused) return st;
            left_.push_back(st.message);
            return Status::Ok();
        }
        if (!exists) return Status::Ok();
        std::vector<HouseFile> want;
        for (const auto& e : top) {
            if (e.name == "edges") want.push_back({"edges", "nexus-house-edges ", 0, 0, {}});
            if (e.name == "turns") want.push_back({"turns", "", 0, 0, {}});
            if (e.name == "asked") {  // a link or a file here is refused by list_dir, as anything v1 never makes
                std::vector<V1DirEntry> asked;
                bool asked_exists = false;
                if (const Status st = v1.list_dir_kept(std::string(kHouseDir) + "/asked", asked, asked_exists); !st.ok()) {
                    if (st.code != StatusCode::Refused) return st;
                    left_.push_back(st.message);
                }
                for (const auto& a : asked) {
                    if (a.name == "started") want.push_back({"asked/started", "", 0, 0, {}});
                    else if (valid_round(a.name)) want.push_back({"asked/" + a.name, "nexus-house-asked ", 0, 0, {}});
                }
            }
        }
        for (auto& f : want) {
            if (const Status st = scan(v1, f); !st.ok()) {
                if (st.code != StatusCode::Refused) return st;
                left_.push_back(st.message);
                continue;
            }
            if (f.complete > 0) files_.push_back(std::move(f));
        }
        return Status::Ok();
    }

    Status write(V1Source& v1, ImportSink& v2) override {
        nexus::core::crypto::Sha256Stream summed;
        tally_.count = 0;
        if (!files_.empty()) {
            if (const Status st = v2.make_dirs(kHouseDir); !st.ok()) return st;
        }
        bool asked_made = false;
        for (const auto& f : files_) {
            if (!asked_made && f.rel.rfind("asked/", 0) == 0) {
                if (const Status st = v2.make_dirs(std::string(kHouseDir) + "/asked"); !st.ok()) return st;
                asked_made = true;
            }
            const std::string rel = std::string(kHouseDir) + "/" + f.rel;
            std::unique_ptr<ImportFile> out;
            if (const Status st = v2.create_file(rel, out); !st.ok()) return st;
            summed.update(rel + "\n" + std::to_string(f.complete) + "\n");
            nexus::core::crypto::Sha256Stream again;
            bool exists = false;
            const Status st = v1.stream_file(
                rel,
                [&](std::string_view piece) {
                    summed.update(piece);
                    again.update(piece);
                    return out->append(piece);
                },
                exists, f.complete);
            if (!st.ok()) return st;
            // The same bytes read() counted: v1 only appends to these files, so anything else is a change under the run.
            if (!exists || again.finish_hex() != f.sha256) {
                return Status::ConcurrentV1Mutation("import: house: v1 changed " + rel + " during the import",
                                                    "remove the new directory and run the import again");
            }
            if (const Status fin = out->finish(); !fin.ok()) return fin;
            tally_.count += f.records;
        }
        tally_.sha256 = summed.finish_hex();
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override {
        std::vector<std::string> out;
        for (const std::string& why : left_) out.push_back(kCameWithout + why + ": it stays in v1");
        return out;
    }

private:
    // Streams one file: checks its header, finds where its complete lines end, and counts its records. Nothing of
    // the file is kept but the header's first bytes: the checksum of the complete lines is taken afterwards from the
    // file the source holds open (prefix_sha256), so a long unfinished last line costs no memory.
    static Status scan(V1Source& v1, HouseFile& f) {
        const std::string rel = std::string(kHouseDir) + "/" + f.rel;
        std::string first;          // the first line's start, as far as the header check needs it
        bool in_first = true;
        std::uint64_t at = 0;
        std::uint64_t lines = 0;
        std::uint64_t complete = 0;   // the bytes up to and including the last newline seen
        bool exists = false;
        const Status st = v1.stream_file(
            rel,
            [&](std::string_view piece) {
                for (std::size_t i = 0; i < piece.size(); ++i) {
                    const char c = piece[i];
                    if (in_first) {
                        if (c == '\n') in_first = false;
                        else if (first.size() < f.header_prefix.size()) first.push_back(c);
                    }
                    if (c == '\n') {
                        ++lines;
                        complete = at + i + 1;
                    }
                }
                at += piece.size();
                return Status::Ok();
            },
            exists, kV1WholeFile, V1Growth::Appends);
        if (!st.ok()) return st;
        if (!exists) return Status::Ok();
        f.complete = complete;
        f.records = lines > 0 ? lines - 1 : 0;
        if (!f.header_prefix.empty() && f.complete > 0 && first != f.header_prefix) {
            return Status::Refused("v1's " + rel + " does not start with \"" + f.header_prefix +
                                   "\": it is not a house file v1 reads either");
        }
        return v1.prefix_sha256(rel, f.complete, f.sha256);
    }

    std::vector<HouseFile> files_;
    std::vector<std::string> left_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_house_kind() { return std::make_unique<HouseKind>(); }

}  // namespace nexus::app::migration
