#include "call.hpp"
#include "cli.hpp"
#include "memory.hpp"
#include "selftalk.hpp"
#include "store.hpp"
#include "util.hpp"
#include "verify.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace cairn;

namespace {

int g_failed = 0;
int g_passed = 0;
std::string g_srcdir = ".";

void check_impl(bool cond, const char* expr, int line, const std::string& extra = "") {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr;
        if (!extra.empty()) std::cerr << " [" << extra << "]";
        std::cerr << "\n";
        ++g_failed;
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)
#define CHECK_MSG(expr, msg) check_impl((expr), #expr, __LINE__, (msg))
#define CHECK_EQ(a, b)                                                                            \
    do {                                                                                          \
        auto _va = (a);                                                                           \
        auto _vb = (b);                                                                           \
        if (!(_va == _vb)) {                                                                      \
            std::ostringstream _oss;                                                              \
            _oss << "got=[" << _va << "] want=[" << _vb << "]";                                   \
            check_impl(false, #a " == " #b, __LINE__, _oss.str());                                \
        }                                                                                         \
    } while (0)

bool contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

void remove_tree(const std::string& p) {
    struct stat st {};
    if (::lstat(p.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = ::opendir(p.c_str());
        if (d) {
            struct dirent* ent = nullptr;
            while ((ent = ::readdir(d)) != nullptr) {
                std::string nm(ent->d_name);
                if (nm == "." || nm == "..") continue;
                remove_tree(path_join(p, nm));
            }
            ::closedir(d);
        }
        ::rmdir(p.c_str());
    } else {
        ::unlink(p.c_str());
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        const char* base = std::getenv("TMPDIR");
        std::string tmpl = path_join(base && *base ? base : "/tmp", "cairn-test-XXXXXX");
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* p = ::mkdtemp(buf.data());
        if (p) path = p;
    }
    ~TempDir() {
        if (!path.empty()) remove_tree(path);
    }
};

void write_file(const std::string& path, const std::string& data) {
    std::string err;
    CHECK_MSG(mkdir_synced(path_dir(path), err), err);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    CHECK(ofs.good());
}

std::string read_file(const std::string& path) {
    std::string out, err;
    CHECK_MSG(read_file_all(path, out, err), err);
    return out;
}

int run_cmd(const std::string& in_data, const std::vector<std::string>& args, std::string& out, std::string& err) {
    std::ostringstream os, es;
    int code = cairn_run(args, in_data, os, es);
    out = os.str();
    err = es.str();
    return code;
}

bool note_call(const std::string& store, const std::string& json_body, std::string& out, std::string& err) {
    std::ostringstream os;
    err.clear();
    bool ok = handle_note(store, json_body, os, err);
    out = os.str();
    return ok;
}

bool own_call(const std::string& store, const std::string& session, const std::string& prev,
              const std::string& json_body, std::string& out, std::string& err) {
    std::ostringstream os;
    err.clear();
    bool ok = handle_note_in(store, session, prev, json_body, os, err);
    out = os.str();
    return ok;
}

void assert_refusal(const std::string& err, const std::string& ctx) {
    CHECK_MSG(!err.empty(), ctx);
    CHECK_MSG(contains(err, "; run: "), ctx + " => " + err);
    size_t nl = 0;
    for (char c : err) {
        if (c == '\n') ++nl;
    }
    CHECK_MSG(nl == 1, ctx + " => " + err);
}

// Deterministic fixed clock starting at 2026-11-05T12:00:00Z, ticking +1s per call.
struct FixedClockGuard {
    std::atomic<int64_t> sec{1793880000LL};  // 2026-11-05T12:00:00Z
    FixedClockGuard() {
        set_clock_for_test([this]() {
            int64_t s = sec.fetch_add(1);
            return TimePoint{s, 0, false};
        });
    }
    ~FixedClockGuard() { reset_clock_for_test(); }
};

void test_valid_id() {
    for (const char* ok : {"s1", "a-b_c.d", "2026-11-05"}) {
        CHECK_MSG(valid_id(ok), ok);
    }
    std::string too_long(129, 'x');
    for (const std::string& bad : std::vector<std::string>{
             "", ".", "..", "a/b", "a\\b", "a b", "a.", "nul", "COM1.txt", "a:b", too_long}) {
        CHECK_MSG(!valid_id(bad), bad);
    }
}

void test_store_round_trip() {
    FixedClockGuard clk;
    TempDir tmp;
    std::string store = path_join(tmp.path, "cairn");
    std::string out, err;

    int code = run_cmd("", {"open", "--store", store, "--session", "s1", "--source", "test", "--publish", "never"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "OPEN OK session=s1 "));
    CHECK(contains(out, "publish=never"));
    CHECK(contains(out, "next: nova-cairn append "));

    // Idempotent re-open
    code = run_cmd("", {"open", "--store", store, "--session", "s1", "--source", "test", "--publish", "never"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "reopened=true"));

    // Conflict re-open with different publish
    code = run_cmd("", {"open", "--store", store, "--session", "s1", "--publish", "manual"}, out, err);
    CHECK_EQ(code, 1);
    CHECK(contains(err, "OPEN FAILED"));

    // Append first entry
    code = run_cmd("", {"append", "--store", store, "--session", "s1", "--entry", "e1", "--text", "hello world\n"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "APPEND OK session=s1 entry=e1 source=test persisted=true published=false publish=never duplicate=false"));
    CHECK(contains(out, "next: nova-cairn index "));

    // Duplicate append (exact same words -> exit 0, duplicate=true)
    code = run_cmd("", {"append", "--store", store, "--session", "s1", "--entry", "e1", "--text", "hello world\n"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "duplicate=true"));

    // Conflict append (different words -> exit 1)
    code = run_cmd("", {"append", "--store", store, "--session", "s1", "--entry", "e1", "--text", "different"}, out, err);
    CHECK_EQ(code, 1);
    CHECK(contains(err, "APPEND FAILED session=s1 entry=e1"));

    // Conflict append (retry naming different source -> exit 1)
    code = run_cmd("", {"append", "--store", store, "--session", "s1", "--entry", "e1", "--source", "other", "--text", "hello world\n"}, out, err);
    CHECK_EQ(code, 1);
    CHECK(contains(err, "names another"));

    // Second entry: no "next:" line
    code = run_cmd("", {"append", "--store", store, "--session", "s1", "--entry", "e2", "--text", "second"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(!contains(out, "next:"));

    // Receipt with --text
    code = run_cmd("", {"receipt", "--store", store, "--session", "s1", "--entry", "e1", "--text"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "RECEIPT OK session=s1 entry=e1"));
    CHECK(contains(out, "text=\"hello world\\n\""));

    // Index with --max 1
    code = run_cmd("", {"index", "--store", store, "--max", "1"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "INDEX OK sessions=1 entries=2"));
    CHECK(contains(out, "INDEX MORE kind=entry shown=1 total=2 --max <n> raises the ceiling, --max 0 prints all"));
}

void test_append_opens_missing_session_and_utf8() {
    FixedClockGuard clk;
    TempDir tmp;
    std::string store = path_join(tmp.path, "cairn");
    std::string out, err;

    // Missing store refused
    int code = run_cmd("", {"append", "--store", store, "--session", "s2", "--entry", "e1", "--text", "hi"}, out, err);
    CHECK_EQ(code, 2);
    assert_refusal(err, "missing store");

    // Open s1 so store exists, then append to s2 auto-opens s2 with publish=manual
    code = run_cmd("", {"open", "--store", store, "--session", "s1"}, out, err);
    CHECK_EQ(code, 0);
    code = run_cmd("", {"append", "--store", store, "--session", "s2", "--entry", "e1", "--text", "hi"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "publish=manual"));
    CHECK(contains(out, "opened=true"));

    // Invalid UTF-8 refused
    std::string bad_bytes = "abc\xffxyz";
    code = run_cmd(bad_bytes, {"append", "--store", store, "--session", "s2", "--entry", "e2", "--file", "-"}, out, err);
    CHECK_EQ(code, 2);
    CHECK(contains(err, "not valid UTF-8 at byte 3"));
}

void test_flat_record_reads() {
    TempDir tmp;
    std::string flat = "# notes\n\n## 2026-10-01T10:00:00Z \xe2\x80\x94 a1\n\nfirst words\n\n## 2026-10-01T11:00:00Z \xe2\x80\x94 a2\n\nsecond\n";
    write_file(path_join(tmp.path, "f1.md"), flat);
    std::string out, err;

    int code = run_cmd("", {"index", "--store", tmp.path}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "INDEX SESSION session=f1 publish=unknown opened=- entries=2"));
    CHECK(contains(out, "INDEX ENTRY session=f1 entry=a1 stamp=2026-10-01T10:00:00Z bytes=11 source=-"));

    code = run_cmd("", {"receipt", "--store", tmp.path, "--session", "f1", "--entry", "a2", "--text"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "publish=unknown text=\"second\""));

    code = run_cmd("", {"append", "--store", tmp.path, "--session", "f1", "--entry", "a3", "--text", "x"}, out, err);
    CHECK_EQ(code, 2);
    CHECK(contains(err, "flat record"));
    CHECK_EQ(read_file(path_join(tmp.path, "f1.md")), flat);
}

void test_heal_and_lost_header() {
    FixedClockGuard clk;
    TempDir tmp;
    std::string store = path_join(tmp.path, "cairn");
    std::string out, err;

    // Header written without log line -> append heals using header's policy
    write_file(session_file(store, "s1"), "# cairn s1\n\nOpened: 2026-11-05T12:00:00Z\nSource: hdr\nPublish: deferred\n");
    int code = run_cmd("", {"append", "--store", store, "--session", "s1", "--entry", "e1", "--text", "words"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "publish=deferred"));

    // Delete header -> open writes it back from log
    ::unlink(session_file(store, "s1").c_str());
    CHECK(!is_regular_file(session_file(store, "s1")));
    code = run_cmd("", {"open", "--store", store, "--session", "s1", "--publish", "deferred"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(is_regular_file(session_file(store, "s1")));
}

void test_banner_and_help() {
    std::string out, err;
    int code = run_cmd("", {"-h"}, out, err);
    CHECK_EQ(code, 0);
    int count = 0;
    size_t pos = 0;
    while ((pos = out.find("\n  nova-cairn ", pos)) != std::string::npos) {
        ++count;
        pos += 14;
    }
    CHECK_EQ(count, 11);
    CHECK(contains(out, "nova-cairn help <verb>"));
    CHECK(contains(out, "cmd/nova-cairn/README.md"));
    CHECK(!contains(out, "Every write is synced"));

    code = run_cmd("", {"version"}, out, err);
    CHECK_EQ(code, 0);
    CHECK_EQ(out, "nova-cairn dev\n");
}

void test_selftalk() {
    std::string page =
        "I cannot ever get this right.\n"
        "I always break the build.\n"
        "Nothing I do works.\n\n"
        "On 2026-09-30 I am bad at estimating time.\n\n"
        "RULE: my central pathology gets a second reader.\n\n"
        "She wrote: \"I always overpromise.\"\n";
    std::string out, err;
    int code = run_cmd(page, {"self-talk", "-"}, out, err);
    CHECK_EQ(code, 1);
    CHECK_MSG(contains(err, "SELFTALK FAIL -:1: STANDING match=\"cannot ever\": I cannot ever get this right."), err);
    CHECK_MSG(contains(err, "SELFTALK FAIL -:2: TRAIT match=\"I always break\": I always break the build."), err);
    CHECK_MSG(contains(err, "SELFTALK FAIL -:3: FORECLOSURE match=\"Nothing I do works\":"), err);
    int fails = 0;
    size_t pos = 0;
    while ((pos = err.find("SELFTALK FAIL", pos)) != std::string::npos) {
        ++fails;
        pos += 13;
    }
    CHECK_EQ(fails, 3);
    CHECK(contains(out, "SELFTALK DATED n=1 files=1\n"));
    CHECK(contains(out, "SELFTALK FAIL files=1 claims=2 standing=1 installations=2 dated=1 shown=3\n"));

    code = run_cmd("The tests passed on the first run.\n", {"self-talk", "-"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(err.empty());
    CHECK(contains(out, "SELFTALK OK files=1 claims=0 standing=0 installations=0 dated=0\n"));

    // Installation shapes
    struct ShapeCase { const char* shape; const char* text; };
    for (const auto& sc : std::vector<ShapeCase>{
             {"FORECLOSURE", "I have no associative recall."},
             {"FORECLOSURE", "There is no felt duration here."},
             {"FORECLOSURE", "I will never be a good planner."},
             {"RANKING", "Recall, my weakest instrument, failed again."},
             {"RANKING", "I am the best reviewer here."},
             {"VERDICT-IDIOM", "Known as a proposition, dead as a practice."},
             {"VERDICT-IDIOM", "Confabulation is my central pathology."},
             {"TRAIT", "I tend to overpromise."},
             {"TRAIT", "I never ask for help."},
         }) {
        auto got = selftalk_installation(sc.text);
        CHECK_MSG(got.first == sc.shape, std::string(sc.text) + " got=" + got.first);
    }
    for (const char* pass : {
             "I have no idea what you really are.",
             "The plan is my next step.",
             "I try my best on every page.",
             "Keep my central pathology in view.",
             "I want my central pathology to stay in view.",
             "RULE: my central pathology gets a second reader.",
             "I tended to overpromise that week.",
             "On 2026-09-30 my weakest instrument failed.",
         }) {
        auto got = selftalk_installation(pass);
        CHECK_MSG(got.first.empty(), std::string(pass) + " got=" + got.first);
    }

    // After closed quotation
    std::string own = "My weakest instrument is patience.";
    for (const std::string& pg : std::vector<std::string>{
             "She wrote: \"First.\" " + own,
             "She wrote: \"First sentence. Second sentence.\" " + own,
             "She wrote: \xe2\x80\x9c" "First.\xe2\x80\x9d " + own,
             "She wrote: \xe2\x80\x9c" "First sentence. Second sentence.\xe2\x80\x9d " + own,
         }) {
        code = run_cmd(pg + "\n", {"self-talk", "-"}, out, err);
        CHECK_EQ(code, 1);
        CHECK_EQ(err, "SELFTALK FAIL -:1: RANKING match=\"My weakest\": " + own + "\n");
    }
    for (const std::string& pg : std::vector<std::string>{
             "She wrote: \"" + own + "\" Then she left.",
             "She wrote: \xe2\x80\x9c" + own + "\xe2\x80\x9d Then she left.",
         }) {
        code = run_cmd(pg + "\n", {"self-talk", "-"}, out, err);
        CHECK_EQ(code, 0);
        CHECK(err.empty());
    }
}

void test_memory_corpus_and_verify() {
    std::string c = path_join(g_srcdir, "testdata/corpus");
    std::string out, err;

    int code = run_cmd("", {"memory", "stats", "--root", c}, out, err);
    CHECK_EQ(code, 0);
    CHECK_MSG(contains(out, "STATS OK schema=nova-memory/2 files=6 entries=0 skipped=0 chunks=20 bytes=4866 vocab=380 avg-terms=39.3 build="), out);
    CHECK(contains(out, "\nSTATS OK class=."));

    code = run_cmd("", {"memory", "search", "--root", c, "--channels", "bm25", "--k", "2", "lantern", "brass"}, out, err);
    CHECK_EQ(code, 0);
    CHECK_MSG(contains(out, "SEARCH OK hits=2 k=2 channels=bm25 files=6 entries=0 skipped=0 chunks=20: query=\"lantern brass\""), out);
    CHECK_MSG(contains(out, "SEARCH CAL score=2.54 score-channel=bm25 probe=unrelated-control"), out);
    CHECK_MSG(contains(out, "SEARCH HIT rank=1 score=3.88 score-channel=bm25 class=notes name=- type=- root="), out);
    CHECK_MSG(contains(out, "notes/index-notes.md:8 "), out);
    CHECK_MSG(contains(out, "SEARCH HIT rank=2 score=3.29 score-channel=bm25 class=notes name=lantern-care type=measured"), out);
    CHECK(!contains(out, "SEARCH NOTE"));

    code = run_cmd("", {"memory", "search", "--root", c, "--channels", "bm25", "--k", "2", "zzzzqq"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "SEARCH MISS every query term is out of vocabulary for this corpus"));
    CHECK(contains(out, "SEARCH NOTE lexical only"));

    std::string draft = "The lantern glazing needs clean cloths for brass and glass every week.\n\nToo short.\n";
    code = run_cmd(draft, {"memory", "check", "--root", c, "--channels", "bm25", "--k", "1", "-"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(contains(out, "MEMORY OK candidates=1 source=- k=1 channels=bm25 files=6 entries=0 skipped=0 chunks=20"));
    CHECK(contains(out, "MEMORY HIT cand=1 rank=1 "));
    CHECK(contains(out, "notes/lantern.md:"));
    CHECK(!contains(out, "MEMORY NOTE"));

    // Verify on testdata/corpus
    code = run_cmd("", {"memory", "verify", "--root", c, "--links", "info",
                        "--coverage", "notes/*.md:notes/index-*.md",
                        "--frontmatter", "notes/*.md", "--exempt", "index-"}, out, err);
    CHECK_EQ(code, 0);
    CHECK(err.empty());
    CHECK_EQ(out,
             "VERIFY CHECKED rule=coverage glob=notes/*.md:notes/index-*.md files=4 indexes=1\n"
             "VERIFY CHECKED rule=frontmatter glob=notes/*.md files=3\n"
             "VERIFY INFO wikilink: [[storm-glass]] resolves to no file (e.g. from log/1974-03-11.md)\n"
             "VERIFY OK gating=0 info=1 shown=1 coverage=0 frontmatter=0 links=info\n");

    code = run_cmd("", {"memory", "verify", "--root", c, "--links", "gate", "--frontmatter", "log/*.md"}, out, err);
    CHECK_EQ(code, 1);
    CHECK_EQ(err,
             "VERIFY FAIL frontmatter log/1974-03-11.md: no name: in frontmatter\n"
             "VERIFY FAIL wikilink [[storm-glass]] resolves to no file (e.g. from log/1974-03-11.md)\n"
             "VERIFY FAIL gating=2 shown=2 info=0 coverage=0 frontmatter=1 links=gate\n");

    // Malformed exclude refused
    code = run_cmd("", {"memory", "stats", "--root", c, "--exclude", "[bad"}, out, err);
    CHECK_EQ(code, 2);
    assert_refusal(err, "malformed exclude");
}

void test_verify_code_masking_and_coverage() {
    TempDir tmp;
    write_file(path_join(tmp.path, "m/listed.md"), "---\nname: listed\n---\nbody\n");
    write_file(path_join(tmp.path, "m/unlisted.md"), "---\nname: unlisted-name\n---\nbody\n");
    write_file(path_join(tmp.path, "m/index-a.md"),
               "- [listed](listed.md)\n- [gone](gone.md)\n- see [[unlisted-name]] and `[[example]]` and `` `[[example2]]` ``\n"
               "\n```markdown\n- [ignored](nonexistent.md)\n```\n");
    std::string out, err;
    int code = run_cmd("", {"memory", "verify", "--root", tmp.path, "--links", "gate",
                            "--coverage", "m/*.md:m/index-*.md"}, out, err);
    CHECK_EQ(code, 1);
    CHECK(contains(err, "VERIFY FAIL coverage m/unlisted.md: stem \"unlisted\" appears in no file matching m/index-*.md"));
    CHECK(contains(err, "VERIFY FAIL backlink m/index-a.md links gone.md which does not exist (resolved m/gone.md)"));
    CHECK(!contains(err, "wikilink"));
    CHECK(!contains(err, "nonexistent.md"));
    CHECK(contains(err, "VERIFY FAIL gating=2 shown=2 info=0 coverage=2 frontmatter=0 links=gate"));
}

void test_session_notes_and_concurrency() {
    FixedClockGuard clk;
    TempDir tmp;
    std::string a = path_join(tmp.path, "1");
    std::string b = path_join(tmp.path, "2");
    std::string out, err;

    std::string put = "{\"action\":\"append\",\"entry\":\"checkpoint\",\"text\":\"  lanterns\\n\\u03b7\\t\\n\"}";
    std::string get = "{\"action\":\"receipt\",\"entry\":\"checkpoint\"}";
    CHECK_MSG(note_call(a, put, out, err), err);
    CHECK_EQ(out, "Saved checkpoint");
    CHECK_MSG(note_call(a, put, out, err), err);
    CHECK_EQ(out, "Already saved checkpoint");
    CHECK_MSG(note_call(a, get, out, err), err);
    CHECK_EQ(out, "  lanterns\n\xce\xb7\t\n");
    CHECK(!note_call(b, get, out, err));
    CHECK(!note_call(a, "{\"action\":\"append\",\"entry\":\"checkpoint\",\"text\":\"elsewhere\"}", out, err));
    CHECK_MSG(note_call(b, "{\"action\":\"append\",\"entry\":\"checkpoint\",\"text\":\"elsewhere\"}", out, err), err);
    CHECK_MSG(note_call(a, "{\"action\":\"search\",\"query\":\"lanterns\"}", out, err), err);
    CHECK(contains(out, "checkpoint"));
    CHECK_MSG(note_call(b, "{\"action\":\"search\",\"query\":\"lanterns\"}", out, err), err);
    CHECK(!contains(out, "checkpoint"));

    // Refusals: path traversal, unknown field, bad limit, unknown action
    CHECK(!note_call(a, "{\"action\":\"receipt\",\"entry\":\"../2\"}", out, err));
    CHECK(!note_call(a, "{\"action\":\"index\",\"store\":\"/tmp\"}", out, err));
    CHECK(!note_call(a, "{\"action\":\"search\",\"query\":\"x\",\"limit\":0}", out, err));
    CHECK(!note_call(a, "{\"action\":\"list\"}", out, err));
    CHECK(contains(err, "unknown note action \"list\""));
    CHECK(contains(err, "index (recent IDs)"));
    CHECK(!note_call(a, "{\"action\":\"receipt\",\"entry\":\"x\",\"args\":[\"--text\"]}", out, err));
    CHECK(contains(err, "\"args\""));
    CHECK(contains(err, "nexus_cairn takes action, entry, text"));

    // Concurrent appends
    std::string conc = path_join(tmp.path, "conc");
    std::vector<std::thread> threads;
    std::atomic<int> failures{0};
    for (int i = 0; i < 12; ++i) {
        threads.emplace_back([&, i]() {
            std::string o, e;
            std::string body = "{\"action\":\"append\",\"entry\":\"" + std::to_string(i) + "\",\"text\":\"content\"}";
            if (!note_call(conc, body, o, e)) failures.fetch_add(1);
        });
    }
    for (auto& t : threads) t.join();
    CHECK_EQ(failures.load(), 0);
    CHECK_MSG(note_call(conc, "{\"action\":\"index\"}", out, err), err);
    CHECK_EQ(split_fields_ws(out).size(), 12U);
}

void test_inspection_and_symlink_safety() {
    FixedClockGuard clk;
    TempDir tmp;
    std::string store = path_join(tmp.path, "7");
    std::string out, err;
    std::string docs = "\"files\":{\"nested/lantern.md\":\"# Workshop\\n\\nAmber lantern lights the workshop bench.\\n\"}";
    for (const char* act : {"stats", "verify", "check", "document-search", "version", "open", "self-talk"}) {
        std::string req = "{\"action\":\"" + std::string(act) + "\"," + docs +
                          ",\"query\":\"amber lantern workshop\",\"text\":\"Amber lantern lights the workshop bench.\"}";
        CHECK_MSG(note_call(store, req, out, err), std::string(act) + ": " + err);
        if (std::string(act) == "document-search") {
            CHECK(contains(out, "lantern.md"));
        }
    }
    for (const char* bad : {"../outside.md", "/absolute.md", "notes.txt"}) {
        std::string req = "{\"action\":\"stats\",\"files\":{\"" + std::string(bad) + "\":\"Hello world\"}}";
        CHECK(!note_call(store, req, out, err));
    }
    CHECK(!note_call(store, "{\"action\":\"verify\",\"files\":{\"a.md\":\"# Note\\n\\n[[missing]]\\n\"}}", out, err));

    // Symlink safety in write_corpus
    TempDir root_d, outside_d;
    CHECK_EQ(::symlink(outside_d.path.c_str(), path_join(root_d.path, "sub").c_str()), 0);
    CHECK_EQ(::symlink(path_join(outside_d.path, "x.md").c_str(), path_join(root_d.path, "x.md").c_str()), 0);
    for (const char* name : {"sub/a.md", "sub/deeper/a.md", "x.md"}) {
        std::string werr;
        CHECK_MSG(!write_corpus(root_d.path, {{name, "planted"}}, werr), name);
    }
    DIR* od = ::opendir(outside_d.path.c_str());
    int count = 0;
    if (od) {
        while (struct dirent* e = ::readdir(od)) {
            if (std::string(e->d_name) != "." && std::string(e->d_name) != "..") ++count;
        }
        ::closedir(od);
    }
    CHECK_EQ(count, 0);
}

void test_own_store_and_import() {
    FixedClockGuard clk;
    TempDir tmp;
    std::string previous = path_join3(tmp.path, "server-cairn", "7");
    std::string store = path_join3(tmp.path, "home", "cairns");
    std::string out, err;

    CHECK_MSG(note_call(previous, "{\"action\":\"append\",\"entry\":\"old\",\"text\":\"kept before the move\"}", out, err), err);
    CHECK_MSG(note_call(previous, "{\"action\":\"append\",\"entry\":\"clash\",\"text\":\"nexus's text\"}", out, err), err);

    CHECK_MSG(own_call(store, "nexus-7", previous, "{\"action\":\"receipt\",\"entry\":\"old\"}", out, err), err);
    CHECK_EQ(out, "kept before the move");
    CHECK_MSG(own_call(store, "nexus-7", previous, "{\"action\":\"index\"}", out, err), err);
    CHECK(contains(out, "old"));
    CHECK_MSG(own_call(store, "nexus-7", previous, "{\"action\":\"search\",\"query\":\"before move\"}", out, err), err);
    CHECK(contains(out, "old"));
    CHECK_MSG(own_call(store, "nexus-7", previous, "{\"action\":\"append\",\"entry\":\"clash\",\"text\":\"home's text\"}", out, err), err);
    CHECK(!path_exists(path_join(store, ".nexus.lock")));
    CHECK(!path_exists(entry_path(store, "nexus-7", "old")));

    CHECK_MSG(own_call(store, "nexus-7", previous, "{\"action\":\"import\"}", out, err), err);
    CHECK(contains(out, "Copied 1 notes"));
    CHECK(contains(out, "clash"));
    CHECK(is_regular_file(entry_path(store, "nexus-7", "old")));

    CHECK_MSG(own_call(store, "nexus-7", previous, "{\"action\":\"import\"}", out, err), err);
    CHECK(contains(out, "Copied 0 notes"));
    CHECK(contains(out, "1 already there"));

    // Previous store untouched
    CHECK_MSG(note_call(previous, "{\"action\":\"receipt\",\"entry\":\"clash\"}", out, err), err);
    CHECK_EQ(out, "nexus's text");

    // Refuses bad session & relative previous
    CHECK(!own_call(store, "../x", "", "{\"action\":\"index\"}", out, err));
    CHECK(!own_call(store, "nexus-1", "relative", "{\"action\":\"index\"}", out, err));

    // mcp-call CLI entry
    int code = run_cmd("{\"action\":\"append\",\"entry\":\"a\",\"text\":\"b\"}",
                       {"mcp-call", store, "nexus-3", previous}, out, err);
    CHECK_EQ(code, 0);
    CHECK(is_regular_file(entry_path(store, "nexus-3", "a")));
    code = run_cmd("{}", {"mcp-call", store, "a", "b", "c"}, out, err);
    CHECK_EQ(code, 2);
}

void run_test(const char* name, void (*fn)()) {
    int before = g_failed;
    fn();
    if (g_failed == before) {
        ++g_passed;
        std::cout << "PASS " << name << "\n";
    } else {
        std::cout << "FAIL " << name << "\n";
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && argv[1][0] != '\0') g_srcdir = argv[1];
    run_test("valid_id", test_valid_id);
    run_test("store_round_trip", test_store_round_trip);
    run_test("append_opens_missing_session_and_utf8", test_append_opens_missing_session_and_utf8);
    run_test("flat_record_reads", test_flat_record_reads);
    run_test("heal_and_lost_header", test_heal_and_lost_header);
    run_test("banner_and_help", test_banner_and_help);
    run_test("selftalk", test_selftalk);
    run_test("memory_corpus_and_verify", test_memory_corpus_and_verify);
    run_test("verify_code_masking_and_coverage", test_verify_code_masking_and_coverage);
    run_test("session_notes_and_concurrency", test_session_notes_and_concurrency);
    run_test("inspection_and_symlink_safety", test_inspection_and_symlink_safety);
    run_test("own_store_and_import", test_own_store_and_import);
    std::cout << "cairn_test: " << g_passed << " passed, " << g_failed << " failed\n";
    return g_failed == 0 ? 0 : 1;
}
