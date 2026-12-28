// The tool grants kind (row 5.3; docs/design/import-decisions.md, kind 10): which AI holds which extra power, from v1's
// tool-grants to <to>/tool-grants, byte for byte, at the switch only (V1Source::stopped()).
//
// The file is written whenever v1 is stopped, empty when v1 has none, and the receipt says so ("note own_grants"): from then
// on v2 reads its own and never v1's (state_dir_owns_grants, asked by app/engine/engine.cpp), not even once the person has
// deleted it to take every grant back. v1 grants nothing by a file that is not
// a plain one of this login's that no other can read, or over 64 KiB (v1.0.80 tools/capabilities/grants.go grantsOf): copied,
// it would be a good one and give what v1 refused, so it is not, and is a notice. What v1 makes of a line, v2 does
// (app/broker/registry_tool.cpp tool_grants_allow).
#include "importer.h"

#include "v1_parsers.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

constexpr const char* kFile = "tool-grants";
constexpr const char* kOwnGrants = "own_grants";
constexpr std::uint64_t kMaxBytes = 65536;

// tools/capabilities/grants.go grantIdentifier.
bool grant_name(const std::string& s) {
    const auto plain = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    return !s.empty() && s.size() <= 128 && plain(s[0]) &&
           std::all_of(s.begin(), s.end(), [&](char c) { return plain(c) || c == '.' || c == '_' || c == '-'; });
}

class ToolGrantsKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "tool_grants"; }

    Status read(V1Source& v1) override {
        carried_ = false;
        text_.clear();
        notices_.clear();
        if (!v1.stopped()) {
            notices_.push_back("v1 is running: the AIs' extra grants are carried at the switch only, and v2 reads v1's until "
                               "then");
            return Status::Ok();
        }
#if defined(_WIN32)
        return Status::Refused("import: not built for Windows");
#else
        carried_ = true;
        struct stat st {};
        if (::fstatat(v1.root_fd(), kFile, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
            (!S_ISREG(st.st_mode) || st.st_nlink != 1 || (st.st_mode & 0077) != 0 || st.st_uid != ::geteuid() ||
             static_cast<std::uint64_t>(st.st_size) > kMaxBytes)) {
            notices_.push_back("v1 grants nothing by its tool-grants (it must be a plain file of at most 64 KiB that only its "
                               "own login can read), so v2 is given none");
            return Status::Ok();
        }
        bool exists = false;
        V1ReadBounds bounds;
        bounds.max_bytes = kMaxBytes;
        return v1.read_file(kFile, text_, exists, V1Growth::Replaced, bounds);
#endif
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over the file. Count: its lines that are not blank or a comment.
        tally_ = KindTally{0, sha256_hex_str(text_)};
        bool good = true;
        std::string unasked;
        std::istringstream lines(text_);
        for (std::string line; std::getline(lines, line);) {
            std::istringstream words(line);
            std::string ai, power, more;
            if (!(words >> ai) || ai[0] == '#') continue;
            ++tally_.count;
            good = good && words >> power && !(words >> more) && grant_name(ai) && grant_name(power);
            if (power.compare(0, 9, "registry.") != 0 && power.compare(0, 7, "config.") != 0) {
                unasked += (unasked.empty() ? "" : ", ") + ai + " " + power;
            }
        }
        if (!good) {
            notices_.push_back("a line of tool-grants is not \"<AI> <power>\": the file is carried as it is, and grants nothing in "
                               "v2 as it did in v1");
        } else if (!unasked.empty()) {
            notices_.push_back("v2 looks into tool-grants for the registry's and the configuration's powers only, so far; these "
                               "are carried, and give nothing yet: " + unasked);
        }
        return carried_ ? v2.write_file(kFile, text_) : Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }
    std::vector<std::string> notes() const override {
        return carried_ ? std::vector<std::string>{kOwnGrants} : std::vector<std::string>{};
    }

private:
    bool carried_ = false;
    std::string text_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

bool state_dir_owns_grants(const std::string& state_dir) {
    std::error_code ec;
    if (std::filesystem::symlink_status(state_dir + "/" + kFile, ec).type() != std::filesystem::file_type::not_found) return true;
    const std::string receipt = state_dir + "/" + kImportReceiptName;
    if (std::filesystem::symlink_status(receipt, ec).type() == std::filesystem::file_type::not_found) return false;
    std::ifstream in(receipt, std::ios::binary);
    if (!in) return true;  // an import whose word cannot be read: never v1's grants by mistake
    for (std::string line; std::getline(in, line);) {
        if (line == std::string("note\t") + kOwnGrants) return true;
    }
    return in.bad();
}

std::unique_ptr<ImportKind> make_tool_grants_kind() { return std::make_unique<ToolGrantsKind>(); }

}  // namespace nexus::app::migration
