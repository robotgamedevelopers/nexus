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
// Every harness an AI has an account of is looked at, as each of its conversations may be on another. v2 has one file for
// all: v1 lines with profiles whose files differ are refused. So is a file v2's reader refuses
// (drivers::parse_identities_config). The first notice names the AIs left without a definition; the release says it again
// (importer_gate.cpp). What a definition says is private: none is read here, and none could be.
//
// The profile's config.json goes with it, to <to>/profile/config.json, where v2 reads the git servers and the deploy logins
// (git_hosts, ssh_logins). It is taken for a secret: nothing of it is said, or summed, anywhere.
#include "importer.h"
#include "importer_v1_state.h"

#include "../drivers/registry_definition.h"

#include "v1_parsers.h"

#include <algorithm>
#include <map>
#include <set>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "identities";
constexpr const char* kFile = "identities.json";
constexpr const char* kV2File = "nexus-config/identities.json";
constexpr const char* kConfig = "config.json";
constexpr const char* kV2Config = "profile/config.json";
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

bool has(const std::vector<std::string>& words, const char* word) {
    return std::find(words.begin(), words.end(), word) != words.end();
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
        config_ = vault::SecretBytes{};
        V1Registry roster;
        bool has_roster = false;
        if (const Status st = read_v1_roster(v1, kKind, roster, has_roster); !st.ok()) return st;
        std::string table;
        bool has_table = false;
        if (const Status st = v1.read_file("drivers", table, has_table); !st.ok()) return st;
        std::map<std::string, std::string> profile, harness_of;  // the last line of each in force
        bool unknown_form = false;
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
            if (words[0] == "driver") {
                std::string& dir = profile[words[1]];
                dir = profile_of({words.begin() + 2, words.end()});
                unknown_form = unknown_form || (dir.empty() && (has(words, "ai-driver") || has(words, "friend-driver")));
            }
            if ((words[0] == "ai" || words[0] == "friend") && words.size() <= 4) harness_of[words[1]] = words[2];
        }

        // v1 runs a session by its AI's `ai` line, else by the provider of the session's account (src/server/driver_table.cpp
        // harnessOf), which may be any the AI is linked to; v2 by the provider alone, the first account's for its continuing
        // conversation (engine.cpp provision_primary_drivers).
        std::map<std::string, std::string> provider;
        for (const V1Account& a : roster.accounts) provider[a.name] = a.provider;
        std::vector<std::string> all, asked, without, other_harness;
        std::map<std::string, std::string> of_profile;  // its file, for each profile an AI of the roster starts by
        std::string from;
        for (const V1Ai& ai : roster.ais) {
            all.push_back(ai.name);
            const std::string first = provider[ai.preferred.empty() && !ai.accounts.empty() ? ai.accounts.front() : ai.preferred];
            asked.push_back(ai.name + " (" + (first.empty() ? "no account" : first) + ")");
            std::set<std::string> harnesses{first};
            for (const std::string& account : ai.accounts) harnesses.insert(provider[account]);
            if (const auto line = harness_of.find(ai.name); line != harness_of.end()) {
                harnesses = {line->second};
                if (line->second != first) other_harness.push_back(ai.name + " (" + line->second + " in v1, " + (first.empty() ? std::string("no account") : first) + " in v2)");
            }
            bool all_have = true;
            for (const std::string& harness : harnesses) {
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
                if (dir.empty() || of_profile[dir].empty()) {
                    all_have = false;
                    without.push_back(ai.name + (harness.empty() ? " with no account" : " on " + harness));
                }
            }
            if (!all_have) notes_.push_back("no_definition\t" + ai.name);
        }
        const std::string v2_file = v1.to() + "/" + kV2File;
        if (text_.empty()) {
            if (!all.empty()) {
                notices_.push_back(std::string(kNoDefinition) + joined(all) + " will start on v2 with no definition, the text that "
                                   "says who each is: " +
                                   (!of_profile.empty() ? "there is no " + std::string(kFile) + " in " + of_profile.begin()->first
                                    : unknown_form      ? std::string("no driver line of v1's drivers that runs nexus_policy ai-driver "
                                                                      "is of a form this import knows")
                                                        : std::string("v1's drivers names no profile (nexus_policy ai-driver) for them")) +
                                   "; put one at " + v2_file);
            }
        } else {
            if (!without.empty()) {
                notices_.push_back("NO DEFINITION in v1 for " + joined(without) + ": no line of that harness in v1's drivers names "
                                   "a profile with an " + std::string(kFile) + ". With the file v2 asks the registry for every AI's, "
                                   "and starts no conversation it has none for on that harness");
            }
            if (!other_harness.empty()) {
                notices_.push_back("v1's drivers runs an AI on another harness than its account's, and v2 on its account's: " +
                                   joined(other_harness) + ". v2 starts none whose harness is not the one the registry says: "
                                   "give each an account of the harness it is to have");
            }
            notices_.push_back(std::string(kFile) + " is carried from " + from + "; the import runs no program, so check, as "
                               "v2's login and in its environment, that " + program_ + " answers `friend show <AI> --json` with a "
                               "startup object and this harness for each of: " + joined(asked));
        }
        for (const auto& [dir, text] : of_profile) {
            if (v1.profile_has(dir, "work-routes.json")) {
                notices_.push_back("v1's " + dir + "/work-routes.json (an AI's second repository, GitHub login or bench) is not "
                                   "carried: v2 has no work routes, so the AIs it names lose them");
            }
        }
        std::string config_from;
        for (const auto& [dir, text] : of_profile) {
            vault::SecretBytes one;
            bool exists = false;
            if (const Status st = v1.read_profile_secret(dir, kConfig, kMostBytes, one, exists); !st.ok()) return st;
            if (!exists || one.view_utf8().empty()) continue;
            if (!config_from.empty() && one.view_utf8() != config_.view_utf8()) {
                return Status::Refused("import: identities: v1's " + config_from + "/" + kConfig + " and " + dir + "/" + kConfig +
                                           " differ, and v2 has one for the server",
                                       "make the two the same, then import again");
            }
            if (config_from.empty()) {
                config_from = dir;
                config_ = std::move(one);
            }
        }
        if (config_from.empty()) {
            notices_.push_back("NO SERVER CONFIG: v1's profile has no " + std::string(kConfig) + ", which names the git servers and the "
                               "deploy logins: no walled AI reaches a git server, and nexus_ssh login has none; put one at " + v1.to() +
                               "/" + kV2Config);
        } else {
            notices_.push_back("the profile's " + std::string(kConfig) + " (git servers, deploy logins) is carried from " + config_from);
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over the file (nothing written: of ""). Count: 1 when there is one.
        if (!text_.empty()) {
            if (const Status st = v2.make_dirs("nexus-config"); !st.ok()) return st;
            if (const Status st = v2.write_file(kV2File, text_); !st.ok()) return st;
        }
        if (!config_.view_utf8().empty()) {
            if (const Status st = v2.make_dirs("profile"); !st.ok()) return st;
            if (const Status st = v2.write_file(kV2Config, config_.view_utf8()); !st.ok()) return st;
        }
        tally_ = KindTally{text_.empty() ? 0u : 1u, sha256_hex_str(text_)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }
    std::vector<std::string> notes() const override { return notes_; }

private:
    std::string text_, program_;
    vault::SecretBytes config_;
    std::vector<std::string> notices_, notes_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_identities_kind() { return std::make_unique<IdentitiesKind>(); }

}  // namespace nexus::app::migration
