// The driver launch kind (row 5.3; docs/design/import-decisions.md, kind 15): which vendor program runs each harness, from
// v1's `drivers` into <to>/nexus-config/driver-launch.json, which v2 starts every AI's harness by (engine.cpp
// load_driver_binaries; docs/accounts.md, "Native v2 driver launch"). Without it v2 starts none.
//
// Where v1 keeps it (v1.0.80 src/server/driver_table.cpp parseDriverTable): a line `driver <harness> <program>
// [<argument>...]`, the last for a harness in force, its program v1's own driver, and among the arguments the vendor's
// executable: `--claude <path>`, or `--binary <path>` for the other four; `primary-driver`, the installing AI's own command,
// in words or a JSON array of them, counts where the harness's line names none; and for Claude then the `claude` of the
// server's config (all as src/server/harness_update.cpp programOf). v1 would look on its PATH last: that is a notice here.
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

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// The first word of `line`, and the rest of it as it is, without the blanks round it.
std::string word_of(std::string_view& line) {
    line = trimmed(line);
    const std::size_t end = std::min(line.find_first_of(" \t"), line.size());
    std::string word(line.substr(0, end));
    line = trimmed(line.substr(end));
    return word;
}

// The lines of a v1 settings file: no blank line, no '#' line, no '\r' at the end of one.
std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t nl = std::min(text.find('\n', at), text.size());
        std::string_view line = text.substr(at, nl - at);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        line = trimmed(line);
        if (!line.empty() && line.front() != '#') out.push_back(line);
        at = nl + 1;
    }
    return out;
}

// driver_table.cpp commandWords: a primary-driver's command; empty: not one.
std::vector<std::string> command_of(std::string_view tail) {
    std::vector<std::string> out;
    if (tail.empty() || tail.front() != '[') {
        while (!tail.empty()) out.push_back(word_of(tail));
        return out;
    }
    JsonValue doc;
    if (!parse_json(tail, doc).ok() || !doc.is_array()) return out;
    for (const JsonValue& w : doc.arr) {
        if (!w.is_string() || w.s.find('\0') != std::string::npos) return {};
        out.push_back(w.s);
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
        std::map<std::string, std::vector<std::string>> of_driver, of_primary;
        for (std::string_view line : lines_of(table)) {
            const std::string word = word_of(line), harness = word_of(line);
            if ((word != "driver" && word != "primary-driver") || line.empty()) continue;
            if (word == "driver") {
                std::vector<std::string> words;
                while (!line.empty()) words.push_back(word_of(line));
                of_driver[harness] = std::move(words);
            } else if (std::vector<std::string> words = command_of(line);
                       !words.empty() && !words.front().empty() && words.front()[0] == '/') {
                of_primary[harness] = std::move(words);
            }
        }
        for (const auto* commands : {&of_driver, &of_primary}) {
            for (const auto& [name, words] : *commands) {
                const auto harness = drivers::parse_harness(name);
                if (!harness || *harness == drivers::Harness::Mock) continue;
                if (const std::string program = program_in(words); !program.empty()) programs_.emplace(name, program);
            }
        }
        for (std::string_view line : lines_of(config)) {
            if (word_of(line) != "claude" || line.empty()) continue;
            if (line.front() == '/') programs_.emplace("claude", line);
            break;  // v1 takes the first and refuses the others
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
