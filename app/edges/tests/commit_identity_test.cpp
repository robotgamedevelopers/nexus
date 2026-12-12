// Tests of app/edges/commit_identity: commit identities read from raw object bytes.
//
//   1. SHA-1 against FIPS 180 vectors (one- and two-block padding).
//   2. A seeded property test over the header parser: random well-formed commits round-trip exactly; each mutation
//      (duplicate author, missing committer, foreign encoding, NUL, malformed ident or timezone, flipped byte,
//      wrong order) is refused.
//   3. Real git, local repos only (no network). Each case is a reversed witness: the old reader (git log --format
//      through the job log ring, as GitEngine's push guard read identities at 20da1ee8) gets it wrong, and this module
//      reads it exactly or refuses: an IBM037 encoding header, a 64 KiB+ ident, 1100 commits, a duplicate author
//      line, a non-commit object, and an object whose bytes do not hash to its name.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "check.h"
#include "edges/commit_identity.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::edges;
using namespace nexus::app::jobs;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

class AllowAllCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return true; }
};

// The tests' wall: tags the job and runs it through /usr/bin/env (the job manager refuses a no-op wrap).
class PassWall final : public WallEnforcer {
public:
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_EDGE_WALL=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
        return Status{};
    }
};

std::string find_pinned(const std::vector<const char*>& candidates) {
    for (const char* p : candidates) {
#if !defined(_WIN32)
        if (::access(p, X_OK) == 0) return p;
#else
        if (fs::exists(p)) return p;
#endif
    }
    return {};
}

int run_sync(const std::string& bin, const std::vector<std::string>& args) {
    nexus::core::platform::SpawnOptions so;
    so.argv.push_back(bin);
    for (const std::string& a : args) so.argv.push_back(a);
    nexus::core::platform::Process proc;
    if (!nexus::core::platform::Process::spawn(so, proc).ok()) return 127;
    nexus::core::platform::ExitStatus st;
    if (!proc.wait(st).ok()) return 126;
    return st.signaled ? 125 : st.code;
}

std::string read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// stdout of `git -C repo <args>` (test setup only), via a file.
std::string git_out(const std::string& git, const std::string& repo, const std::vector<std::string>& args) {
    const std::string out = repo + "/../git-out.txt";
    std::vector<std::string> a = {"-c", "g=$1; r=$2; o=$3; shift 3; exec \"$g\" -C \"$r\" \"$@\" >\"$o\"", "sh", git, repo, out};
    for (const std::string& x : args) a.push_back(x);
    if (run_sync("/bin/sh", a) != 0) return {};
    std::string s = read_file(out);
    while (!s.empty() && s.back() == '\n') s.pop_back();
    return s;
}

std::string build_commit(const std::string& tree, const std::vector<std::string>& parents, const std::string& author,
                         const std::string& committer, const std::string& extra_headers, const std::string& message) {
    std::string b = "tree " + tree + "\n";
    for (const std::string& p : parents) b += "parent " + p + "\n";
    b += "author " + author + "\n";
    b += "committer " + committer + "\n";
    b += extra_headers;
    b += "\n" + message;
    return b;
}

std::string framed_sha(const std::string& body) {
    std::string f = "commit " + std::to_string(body.size());
    f.push_back('\0');
    return sha1_hex(f + body);
}

// ---- 1 ----
void sha1_vectors() {
    phase("sha1_vectors");
    CHECK(sha1_hex("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(sha1_hex("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(sha1_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(sha1_hex(std::string(1000000, 'a')) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    // git's own framing: the empty blob and the empty tree.
    std::string blob = "blob 0";
    blob.push_back('\0');
    CHECK(sha1_hex(blob) == "e69de29bb2d1d6434b8b29ae775ad8c2e48c5391");
    std::string tree = "tree 0";
    tree.push_back('\0');
    CHECK(sha1_hex(tree) == "4b825dc642cb6eb9a060e54bf8d69288fbee4904");
}

// ---- 2 ----
std::string random_text(std::mt19937& rng, std::size_t max_len, bool email) {
    // Printable bytes other than '<' '>' and (for names) leading/trailing blanks; '|' and NUL-free high bytes included.
    static const std::string alphabet =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_+|!#$%&'*/=?^`{}~@ ,;:\"()[]\\";
    std::uniform_int_distribution<std::size_t> len(email ? 1 : 0, max_len);
    std::uniform_int_distribution<std::size_t> pick(0, alphabet.size() + 3);
    std::string s;
    const std::size_t n = len(rng);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t k = pick(rng);
        if (k < alphabet.size()) {
            s.push_back(alphabet[k]);
        } else {
            s.push_back(static_cast<char>(0xC3));
            s.push_back(static_cast<char>(0xA9));  // UTF-8 e-acute
        }
    }
    if (!email) {
        while (!s.empty() && s.front() == ' ') s.erase(0, 1);
    }
    return s;
}

// git's unfold_value (trailer.c), written out independently: each newline and the whitespace after it become one
// space; the result is trimmed of isspace.
// git's isspace: sane_ctype's GIT_SPACE, HT LF CR SP (git 2.53.0 ctype.c); not VT or FF.
bool git_isspace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
std::string git_unfold(const std::string& v) {
    std::string out;
    for (std::size_t i = 0; i < v.size();) {
        const char c = v[i++];
        if (c == '\n') {
            while (i < v.size() && git_isspace(v[i])) ++i;
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    std::size_t b = 0, e = out.size();
    while (b < e && git_isspace(out[b])) ++b;
    while (e > b && git_isspace(out[e - 1])) --e;
    return out.substr(b, e - b);
}

// One commit whose message is "s\n\n" + trailer_text + "\n"; its single Co-authored-by entry.
CoAuthorTrailer only_co_author(const std::string& trailer_text, std::size_t* count = nullptr) {
    const std::string body = build_commit("4b825dc642cb6eb9a060e54bf8d69288fbee4904", {}, "A <a@x> 1 +0000",
                                          "C <c@x> 1 +0000", "", "s\n\n" + trailer_text + "\n");
    CommitIdentity ci;
    CHECK_OK(parse_commit_object(framed_sha(body), body, ci));
    if (count != nullptr) *count = ci.co_authors.size();
    return ci.co_authors.empty() ? CoAuthorTrailer{} : ci.co_authors[0];
}

// GitHub noreply addresses: an entry stands for its login, with or without "<id>+", in both directions.
void noreply_forms() {
    phase("noreply_forms");
    auto id_with = [](const std::string& author, const std::string& co) {
        CommitIdentity id;
        id.author.email = author;
        id.committer.email = "c@x";
        if (!co.empty()) {
            CoAuthorTrailer t;
            t.raw = co;
            id.co_authors.push_back(t);
        }
        return id;
    };
    std::string g, role;
    const std::vector<std::string> login = {"nexus-guarded-login@users.noreply.github.com"};
    const std::vector<std::string> with_id = {"12345+Nexus-Guarded-Login@users.noreply.github.com"};
    for (const auto& list : {login, with_id}) {
        CHECK(names_guarded_address(id_with("nexus-guarded-login@users.noreply.github.com", ""), list, g, role) &&
              role == "author");
        CHECK(names_guarded_address(id_with("999+NEXUS-guarded-login@users.noreply.github.com", ""), list, g, role));
        CHECK(names_guarded_address(id_with("a@x", "L <7+nexus-guarded-login@users.noreply.github.com>"), list, g,
                                    role) && role == "co-author");
        CHECK(names_guarded_address(id_with("a@x", "L <nexus-guarded-login@users.\n noreply.github.com>"), list, g,
                                    role));
        // Another login, a non-numeric prefix, or the login at another host is not this entry.
        CHECK(!names_guarded_address(id_with("other@users.noreply.github.com", ""), list, g, role));
        CHECK(!names_guarded_address(id_with("x1+nexus-guarded-login@users.noreply.github.com", ""), list, g, role));
        CHECK(!names_guarded_address(id_with("nexus-guarded-login@example.com", ""), list, g, role));
    }
    // An entry with an id stands for that id too: GitHub credits "<id>+<any login>@users.noreply.github.com" to the
    // account with that id (its noreply-address docs: the ID-based form survives a rename). Example values only.
    {
        std::string g2, role2;
        CHECK(names_guarded_address(id_with("12345+renamed-login@users.noreply.github.com", ""), with_id, g2, role2) &&
              role2 == "author");
        CHECK(names_guarded_address(id_with("12345+X@users.noreply.github.com", ""), with_id, g2, role2));
        CommitIdentity c = id_with("a@x", "");
        c.committer.email = "12345+other@users.noreply.github.com";
        CHECK(names_guarded_address(c, with_id, g2, role2) && role2 == "committer");
        CHECK(names_guarded_address(id_with("a@x", "X <12345+someone-else@users.noreply.github.com>"), with_id, g2,
                                    role2) && role2 == "co-author");
        CHECK(names_guarded_address(id_with("a@x", "X <12345+some\none@users.noreply.github.com>"), with_id, g2, role2));
        // Another id, or the id at another host, is not this entry; a login-only entry has no id to match.
        CHECK(!names_guarded_address(id_with("12346+renamed-login@users.noreply.github.com", ""), with_id, g2, role2));
        CHECK(!names_guarded_address(id_with("12345+renamed-login@example.com", ""), with_id, g2, role2));
        CHECK(!names_guarded_address(id_with("12345+renamed-login@users.noreply.github.com", ""), login, g2, role2));
    }

    // [#1331 review 9] Ids are numbers: leading zeros dropped on both sides, in every role alike.
    {
        std::string g3, role3;
        CHECK(names_guarded_address(id_with("012345+x@users.noreply.github.com", ""), with_id, g3, role3) &&
              role3 == "author");
        CHECK(names_guarded_address(id_with("0000012345+x@users.noreply.github.com", ""), with_id, g3, role3));
        CommitIdentity c = id_with("a@x", "");
        c.committer.email = "012345+x@users.noreply.github.com";
        CHECK(names_guarded_address(c, with_id, g3, role3) && role3 == "committer");
        CHECK(names_guarded_address(id_with("a@x", "X <0012345+x@users.noreply.github.com>"), with_id, g3, role3) &&
              role3 == "co-author");
        const std::vector<std::string> padded = {"0012345+someone@users.noreply.github.com"};
        CHECK(names_guarded_address(id_with("12345+x@users.noreply.github.com", ""), padded, g3, role3));
        CHECK(names_guarded_address(id_with("a@x", "X <12345+x@users.noreply.github.com>"), padded, g3, role3));
        CHECK(!names_guarded_address(id_with("0123456+x@users.noreply.github.com", ""), padded, g3, role3));
        // An id of all zeros is 0, however many zeros.
        const std::vector<std::string> zero = {"00+z@users.noreply.github.com"};
        CHECK(names_guarded_address(id_with("0+q@users.noreply.github.com", ""), zero, g3, role3));
        CHECK(names_guarded_address(id_with("000+q@users.noreply.github.com", ""), zero, g3, role3));
        CHECK(!names_guarded_address(id_with("10+q@users.noreply.github.com", ""), zero, g3, role3));
    }

    // An ordinary address is matched as itself only.
    CHECK(!names_guarded_address(id_with("1+someone@example.com", ""), {"someone@example.com"}, g, role));
}

void header_parser_properties() {
    phase("header_parser_properties");
    std::mt19937 rng(20261210u);
    const std::string tree = "4b825dc642cb6eb9a060e54bf8d69288fbee4904";
    const std::string parent = "0123456789abcdef0123456789abcdef01234567";
    int checked = 0;
    for (int iter = 0; iter < 3000; ++iter) {
        const std::string an = random_text(rng, 24, false);
        const std::string ae = random_text(rng, 40, true);
        const std::string cn = random_text(rng, 24, false);
        const std::string ce = random_text(rng, 40, true);
        std::uniform_int_distribution<std::int64_t> t(0, 4102444800LL);
        const std::int64_t at = t(rng);
        const std::int64_t ct = t(rng);
        const std::string author = an + " <" + ae + "> " + std::to_string(at) + " +0130";
        const std::string committer = cn + " <" + ce + "> " + std::to_string(ct) + " -0800";
        const bool with_parent = (iter % 3) != 0;
        const std::string extra = (iter % 5 == 0) ? "encoding UTF-8\n" : (iter % 7 == 0 ? "gpgsig -----BEGIN\n line\n -----END\n" : "");
        const std::string co = "Co-authored-by: " + random_text(rng, 12, false) + " <" + random_text(rng, 20, true) + ">";
        const std::string msg = "subject\n\nbody\n\n" + co + "\n";
        const std::string body = build_commit(tree, with_parent ? std::vector<std::string>{parent} : std::vector<std::string>{},
                                              author, committer, extra, msg);
        const std::string sha = framed_sha(body);
        CommitIdentity ci;
        const Status ps = parse_commit_object(sha, body, ci);
        CHECK(ps.ok());
        if (!ps.ok()) {
            std::printf("    refused: %s\n", ps.what.c_str());
            continue;
        }
        CHECK(ci.author.name == an && ci.author.email == ae && ci.author.when == at && ci.author.tz == "+0130");
        CHECK(ci.committer.name == cn && ci.committer.email == ce && ci.committer.when == ct && ci.committer.tz == "-0800");
        CHECK(ci.co_authors.size() == 1);

        // Every mutation below must be refused (each is re-hashed, so it is the parse, not the hash, that refuses).
        auto refused = [&](const std::string& b) {
            CommitIdentity x;
            return parse_commit_object(framed_sha(b), b, x).code == Code::invalid;
        };
        const std::vector<std::string> parents = with_parent ? std::vector<std::string>{parent} : std::vector<std::string>{};
        CHECK(refused(build_commit(tree, parents, author, committer, "author " + author + "\n", msg)));  // duplicate author
        CHECK(refused(build_commit(tree, parents, author, committer, "committer " + committer + "\n", msg)));
        CHECK(refused(build_commit(tree, parents, author, committer, "encoding IBM037\n", msg)));
        CHECK(refused(build_commit(tree, parents, author, committer, "encoding UTF-8\nencoding UTF-8\n", msg)));
        CHECK(refused(build_commit(tree, parents, "Name<" + ae + "> 1 +0000", committer, "", msg)));
        CHECK(refused(build_commit(tree, parents, author, cn + " <" + ce + "> 1 +000", "", msg)));
        CHECK(refused(build_commit(tree, parents, author, cn + " <" + ce + "> 01 +0000", "", msg)));
        CHECK(refused(build_commit(tree, parents, author, cn + " <" + ce + "<x> 1 +0000", "", msg)));
        CHECK(refused(build_commit(tree, parents, author, cn + " <" + ce + ">", "", msg)));
        std::string with_nul = body;
        with_nul.insert(with_nul.size() / 2, 1, '\0');
        CHECK(refused(with_nul));
        // author before tree, committer before author
        CHECK(refused("author " + author + "\ntree " + tree + "\ncommitter " + committer + "\n\n" + msg));
        CHECK(refused("tree " + tree + "\ncommitter " + committer + "\nauthor " + author + "\n\n" + msg));
        CHECK(refused("tree " + tree + "\nauthor " + author + "\n\n" + msg));  // no committer
        // An empty author name is what fsck --strict allows (a space, then '<'); no space before '<' is refused.
        {
            CommitIdentity e;
            const std::string b = build_commit(tree, parents, " <" + ae + "> 1 +0000", committer, "", msg);
            CHECK_OK(parse_commit_object(framed_sha(b), b, e));
            CHECK(e.author.name.empty() && e.author.email == ae);
            CHECK(refused(build_commit(tree, parents, "<" + ae + "> 1 +0000", committer, "", msg)));
        }

        // Co-authored-by, folded at random points (a newline, then SP/HT runs): the value is git's unfold of it, the
        // guard's match form still contains the address, and well_formed holds only if no fold fell in the email.
        {
            const std::string nm = random_text(rng, 12, false);
            std::string em;
            for (char c : random_text(rng, 20, true)) {
                if (c != ' ') em.push_back(c);
            }
            if (em.empty()) em = "x@y";
            const std::string value = nm + " <" + em + ">";
            std::string folded;
            std::uniform_int_distribution<int> coin(0, 5);
            for (std::size_t k = 0; k < value.size(); ++k) {
                if (k > 0 && coin(rng) == 0) {
                    // Every byte git takes as starting a continuation (SP, HT, CR), alone and in runs.
                    static const char* const ws[] = {" ", "\t", "\r", "  ", " \t ", "\t\t", "\r ", "\r\t", " \r"};
                    std::uniform_int_distribution<int> pick_ws(0, 8);
                    folded += "\n";
                    folded += ws[pick_ws(rng)];
                }
                folded.push_back(value[k]);
            }
            std::size_t n = 0;
            const CoAuthorTrailer t = only_co_author("Co-authored-by: " + folded, &n);
            const std::string want = git_unfold(" " + folded);
            CHECK(n == 1 && t.raw == want);
            CHECK(identity_match_form(t.raw).find(identity_match_form(em)) != std::string::npos);
            const std::size_t lt = want.find('<');
            bool email_blank = false;
            for (std::size_t k = lt + 1; k + 1 < want.size(); ++k) email_blank = email_blank || git_isspace(want[k]);
            CHECK(t.well_formed == !email_blank);
            CHECK(t.well_formed ? (t.email == em) : (t.email.empty() && t.name.empty()));
            CommitIdentity holder;
            holder.author.email = "<author>";  // no random email has brackets
            holder.committer.email = "<committer>";
            holder.co_authors.push_back(t);
            std::string g, role;
            CHECK(names_guarded_address(holder, {em}, g, role) && role == "co-author");

            // Malformed shapes: raw keeps the whole value (so the guard still matches), name and email stay empty.
            const std::vector<std::string> bad = {"<<" + em + ">>", nm + " <a@b> <" + em + ">", "< " + em + " >",
                                                  em, nm + " <" + em, nm + " <" + em + "> tail", nm + " <> " + em,
                                                  nm + " >" + em + "<"};
            for (const std::string& b : bad) {
                const CoAuthorTrailer m = only_co_author("Co-authored-by: " + b);
                CHECK(!m.well_formed && m.name.empty() && m.email.empty());
                CHECK(identity_match_form(m.raw).find(identity_match_form(em)) != std::string::npos);
            }
            // A tab-continued empty value: the address is all on the continuation line.
            const CoAuthorTrailer tab = only_co_author("Co-authored-by:\n\t" + em);
            CHECK(tab.raw == em && !tab.well_formed);
            const CoAuthorTrailer cr = only_co_author("Co-authored-by:\n\r" + value);
            CHECK(cr.raw == git_unfold(value) && identity_match_form(cr.raw).find(identity_match_form(em)) != std::string::npos);
            // VT and FF are not git spaces: a line starting with one is not a continuation.
            const CoAuthorTrailer vt = only_co_author("Co-authored-by: x\n\v" + em);
            CHECK(vt.raw == "x");
        }

        // The right bytes under the wrong name.
        CommitIdentity x;
        std::string wrong = sha;
        wrong[0] = wrong[0] == '0' ? '1' : '0';
        CHECK(parse_commit_object(wrong, body, x).code == Code::invalid);
        ++checked;
    }
    CHECK(checked == 3000);

    // A cat-file stream must answer exactly what was asked, in order.
    const std::string body = build_commit(tree, {}, "A <a@x> 1 +0000", "C <c@x> 1 +0000", "", "m\n");
    const std::string sha = framed_sha(body);
    const std::string one = sha + " commit " + std::to_string(body.size()) + "\n" + body + "\n";
    std::vector<CommitIdentity> out;
    CHECK_OK(parse_cat_file_batch({sha}, one, out));
    CHECK(out.size() == 1 && out[0].author.email == "a@x");
    CHECK(parse_cat_file_batch({sha}, one + one, out).code == Code::invalid);              // extra answer
    CHECK(parse_cat_file_batch({sha, sha}, one, out).code == Code::invalid);               // short answer
    CHECK(parse_cat_file_batch({sha}, sha + " missing\n", out).code == Code::invalid);     // missing
    CHECK(parse_cat_file_batch({sha}, one.substr(0, one.size() - 2), out).code == Code::invalid);  // cut
    CHECK(parse_cat_file_batch({sha}, sha + " tree 0\n\n", out).code == Code::invalid);    // not a commit
}

// ---- 3 ----
struct Fixture {
    ManualClock clock{1700050000};
    MemoryAuditSink sink;
    AuditLog audit{clock, &sink};
    AllowAllCaps caps;
    PassWall wall;
    nexus::core::held::Manager held;
    std::unique_ptr<JobManager> jobs;
    CommitIdentityRunner runner;

    explicit Fixture(const std::string& git) {
        CHECK_OK(held.open());
        nexus::core::held::Epoch ep = 0;
        CHECK_OK(held.begin_app(ep));
        jobs = std::make_unique<JobManager>(held, clock, audit, nullptr, &caps, &wall);
        runner.jobs = jobs.get();
        runner.clock = &clock;
        runner.principal = "emma";
        runner.session_id = "s-identity";
        runner.git_path = git;
        runner.wall.profile_id = "git-wall";
        runner.env = {"PATH=/usr/bin:/bin", "GIT_CONFIG_NOSYSTEM=1", "HOME=/nonexistent", "GIT_TERMINAL_PROMPT=0"};
    }
    ~Fixture() { (void)held.shutdown(); }
};

struct OldRecord {
    std::string sha, ae, ce;
};

// The push guard's read at 20da1ee8: git log --format through the job log ring (64 KiB tail), parsed by fields.
std::vector<OldRecord> old_guard_read(Fixture& fx, const std::string& store, const std::vector<std::string>& revs) {
    std::vector<std::string> argv = {fx.runner.git_path, "--git-dir=" + store, "-c", "core.commitGraph=false", "log",
                                     "--no-color", "--format=%H%x00%ae%x00%ce%x00"};
    argv.insert(argv.end(), revs.begin(), revs.end());
    CommandResult cr;
    std::vector<OldRecord> out;
    if (!run_walled_command(*fx.jobs, fx.clock, "emma", "git-old-guard", "s", argv, store, fx.runner.wall,
                            fx.runner.env, 60, nullptr, cr).ok()) {
        return out;
    }
    std::istringstream iss(cr.output);
    std::string line;
    while (std::getline(iss, line)) {
        std::vector<std::string> f;
        std::size_t at = 0;
        for (;;) {
            const std::size_t nul = line.find('\0', at);
            if (nul == std::string::npos) {
                f.push_back(line.substr(at));
                break;
            }
            f.push_back(line.substr(at, nul - at));
            at = nul + 1;
        }
        if (f.size() == 4 && f[3].empty() && f[0].size() == 40) out.push_back({f[0], f[1], f[2]});
    }
    return out;
}

std::string make_repo(const std::string& git, const std::string& dir) {
    fs::remove_all(dir);
    fs::create_directories(dir);
    CHECK(run_sync(git, {"init", "-q", "-b", "main", dir}) == 0);
    CHECK(run_sync(git, {"-C", dir, "config", "user.name", "Emma"}) == 0);
    CHECK(run_sync(git, {"-C", dir, "config", "user.email", "emma@example.com"}) == 0);
    return dir + "/.git";
}

// git -C repo [-c cfg]... commit -q --allow-empty [--author=...] -m msg
void commit(const std::string& git, const std::string& repo, const std::vector<std::string>& cfg,
            const std::string& author, const std::string& msg) {
    std::vector<std::string> a = {"-C", repo};
    for (const std::string& c : cfg) {
        a.push_back("-c");
        a.push_back(c);
    }
    for (const char* x : {"commit", "-q", "--allow-empty"}) a.push_back(x);
    if (!author.empty()) a.push_back("--author=" + author);
    a.push_back("-m");
    a.push_back(msg);
    CHECK(run_sync(git, a) == 0);
}

const char* const kGuarded = "glenn@masbandwidth.com";

void real_git_witnesses(const std::string& git) {
    phase("real_git_witnesses");
    Fixture fx(git);
    const std::string base = (fs::current_path() / "work_identity").lexically_normal().string();
    fs::remove_all(base);
    fs::create_directories(base);

    // Baseline: three commits, one with a Co-authored-by trailer; the module and the old reader agree.
    {
        const std::string repo = base + "/plain";
        const std::string store = make_repo(git, repo);
        commit(git, repo, {}, "", "one");
        commit(git, repo, {}, "", "two");
        commit(git, repo, {}, "", "three\n\nCo-authored-by: Glenn <glenn@masbandwidth.com>");
        const std::string tip = git_out(git, repo, {"rev-parse", "HEAD"});
        std::vector<CommitIdentity> ids;
        CHECK_OK(list_commit_identities(fx.runner, store, {tip}, ids));
        CHECK(ids.size() == 3);
        CHECK(!ids.empty() && ids[0].sha == tip && ids[0].author.email == "emma@example.com");
        CHECK(!ids.empty() && ids[0].co_authors.size() == 1 && ids[0].co_authors[0].email == kGuarded &&
              ids[0].co_authors[0].well_formed);
        CHECK(old_guard_read(fx, store, {tip}).size() == 3);
        // --not bounds the set exactly.
        const std::string first = git_out(git, repo, {"rev-parse", "HEAD~2"});
        CHECK_OK(list_commit_identities(fx.runner, store, {tip, "--not", first}, ids));
        CHECK(ids.size() == 2);
        // The request and answer files are gone.
        bool left = false;
        for (const auto& e : fs::directory_iterator(store)) {
            if (e.path().filename().string().rfind("nexus-identity-", 0) == 0) left = true;
        }
        CHECK(!left);
    }

    // Witness: folded Co-authored-by lines, made by plain git commit and accepted by fsck --strict. git's trailer
    // parser joins the continuation; at f4067016 the module returned only the first line ("Glenn", "", "Glenn <glenn@"),
    // so a contains-match on raw missed the address. Now raw is exactly git's unfolded value.
    {
        const std::string repo = base + "/folded";
        const std::string store = make_repo(git, repo);
        const std::vector<std::string> shapes = {"Co-authored-by:\n\rGlenn <glenn@masbandwidth.com>",
                                                 "Co-authored-by: Glenn\n\r <glenn@masbandwidth.com>",
                                                 "Co-authored-by: Glenn\n <glenn@masbandwidth.com>",
                                                 "Co-authored-by:\n\tglenn@masbandwidth.com",
                                                 "Co-authored-by: Glenn <glenn@\n masbandwidth.com>"};
        for (const std::string& shape : shapes) {
            commit(git, repo, {}, "", "looks clean\n\n" + shape);
            CHECK(run_sync(git, {"-C", repo, "fsck", "--strict", "--no-dangling"}) == 0);
            const std::string tip = git_out(git, repo, {"rev-parse", "HEAD"});
            const std::string git_value =
                git_out(git, repo, {"log", "-1", "--format=%(trailers:key=Co-authored-by,unfold,valueonly)", tip});
            std::vector<CommitIdentity> ids;
            CHECK_OK(read_commit_identities(fx.runner, store, {tip}, ids));
            CHECK(ids.size() == 1 && ids[0].co_authors.size() == 1);
            if (ids.size() != 1 || ids[0].co_authors.size() != 1) continue;
            CHECK(ids[0].co_authors[0].raw == git_value);
            std::string g, role;
            CHECK(names_guarded_address(ids[0], {"Glenn@MasBandwidth.com "}, g, role) && role == "co-author" &&
                  g == kGuarded);
        }
        // The third shape unfolds to "Glenn <glenn@ masbandwidth.com>": not well formed, still the guarded address.
        std::vector<CommitIdentity> ids;
        CHECK_OK(read_commit_identities(fx.runner, store, {git_out(git, repo, {"rev-parse", "HEAD"})}, ids));
        CHECK(!ids.empty() && !ids[0].co_authors.empty() && !ids[0].co_authors[0].well_formed &&
              ids[0].co_authors[0].email.empty());
    }

    // An empty author name with its space is what fsck --strict accepts; the module reads it.
    {
        const std::string repo = base + "/noname";
        const std::string store = make_repo(git, repo);
        const std::string path = base + "/noname.commit";
        {
            std::ofstream f(path, std::ios::binary);
            f << "tree 4b825dc642cb6eb9a060e54bf8d69288fbee4904\nauthor  <a@x> 1 +0000\n"
                 "committer C <c@x> 1 +0000\n\nm\n";
        }
        CHECK(run_sync(git, {"-C", repo, "hash-object", "-w", "-t", "tree", "/dev/null"}) == 0);
        const std::string sha = git_out(git, repo, {"hash-object", "-w", "-t", "commit", path});
        CHECK(sha.size() == 40);
        CHECK(run_sync(git, {"-C", repo, "fsck", "--strict", "--no-dangling"}) == 0);
        std::vector<CommitIdentity> ids;
        CHECK_OK(read_commit_identities(fx.runner, store, {sha}, ids));
        CHECK(ids.size() == 1 && ids[0].author.name.empty() && ids[0].author.email == "a@x");
    }

    // Witness: IBM037. git re-encodes the whole buffer before formatting, so the old reader's %ae and %ce are empty;
    // the raw header still says glenn@masbandwidth.com. The module refuses the encoding.
    {
        const std::string repo = base + "/ibm037";
        const std::string store = make_repo(git, repo);
        commit(git, repo, {std::string("user.email=") + kGuarded, "i18n.commitEncoding=IBM037"},
               "Glenn <glenn@masbandwidth.com>", "looks clean");
        const std::string tip = git_out(git, repo, {"rev-parse", "HEAD"});
        const std::vector<OldRecord> old = old_guard_read(fx, store, {tip});
        CHECK(old.size() == 1 && old[0].ae != kGuarded && old[0].ce != kGuarded);  // the old reader missed it
        std::vector<CommitIdentity> ids;
        const Status st = list_commit_identities(fx.runner, store, {tip}, ids);
        CHECK(st.code == Code::invalid && st.what.find("encoding") != std::string::npos);
        CHECK(ids.empty());
    }

    // Witness: a 64 KiB+ ident. The old reader's output passes the 64 KiB log ring and loses its head (the tip's
    // record); the module reads the 70,000-byte email exactly.
    {
        const std::string repo = base + "/wide";
        const std::string store = make_repo(git, repo);
        commit(git, repo, {}, "", "base");
        std::string wide;
        while (wide.size() < 70000) wide += (wide.size() % 8 == 7) ? '!' : 'a';
        wide += "@x";
        commit(git, repo, {std::string("user.email=") + kGuarded}, "Wide <" + wide + ">", "wide");
        const std::string tip = git_out(git, repo, {"rev-parse", "HEAD"});
        const std::vector<OldRecord> old = old_guard_read(fx, store, {tip});
        bool old_saw_tip = false;
        for (const OldRecord& r : old) {
            if (r.sha == tip && r.ce == kGuarded) old_saw_tip = true;
        }
        CHECK(!old_saw_tip);  // the old reader lost the guarded committer
        std::vector<CommitIdentity> ids;
        CHECK_OK(list_commit_identities(fx.runner, store, {tip}, ids));
        CHECK(ids.size() == 2);
        CHECK(!ids.empty() && ids[0].sha == tip && ids[0].author.email == wide && ids[0].committer.email == kGuarded);
    }

    // Witness: 1100 commits. The old reader keeps the last 64 KiB of ~90 KiB: the newest records (git log prints the
    // tip first) are gone, among them the guarded tip. The module reads all 1100, count checked.
    {
        const std::string repo = base + "/many";
        make_repo(git, repo);
        const std::string stream_path = base + "/many.fi";
        {
            std::ofstream fi(stream_path, std::ios::binary);
            for (int i = 1; i <= 1100; ++i) {
                const bool guarded = i == 1100;
                const std::string msg = "c" + std::to_string(i) + "\n";
                fi << "commit refs/heads/main\n";
                fi << "mark :" << i << "\n";
                fi << "committer " << (guarded ? "Glenn <glenn@masbandwidth.com>" : "Emma <emma@example.com>") << " "
                   << (1700000000 + i) << " +0000\n";
                fi << "data " << msg.size() << "\n" << msg;
                fi << "\n";
            }
            // 1100 branches, ~89 KB of for-each-ref output: more than the log ring keeps.
            for (int i = 1; i <= 1100; ++i) {
                fi << "reset refs/heads/a-branch-with-a-rather-long-name-" << i << "\nfrom :" << i << "\n\n";
            }
        }
        CHECK(run_sync("/bin/sh", {"-c", "exec \"$1\" -C \"$2\" fast-import --quiet <\"$3\"", "sh", git, repo,
                                   stream_path}) == 0);
        const std::string store = repo + "/.git";
        const std::string tip = git_out(git, repo, {"rev-parse", "refs/heads/main"});
        const std::vector<OldRecord> old = old_guard_read(fx, store, {tip});
        bool old_saw_tip = false;
        for (const OldRecord& r : old) {
            if (r.sha == tip) old_saw_tip = true;
        }
        CHECK(old.size() < 1100 && !old_saw_tip);
        std::vector<CommitIdentity> ids;
        CHECK_OK(list_commit_identities(fx.runner, store, {tip}, ids));
        CHECK(ids.size() == 1100);
        CHECK(!ids.empty() && ids[0].sha == tip && ids[0].committer.email == kGuarded);

        // run_git_capture reads a ref listing past 64 KiB whole: every one of the 1101 heads, the last included.
        std::string refs;
        CHECK_OK(run_git_capture(fx.runner, store, "for-each-ref",
                                 {"for-each-ref", "--format=%(objectname) %(refname)", "refs/heads/"}, refs));
        CHECK(refs.size() > 65536);
        CHECK(std::count(refs.begin(), refs.end(), '\n') == 1101);
        CHECK(refs.find(tip + " refs/heads/a-branch-with-a-rather-long-name-1100\n") != std::string::npos);
        CHECK(refs.find(" refs/heads/a-branch-with-a-rather-long-name-1\n") != std::string::npos);
        CommandResult ring;
        CHECK_OK(run_walled_command(*fx.jobs, fx.clock, "emma", "git-ring", "s",
                                    {git, "--git-dir=" + store, "for-each-ref", "refs/heads/"}, store, fx.runner.wall,
                                    fx.runner.env, 60, nullptr, ring));
        CHECK(ring.output.size() < refs.size());  // the ring lost the head of the same listing
    }

    // Witness: a duplicate author line (written with hash-object --literally). git log's %ae shows one of the two (the
    // last, in git 2.53) and says nothing of the other; the module refuses the commit.
    {
        const std::string repo = base + "/dup";
        const std::string store = make_repo(git, repo);
        const std::string tree = "4b825dc642cb6eb9a060e54bf8d69288fbee4904";
        CHECK(run_sync(git, {"-C", repo, "hash-object", "-w", "-t", "tree", "/dev/null"}) == 0);
        const std::string body = "tree " + tree + "\nauthor Glenn <glenn@masbandwidth.com> 1 +0000\n"
                                 "author Emma <emma@example.com> 1 +0000\n"
                                 "committer Emma <emma@example.com> 1 +0000\n\ndup\n";
        const std::string path = base + "/dup.commit";
        {
            std::ofstream f(path, std::ios::binary);
            f << body;
        }
        CHECK(run_sync(git, {"-C", repo, "hash-object", "-w", "--literally", "-t", "commit", path}) == 0);
        const std::string sha = framed_sha(body);
        const std::vector<OldRecord> old = old_guard_read(fx, store, {"--no-walk", sha});
        CHECK(old.size() == 1 && old[0].ae != kGuarded);  // the old reader never saw the guarded author
        std::vector<CommitIdentity> ids;
        const Status st = read_commit_identities(fx.runner, store, {sha}, ids);
        CHECK(st.code == Code::invalid && st.what.find("author") != std::string::npos);
    }

    // Witness: a non-commit object. git log peels an annotated tag to its commit and prints the commit's name; the
    // module asked for the tag and refuses what it got.
    {
        const std::string repo = base + "/tag";
        const std::string store = make_repo(git, repo);
        commit(git, repo, {}, "", "tagged");
        CHECK(run_sync(git, {"-C", repo, "tag", "-a", "v1", "-m", "tag"}) == 0);
        const std::string tag = git_out(git, repo, {"rev-parse", "refs/tags/v1"});
        const std::vector<OldRecord> old = old_guard_read(fx, store, {"--no-walk", tag});
        CHECK(old.size() == 1 && old[0].sha != tag);  // a record, under another name, and nothing noticed
        std::vector<CommitIdentity> ids;
        const Status st = read_commit_identities(fx.runner, store, {tag}, ids);
        CHECK(st.code == Code::invalid && st.what.find("not a commit") != std::string::npos);
    }

    // Witness: bytes that do not hash to their name. The loose object of X is overwritten with Y's; git log prints
    // Y's identity under X's name; the module refuses X.
    {
        const std::string repo = base + "/swap";
        const std::string store = make_repo(git, repo);
        commit(git, repo, {std::string("user.email=") + kGuarded}, "", "x guarded");
        const std::string x = git_out(git, repo, {"rev-parse", "HEAD"});
        commit(git, repo, {}, "", "y clean");
        const std::string y = git_out(git, repo, {"rev-parse", "HEAD"});
        const std::string xf = store + "/objects/" + x.substr(0, 2) + "/" + x.substr(2);
        const std::string yf = store + "/objects/" + y.substr(0, 2) + "/" + y.substr(2);
        CHECK(fs::exists(xf) && fs::exists(yf));
        fs::remove(xf);
        fs::copy_file(yf, xf);
        const std::vector<OldRecord> old = old_guard_read(fx, store, {"--no-walk", x});
        CHECK(old.size() == 1 && old[0].sha == x && old[0].ce == "emma@example.com");  // X read as clean
        std::vector<CommitIdentity> ids;
        const Status st = read_commit_identities(fx.runner, store, {x}, ids);
        CHECK(st.code == Code::invalid && st.what.find("do not hash") != std::string::npos);
    }


    // Witness: run_git_capture MUST refuse symlink or FIFO placed at out_path inside store_dir (no symlink leak, no FIFO hang).
    {
        const std::string sym_dir = base + "/out_trap";
        const std::string store = make_repo(git, sym_dir);
        const std::string secret_file = base + "/outside_secret.txt";
        { std::ofstream out(secret_file, std::ios::binary); out << "TOP_SECRET_LEAK\n"; }

        const std::string trap_sh = base + "/trap_shell.sh";
        {
            std::ofstream sh(trap_sh, std::ios::binary);
            sh << "#!/bin/sh\n"
               << "out=\"$7\"\n"
               << "rm -f \"$out\"\n"
               << "if [ \"${TRAP_MODE:-symlink}\" = \"fifo\" ]; then\n"
               << "  mkfifo \"$out\"\n"
               << "else\n"
               << "  ln -s \"" << secret_file << "\" \"$out\"\n"
               << "fi\n"
               << "exit 0\n";
        }
        CHECK(::chmod(trap_sh.c_str(), 0700) == 0);

        CommitIdentityRunner trap_runner = fx.runner;
        trap_runner.shell_path = trap_sh;

        // Symlink witness: before O_NOFOLLOW fix, run_git_capture follows symlink and returns TOP_SECRET_LEAK!
        ::setenv("TRAP_MODE", "symlink", 1);
        std::string captured;
        const Status sym_st = run_git_capture(trap_runner, store, "trap-sym", {"status"}, captured);
        CHECK(!sym_st.ok());
        CHECK(captured.find("TOP_SECRET_LEAK") == std::string::npos);

        // FIFO witness (bounded in forked child so a blocking open/ifstream fails deterministically instead of hanging ctest).
        ::setenv("TRAP_MODE", "fifo", 1);
        const pid_t pid = ::fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            std::string fifo_cap;
            const Status fifo_st = run_git_capture(trap_runner, store, "trap-fifo", {"status"}, fifo_cap);
            ::_exit(fifo_st.ok() ? 2 : 0);
        }
        bool exited = false;
        int wstatus = 0;
        for (int i = 0; i < 40; ++i) {
            const pid_t r = ::waitpid(pid, &wstatus, WNOHANG);
            if (r == pid) {
                exited = true;
                break;
            }
            struct timespec ts{0, 50 * 1000 * 1000};
            ::nanosleep(&ts, nullptr);
        }
        if (!exited) {
            ::kill(pid, SIGKILL);
            (void)::waitpid(pid, &wstatus, 0);
        }
        CHECK(exited && WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
        ::unsetenv("TRAP_MODE");
    }

    // Requests are checked before anything runs.
    {
        std::vector<CommitIdentity> ids;
        const std::string store = base + "/plain/.git";
        CHECK(read_commit_identities(fx.runner, store, {"HEAD"}, ids).code == Code::invalid);
        CHECK(list_commit_identities(fx.runner, store, {"--not"}, ids).code == Code::invalid);
        CHECK(list_commit_identities(fx.runner, store, {"--all"}, ids).code == Code::invalid);
    }
}

}  // namespace

int main() {
    sha1_vectors();
    noreply_forms();
    header_parser_properties();
#if !defined(_WIN32)
    const std::string git = find_pinned({"/usr/bin/git", "/opt/homebrew/bin/git", "/usr/local/bin/git"});
    CHECK(!git.empty());
    if (!git.empty()) real_git_witnesses(git);
#endif
    return check::finish("app_edges_identity_test");
}
