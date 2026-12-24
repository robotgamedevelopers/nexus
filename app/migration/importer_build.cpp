// The v1 build kind: which v1 build the data comes from, found through <v1>/current, and the store formats it writes
// (importer.h make_v1_build_kind).
//
// v1.0.80 (src/server/build_manifest.h, builds.h): <server dir>/current -> builds/active/current, builds/active ->
// pair-<current>-<previous|none>, and pair-<c>-<p>/current -> ../<c>, each link made relative and replaced by one
// rename. A placed build folder builds/<hash>/ holds `formats`, one `format <name> <writes> <reader>` line per format
// (`#` comments and blank lines skipped; build_manifest.cpp readFormats), and is never changed once placed.
#include "importer.h"

#include "v1_parsers.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::migration {

namespace {

constexpr const char* kCurrentRel = "current";

// The newest reader byte the v1 store readers know (v1_parsers.cpp kV1RecReader, kV1SnapReader: v1.0.80's
// store::kRecordReader and kSnapshotReader). A build whose records or snapshots need a newer reader writes what the
// importer cannot read.
constexpr std::uint32_t kKnownRecordReader = 3;
constexpr std::uint32_t kKnownSnapshotReader = 4;

bool read_u32(const std::string& text, std::uint32_t& out) {
    if (text.empty() || text.size() > 10) return false;
    std::uint64_t v = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<std::uint64_t>(c - '0');
    }
    if (v > 0xFFFFFFFFull) return false;
    out = static_cast<std::uint32_t>(v);
    return true;
}

// v1's formats file, as build_manifest.cpp readFormats reads it: the reader of each format it names.
Status parse_formats(const std::string& rel, const std::string& text,
                     std::vector<std::pair<std::string, std::uint32_t>>& readers) {
    readers.clear();
    std::size_t start = 0;
    std::size_t n = 0;
    while (start < text.size()) {
        std::size_t nl = text.find('\n', start);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(start, nl - start);
        start = nl + 1;
        ++n;
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::size_t at = 0;
        while (at <= line.size()) {
            const std::size_t sp = line.find(' ', at);
            f.push_back(line.substr(at, sp == std::string::npos ? std::string::npos : sp - at));
            if (sp == std::string::npos) break;
            at = sp + 1;
        }
        std::uint32_t writes = 0;
        std::uint32_t reader = 0;
        if (f.size() != 4 || f[0] != "format" || f[1].empty() || !read_u32(f[2], writes) || !read_u32(f[3], reader) ||
            reader > writes) {
            return Status::Refused("import: v1 build: " + rel + " line " + std::to_string(n) +
                                   " is not `format <name> <writes> <reader>`");
        }
        for (const auto& known : readers) {
            if (known.first == f[1]) return Status::Refused("import: v1 build: " + rel + " names " + f[1] + " twice");
        }
        readers.emplace_back(f[1], reader);
    }
    return Status::Ok();
}

class BuildKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "v1_build"; }

    Status read(V1Source& v1) override {
        build_.clear();
        formats_.clear();
        present_ = false;
        if (const Status st = v1.resolve(kCurrentRel, build_, present_); !st.ok()) return st;
        if (!present_) return Status::Ok();
        const std::string rel = build_ + "/formats";
        bool has = false;
        if (const Status st = v1.read_file(rel, formats_, has); !st.ok()) return st;
        if (!has) {
            return Status::Refused("import: v1 build: " + rel + " is not there; every placed v1 build has it",
                                   "check that " + std::string(kCurrentRel) + " names a placed build");
        }
        std::vector<std::pair<std::string, std::uint32_t>> readers;
        if (const Status st = parse_formats(rel, formats_, readers); !st.ok()) return st;
        for (const auto& [fmt, reader] : readers) {
            const bool record = fmt == "store-record";
            if ((record && reader > kKnownRecordReader) || (fmt == "store-snapshot" && reader > kKnownSnapshotReader)) {
                return Status::Refused("import: v1 build " + build_ + " writes " + fmt + " for reader " +
                                           std::to_string(reader) + ", newer than this importer reads (" +
                                           std::to_string(record ? kKnownRecordReader : kKnownSnapshotReader) + ")",
                                       "use an importer from a v2 build that reads it");
            }
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink&) override {
        // Nothing is written: the receipt names the build by this kind's line and by the read of its formats file.
        tally_.count = present_ ? 1 : 0;
        tally_.sha256 = sha256_hex_str(present_ ? build_ + "\n" + std::to_string(formats_.size()) + "\n" + formats_
                                                : std::string());
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }

private:
    bool present_ = false;
    std::string build_;
    std::string formats_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_v1_build_kind() { return std::make_unique<BuildKind>(); }

}  // namespace nexus::app::migration
