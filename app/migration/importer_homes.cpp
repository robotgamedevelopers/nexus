// The vendor homes kind: what importer_homes.h plans, copied.
//
// v1 keeps one home for each account (harness/<provider>/<account>/) and every AI on it shares it; v2 has one for each AI
// (harness/<provider>/<ai>/, #2386). Each AI is given what its own sessions go on in, found by the vendor's session id in
// the names under the places below, and the person's settings of its account. Where each vendor puts a conversation is from
// v1.0.80: Claude's in drivers/claude/src/session-title.ts:37-47,160 (projectFolder, <id>.jsonl); Codex's and Muse's in the
// answers it recorded (drivers/rpc/fixtures/codex-0.167.2-steer-late.json, muse-1.4.25-steer-late.json: "path"); Grok's in
// fixtures/grok-1.0.92-goal-pause.json (.grok/sessions/<the directory it runs in, percent-encoded>/<id>/), where v1 ran it in
// the account's own room (driver.py:1804) and v2 runs it in the AI's home; Antigravity's in project_tools.py:278-300
// (brain/<id>/; v1 names no other file of it, so whatever has the id in its name there is taken). Claude's own directory is the account's home
// itself in v1 (drivers/claude/src/account.ts configDirOf) and .claude in it in v2 (app/drivers/wall_spec.cpp).
//
// A session goes on only when the file its harness resumes from is there (holds_it). A file with a second name (a hard link)
// is not read, as nowhere in v1's directory: it is left and counted, and a conversation whose own file is one starts afresh.
//
// Left where they are: sign-ins (another kind's), whatever a CLI makes again (caches, logs, shell snapshots, its programs,
// databases it fills from its own transcripts), and conversations no session of v1 names. Everything is streamed.
//
// Count: the files carried. SHA-256 over "<path under --to>\n<length>\n<sha256>\n" for each, in order.
#include "importer_homes.h"

#include "../drivers/protocol.h"
#include "../drivers/rooms.h"
#include "../drivers/sessions.h"
#include "importer_v1_state.h"
#include "v1_parsers.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <utility>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "vendor_homes";

struct ProviderLayout {
    std::string_view provider;
    std::string_view v2_prefix;                    // v1's home is this directory of v2's
    HomeFile::Folder folder;                       // how the first place names a working directory's folder
    std::vector<std::string_view> conversations;   // the first holds what a resume reads
    std::vector<std::string_view> settings;        // files, or directories taken whole
};

const std::vector<ProviderLayout>& layouts() {
    using F = HomeFile::Folder;
    static const std::vector<ProviderLayout> all = {
        {"claude", ".claude", F::Claude,
         {"projects", "file-history", "todos", "tasks"},
         {"settings.json", "settings.local.json", "CLAUDE.md", "keybindings.json", "agents", "commands", "skills",
          "output-styles", "hooks", "plugins"}},
        {"codex", "", F::None,
         {".codex/sessions", ".codex/archived_sessions", ".codex/generated_images"},
         {".codex/config.toml", ".codex/AGENTS.md", ".codex/AGENTS.override.md", ".codex/hooks.json", ".codex/prompts",
          ".codex/skills", ".codex/rules"}},
        {"grok", "", F::Grok,
         {".grok/sessions", ".nexus-grok-batches"},
         {".grok/config.toml", ".grok/settings.json", ".grok/user-settings.json", ".grok/AGENTS.md", ".grok/GROK.md",
          ".grok/skills", ".grok/commands", ".grok/hooks"}},
        {"antigravity", "", F::None,
         {".gemini/antigravity-cli"},
         {".gemini/config", ".gemini/GEMINI.md", ".gemini/antigravity-cli/settings.json",
          ".gemini/antigravity-cli/knowledge", ".gemini/antigravity-cli/skills"}},
        {"muse", "", F::None, {".local/share/muse/sessions"}, {".config/muse"}},
    };
    return all;
}

const ProviderLayout* layout_of(std::string_view provider) {
    for (const ProviderLayout& l : layouts()) {
        if (l.provider == provider) return &l;
    }
    return nullptr;
}

std::string joined(std::string_view a, std::string_view b) {
    if (a.empty() || b.empty()) return std::string(a.empty() ? b : a);
    return std::string(a) + "/" + std::string(b);
}

// The vendors' ids are of these characters; anything else (or a very short one, which would match by chance) names no file.
bool usable_id(std::string_view id) {
    return id.size() >= 8 && id.size() <= 128 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_';
    });
}

// `name` has `id` as a whole word of its own: <id>, <id>.jsonl, rollout-<time>-<id>.jsonl, <id>.db-wal.
bool names(std::string_view name, std::string_view id) {
    const auto wordy = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t at = name.find(id); at != std::string_view::npos; at = name.find(id, at + 1)) {
        const std::size_t end = at + id.size();
        if ((at == 0 || !wordy(name[at - 1])) && (end == name.size() || !wordy(name[end]))) return true;
    }
    return false;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// A directory of a vendor's that holds nothing of a conversation, whatever its files are named.
bool made_again(std::string_view name) { return name == "log" || name == "logs" || name == "cache" || name == "tmp"; }

bool same_name(std::string_view a, std::string_view b) { return !b.empty() && lower(a) == lower(b); }

// Whether an instance's machine is this one, as v1 and the engine decide it (v1.0.80 src/server/home.cpp:329-349;
// app/engine/roster_settings.cpp same_machine): the config's machine, else the host's short name; or the whole host name.
bool here(const V1Instance& in, const std::string& configured) {
    std::string host;
#if !defined(_WIN32)
    char name[256] = {};
    if (::gethostname(name, sizeof name - 1) == 0) host = name;
#endif
    return same_name(in.machine, configured) || same_name(in.machine, host.substr(0, host.find('.'))) ||
           same_name(in.machine, host);
}

// A vendor's own id for a conversation (a UUID): a directory of that name is one conversation, and nothing in it is another's.
bool conversation_id(std::string_view name) {
    if (name.size() != 36) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? name[i] != '-' : std::isxdigit(static_cast<unsigned char>(name[i])) == 0) return false;
    }
    return true;
}

class Planner {
public:
    Planner(V1Source& v1, HomesPlan& out) : v1_(v1), out_(out) {}

    struct Wanted {
        std::uint64_t session = 0;
        std::string id;
        std::string ai;
        std::string dir;      // where v2 runs it
        std::string v1_dir;   // where v1 did, as v1 names it
        std::string home;     // the home it goes to
    };

    // Every conversation of `wanted` under one account's home.
    Status conversations(const ProviderLayout& lay, const std::string& home, const std::vector<Wanted>& wanted) {
        for (std::size_t i = 0; i < lay.conversations.size(); ++i) {
            const std::string root(lay.conversations[i]);
            if (const Status st = find(lay, home, root, "", i == 0, wanted, 0); !st.ok()) return st;
        }
        return Status::Ok();
    }

    Status settings(const ProviderLayout& lay, const std::string& home, const std::string& ai, const std::string& to) {
        for (const std::string_view rel : lay.settings) {
            const std::string path(rel);
            const std::size_t slash = path.rfind('/');
            const std::string dir = slash == std::string::npos ? "" : path.substr(0, slash);
            const std::string leaf = slash == std::string::npos ? path : path.substr(slash + 1);
            const std::vector<V1DirEntry>* entries = nullptr;
            if (const Status st = list(joined(home, dir), entries, false); !st.ok()) return st;
            if (std::none_of(entries->begin(), entries->end(), [&](const V1DirEntry& e) { return e.name == leaf; })) {
                v1_.saw_none(joined(home, path));
            }
            for (const V1DirEntry& e : *entries) {
                if (e.name != leaf) continue;
                std::vector<std::string> files;
                if (const Status st = whole(home, path, e, files, true); !st.ok()) return st;
                for (const std::string& f : files) {
                    if (const Status st = add(lay, home, ai, to, f, HomeFile::Folder::None, "", "", 0); !st.ok()) return st;
                }
            }
        }
        return Status::Ok();
    }

private:
    // Listed once each: two AIs on one account look in the same places. `kept`: what is in it is carried or looked through,
    // so the receipt has its names; else it is where one setting was looked for, among what the CLI makes as it runs.
    Status list(const std::string& rel, const std::vector<V1DirEntry>*& out, bool kept = true) {
        const auto [at, fresh] = listed_.try_emplace(rel);
        if (fresh || (kept && kept_.count(rel) == 0)) {
            bool exists = false;
            const Status st = kept ? v1_.list_dir_kept(rel, at->second, exists, V1Growth::Still)
                                   : v1_.list_dir(rel, at->second, exists, V1Growth::Still);
            if (!st.ok()) return st;
            if (kept) kept_.insert(rel);
        }
        out = &at->second;
        return Status::Ok();
    }

    // Every file of `path` (itself, or all under it), as paths under `home`.
    Status whole(const std::string& home, const std::string& path, const V1DirEntry& e, std::vector<std::string>& files,
                 bool setting) {
        if (e.type == V1DirEntry::Type::File) {
            if (sign_in_file(e.name, setting)) {
                if (left_.insert(home + "/" + path).second) {
                    ++out_.sign_ins;
                    if (setting) out_.sign_in_settings.push_back(path);
                }
            } else if (e.shared) {
                out_.links += left_.insert(home + "/" + path).second;
            } else {
                files.push_back(path);
            }
            return Status::Ok();
        }
        if (e.type != V1DirEntry::Type::Dir) {
            out_.links += left_.insert(home + "/" + path).second;
            return Status::Ok();
        }
        const std::vector<V1DirEntry>* entries = nullptr;
        if (const Status st = list(home + "/" + path, entries); !st.ok()) return st;
        for (const V1DirEntry& sub : *entries) {
            if (const Status st = whole(home, path + "/" + sub.name, sub, files, setting); !st.ok()) return st;
        }
        return Status::Ok();
    }

    Status find(const ProviderLayout& lay, const std::string& home, const std::string& root, const std::string& under,
                bool main, const std::vector<Wanted>& wanted, int depth) {
        const std::string dir = joined(root, under);
        const std::vector<V1DirEntry>* entries = nullptr;
        if (const Status st = list(home + "/" + dir, entries); !st.ok()) return st;
        for (const V1DirEntry& e : *entries) {
            std::vector<const Wanted*> whose;
            for (const Wanted& w : wanted) {
                if (names(e.name, w.id)) whose.push_back(&w);
            }
            const std::string path = dir + "/" + e.name;
            if (whose.empty()) {
                // The dated and the per-directory folders the vendors file under are at most this deep.
                if (e.type == V1DirEntry::Type::Dir && conversation_id(e.name)) {
                    out_.others += main && lay.provider != "antigravity";
                } else if (e.type == V1DirEntry::Type::Dir && depth < 4 && !made_again(e.name)) {
                    if (const Status st = find(lay, home, root, joined(under, e.name), main, wanted, depth + 1); !st.ok()) {
                        return st;
                    }
                } else if (main && lay.provider != "antigravity" && e.type == V1DirEntry::Type::File) {
                    ++out_.others;
                }
                continue;
            }
            // Taken as it is, by one call: a conversation may be of a hundred thousand files, and v1 is stopped meanwhile.
            if (e.type != V1DirEntry::Type::Dir && (e.type != V1DirEntry::Type::File || e.shared)) {
                out_.links += left_.insert(home + "/" + path).second;
                continue;
            }
            const std::vector<V1DirEntry>* in = nullptr;
            if (e.type == V1DirEntry::Type::Dir) {
                if (const Status st = list(home + "/" + path, in); !st.ok()) return st;
            }
            for (const Wanted* w : whose) {
                HomeFile::Folder folder = main && !under.empty() ? lay.folder : HomeFile::Folder::None;
                const bool own = folder == HomeFile::Folder::Claude
                                     ? under == claude_folder(w->v1_dir) || under == claude_folder(w->dir)
                                     : under == grok_folder(v1_.root() + "/" + home + "/room");
                // Claude shortens a long directory's name in a way of its own: one found under another name stays there
                // while the AI works where it did.
                if (folder == HomeFile::Folder::Claude && !own && !w->dir.empty()) folder = HomeFile::Folder::None;
                if (const Status st = add(lay, home, w->ai, w->home, path, folder, root, w->dir, w->session, own, in != nullptr); !st.ok()) return st;
                if (main && holds_it(lay.provider, e.name, w->id, in)) out_.sessions[w->session].resume = HomeResume::Resume;
            }
        }
        return Status::Ok();
    }

    // Whether `name`, found for the conversation `id` and a directory when it has something `in` it, has what its harness resumes
    // from. v1 does not say which that is for Grok and Antigravity: anything of the conversation's there counts.
    static bool holds_it(std::string_view provider, const std::string& name, const std::string& id, const std::vector<V1DirEntry>* in) {
        const std::string file = id + ".jsonl";
        if (provider == "claude") return in == nullptr && name == file;
        if (provider == "codex") {
            return in == nullptr && name.size() >= file.size() && name.compare(name.size() - file.size(), file.size(), file) == 0;
        }
        if (provider == "muse") {
            return in != nullptr && std::any_of(in->begin(), in->end(), [](const V1DirEntry& e) {
                return e.name == "session.jsonl" && e.type == V1DirEntry::Type::File && !e.shared;
            });
        }
        return in == nullptr || !in->empty();
    }

    // `session`: whose conversation; 0 for a setting. `tree`: `path` is a whole directory.
    Status add(const ProviderLayout& lay, const std::string& home, const std::string& ai, const std::string& to, const std::string& path,
               HomeFile::Folder folder, const std::string& root, const std::string& dir, std::uint64_t session,
               bool first = false, bool tree = false) {
        HomeFile f;
        f.from = home + "/" + path;
        f.ai = ai;
        f.home = to;
        f.setting = session == 0;
        f.tree = tree;
        if (session != 0) f.sessions.push_back(session);
        const std::string base = joined(to, lay.v2_prefix);
        if (folder == HomeFile::Folder::None) {
            f.head = base;
            f.tail = path;
        } else {
            f.head = base + "/" + root;
            f.folder = folder;
            f.dir = dir;
            f.tail = path.substr(path.find('/', root.size() + 1) + 1);  // under the old folder
        }
        return put(std::move(f), first);
    }

    // One place, one file: a conversation may be filed under two directories (the session's own is the one that goes on),
    // be two sessions', or be found among the settings as well.
    Status put(HomeFile f, bool first) {
        const std::string to = f.to("");
        for (std::size_t cut = to.rfind('/'); cut != std::string::npos && cut != 0; cut = to.rfind('/', cut - 1)) {
            const auto above = place_.find(to.substr(0, cut));
            if (above != place_.end() && out_.files[above->second].tree) return Status::Ok();  // it comes with the directory it is in
        }
        if (f.tree && apart_.count(to) != 0) return apart(f, first);  // a third one for a place that is taken apart
        const auto [at, fresh] = place_.try_emplace(to, out_.files.size());
        if (fresh) {
            out_.files.push_back(std::move(f));
            return Status::Ok();
        }
        const std::size_t n = at->second;
        if (f.from != out_.files[n].from && (f.tree || out_.files[n].tree)) {
            // Two directories for one place, which are to be one.
            const HomeFile there = std::exchange(out_.files[n], HomeFile{});
            place_.erase(at);
            apart_.insert(to);
            if (const Status st = apart(there, false); !st.ok()) return st;
            return apart(f, first);
        }
        HomeFile& there = out_.files[n];
        f.setting = f.setting || there.setting;
        for (const std::uint64_t id : there.sessions) {
            if (std::find(f.sessions.begin(), f.sessions.end(), id) == f.sessions.end()) f.sessions.push_back(id);
        }
        if (!first) {
            f.from = there.from;
            f.link = there.link;
        }
        there = std::move(f);
        return Status::Ok();
    }

    // A directory that cannot be taken whole, since another is for the same place: what is directly in it, each for itself. Where two
    // of those are directories for one place, they are taken apart in turn. Nothing of a conversation is looked at, or left.
    Status apart(const HomeFile& f, bool first) {
        if (!f.tree) return put(f, first);
        const std::vector<V1DirEntry>* in = nullptr;
        if (const Status st = list(f.from, in); !st.ok()) return st;
        const std::vector<V1DirEntry> entries = *in;  // what is below may be listed too
        for (const V1DirEntry& e : entries) {
            if (e.type == V1DirEntry::Type::Other) continue;
            HomeFile one = f;
            one.tree = e.type == V1DirEntry::Type::Dir;
            one.link = e.type == V1DirEntry::Type::Symlink || e.shared;
            one.from += "/" + e.name;
            one.tail += "/" + e.name;
            if (const Status st = put(std::move(one), first); !st.ok()) return st;
        }
        return Status::Ok();
    }

    V1Source& v1_;
    HomesPlan& out_;
    std::map<std::string, std::vector<V1DirEntry>> listed_;
    std::set<std::string> kept_;
    std::map<std::string, std::size_t> place_;
    std::set<std::string> apart_;  // the places that two directories are for
    std::set<std::string> left_;  // counted once, whoever else looks there
};

class VendorHomesKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        plan_ = HomesPlan{};
        sizes_.clear();
        stopped_ = v1.stopped();
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        V1Registry roster;
        bool has_roster = false;
        if (const Status st = read_v1_roster(v1, kKind, roster, has_roster); !st.ok()) return st;
        if (const Status st = plan_vendor_homes(v1, store, has_roster ? &roster : nullptr, plan_); !st.ok()) return st;
        // A tree is known by its name and what is directly in it (Planner::list); a file by its stamp. Neither is read: v1 is
        // stopped, and what is deeper is compared before an AI may start (homes_check.h).
        for (const HomeFile& f : plan_.files) {
            if (f.tree || f.link || sizes_.count(f.from) != 0) continue;
            std::uint64_t size = 0;
            bool exists = false;
            if (const Status st = v1.saw_file(f.from, size, exists); !st.ok()) return st;
            if (exists) sizes_[f.from] = size;
        }
        plan_.files.erase(std::remove_if(plan_.files.begin(), plan_.files.end(),
                                         [&](const HomeFile& f) { return !f.tree && !f.link && sizes_.count(f.from) == 0; }),
                          plan_.files.end());
        return Status::Ok();
    }

    Status write(V1Source& v1, ImportSink& v2) override {
        tally_ = KindTally{};
        notices_.clear();
        std::string summed, trees;
        std::size_t whole = 0, settings = 0;
        for (const HomeFile& f : plan_.files) {
            const std::string to = f.to(v2.root());
            if (const Status st = v2.make_dirs(to.substr(0, to.rfind('/'))); !st.ok()) return st;
            const Status st = v2.place(to, [&](int dir, const std::string& name) { return v1.clone_to(f.from, dir, name); });
            if (!st.ok()) return st;
            if (f.tree) trees += f.from + "\t" + to + "\n";
            whole += f.tree;
            settings += f.setting;
            summed += to + "\n" + (f.tree ? std::string("directory") : f.link ? std::string("link") : std::to_string(sizes_[f.from])) + "\n";
        }
        if (!plan_.files.empty()) {
            if (!trees.empty()) {
                if (const Status st = v2.write_file(kHomesToCheck, trees); !st.ok()) return st;
            }
            if (const Status st = v2.sync_all(); !st.ok()) return st;
        }
        tally_.count = plan_.files.size();
        tally_.sha256 = sha256_hex_str(summed);
        const bool any = std::any_of(plan_.sessions.begin(), plan_.sessions.end(),
                                     [](const auto& s) { return s.second.resume != HomeResume::None; });
        if (!any && plan_.files.empty() && plan_.sign_ins + plan_.links + plan_.others == 0) return Status::Ok();
        if (!stopped_) {
            notices_.push_back("v1 is running, so nothing of its harnesses' homes is carried: each session starts afresh, "
                               "given a summary; the import at the switch, with v1 stopped, brings their conversations");
            return Status::Ok();
        }
        notices_.push_back(std::to_string(plan_.files.size() - settings) + " files and directories of conversations (" + std::to_string(whole) +
                           " whole directories, compared before an AI may start) and " + std::to_string(settings) +
                           " files of settings: each AI's own conversations and its account's settings. Left in v1: sign-ins (" +
                           std::to_string(plan_.sign_ins) + " by name among the settings), caches, logs, shell snapshots, the CLIs' programs "
                           "and databases (made again), and " + std::to_string(plan_.others) + " conversations no session names");
        if (plan_.links != 0) {
            notices_.push_back(std::to_string(plan_.links) + " links are not carried: only files with one name are");
        }
        if (!plan_.sign_in_settings.empty()) {
            std::string line = "left among the settings, since their names say a sign-in:";
            for (std::size_t i = 0; i < plan_.sign_in_settings.size() && i < 10; ++i) line += " " + plan_.sign_in_settings[i];
            const std::size_t more = plan_.sign_in_settings.size() - std::min<std::size_t>(plan_.sign_in_settings.size(), 10);
            notices_.push_back(line + (more != 0 ? " and " + std::to_string(more) + " more" : ""));
        }
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    HomesPlan plan_;
    std::map<std::string, std::uint64_t> sizes_;
    bool stopped_ = false;
    KindTally tally_;
    std::vector<std::string> notices_;
};

}  // namespace

std::string v2_harness_home(std::string_view provider, std::string_view ai, std::string_view account, std::string_view first) {
    const std::string of = std::string(provider) + "/" + std::string(ai);
    if (provider == "claude" || account.empty() || account == first) return "harness/" + of;
    return "harness-accounts/" + of + "/" + std::string(account);
}

std::string claude_folder(std::string_view dir) {
    std::string out(dir);
    for (char& c : out) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0) c = '-';
    }
    return out;
}

std::string grok_folder(std::string_view dir) {
    std::string out;
    for (const char c : dir) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) != 0 || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(c);
        } else {
            out.push_back('%');
            out.push_back("0123456789ABCDEF"[u >> 4]);
            out.push_back("0123456789ABCDEF"[u & 15u]);
        }
    }
    return out;
}

bool sign_in_file(std::string_view name, bool setting) {
    const std::string n = lower(name);
    const auto ends = [&n](std::string_view tail) {
        return n.size() >= tail.size() && n.compare(n.size() - tail.size(), tail.size(), tail) == 0;
    };
    // In the person's settings, any file its name says may hold one; not a text about them.
    if (setting && !ends(".md")) {
        for (const std::string_view word : {"token", "secret", "password", "cookie", "keyring", "login", "jwt"}) {
            if (n.find(word) != std::string::npos) return true;
        }
    }
    return n.find("auth.json") != std::string::npos || n.find("oauth") != std::string::npos ||
           n.find("credential") != std::string::npos || n.rfind(".nexus-enroll", 0) == 0 || ends(".pem") ||
           ends(".key") || ends(".p12");
}

std::string v2_start_dir(std::string_view provider, const std::string& home, const std::string& to_root, const std::string& project_dir) {
    const auto harness = drivers::parse_harness(provider);
    return harness ? drivers::driver_working_dir(*harness, to_root + "/" + home, project_dir, {}, false) : project_dir;
}

std::string HomeFile::to(const std::string& to_root) const {
    if (folder == Folder::None) return head + "/" + tail;
    const std::string named = v2_start_dir(folder == Folder::Claude ? "claude" : "grok", home, to_root,
                                           dir.empty() ? to_root + "/work/" + ai : dir);
    return head + "/" + (folder == Folder::Claude ? claude_folder(named) : grok_folder(named)) + "/" + tail;
}

SessionAccount session_account(const V1Registry* roster, const V1SessionInfo& info, bool continuing) {
    if (roster == nullptr || info.closed || info.archived) return {info.account, info.harness};
    const auto provider_of = [&](const std::string& account) -> std::string {
        for (const V1Account& a : roster->accounts) {
            if (a.name == account) return a.provider;
        }
        return {};
    };
    for (const V1Ai& ai : roster->ais) {
        if (ai.name != info.ai_name) continue;
        const std::string provider = provider_of(info.account);
        if (drivers::parse_harness(provider) &&
            std::find(ai.accounts.begin(), ai.accounts.end(), info.account) != ai.accounts.end()) {
            return {info.account, provider};
        }
        const std::string given = !ai.preferred.empty() ? ai.preferred : ai.accounts.empty() ? "" : ai.accounts.front();
        if (!given.empty() && drivers::parse_harness(provider_of(given)) &&
            (continuing || provider_of(given) == info.harness)) {
            return {given, provider_of(given)};
        }
    }
    return {info.account, provider_of(info.account)};
}

const V1Instance* other_instance(const V1Registry* roster, const V1SessionInfo& info) {
    if (roster == nullptr) return nullptr;
    for (const V1Ai& a : roster->ais) {
        if (a.name != info.ai_name) continue;
        for (std::size_t i = 1; i < a.instances.size(); ++i) {
            if (a.instances[i].name == info.instance) return &a.instances[i];
        }
    }
    return nullptr;
}

std::map<std::string, std::uint64_t> continuing_sessions(const V1StoreState& store, const V1Registry* roster) {
    std::map<std::string, std::uint64_t> out;
    for (const auto& [id, s] : store.sessions) {
        if (s.info.closed || s.info.archived || other_instance(roster, s.info) != nullptr ||
            (roster == nullptr && v2_instance(s.info.instance) != "local")) {
            continue;
        }
        out.emplace(s.info.ai_name, id);
    }
    return out;
}

std::map<std::string, std::string> first_accounts(const V1StoreState& store, const V1Registry& roster) {
    std::map<std::string, std::string> out;
    const auto going = continuing_sessions(store, &roster);
    for (const V1Ai& ai : roster.ais) {
        std::string& account = out[ai.name];
        account = !ai.preferred.empty() ? ai.preferred : ai.accounts.empty() ? std::string() : ai.accounts.front();
        const auto at = going.find(ai.name);
        if (at == going.end()) continue;
        const SessionAccount on = session_account(&roster, store.sessions.at(at->second).info, true);
        if (!on.account.empty()) account = on.account;
    }
    return out;
}

Status plan_vendor_homes(V1Source& v1, const V1StoreState& store, const V1Registry* roster, HomesPlan& out) {
    out = HomesPlan{};
    std::string configured;
    {
        std::string text;
        bool exists = false;
        if (const Status st = v1.read_file("config", text, exists); !st.ok()) return st;
        V1ServerSettings settings;
        // A line v1 would refuse is the dashboards kind's to say; the host's own name is then the machine's.
        if (exists && parse_v1_server_config(text, settings).ok()) configured = settings.machine;
    }
    const auto first = continuing_sessions(store, roster);
    using Home = std::pair<std::string, std::string>;  // provider, account
    std::map<Home, std::vector<Planner::Wanted>> wanted;
    std::map<std::string, std::string> starts_on;
    if (roster != nullptr) starts_on = first_accounts(store, *roster);
    const auto home_for = [&](const std::string& provider, const std::string& ai, const std::string& account) {
        const auto at = starts_on.find(ai);
        // Of an AI that is gone, or without a roster, nothing says which account is its first: all is in the one home.
        return v2_harness_home(provider, ai, account, at == starts_on.end() ? account : at->second);
    };
    std::map<std::pair<std::string, std::string>, std::string> account_of;  // AI, home: the account whose settings go there
    if (roster != nullptr) {
        // The session an AI goes on in says which account's settings are its; without one, ais.json does.
        for (const V1Ai& ai : roster->ais) {
            V1SessionInfo info;
            info.ai_name = ai.name;
            if (const auto at = first.find(ai.name); at != first.end()) info = store.sessions.at(at->second).info;
            const SessionAccount on = session_account(roster, info, true);
            if (!on.provider.empty()) account_of.try_emplace({ai.name, home_for(on.provider, ai.name, on.account)}, on.provider + "/" + on.account);
        }
        // Each further account's home has that account's own.
        for (const V1Ai& ai : roster->ais) {
            for (const V1Account& a : roster->accounts) {
                if (a.provider == "claude" || std::find(ai.accounts.begin(), ai.accounts.end(), a.name) == ai.accounts.end()) continue;
                account_of.try_emplace({ai.name, home_for(a.provider, ai.name, a.name)}, a.provider + "/" + a.name);
            }
        }
    }
    for (const auto& [id, s] : store.sessions) {
        const auto lead = first.find(s.info.ai_name);
        const SessionAccount on = session_account(roster, s.info, lead != first.end() && lead->second == id);
        HomeSession& hs = out.sessions[id];
        const V1Instance* in = nullptr;
        if (roster != nullptr) {
            const auto ai = std::find_if(roster->ais.begin(), roster->ais.end(),
                                         [&, n = s.info.ai_name](const V1Ai& a) { return a.name == n; });
            if (ai != roster->ais.end()) {
                if (!on.provider.empty()) {
                    account_of.try_emplace({ai->name, home_for(on.provider, ai->name, on.account)}, on.provider + "/" + on.account);
                }
                in = other_instance(roster, s.info);
                if (in == nullptr && !ai->instances.empty()) in = &ai->instances.front();
            }
        }
        if (in != nullptr && here(*in, configured)) {
            std::error_code ec;
            const auto real = std::filesystem::canonical(in->dir, ec);  // as the engine names it (ready_home)
            if (ec && ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory) {
                return Status::IoError("import: the directory of " + s.info.ai_name + ", " + in->dir + ": " + ec.message());
            }
            hs.dir = ec ? in->dir : real.string();
        }
        if (s.driver.session.empty()) continue;
        if (!v1.stopped()) {
            hs.resume = HomeResume::V1Running;
        } else if (!s.driver.session_account) {
            hs.resume = HomeResume::NoAccount;
        } else if (*s.driver.session_account != on.account || on.provider != s.info.harness) {
            hs.resume = HomeResume::OtherAccount;
        } else if (in != nullptr && !s.driver.session_dir.empty() && s.driver.session_dir != in->dir) {
            hs.resume = HomeResume::OtherDirectory;
        } else {
            hs.resume = HomeResume::NotFound;  // until its files are found
            if (usable_id(s.driver.session) && layout_of(on.provider) != nullptr && !on.account.empty()) {
                wanted[{on.provider, on.account}].push_back(
                    {id, s.driver.session, s.info.ai_name, hs.dir, in != nullptr ? in->dir : s.driver.session_dir,
                     home_for(on.provider, s.info.ai_name, on.account)});
            }
        }
    }
    if (!v1.stopped()) return Status::Ok();
    Planner planner(v1, out);
    for (const auto& [home, sessions] : wanted) {
        if (const Status st = planner.conversations(*layout_of(home.first),
                                                    "harness/" + home.first + "/" + home.second, sessions);
            !st.ok()) {
            return st;
        }
    }
    for (const auto& [who, account] : account_of) {
        const std::size_t slash = account.find('/');
        const ProviderLayout* lay = layout_of(std::string_view(account).substr(0, slash));
        if (lay == nullptr || slash + 1 == account.size()) continue;
        if (const Status st = planner.settings(*lay, "harness/" + account, who.first, who.second); !st.ok()) return st;
    }
    // What was found of a conversation that does not go on stays in v1.
    out.files.erase(std::remove_if(out.files.begin(), out.files.end(),
                                   [&](const HomeFile& f) {
                                       return f.from.empty() || (!f.setting && std::none_of(f.sessions.begin(), f.sessions.end(), [&](auto id) {
                                           return out.sessions[id].resume == HomeResume::Resume;
                                       }));
                                   }),
                    out.files.end());
    std::sort(out.files.begin(), out.files.end(), [](const HomeFile& a, const HomeFile& b) {
        return std::tie(a.head, a.dir, a.tail) < std::tie(b.head, b.dir, b.tail);
    });
    return Status::Ok();
}

std::unique_ptr<ImportKind> make_vendor_homes_kind() { return std::make_unique<VendorHomesKind>(); }

}  // namespace nexus::app::migration
