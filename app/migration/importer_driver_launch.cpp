// The driver launch kind (row 5.3; docs/design/import-decisions.md, kind 15): which vendor program runs each harness, from
// v1's `drivers` into <to>/nexus-config/driver-launch.json, which v2 starts every AI's harness by (engine.cpp
// load_driver_binaries; docs/accounts.md, "Native v2 driver launch"). Without it v2 starts none.
//
// Where v1 keeps it (v1.0.80 src/server/driver_table.h): a line `driver <harness> <program> [<argument>...]`, its program
// v1's own driver, and among the arguments the vendor's executable: `--claude <path>`, or `--binary <path>` for the other
// four (src/server/harness_update.cpp driverBinary reads it the same way). A Claude line without one, from before setup
// wrote it, runs the `claude` of the server's config (drivers/claude/src/claude.ts findClaude). `primary-driver`, the
// installing AI's own command (words, or a JSON array of them), counts where the harness has no line of its own.
//
// The rest of the file is v1's own programs and is not carried (importer_left_behind.cpp names the lines).
#include "importer.h"
#include "importer_v1_state.h"
#include "v1_json.h"

#include "../drivers/status.h"

#include "v1_parsers.h"

#include <algorithm>
#include <map>
#include <set>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "driver_launch";
constexpr const char* kFile = "nexus-config/driver-launch.json";

// The lines of a v1 settings file as v1 splits them: words on spaces and tabs, no blank line, no '#' line.
std::vector<std::vector<std::string>> lines_of(const std::string& text) {
    std::vector<std::vector<std::string>> out;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t nl = std::min(text.find('\n', at), text.size());
        std::vector<std::string> words;
        for (std::size_t i = at; i < nl;) {
            const std::size_t from = std::min(text.find_first_not_of(" \t\r", i), nl);
            i = std::min(text.find_first_of(" \t\r", from), nl);
            if (i > from) words.push_back(text.substr(from, i - from));
        }
        if (!words.empty() && words[0][0] != '#') out.push_back(std::move(words));
        at = nl + 1;
    }
    return out;
}

std::string program_in(const std::vector<std::string>& words) {
    for (std::size_t i = 0; i + 1 < words.size(); ++i) {
        if ((words[i] == "--claude" || words[i] == "--binary") && words[i + 1].size() > 1 && words[i + 1][0] == '/') {
            return words[i + 1];
        }
    }
    return {};
}

class DriverLaunchKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        programs_.clear();
        notices_.clear();
        V1Registry roster;
        bool has_roster = false;
        if (const Status st = read_v1_roster(v1, kKind, roster, has_roster); !st.ok()) return st;
        std::string table, config;
        bool exists = false;
        if (const Status st = v1.read_file("drivers", table, exists); !st.ok()) return st;
        if (const Status st = v1.read_file("config", config, exists); !st.ok()) return st;
        std::map<std::string, std::string> primary;
        for (const std::vector<std::string>& words : lines_of(table)) {
            if (words.size() < 3 || (words[0] != "driver" && words[0] != "primary-driver")) continue;
            const auto harness = drivers::parse_harness(words[1]);
            if (!harness || *harness == drivers::Harness::Mock) continue;
            std::vector<std::string> command(words.begin() + 2, words.end());
            if (command[0][0] == '[') {
                std::string array;
                for (const std::string& w : command) array += (array.empty() ? "" : " ") + w;
                JsonValue doc;
                command.clear();
                if (parse_json(array, doc).ok() && doc.is_array()) {
                    for (const JsonValue& w : doc.arr) command.push_back(w.s);
                }
            }
            if (const std::string program = program_in(command); !program.empty()) {
                (words[0] == "driver" ? programs_ : primary)[words[1]] = program;
            }
        }
        programs_.insert(primary.begin(), primary.end());  // only where there is none
        for (const std::vector<std::string>& words : lines_of(config)) {
            if (words[0] == "claude" && words.size() == 2 && words[1].size() > 1 && words[1][0] == '/') {
                programs_.emplace("claude", words[1]);
            }
        }
        for (auto it = programs_.begin(); it != programs_.end();) {
            it = is_valid_utf8(it->second) ? std::next(it) : programs_.erase(it);
        }
        if (!has_roster) return Status::Ok();
        std::set<std::string> without;
        for (const V1Ai& ai : roster.ais) {
            const std::string account = ai.preferred.empty() && !ai.accounts.empty() ? ai.accounts.front() : ai.preferred;
            for (const V1Account& a : roster.accounts) {
                if (a.name == account && programs_.count(a.provider) == 0) without.insert(a.provider);
            }
        }
        for (const std::string& harness : without) {
            notices_.push_back("v1's drivers names no program for " + harness + ", so v2 cannot start the AIs that run it: "
                               "name it in " + kFile);
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over the file (nothing written: of ""). Count: the harnesses with a program.
        std::string text;
        if (!programs_.empty()) {
            JsonValue doc, version, binaries;
            doc.kind = binaries.kind = JsonValue::Kind::Object;
            version.kind = JsonValue::Kind::Int;
            version.i = 1;
            for (const auto& [harness, program] : programs_) {
                JsonValue p;
                p.kind = JsonValue::Kind::String;
                p.s = program;
                binaries.obj.emplace_back(harness, std::move(p));
            }
            doc.obj.emplace_back("version", std::move(version));
            doc.obj.emplace_back("binaries", std::move(binaries));
            text = encode_json_canonical(doc) + "\n";
            if (const Status st = v2.make_dirs("nexus-config"); !st.ok()) return st;
            if (const Status st = v2.write_file(kFile, text); !st.ok()) return st;
        }
        tally_ = KindTally{programs_.size(), sha256_hex_str(text)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    std::map<std::string, std::string> programs_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_driver_launch_kind() { return std::make_unique<DriverLaunchKind>(); }

}  // namespace nexus::app::migration
