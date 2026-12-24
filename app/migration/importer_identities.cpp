// The identities kind (row 5.3; docs/design/import-decisions.md, kind 19): the file that says where the AIs' definitions are
// asked for, <profile>/identities.json, into <to>/nexus-config/identities.json, byte for byte, where v2 reads it at each
// start of a driver (app/engine/engine.cpp read_identities). It names the registry command, {"nova_config": [...]}, and
// holds no definition: v1's launcher asks `nova-config friend show <AI> --json` (policy/ai_identity.py registry_items).
//
// Where v1 keeps it (v1.0.80 docs/policy.md, "AI identity at startup"): in the server's profile, a directory named only by
// v1's own configuration, on the harness's line of <server>/drivers, and perhaps outside every directory of the import:
//     driver <harness> [<wrapper>...] <python> -I -m nexus_policy ai-driver <profile> {ai} {harness} <driver> ...
// (src/server/bus_grants.cpp queryFor, whose rule for such a line is used here; `friend-driver` is its name before). That
// one file is read, by policy/nexus_policy.py read_profile_file's rules (a plain file with one name, at most 64 KiB, in a
// directory that is no link), and nothing else there: the receipt names it as "profile:<path>".
//
// v2 has one file for all: v1 lines with profiles whose files differ are refused. So is a file v2's reader refuses
// (drivers::parse_identities_config). The first notice names the AIs left without a definition; the release says it again
// (importer_gate.cpp). What a definition says is private: none is read here, and none could be.
#include "importer.h"
#include "importer_v1_state.h"

#include "../drivers/registry_definition.h"

#include "v1_parsers.h"

#include <algorithm>
#include <map>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "identities";
constexpr const char* kFile = "identities.json";
constexpr const char* kV2File = "nexus-config/identities.json";
constexpr std::size_t kMostBytes = 64u * 1024u;  // policy/nexus_policy.py MAX_SOURCE

// The profile a driver's command names; empty: it is not the launcher that reads one.
std::string profile_of(const std::vector<std::string>& argv) {
    const auto absolute = [](const std::string& w) { return !w.empty() && w.front() == '/'; };
    std::size_t at = 0;
    while (at + 1 < argv.size() && absolute(argv[at]) && absolute(argv[at + 1])) ++at;
    if (at + 1 >= argv.size() || argv[at + 1] != "-I") at = 0;
    if (argv.size() < at + 9 || !absolute(argv[at]) || argv[at + 1] != "-I" || argv[at + 2] != "-m" ||
        argv[at + 3] != "nexus_policy" || (argv[at + 4] != "ai-driver" && argv[at + 4] != "friend-driver") ||
        !absolute(argv[at + 5])) {
        return {};
    }
    return argv[at + 5];
}

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& n : names) out += (out.empty() ? "" : ", ") + n;
    return out;
}

class IdentitiesKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        text_.clear();
        notices_.clear();
        notes_.clear();
        V1Registry roster;
        bool has_roster = false;
        if (const Status st = read_v1_roster(v1, kKind, roster, has_roster); !st.ok()) return st;
        std::string table;
        bool has_table = false;
        if (const Status st = v1.read_file("drivers", table, has_table); !st.ok()) return st;
        std::map<std::string, std::string> profile, harness_of;  // the last line of each in force
        for (std::size_t at = 0; at < table.size();) {
            const std::size_t nl = std::min(table.find('\n', at), table.size());
            std::vector<std::string> words;
            for (std::size_t i = at; i < nl;) {
                const std::size_t from = std::min(table.find_first_not_of(" \t\r", i), nl);
                i = std::min(table.find_first_of(" \t\r", from), nl);
                if (i > from) words.push_back(table.substr(from, i - from));
            }
            at = nl + 1;
            if (words.size() < 3) continue;
            if (words[0] == "driver") profile[words[1]] = profile_of({words.begin() + 2, words.end()});
            if ((words[0] == "ai" || words[0] == "friend") && words.size() <= 4) harness_of[words[1]] = words[2];
        }

        std::vector<std::string> all, without;
        std::map<std::string, std::string> of_profile;  // its file, for each profile an AI of the roster starts by
        std::string from;
        for (const V1Ai& ai : roster.ais) {
            all.push_back(ai.name);
            std::string harness;
            if (const auto line = harness_of.find(ai.name); line != harness_of.end()) {
                harness = line->second;
            } else {
                const std::string account = ai.preferred.empty() && !ai.accounts.empty() ? ai.accounts.front() : ai.preferred;
                for (const V1Account& a : roster.accounts) {
                    if (a.name == account) harness = a.provider;
                }
            }
            const auto named = profile.find(harness);
            const std::string dir = named == profile.end() ? std::string() : named->second;
            if (!dir.empty() && of_profile.count(dir) == 0) {
                std::string text;
                bool exists = false;
                if (const Status st = v1.read_profile_file(dir, kFile, kMostBytes, text, exists); !st.ok()) return st;
                if (exists) {
                    std::vector<std::string> command;
                    if (const auto ok = drivers::parse_identities_config(text, command); !ok.is_ok()) {
                        return Status::Refused("import: identities: v1's " + dir + "/" + kFile + " does not read: " + ok.message(),
                                               "v1 starts no AI by it either: put it right there, then import again");
                    }
                    if (!from.empty() && text != text_) {
                        return Status::Refused("import: identities: v1's " + from + "/" + kFile + " and " + dir + "/" + kFile +
                                                   " differ, and v2 has one for every AI",
                                               "make the two the same, then import again");
                    }
                    if (from.empty()) {
                        from = dir;
                        text_ = text;
                        program_ = command.front();
                    }
                }
                of_profile[dir] = text;
            }
            if (dir.empty() || of_profile[dir].empty()) without.push_back(ai.name);
        }
        if (text_.empty()) {
            if (!all.empty()) {
                notices_.push_back("NO DEFINITION: " + joined(all) + " will start on v2 with no definition, the text that says "
                                   "who each is: " +
                                   (of_profile.empty() ? std::string("v1's drivers names no profile (nexus_policy ai-driver) for them")
                                                       : "there is no " + std::string(kFile) + " in " + of_profile.begin()->first) +
                                   "; put one in " + kV2File);
            }
        } else {
            if (!without.empty()) {
                notices_.push_back("NO DEFINITION in v1 for " + joined(without) + ": their harness's line in v1's drivers names no "
                                   "profile with an " + std::string(kFile) + ". With the file v2 asks the registry for every AI's, "
                                   "and starts none it has none for: give each a startup object there first");
            }
            notices_.push_back(std::string(kFile) + " is carried from " + from + "; the import runs no program, so check, as "
                               "v2's login and in its environment, that " + program_ + " answers `friend show <AI> --json`, and "
                               "with a startup object, for each of: " + joined(all));
        }
        for (const std::string& ai : text_.empty() ? all : without) notes_.push_back("no_definition\t" + ai);
        for (const auto& [dir, text] : of_profile) {
            if (v1.profile_has(dir, "work-routes.json")) {
                notices_.push_back("v1's " + dir + "/work-routes.json (an AI's second repository, GitHub login or bench) is not "
                                   "carried: v2 has no work routes, so the AIs it names lose them");
            }
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over the file (nothing written: of ""). Count: 1 when there is one.
        if (!text_.empty()) {
            if (const Status st = v2.make_dirs("nexus-config"); !st.ok()) return st;
            if (const Status st = v2.write_file(kV2File, text_); !st.ok()) return st;
        }
        tally_ = KindTally{text_.empty() ? 0u : 1u, sha256_hex_str(text_)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }
    std::vector<std::string> notes() const override { return notes_; }

private:
    std::string text_, program_;
    std::vector<std::string> notices_, notes_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_identities_kind() { return std::make_unique<IdentitiesKind>(); }

}  // namespace nexus::app::migration
