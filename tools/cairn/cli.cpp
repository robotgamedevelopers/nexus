#include "cli.hpp"
#include "call.hpp"
#include "memory.hpp"
#include "selftalk.hpp"
#include "store.hpp"
#include "util.hpp"

#include <sstream>
#include <utility>

namespace cairn {

namespace {

constexpr const char* kVersion = "dev";

constexpr const char* kIntro =
    "nova-cairn: the record an AI keeps for its next session: kept words, keyword search,\n"
    "and a self-talk check. Plain files; nothing is ever sent anywhere. Search is by\n"
    "keywords only: a paraphrase that shares almost no words with the entry is not found.\n";

constexpr const char* kLongHelp =
    "Long help for one verb: nova-cairn help <verb>. The full guide: cmd/nova-cairn/README.md.\n";

constexpr const char* kExits =
    "Exit 0 done, 1 a finding or a conflict, 2 could not run. Every refusal ends with what to run next.\n";

constexpr const char* kVerbList =
    "open, append, index, receipt, memory (search, check, stats, verify), self-talk, help, version";

struct HelpGroup {
    const char* title;
    const char* notes;
    std::vector<std::pair<const char*, const char*>> verbs;
};

const std::vector<HelpGroup>& help_groups() {
    static const std::vector<HelpGroup> kGroups = {
        {"Keep a session's words (a store is a directory you name):",
         "\n      Append to a session that does not exist yet opens it (publish=manual unless named); only open creates a store. Every write is synced to disk before OK. An entry is never overwritten: the same id\n"
         "      with the same words is duplicate=true (exit 0), with other words a conflict (exit 1).\n"
         "      The words, new ids and source must be valid UTF-8, so what is accepted is kept\n"
         "      byte for byte. receipt takes --store, --session and --entry (no stamp) and reads that entry\n"
         "      back as stored. --publish records a policy for later (default never on open): nothing is sent, and append and\n"
         "      receipt say published=false. --max <n> caps each kind index lists (default 20, 0\n"
         "      lists all); a capped kind ends with one MORE line for that kind.",
         {
             {"open", "open    --store <dir> --session <id> [--publish <never|manual|deferred|immediate>] [--source <ptr>]"},
             {"append", "append  --store <dir> --session <id> --entry <id> (--text <words> | --file <path|->) [--source <ptr>] [--publish <policy>]"},
             {"index", "index   --store <dir> [--session <id>] [--max <n>]"},
             {"receipt", "receipt --store <dir> --session <id> --entry <id> [--text]"},
         }},
        {"Search and check the memory (each --root: .md notes, and the entries of any store in it):",
         "\n      Every memory verb takes --exclude <glob>, repeatable, and writes nothing; the index is\n"
         "      built in memory each run. search prints the k best files for the words (default --channels bm25 --k 5), one hit each:\n"
         "      its best paragraph. A hit from a store entry names its store, session, entry and\n"
         "      stamp, for receipt. check does the same for each paragraph of a draft, and never\n"
         "      judges. verify (notes only) always needs --links gate or info; --links info with no\n"
         "      --coverage and no --frontmatter is refused, since it could not fail. It exits 1 on a\n"
         "      note no index names (--coverage), a link to a missing file, a note with no\n"
         "      frontmatter name: (--frontmatter), or with --links gate a [[wikilink]] to nothing.\n"
         "      A capped kind of finding ends with one MORE line for that kind (--fail-max).\n"
         "      Its globs match paths relative to --root (notes/*.md, not ~/memory/notes/*.md).",
         {
             {"memory search", "memory search --root <dir>... [--channels bm25] [--k <n>] <words>..."},
             {"memory check", "memory check  --root <dir>... [--channels bm25] [--k <n>] <file|->"},
             {"memory stats", "memory stats  --root <dir>..."},
             {"memory verify", "memory verify --root <dir> --links <gate|info> [--coverage <A:B>]... [--frontmatter <glob>]...\n                           [--exempt <prefix>]... [--fail-max <n>]"},
         }},
        {"Check self-talk:",
         "\n      Flags a first-person claim with a word of failure (STANDING), or a standing verdict in\n"
         "      neutral words (RANKING, FORECLOSURE, VERDICT-IDIOM, TRAIT). A dated claim is a record,\n"
         "      never flagged. Exit 1 on findings. A green clears the known shapes, never the file.",
         {
             {"self-talk", "self-talk [--skip <basename>]... [--rule-doc <basename>]... [--max <n>] <file|->..."},
         }},
        {"Other:",
         "\n      help <verb> or <verb> -h prints one verb's help.",
         {
             {"help", "help [<verb>]"},
             {"version", "version"},
         }},
    };
    return kGroups;
}

}  // namespace

bool cairn_help(std::ostream& w, const std::string& path) {
    if (path.empty()) {
        w << kIntro;
        for (const auto& g : help_groups()) {
            for (const auto& v : g.verbs) {
                auto fields = split_fields_ws(v.second);
                w << "  nova-cairn";
                for (const auto& f : fields) w << " " << f;
                w << "\n";
            }
        }
        w << kLongHelp << "\n" << kExits;
        return true;
    }
    std::ostringstream b;
    for (const auto& g : help_groups()) {
        std::vector<std::string> lines;
        for (const auto& v : g.verbs) {
            std::string_view vp(v.first);
            if (vp == path || starts_with(vp, path + " ")) {
                lines.push_back(std::string("  nova-cairn ") + v.second);
            }
        }
        if (!lines.empty()) {
            b << "\n" << g.title << "\n";
            for (size_t i = 0; i < lines.size(); ++i) {
                if (i > 0) b << "\n";
                b << lines[i];
            }
            b << g.notes << "\n";
        }
    }
    std::string body = b.str();
    if (body.empty()) return false;
    w << kIntro << body << "\n" << kExits;
    return true;
}

int cairn_run(const std::vector<std::string>& args, const std::string& stdin_data,
              std::ostream& stdout_os, std::ostream& stderr_os) {
    if (args.empty() || args[0] == "-h" || args[0] == "--help") {
        cairn_help(stdout_os, "");
        return 0;
    }
    const std::string& verb = args[0];
    std::vector<std::string> rest(args.begin() + 1, args.end());
    auto help_fn = [](std::ostream& w, const std::string& p) { (void)cairn_help(w, p); };

    if (verb == "mcp-call") {
        if (rest.empty() || rest.size() > 3) return 2;
        std::string session = rest.size() > 1 ? rest[1] : "";
        std::string previous = rest.size() > 2 ? rest[2] : "";
        std::string err;
        if (!handle_note_in(rest[0], session, previous, stdin_data, stdout_os, err)) {
            stderr_os << err << "\n";
            return 1;
        }
        return 0;
    }
    if (verb == "open" || verb == "append" || verb == "index" || verb == "receipt") {
        return run_store(verb, rest, stdin_data, stdout_os, stderr_os, help_fn);
    }
    if (verb == "self-talk") {
        return run_selftalk(rest, stdin_data, stdout_os, stderr_os, help_fn);
    }
    if (verb == "memory") {
        return run_memory(rest, stdin_data, stdout_os, stderr_os, help_fn);
    }
    if (verb == "version") {
        FlagParser fs;
        int code = fs.parse("version", rest, stdout_os, stderr_os, help_fn);
        if (code >= 0) return code;
        if (!fs.positionals().empty()) {
            return refused(stderr_os, "version", "version takes no argument", "");
        }
        stdout_os << "nova-cairn " << kVersion << "\n";
        return 0;
    }
    if (verb == "help") {
        FlagParser fs;
        int code = fs.parse("help", rest, stdout_os, stderr_os, help_fn);
        if (code >= 0) return code;
        std::string path;
        for (size_t i = 0; i < fs.positionals().size(); ++i) {
            if (i > 0) path.push_back(' ');
            path += fs.positionals()[i];
        }
        if (path == "help") path.clear();
        if (!cairn_help(stdout_os, path)) {
            return refused(stderr_os, "help", "no verb " + path + "; the verbs are " + kVerbList, "nova-cairn help");
        }
        return 0;
    }
    say(stderr_os, "nova-cairn", "unknown verb " + verb + "; the verbs are " + kVerbList, "nova-cairn help");
    return 2;
}

}  // namespace cairn
