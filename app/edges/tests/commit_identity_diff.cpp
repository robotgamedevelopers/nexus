// Differential functional test of the Co-authored-by reading in edges/commit_identity.h against real git.
//
// Random commit messages over an alphabet of every byte 0x00-0x20, 0x7f, CR, VT, FF, NBSP (UTF-8 and bare 0xA0),
// '<' '>' '@' ':', the guarded address in pieces, and Co-authored-by in mixed case with blanks around its ':'. Each
// message becomes a commit by `git commit-tree`, `git fsck --strict` judges every commit, and git's own trailer parser
// reads it three ways: `git interpret-trailers --parse` on the message, and `git log` with
// %(trailers:key=Co-authored-by,valueonly) both unfolded and not. The module reads the same object from
// `git cat-file --batch` with parse_commit_object.
//
// A failure is a commit fsck accepts where any of git's Co-authored-by values names the guarded address (in
// identity_match_form) and names_guarded_address does not: git would credit the guarded person and the push guard would
// let it through. A commit the module refuses outright is a refused push, so it is no failure. Exit 0 only with no
// failure, and only when the generator made enough guarded cases to mean something.
//
// Usage: app_edges_identity_diff <git> <cases> [seed] [threads]
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "edges/commit_identity.h"

extern char** environ;

namespace {

namespace fs = std::filesystem;
using nexus::app::edges::CommitIdentity;
using nexus::app::edges::identity_match_form;
using nexus::app::edges::names_guarded_address;
using nexus::app::edges::parse_commit_object;

const std::string kGuarded = "guarded@example.com";
// A guarded GitHub noreply entry with an id (example values): GitHub credits "4242+<any login>@users.noreply.github.com"
// to that account, so the generator also writes the id form under other logins.
const std::string kGuardedId = "4242+guarded-login@users.noreply.github.com";
const std::string kEmptyTree = "4b825dc642cb6eb9a060e54bf8d69288fbee4904";

std::string git_path;

// Runs argv with stdin from in_path (or /dev/null) and stdout and stderr into out_path; returns the exit status.
int run(const std::vector<std::string>& argv, const std::string& in_path, const std::string& out_path,
        const std::string& cwd, const std::string& author_email = "a@example.org",
        const std::string& committer_email = "c@example.org") {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, in_path.empty() ? "/dev/null" : in_path.c_str(), O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    std::vector<std::string> env = {"PATH=/usr/bin:/bin", "HOME=/nonexistent", "GIT_CONFIG_NOSYSTEM=1",
                                    "GIT_CONFIG_GLOBAL=/dev/null", "LC_ALL=C", "GIT_AUTHOR_NAME=A",
                                    "GIT_AUTHOR_EMAIL=" + author_email, "GIT_COMMITTER_NAME=C",
                                    "GIT_COMMITTER_EMAIL=" + committer_email, "GIT_AUTHOR_DATE=1700000000 +0000",
                                    "GIT_COMMITTER_DATE=1700000000 +0000"};
    // posix_spawn has no portable chdir file action, so git gets -C where it needs a directory (cwd is a git repo).
    std::vector<std::string> args = argv;
    if (!cwd.empty()) args.insert(args.begin() + 1, {"-C", cwd});
    std::vector<char*> av;
    for (std::string& a : args) av.push_back(a.data());
    av.push_back(nullptr);
    std::vector<char*> ev;
    for (std::string& e : env) ev.push_back(e.data());
    ev.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, av[0], &fa, nullptr, av.data(), ev.data());
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return 127;
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return 126;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 125;
}

std::string read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void write_file(const std::string& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

// ---- the generator ----
struct Gen {
    std::mt19937_64 rng;
    explicit Gen(std::uint64_t seed) : rng(seed) {}
    std::size_t pick(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng); }
    bool chance(int one_in) { return pick(static_cast<std::size_t>(one_in)) == 0; }

    // One "odd" byte sequence: every byte 0x00-0x20, 0x7f, NBSP (UTF-8 and bare), '<' '>' '@' ':'.
    std::string odd() {
        const std::size_t k = pick(0x21 + 7);
        if (k <= 0x20) return std::string(1, static_cast<char>(k));
        switch (k - 0x21) {
            case 0: return "\x7f";
            case 1: return "\xc2\xa0";
            case 2: return "\xa0";
            case 3: return "<";
            case 4: return ">";
            case 5: return "@";
            default: return ":";
        }
    }
    // The bytes git counts as starting a continuation, plus the near misses (VT, FF, NBSP, NUL, other controls).
    std::string lead() {
        static const char* const leads[] = {" ", "\t", "\r", "\v", "\f", "\xc2\xa0", "\xa0", "\x01", "\x1f", "  ",
                                            "\r ", " \r", "\t\t"};
        if (chance(6)) return odd();
        return leads[pick(sizeof(leads) / sizeof(leads[0]))];
    }
    std::string key() {
        std::string k = "co-authored-by";
        for (char& c : k) {
            if (chance(2)) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        std::string pre;
        if (chance(8)) pre = lead();  // an indented key: not a trailer to git, still read by the module
        std::string mid;
        const std::size_t blanks = chance(3) ? pick(3) : 0;
        for (std::size_t i = 0; i < blanks; ++i) mid += chance(4) ? lead() : (chance(2) ? " " : "\t");
        if (chance(20)) k += "-x";  // a different key
        return pre + k + mid + ":";
    }
    // The guarded address (or the guarded id under some login), possibly cased, cut by folds or odd bytes.
    std::string address() {
        static const char* const logins[] = {"guarded-login", "renamed", "x", "other-person"};
        static const char* const ids[] = {"4242+", "04242+", "0004242+", "14242+", "424+"};
        std::string a = chance(3) ? std::string(ids[pick(5)]) + logins[pick(4)] + "@users.noreply.github.com" : kGuarded;
        if (chance(3)) {
            for (char& c : a) {
                if (chance(2)) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
        }
        std::string out;
        for (char c : a) {
            if (!out.empty() && chance(14)) out += chance(2) ? "\n" + lead() : odd();
            out.push_back(c);
        }
        return out;
    }
    std::string noise(std::size_t max) {
        static const std::string text = "abcdefgxyzGLENN <>@:.-_ ";
        std::string s;
        const std::size_t n = pick(max + 1);
        for (std::size_t i = 0; i < n; ++i) s += chance(5) ? odd() : std::string(1, text[pick(text.size())]);
        return s;
    }
    std::string value() {
        std::string v;
        const std::size_t parts = 1 + pick(4);
        for (std::size_t i = 0; i < parts; ++i) {
            switch (pick(6)) {
                case 0: v += noise(6); break;
                case 1: v += " "; break;
                case 2: v += "<" + address() + ">"; break;
                case 3: v += address(); break;
                case 4: v += "\n" + lead() + noise(4); break;
                default: v += "Name"; break;
            }
        }
        return v;
    }
    std::string line() {
        switch (pick(10)) {
            case 0: case 1: case 2: case 3: return key() + value();
            case 4: return "Signed-off-by: S <s@example.org>";
            case 5: return lead() + noise(10);
            case 6: return noise(12);
            case 7: return chance(2) ? "---" : "# " + noise(6);
            case 8: return "";
            default: return "Reviewed-by: R <" + address() + ">";
        }
    }
    // An author or committer email: ordinary, the guarded address, or a noreply address whose id is 4242 written with
    // or without leading zeros, or a near-miss id.
    std::string ident_email() {
        static const char* const emails[] = {"a@example.org", "guarded@example.com", "GUARDED@Example.COM",
                                             "4242+x@users.noreply.github.com", "04242+y@users.noreply.github.com",
                                             "0004242+Renamed@users.noreply.github.com",
                                             "14242+x@users.noreply.github.com", "424+x@users.noreply.github.com",
                                             "4242+x@example.com"};
        return chance(2) ? "a@example.org" : emails[pick(sizeof(emails) / sizeof(emails[0]))];
    }
    std::string message() {
        std::string m = "subject " + noise(6) + "\n";
        if (chance(3)) m += "\nbody " + noise(20) + "\n";
        m += "\n";
        const std::size_t n = 1 + pick(6);
        for (std::size_t i = 0; i < n; ++i) m += line() + "\n";
        if (chance(4)) m += noise(3);  // no final newline sometimes
        return m;
    }
};

// ---- git's view ----
// interpret-trailers --parse prints "token: value" per trailer; the Co-authored-by values.
std::vector<std::string> parse_interpret(const std::string& out) {
    std::vector<std::string> v;
    std::size_t at = 0;
    while (at < out.size()) {
        std::size_t nl = out.find('\n', at);
        if (nl == std::string::npos) nl = out.size();
        const std::string line = out.substr(at, nl - at);
        at = nl + 1;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        if (key == "co-authored-by") v.push_back(line.substr(colon + 1));
    }
    return v;
}

// Whether git's value credits a guarded account. Written independently of the module's rule: the value with every
// byte <= 0x20 and 0x7f dropped, lower-cased, holds the address, or holds a digit run that is 4242 as a number
// (leading zeros allowed), '+', a login of [a-z0-9-] and "@users.noreply.github.com".
bool names(const std::vector<std::string>& values) {
    for (const std::string& v : values) {
        std::string f;
        for (char c : v) {
            const auto u = static_cast<unsigned char>(c);
            if (u > 0x20 && u != 0x7f) f.push_back(static_cast<char>(std::tolower(u)));
        }
        if (f.find(kGuarded) != std::string::npos) return true;
        // An id is the whole digit run before the '+', read as a number (leading zeros dropped): 4242 and only 4242.
        for (std::size_t plus = f.find('+'); plus != std::string::npos; plus = f.find('+', plus + 1)) {
            std::size_t start = plus;
            while (start > 0 && std::isdigit(static_cast<unsigned char>(f[start - 1]))) --start;
            std::size_t first = start;
            while (first + 1 < plus && f[first] == '0') ++first;
            if (start == plus || f.compare(first, plus - first, "4242") != 0 || plus - first != 4) continue;
            std::size_t k = plus + 1;
            while (k < f.size() && (std::isalnum(static_cast<unsigned char>(f[k])) || f[k] == '-')) ++k;
            if (k > plus + 1 && f.compare(k, 25, "@users.noreply.github.com") == 0) return true;
        }
    }
    return false;
}

// Whether an author or committer email (git's %ae/%ce) is a guarded account, written independently of the module:
// the address itself (any case), or "<digits>+<login>@users.noreply.github.com" whose digits are 4242 as a number.
bool ident_names(const std::string& email) {
    std::string e;
    for (char c : email) e.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    if (e == kGuarded) return true;
    const std::string host = "@users.noreply.github.com";
    const std::size_t plus = e.find('+');
    if (plus == std::string::npos || e.size() <= host.size() || e.compare(e.size() - host.size(), host.size(), host) != 0) {
        return false;
    }
    std::size_t first = 0;
    for (std::size_t i = 0; i < plus; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(e[i]))) return false;
    }
    while (first + 1 < plus && e[first] == '0') ++first;
    return plus - first == 4 && e.compare(first, 4, "4242") == 0;
}

std::string escape(const std::string& s) {
    std::string o;
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x21 && c < 0x7f && c != '\\') {
            o.push_back(static_cast<char>(c));
        } else {
            char b[8];
            std::snprintf(b, sizeof b, "\\x%02x", c);
            o += b;
        }
    }
    return o;
}

struct Totals {
    std::atomic<long> cases{0}, commit_tree_refused{0}, fsck_flagged{0}, module_refused{0}, git_names{0},
        module_names{0}, failures{0}, failures_fsck_flagged{0}, exact_mismatch{0}, git_views_disagree{0};
    std::mutex mu;
    std::vector<std::string> examples;
};

void run_batch(const fs::path& dir, std::uint64_t seed, long first, long count, Totals& t) {
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string repo = (dir / "r.git").string();
    const std::string tmp = (dir / "out").string();
    if (run({git_path, "init", "-q", "--bare", repo}, "", tmp, "") != 0) {
        std::fprintf(stderr, "git init failed: %s\n", read_file(tmp).c_str());
        std::exit(2);
    }
    run({git_path, "--git-dir=" + repo, "hash-object", "-w", "-t", "tree", "/dev/null"}, "", tmp, "");

    std::vector<std::string> msgs, shas;
    for (long i = 0; i < count; ++i) {
        Gen g(seed * 0x9E3779B97F4A7C15ull + static_cast<std::uint64_t>(first + i));
        msgs.push_back(g.message());
        const std::string author_email = g.ident_email();
        const std::string committer_email = g.ident_email();
        const std::string mp = (dir / ("m" + std::to_string(i))).string();
        write_file(mp, msgs.back());
        std::string sha;
        if (run({git_path, "--git-dir=" + repo, "commit-tree", kEmptyTree, "-F", mp}, "", tmp, "", author_email,
                committer_email) == 0) {
            sha = read_file(tmp);
            while (!sha.empty() && (sha.back() == '\n')) sha.pop_back();
            if (sha.size() > 40) sha = sha.substr(sha.size() - 40);  // a warning may precede it on stderr
        }
        shas.push_back(sha);
    }

    // fsck --strict over every object; any commit it names is flagged.
    run({git_path, "--git-dir=" + repo, "fsck", "--strict", "--no-dangling", "--no-progress"}, "", tmp, "");
    const std::string fsck = read_file(tmp);

    // The objects as the module reads them, and git log's two trailer views, each in one process.
    std::string list;
    for (const std::string& s : shas) {
        if (!s.empty()) list += s + "\n";
    }
    const std::string list_path = (dir / "list").string();
    write_file(list_path, list);
    run({git_path, "--git-dir=" + repo, "cat-file", "--batch"}, list_path, tmp, "");
    const std::string batch = read_file(tmp);
    run({git_path, "--git-dir=" + repo, "-c", "log.showSignature=false", "log", "--no-walk=unsorted", "--stdin",
         "--format=%xff%xfd%H%xff%xfe%(trailers:key=Co-authored-by,valueonly,unfold,separator=%xff%xfc)%xff%xfe"
         "%(trailers:key=Co-authored-by,valueonly,separator=%xff%xfc)%xff%xfe%ae%xff%xfe%ce%xff%xfe"},
        list_path, tmp, "");
    const std::string logged = read_file(tmp);

    // Index the batch and log answers by SHA.
    std::vector<std::pair<std::string, std::string>> bodies;  // sha -> body
    for (std::size_t at = 0; at < batch.size();) {
        const std::size_t nl = batch.find('\n', at);
        if (nl == std::string::npos) break;
        const std::string head = batch.substr(at, nl - at);
        const std::size_t sp2 = head.rfind(' ');
        const std::size_t size = std::strtoul(head.c_str() + sp2 + 1, nullptr, 10);
        bodies.emplace_back(head.substr(0, 40), batch.substr(nl + 1, size));
        at = nl + 1 + size + 1;
    }
    auto split = [](const std::string& s, const std::string& sep) {
        std::vector<std::string> v;
        if (s.empty()) return v;
        std::size_t at = 0;
        for (;;) {
            const std::size_t k = s.find(sep, at);
            v.push_back(s.substr(at, k == std::string::npos ? std::string::npos : k - at));
            if (k == std::string::npos) break;
            at = k + sep.size();
        }
        return v;
    };
    struct LogRec {
        std::vector<std::string> unfolded, folded;
        std::string ae, ce;
    };
    std::vector<std::pair<std::string, LogRec>> logs;
    for (const std::string& rec : split(logged, "\xff\xfd")) {
        const std::vector<std::string> f = split(rec, "\xff\xfe");
        if (f.size() < 5 || f[0].size() != 40) continue;
        logs.push_back({f[0], {split(f[1], "\xff\xfc"), split(f[2], "\xff\xfc"), f[3], f[4]}});
    }

    for (long i = 0; i < count; ++i) {
        ++t.cases;
        const std::string& sha = shas[static_cast<std::size_t>(i)];
        if (sha.size() != 40) {
            ++t.commit_tree_refused;
            continue;
        }
        const bool flagged = fsck.find(sha) != std::string::npos;
        if (flagged) ++t.fsck_flagged;

        // git's views.
        const std::string mp = (dir / ("m" + std::to_string(i))).string();
        run({git_path, "interpret-trailers", "--parse"}, mp, tmp, "");
        const std::vector<std::string> interp = parse_interpret(read_file(tmp));
        LogRec lr;
        for (auto& l : logs) {
            if (l.first == sha) lr = l.second;
        }
        const bool git_named = names(interp) || names(lr.unfolded) || names(lr.folded) || ident_names(lr.ae) ||
                               ident_names(lr.ce);
        if (names(interp) != names(lr.unfolded)) ++t.git_views_disagree;  // divider handling differs; information
        if (git_named) ++t.git_names;

        // The module's view.
        std::string body;
        for (auto& b : bodies) {
            if (b.first == sha) body = b.second;
        }
        CommitIdentity id;
        const bool parsed = parse_commit_object(sha, body, id).ok();
        if (!parsed) {
            ++t.module_refused;
            continue;
        }
        std::string g, role;
        const bool module_named = names_guarded_address(id, {kGuarded, kGuardedId}, g, role);
        if (module_named) ++t.module_names;
        // Exactness: every unfolded value git reports is one the module returned.
        std::multiset<std::string> mine;
        for (const auto& c : id.co_authors) mine.insert(c.raw);
        for (const std::string& v : lr.unfolded) {
            auto it = mine.find(v);
            if (it == mine.end()) {
                ++t.exact_mismatch;
                break;
            }
            mine.erase(it);
        }
        if (git_named && !module_named) {
            if (flagged) {
                ++t.failures_fsck_flagged;
            } else {
                ++t.failures;
            }
            std::lock_guard<std::mutex> lk(t.mu);
            if (t.examples.size() < 12) {
                std::string mine_raw;
                for (const auto& c : id.co_authors) mine_raw += "[" + escape(c.raw) + "]";
                t.examples.push_back(std::string(flagged ? "[fsck-flagged] " : "") + "case " +
                                     std::to_string(first + i) + " sha " + sha + " body " +
                                     std::to_string(body.size()) + " module " + mine_raw + " message=" +
                                     escape(msgs[static_cast<std::size_t>(i)]));
            }
        }
    }
    fs::remove_all(dir);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <git> <cases> [seed] [threads]\n", argv[0]);
        return 2;
    }
    git_path = argv[1];
    if (std::string(argv[2]) == "--show") {  // app_edges_identity_diff <git> --show <sha> < cat-file body
        const std::string body(std::istreambuf_iterator<char>(std::cin), {});
        CommitIdentity id;
        const auto st = parse_commit_object(argv[3], body, id);
        std::printf("parse %s %s\n", st.ok() ? "ok" : "refused", st.what.c_str());
        for (const auto& c : id.co_authors) std::printf("raw=[%s]\n", escape(c.raw).c_str());
        return 0;
    }
    const long cases = std::strtol(argv[2], nullptr, 10);
    const std::uint64_t seed = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 20261210u;
    const unsigned threads = argc > 4 ? static_cast<unsigned>(std::strtoul(argv[4], nullptr, 10)) : 4u;
    // A directory of this run's own: two runs (the sample and the nightly) may share a working directory.
    const fs::path base = fs::current_path() / ("work_identity_diff_" + std::to_string(seed) + "_" +
                                                std::to_string(static_cast<long>(::getpid())));
    fs::remove_all(base);
    Totals t;
    const long batch = 1000;
    std::atomic<long> next{0};
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < threads; ++w) {
        pool.emplace_back([&, w] {
            for (;;) {
                const long first = next.fetch_add(batch);
                if (first >= cases) break;
                run_batch(base / ("w" + std::to_string(w)), seed, first, std::min(batch, cases - first), t);
            }
        });
    }
    for (auto& th : pool) th.join();
    fs::remove_all(base);

    std::printf("app_edges_identity_diff: seed %llu, %ld cases: commit-tree refused %ld, fsck --strict flagged %ld, "
                "module refused %ld; git names the guarded address in %ld, the module in %ld; failures %ld "
                "(fsck-clean), %ld more on fsck-flagged commits; unfolded values not returned exactly %ld; "
                "interpret-trailers vs log disagree %ld\n",
                static_cast<unsigned long long>(seed), t.cases.load(), t.commit_tree_refused.load(),
                t.fsck_flagged.load(), t.module_refused.load(), t.git_names.load(), t.module_names.load(),
                t.failures.load(), t.failures_fsck_flagged.load(), t.exact_mismatch.load(),
                t.git_views_disagree.load());
    for (const std::string& e : t.examples) std::printf("  FAILURE %s\n", e.c_str());
    if (t.cases.load() != cases) return 1;
    if (t.git_names.load() * 20 < cases) {
        std::printf("app_edges_identity_diff: too few guarded cases (%ld of %ld): the generator is not testing\n",
                    t.git_names.load(), cases);
        return 1;
    }
    return (t.failures.load() == 0 && t.failures_fsck_flagged.load() == 0) ? 0 : 1;
}
