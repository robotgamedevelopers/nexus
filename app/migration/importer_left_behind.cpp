// The left-behind kind (row 5.3; docs/design/import-decisions.md, kinds 3, 9, 15 and 19): what of v1's settings no other
// kind takes, by its name and never its value, so that the person knows what to set again in v2. It writes nothing but the
// receipt: a notice a group for him, and for a program one "note left <group> <name>" line each.
//
//   setting      a key of v1's config other than those the dashboards and driver launch kinds take (v1.0.80
//                src/server/home.h kServerConfigKeys). A word v1 does not know is not repeated, only its line's number.
//   window_setting  a key of the window's config (src/client_home.h kClientConfigKeys)
//   drivers      a line of v1's drivers other than the harnesses' programs (src/server/driver_table.h): the enrollment
//                programs, the installing AI, an AI's own line. The words after its name are not said.
//   vault_job    vault-jobs/<ai>/<account>/<job>.json: dropped by decision, v2 has no vault jobs
//   policy       policy.bundle.json of the server or the window, when its rules are not those v1.0.80 packages: the same
//                comparison as v1's own (policy/native/src/lib.rs difference), by checksum
//   installed    what a fleet play installed into v1's directory, to be installed again into v2's
#include "importer.h"
#include "v1_json.h"

#include "v1_parsers.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "left_behind";

struct Packaged {
    const char* side;
    const char* file;
    const char* sha256;
};
// SHA-256 of each file of policy/rules at v1.0.80 (6f6b54693) that an entry point loads; config.json's is of its canonical
// form (encode_json_canonical), as a bundle holds the settings and not the file.
constexpr Packaged kPackaged[] = {
    {"client", "client.star",
     "af2b043f754f0a7ca5e2bc5b57529b1e650851f19a1efe9b830c59c6303f7d44"},
    {"client", "client/accounts.star",
     "7d528891a56d461d95283dd866a2ffd3b402a3ae3ae4a0222600d0a0d3f0ea05"},
    {"client", "client/window.star",
     "0178e25bac63ba52bdb55cf86c65bc9615fa370fc287e67e90169d5a8a1ffb5c"},
    {"server", "server.star",
     "dc5064200218b45341aa81d252ad89aab3e1853a96b14b72f589a3ccd6e63320"},
    {"server", "server/conversation.star",
     "f7c391724b0818e55de833d87868b8762ff23a7f650a412a89a1a2097cef085d"},
    {"server", "server/credentials.star",
     "4660789631b243e49d533f5a85df7545fffcafadcade8b278657366b97c92e43"},
    {"server", "server/credentials_services.star",
     "bc7de354e81b17d5f9ccf84ce092e6ae57a9ae6a5ddf57c360c1ed394d8bf012"},
    {"server", "server/fleet.star",
     "4df4088f84a719bfbff474072987df0fb29ed97ba270e40364abb23e46b47c1a"},
    {"server", "server/git_hosts.star",
     "d7c0c57139b98f8665efbdc32a65b63827ff91f4582b9f9dda9869736f3fff76"},
    {"server", "server/github.star",
     "41f7cb65e1024a833c6bbbbb084367874f0f85dded05758de0d3cdd88e04fc2c"},
    {"server", "server/housekeeping.star",
     "7647b8a3554c3ae113c50651a396c9e40621c6d9e55ca2c86813b97440998f5b"},
    {"server", "server/sessions.star",
     "98f24cac102d8bca94e85465f4f1fa2615036ebeed1f9443e2b6a378865dcf1f"},
    {"server", "server/wall.star",
     "93d7e57fef47a8bf4bb0ca93f58b44c001986e969ce838871dc2a79d01787598"},
};
constexpr const char* kPackagedConfig = "4b67c6d873515ace191ef2333ac98e884e50d8d9607a36256a130540e4ff8e1b";

class LeftBehindKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        left_.clear();
        notices_.clear();
        std::string text;
        bool exists = false;
        if (const Status st = v1.read_file("config", text, exists); !st.ok()) return st;
        settings(text, "setting", {"bus-launcher", "bus-names", "retire-at-idle", "mock-provider"},
                 {"machine", "claude", "dashboard", "asked-every"});
        if (const Status st = v1.read_file("drivers", text, exists); !st.ok()) return st;
        driver_lines(text);
        if (const Status st = vault_jobs(v1); !st.ok()) return st;
        if (const Status st = policy(v1, "server"); !st.ok()) return st;
        if (v1.client() == nullptr) {
            notices_.push_back("v1's window directory was not given (--client), so its settings and rules were not looked at");
        } else {
            if (const Status st = v1.client()->read_file("config", text, exists); !st.ok()) return st;
            settings(text, "window_setting", {"nova-config", "server", "server-command"}, {});
            if (const Status st = policy(*v1.client(), "client"); !st.ok()) return st;
        }
        for (const char* name : {"nightly", "push-guard", "profile"}) {
            std::filesystem::file_type type{};
            if (const Status st = type_of(v1, name, type); !st.ok()) return st;
            if (type != std::filesystem::file_type::not_found) left_["installed"].insert(name);
        }
        say("setting", "v1's settings v2 does not have, not carried");
        say("window_setting", "settings of v1's window v2's does not have, not carried");
        say("drivers", "lines of v1's drivers v2 does not need or have, not carried");
        say("vault_job", "vault jobs, not carried: v2 has none, and whoever installed them installs them again when it does");
        say("installed", "installed into v1's directory by the fleet's plays, not carried: they install it again for v2");
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink&) override {
        // Checksum: SHA-256 over "<group>\t<name>\n" for each, in order. Count: the names.
        std::string all;
        tally_ = KindTally{};
        for (const auto& [group, names] : left_) {
            for (const std::string& n : names) {
                all += group + "\t" + n + "\n";
                ++tally_.count;
            }
        }
        tally_.sha256 = sha256_hex_str(all);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }
    std::vector<std::string> notes() const override {
        std::vector<std::string> out;
        for (const auto& [group, names] : left_) {
            for (const std::string& n : names) out.push_back("left\t" + group + "\t" + n);
        }
        return out;
    }

private:
    // A name out of v1's files that goes into the receipt, one line a name: only what a name is made of.
    static bool plain(const std::string& s) {
        return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                   c == '-' || c == '@' || c == '+';
        });
    }

    // Each line's first two words, and its number; blank lines and comments left out.
    template <typename Take>
    static void each_line(const std::string& text, Take take) {
        std::size_t number = 0;
        for (std::size_t at = 0; at < text.size();) {
            const std::size_t nl = std::min(text.find('\n', at), text.size());
            ++number;
            std::string words[2];
            std::size_t i = at;
            for (std::string& w : words) {
                const std::size_t from = std::min(text.find_first_not_of(" \t\r", i), nl);
                i = std::min(text.find_first_of(" \t\r", from), nl);
                w = text.substr(from, i - from);
            }
            if (!words[0].empty() && words[0][0] != '#') take(words[0], words[1], "line " + std::to_string(number));
            at = nl + 1;
        }
    }

    // By name only, and unrecorded: what is in v1's directory itself, which v1 changes all the time.
    static Status type_of(const V1Source& v1, const std::string& name, std::filesystem::file_type& type) {
        std::error_code ec;
        type = std::filesystem::symlink_status(v1.root() + "/" + name, ec).type();
        return type == std::filesystem::file_type::none ? Status::IoError("import: lstat " + name + ": " + ec.message()) : Status::Ok();
    }

    void settings(const std::string& text, const char* group, const std::set<std::string>& known,
                  const std::set<std::string>& taken) {
        each_line(text, [&](const std::string& key, const std::string&, const std::string& line) {
            if (taken.count(key) != 0) return;
            left_[group].insert(known.count(key) != 0 ? key : line + " (not a setting v1 has)");
        });
    }

    void driver_lines(const std::string& text) {
        static const std::set<std::string> known{"signin",         "ai",           "friend",      "primary",
                                                 "primary-resume", "primary-name", "primary-admin"};
        each_line(text, [&](const std::string& word, const std::string& name, const std::string& line) {
            if (word == "driver" || word == "primary-driver") return;
            if (known.count(word) == 0) {
                left_["drivers"].insert(line + " (not one v1 has)");
            } else {
                const bool named = word == "signin" || word == "ai" || word == "friend";
                left_["drivers"].insert(named && plain(name) ? word + " " + name : word);
            }
        });
    }

    Status vault_jobs(V1Source& v1) {
        std::filesystem::file_type type{};
        if (const Status st = type_of(v1, "vault-jobs", type); !st.ok()) return st;
        if (type != std::filesystem::file_type::directory) return Status::Ok();
        return vault_jobs(v1, "vault-jobs", "", 0);
    }
    Status vault_jobs(V1Source& v1, const std::string& dir, const std::string& name, int depth) {
        std::vector<V1DirEntry> entries;
        bool exists = false;
        if (const Status st = v1.list_dir(dir, entries, exists); !st.ok()) return st;
        for (const V1DirEntry& e : entries) {
            if (!plain(e.name)) continue;
            if (e.type == V1DirEntry::Type::Dir && depth < 2) {
                if (const Status st = vault_jobs(v1, dir + "/" + e.name, name + e.name + "/", depth + 1); !st.ok()) return st;
            } else if (depth == 2 && e.name.size() > 5 && e.name.compare(e.name.size() - 5, 5, ".json") == 0) {
                left_["vault_job"].insert(name + e.name.substr(0, e.name.size() - 5));
            }
        }
        return Status::Ok();
    }

    // The first way a bundle differs from the packaged rules, as v1 says it; empty: it does not.
    static std::string difference(const std::string& text, const std::string& side) {
        JsonValue doc;
        if (!parse_json(text, doc).ok() || !doc.is_object()) return "it is not a policy bundle";
        const JsonValue* version = doc.find("version");
        const JsonValue* of = doc.find("side");
        const JsonValue* sources = doc.find("sources");
        const JsonValue* config = doc.find("config");
        if (doc.obj.size() != 4 || version == nullptr || !version->is_int() || version->i != 1 || of == nullptr || of->s != side ||
            sources == nullptr || !sources->is_object() || config == nullptr) {
            return "it is not a version 1 " + side + " bundle";
        }
        std::set<std::string> expected;
        for (const Packaged& p : kPackaged) {
            if (side != p.side) continue;
            expected.insert(p.file);
            const JsonValue* source = sources->find(p.file);
            if (source == nullptr) return std::string("it lacks ") + p.file;
            if (sha256_hex_str(source->s) != p.sha256) return std::string("its ") + p.file + " differs";
        }
        for (const auto& [file, source] : sources->obj) {
            if (expected.count(file) == 0) return "it has a file v1.0.80 does not package";
        }
        return sha256_hex_str(encode_json_canonical(*config)) == kPackagedConfig ? "" : "its config differs";
    }

    Status policy(V1Source& from, const std::string& side) {
        std::filesystem::file_type type{};
        if (const Status st = type_of(from, "policy.bundle.json", type); !st.ok()) return st;
        std::string text, why;
        bool exists = false;
        if (type != std::filesystem::file_type::regular && type != std::filesystem::file_type::not_found) {
            why = "it is not a plain file";
        } else if (const Status st = from.read_file("policy.bundle.json", text, exists); st.code == StatusCode::Refused) {
            why = "it does not read as a file of v1's";
        } else if (!st.ok() || !exists) {
            return st;
        } else {
            why = difference(text, side);
        }
        if (why.empty()) return Status::Ok();
        left_["policy"].insert(side);
        notices_.push_back("the " + std::string(side == "client" ? "window's" : "server's") + " policy.bundle.json is not the "
                           "rules v1.0.80 packages (" + why + "): not carried; what was changed there is changed again in v2's "
                           "scripts/");
        return Status::Ok();
    }

    void say(const std::string& group, const std::string& what) {
        const auto it = left_.find(group);
        if (it == left_.end()) return;
        std::string names;
        for (const std::string& n : it->second) names += (names.empty() ? "" : ", ") + n;
        notices_.push_back(what + ": " + names);
    }

    std::map<std::string, std::set<std::string>> left_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_left_behind_kind() { return std::make_unique<LeftBehindKind>(); }

}  // namespace nexus::app::migration
