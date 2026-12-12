#include "cli.hpp"
#include "roadmap.hpp"
#include "sexp.hpp"

#include <zlib.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

static int g_failed = 0;
static std::string g_root;

static void fail(const char* file, int line, const std::string& msg) {
    std::cerr << file << ":" << line << " " << msg << "\n";
    ++g_failed;
}

#define CHECK(cond) do { if (!(cond)) fail(__FILE__, __LINE__, std::string("check failed: ") + #cond); } while (0)
#define CHECK_MSG(cond, msg) do { if (!(cond)) fail(__FILE__, __LINE__, msg); } while (0)

static std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const auto n = in.tellg();
    in.seekg(0);
    std::string s(static_cast<std::size_t>(n), '\0');
    if (n > 0) in.read(s.data(), n);
    return s;
}

static void write_file(const std::string& path, const std::string& data) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream out(path, std::ios::binary);
    out << data;
}

static std::string temp_dir() {
    std::string t = fs::temp_directory_path().string() + "/nova-roadmap-XXXXXX";
    if (::mkdtemp(t.data()) == nullptr) {
        fail(__FILE__, __LINE__, "mkdtemp");
        return "/tmp";
    }
    return t;
}

static void check_eq(const char* file, int line, const std::string& got, const std::string& want, const std::string& what) {
    if (got == want) return;
    std::size_t i = 0;
    while (i < got.size() && i < want.size() && got[i] == want[i]) ++i;
    std::cerr << file << ":" << line << " " << what << " differ at " << i << " got " << got.size() << " want " << want.size() << "\n";
    auto snip = [](const std::string& s, std::size_t at) {
        const std::size_t a = at > 40 ? at - 40 : 0;
        return s.substr(a, 80);
    };
    std::cerr << " got: " << snip(got, i) << "\n want: " << snip(want, i) << "\n";
    ++g_failed;
}

#define EQ(got, want) check_eq(__FILE__, __LINE__, got, want, #got)

static bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

static std::string gunzip_file(const std::string& path) {
    gzFile f = gzopen(path.c_str(), "rb");
    if (!f) return {};
    std::string out;
    char buf[8192];
    int n = 0;
    while ((n = gzread(f, buf, sizeof buf)) > 0) out.append(buf, buf + n);
    gzclose(f);
    if (n < 0) return {};
    return out;
}

static Limits test_limits() { return Limits{65536, 64, 4096}; }

static void test_reader() {
    {
        const std::string data = "(:plan :version 1 :goal #.(error \"x\"))\n";
        const auto off = data.find('#');
        auto r = sexp_read("roadmap.sexp", data, test_limits());
        CHECK(r.error);
        CHECK(contains(r.error->text, "dispatch macro"));
        CHECK(contains(r.error->text, "byte=" + std::to_string(off)));
        CHECK(contains(r.error->text, "roadmap.sexp"));
    }
    {
        Limits wide{1 << 20, 64, 4096};
        auto bytes = wide;
        bytes.max_bytes = 8;
        auto r = sexp_read("roadmap.sexp", "(:plan :version 1 (:node :id \"n1\" :kind docs))", bytes);
        CHECK(r.error && contains(r.error->text, "max-bytes") && contains(r.error->text, "roadmap.sexp"));
        auto depth = wide;
        depth.max_depth = 2;
        r = sexp_read("roadmap.sexp", "(:plan (:a (:b (:c (:d)))))", depth);
        CHECK(r.error && contains(r.error->text, "max-depth"));
        auto nodes = wide;
        nodes.max_nodes = 2;
        r = sexp_read("roadmap.sexp", "(:plan :version 1 :clip :per-node)", nodes);
        CHECK(r.error && contains(r.error->text, "max-nodes"));
    }
    const char* toks[][2] = {{"#", "dispatch macro"}, {"|", "multiple escape"}, {"'", "quote"}, {"`", "backquote"}, {",", "unquote"}, {"\\", "single escape"}};
    for (auto& c : toks) {
        auto r = sexp_read("tree.lisp", std::string("(tree ") + c[0] + "x)", test_limits());
        CHECK_MSG(r.error && contains(r.error->text, c[1]) && contains(r.error->text, "byte=6"), c[1]);
        const std::string opaque = std::string("(tree \"a") + c[0] + "b\" ; " + c[0] + "\n 1)";
        r = sexp_read("tree.lisp", opaque, test_limits());
        CHECK_MSG(!r.error, std::string("opaque ") + c[1] + (r.error ? ": " + r.error->text : ""));
    }
    {
        const std::string data = "(a :k \"s\\\"q\" -12 ())";
        auto r = sexp_read("tree.lisp", data, test_limits());
        CHECK(!r.error);
        CHECK(r.form.kind == Kind::List);
        CHECK(r.form.list.size() == 5);
        CHECK(r.form.list[0].kind == Kind::Symbol);
        CHECK(r.form.list[1].kind == Kind::Keyword && r.form.list[1].value == "k");
        CHECK(r.form.list[2].kind == Kind::String && r.form.list[2].value == "s\"q");
        CHECK(r.form.list[3].kind == Kind::Integer && r.form.list[3].i == -12);
        CHECK(r.form.list[4].kind == Kind::List && r.form.list[4].list.empty());
        CHECK(r.form.offset == 0 && r.form.end == static_cast<int>(data.size()));
        CHECK(r.form.list[1].offset == 3 && r.form.list[1].end == 5);
        CHECK(r.form.list[0].offset == 1 && r.form.list[0].end == 2);
        CHECK(r.form.list[2].offset == 6 && r.form.list[2].end == 12);
        CHECK(r.form.list[3].offset == 13 && r.form.list[3].end == 16);
        CHECK(r.form.list[4].offset == 17 && r.form.list[4].end == 19);
    }
    for (const char* src : {"(a b", "(a) (b)", "(a \"b)", "", ":", "12x"}) {
        auto r = sexp_read("tree.lisp", src, test_limits());
        CHECK_MSG(r.error, src);
    }
    {
        auto r = sexp_read("tree.lisp", "(a)", Limits{});
        CHECK(r.error);
    }
    {
        auto ok = sexp_read("tree.lisp", "9223372036854775807", test_limits());
        CHECK(!ok.error && ok.form.kind == Kind::Integer && ok.form.i == 9223372036854775807LL);
        auto mn = sexp_read("tree.lisp", "-9223372036854775808", test_limits());
        CHECK(!mn.error && mn.form.i == static_cast<std::int64_t>(-9223372036854775807LL - 1));
        struct { const char* raw; std::int64_t val; } small[] = {{"0", 0}, {"42", 42}, {"-42", -42}, {"+42", 42}, {"123456789", 123456789}, {"-123456789", -123456789}};
        for (auto s : small) {
            auto f = sexp_read("tree.lisp", s.raw, test_limits());
            CHECK(!f.error && f.form.i == s.val);
        }
        const char* bad[] = {"9223372036854775808", "18446744073709551623", "1234567890123456789012345678901234567890", "-9223372036854775809", "-18446744073709551623", "-1234567890123456789012345678901234567890"};
        for (const char* raw : bad) {
            auto f = sexp_read("tree.lisp", raw, test_limits());
            CHECK_MSG(f.error && contains(f.error->text, "forbidden token at byte=0"), raw);
            auto g = sexp_read("tree.lisp", std::string("(num ") + raw + ")", test_limits());
            CHECK_MSG(g.error && contains(g.error->text, "forbidden token at byte=5"), raw);
        }
    }
}

static const char* kMinimal = R"sexp((:schema 1 :root "goal"
 :page (:roadmaps ("a"))
 :nodes
 ((:id "goal" :type :work-set :children ("a"))
  (:id "a" :type :roadmap :title "A"
   :rows (("r1" "Row 1") ("r2" "Row 2")) :columns (("done" "done"))
   :cells (("r1" "done" "t1") ("r2" "done" "t2")))
  (:id "t1" :type :task :title "T1" :state :done :evidence ("a_test.go: TestOne"))
  (:id "t2" :type :task :title "T2" :state :todo))))sexp";

static std::string replace_once(std::string s, const std::string& from, const std::string& to) {
    const auto i = s.find(from);
    if (i == std::string::npos) return s;
    s.replace(i, from.size(), to);
    return s;
}

static void test_shape() {
    auto ok = roadmap_decode("ok.sexp", kMinimal);
    CHECK_MSG(!ok.error.empty() == false, ok.error);
    struct Case { const char* name; const char* from; const char* to; const char* want; };
    const Case cases[] = {
        {"wrong version", "(:schema 1", "(:schema 2", "want :schema 1"},
        {"no root", ":root \"goal\"", ":rootx \"goal\"", "want a non-empty string :root"},
        {"root names none", ":root \"goal\"", ":root \"nope\"", ":root \"nope\" names no node"},
        {"duplicate key", ":title \"T1\"", ":title \"T1\" :title \"T1b\"", "key :title stands twice"},
        {"duplicate id", "(:id \"t2\"", "(:id \"t1\"", "the id stands twice"},
        {"unknown type", "(:id \"t2\" :type :task", "(:id \"t2\" :type :wish", ":type wants :task, :work-set or :roadmap"},
        {"done no evidence", ":state :done :evidence (\"a_test.go: TestOne\")", ":state :done", "done task \"t1\" has no :evidence"},
        {"blank evidence", "(\"a_test.go: TestOne\")", "(\"   \")", "done task \"t1\" has no :evidence"},
        {"bad state", ":state :todo", ":state :finished", "has state :finished"},
        {"dangling child", ":children (\"a\")", ":children (\"a\" \"ghost\")", "child \"ghost\" names no node"},
        {"empty work-set", ":children (\"a\")", ":children ()", "a work-set wants a non-empty :children"},
        {"missing cell", "(\"r2\" \"done\" \"t2\")", "", "no cell for row \"r2\" and column \"done\""},
        {"duplicate cell", "(\"r2\" \"done\" \"t2\")", "(\"r2\" \"done\" \"t2\") (\"r2\" \"done\" \"t1\")", "cell (\"r2\", \"done\") stands twice"},
        {"unknown column", "(\"r2\" \"done\" \"t2\")", "(\"r2\" \"nope\" \"t2\")", "names an unknown row or column"},
        {"cell to nothing", "(\"r2\" \"done\" \"t2\")", "(\"r2\" \"done\" \"ghost\")", "names no node \"ghost\""},
        {"pipe in title", "\"Row 2\"", "\"Row | 2\"", "would break the table"},
        {"unknown row key", "(\"r2\" \"Row 2\")", "(\"r2\" \"Row 2\" :soon t)", "unknown key :soon"},
        {"cycle", "(:id \"t2\" :type :task :title \"T2\" :state :todo)", "(:id \"t2\" :type :work-set :children (\"w2\")) (:id \"w2\" :type :work-set :children (\"t2\"))", "cycle:"},
        {"unreachable area", ":children (\"a\")", ":children (\"t1\")", "no area reachable from :root"},
        {"area twice", ":roadmaps (\"a\")", ":roadmaps (\"a\" \"a\")", "names \"a\" twice"},
        {"no page", ":page (:roadmaps (\"a\"))", "", "want :page"},
        {"prose on the page", ":roadmaps (\"a\")", ":roadmaps (\"a\") :title \"P\"", ":page: carries :title; it holds :roadmaps only"},
        {"prose in an area", ":title \"A\"", ":title \"A\" :text \"What A is.\"", "area \"a\" carries :text"},
        {"bad implementation", ":title \"T2\"", ":title \"T2\" :implementation :implemented", ":implementation wants"},
        {"evaluation form", ":title \"T2\"", ":title #.(x)", "dispatch macro"},
        {"quote", ":title \"T2\"", ":title 'x", "quote at byte"},
        {"trailing form", "(:id \"t2\" :type :task :title \"T2\" :state :todo)))", "(:id \"t2\" :type :task :title \"T2\" :state :todo))) (:extra 1)", "trailing bytes"},
    };
    for (const auto& c : cases) {
        const std::string src = replace_once(kMinimal, c.from, c.to);
        CHECK_MSG(src != kMinimal, c.name);
        auto rm = roadmap_decode("bad.sexp", src);
        CHECK_MSG(!rm.roadmap && contains(rm.error, c.want) && contains(rm.error, "bad.sexp"), std::string(c.name) + ": " + rm.error);
    }
}

static void test_evidence() {
    auto base = roadmap_decode("ok.sexp", kMinimal);
    CHECK(base.roadmap);
    if (!base.roadmap) return;
    auto n = base.roadmap->apply_evidence("ev.sexp", "; proof\n(:id \"t2\" :state :done :evidence (\"b_test.go: TestTwo\"))\n(:id \"t1\" :state :unknown :note \"re-check\") ; trailing comment");
    CHECK(n.second.empty() && n.first == 2);
    CHECK(base.roadmap->nodes["t1"].evidence.size() == 1 && base.roadmap->nodes["t1"].evidence[0] == "a_test.go: TestOne");
    CHECK(contains(base.roadmap->table("a", "s"), "| Row 1 | \xE2\x9D\x8C |\n| Row 2 | \xE2\x9C\x85 |\n"));
    const char* bad[] = {
        "(:id \"nope\" :state :done :evidence (\"x\"))",
        "(:id \"a\" :state :done :evidence (\"x\"))",
        "(:id \"t1\" :state :done :evidence (\" \"))",
        "(:id \"t1\" :state :finished)",
        "(:id \"t1\")",
        "(:id \"t1\" :state :done :evidence #.(list 1))",
        "(:id \"t2\" :state :done :evidence (\"x\")) (:id \"nope\" :state :done :evidence (\"x\"))",
    };
    for (const char* b : bad) {
        auto rm = roadmap_decode("ok.sexp", kMinimal);
        auto err = rm.roadmap->apply_evidence("ev.sexp", b);
        CHECK_MSG(!err.second.empty(), b);
        CHECK(rm.roadmap->nodes["t1"].state == "done");
        CHECK(rm.roadmap->nodes["t2"].state == "todo");
    }
}

static void test_fixture_and_schema() {
    auto loaded = roadmap_load(g_root + "/testdata/fixture/docs/roadmap.sexp", "");
    CHECK_MSG(loaded.error.empty(), loaded.error);
    CHECK(loaded.files == 1 && loaded.entries == 1);
    CHECK(loaded.roadmap->rows() == 5);
    auto page = loaded.roadmap->starter("docs/roadmap.sexp");
    CHECK_MSG(page.second.empty(), page.second);
    const std::string golden = read_file(g_root + "/testdata/fixture/ROADMAP.golden.md");
    EQ(page.first, golden);
    auto again = loaded.roadmap->splice(page.first, "docs/roadmap.sexp");
    CHECK(again.second.empty());
    EQ(again.first, page.first);
    for (const char* want : {"## Packet wire\n", "| feature | go | cs |\n|---|:---:|:---:|\n", "| integers | \xE2\x9C\x85 | \xE2\x9C\x85 |\n", "| floats | \xE2\x9C\x85 | \xE2\x9D\x8C |\n", "| tagged unions (later) | \xE2\x9D\x8C | \xE2\x9D\x8C |\n", "| complete | 66% | 33% |\n", "| feature | done |\n|---|:---:|\n| render a page | \xE2\x9C\x85 |\n| check for drift | \xE2\x9D\x8C |\n| complete | 50% |\n", "[Source data](docs/roadmap.sexp)"}) {
        CHECK_MSG(contains(page.first, want), want);
    }
    CHECK(!contains(page.first, "cs-floats"));

    const std::string hand = "# My roadmap\n\nIntro, by hand.\n\n## Wire\n\nWhat the wire is.\n\n" + start_marker("wire") + "\nstale table\n" + end_marker("wire") + "\n\nBetween.\n\n" + start_marker("tools") + "\n" + end_marker("tools") + "\n\n## Fund this work\n\nThanks.\n";
    auto spliced = loaded.roadmap->splice(hand, "docs/roadmap.sexp");
    CHECK_MSG(spliced.second.empty(), spliced.second);
    EQ(hand_written(hand), hand_written(spliced.first));
    CHECK(contains(spliced.first, start_marker("wire") + "\n\n| feature | go | cs |\n"));
    CHECK(!contains(spliced.first, "stale table"));

    const std::string data = gunzip_file(g_root + "/testdata/schema/docs/roadmap.sexp.gz");
    CHECK(!data.empty());
    const std::string dir = temp_dir();
    write_file(dir + "/roadmap.sexp", data);
    auto schema = roadmap_load(dir + "/roadmap.sexp", g_root + "/testdata/schema/docs/roadmap-evidence");
    CHECK_MSG(schema.error.empty(), schema.error);
    CHECK(schema.files > 0 && schema.entries > 0);
    const std::string want = read_file(g_root + "/testdata/schema/ROADMAP.md");
    const std::string emptied = hand_written(want);
    CHECK(!contains(emptied, "| complete"));
    auto got = schema.roadmap->splice(emptied, "docs/roadmap.sexp");
    CHECK_MSG(got.second.empty(), got.second);
    EQ(got.first, want);
    auto once = schema.roadmap->splice(want, "docs/roadmap.sexp");
    CHECK(once.second.empty());
    EQ(once.first, want);
    fs::remove_all(dir);

    auto missing = roadmap_load(g_root + "/testdata/fixture/docs/roadmap.sexp", g_root + "/testdata/no-such-dir");
    CHECK(contains(missing.error, "--evidence " + g_root + "/testdata/no-such-dir is not a directory"));
    auto gone = roadmap_load(g_root + "/testdata/no-such.sexp", "");
    CHECK(contains(gone.error, "reading " + g_root + "/testdata/no-such.sexp"));
}

static std::string call(const std::string& dir, const std::vector<std::string>& args, int& code, std::string& err) {
    std::string out;
    code = roadmap_run(dir, args, out, err);
    return out;
}

static void test_cli() {
    for (const auto& args : {std::vector<std::string>{}, std::vector<std::string>{"help"}, std::vector<std::string>{"--help"}}) {
        int code = 1;
        std::string err;
        const std::string out = call(temp_dir(), args, code, err);
        CHECK(code == 0);
        for (const char* w : {"example", "render", "check", "version", "help form", "exit codes", "<!-- nova-work:<area id>:start -->"}) CHECK(contains(out, w));
    }
    for (const char* verb : {"example", "render", "check"}) {
        int code = 1;
        std::string err;
        const std::string out = call(temp_dir(), {"help", verb}, code, err);
        CHECK(code == 0 && out.rfind("usage: nova-roadmap " + std::string(verb), 0) == 0);
        int code2 = 1;
        std::string err2;
        const std::string out2 = call(temp_dir(), {verb, "-h"}, code2, err2);
        EQ(out2, out);
        CHECK(code2 == 0);
    }
    int code = 1;
    std::string err;
    CHECK(contains(call("", {"version"}, code, err), "nova-roadmap "));

    code = 1;
    err.clear();
    const std::string form = call("", {"help", "form"}, code, err);
    CHECK(code == 0);
    const auto start = form.find("(:schema 1");
    CHECK(start != std::string::npos);
    const auto end = form.find("\n\n", start);
    CHECK(end != std::string::npos);
    std::string data = form.substr(start, end - start);
    std::string undented;
    for (std::size_t i = 0; i < data.size();) {
        if (data.compare(i, 3, "\n  ") == 0) {
            undented.push_back('\n');
            i += 3;
        } else {
            undented.push_back(data[i++]);
        }
    }
    auto rm = roadmap_decode("help", undented);
    CHECK_MSG(!rm.error.empty() == false, rm.error);
    auto page = rm.roadmap->starter("docs/roadmap.sexp");
    CHECK(page.second.empty());
    CHECK(contains(page.first, "| feature | done |\n|---|:---:|\n| Connect tokens | \xE2\x9C\x85 |\n| IPv6 (later) | \xE2\x9D\x8C |\n| complete | 50% |\n\n[Source data](docs/roadmap.sexp)\n"));
    CHECK(contains(page.first, "| feature | Go | C# |\n|---|:---:|:---:|\n| Connect | \xE2\x9C\x85 | \xE2\x9D\x8C |\n| Send and receive | \xE2\x9D\x8C | \xE2\x9D\x8C |\n| complete | 50% | 0% |\n"));

    const std::string dir = temp_dir();
    code = 1;
    err.clear();
    const std::string banner = call(dir, {}, code, err);
    const auto block = banner.find("example (a first run");
    CHECK(block != std::string::npos);
    int lines = 0;
    std::size_t i = banner.find('\n', block);
    while (i != std::string::npos && i + 1 < banner.size()) {
        const auto nl = banner.find('\n', i + 1);
        const std::string line = banner.substr(i + 1, (nl == std::string::npos ? banner.size() : nl) - (i + 1));
        if (line.find("nova-roadmap") != std::string::npos) {
            std::vector<std::string> args;
            std::string cur;
            for (char c : line) {
                if (c == ' ') {
                    if (!cur.empty()) {
                        args.push_back(cur);
                        cur.clear();
                    }
                } else cur.push_back(c);
            }
            if (!cur.empty()) args.push_back(cur);
            if (args.size() > 1 && args[0] == "nova-roadmap") {
                args.erase(args.begin());
                int ccode = 1;
                std::string cerrs;
                call(dir, args, ccode, cerrs);
                CHECK_MSG(ccode == 0, line + cerrs);
                ++lines;
            }
        }
        if (nl == std::string::npos) break;
        i = nl;
        if (line.empty()) break;
    }
    CHECK(lines == 3);
    const std::string starter = read_file(dir + "/ROADMAP.md");
    CHECK(starter.rfind("# Roadmap\n", 0) == 0);
    CHECK(contains(starter, "## Protocol\n\n<!-- nova-work:protocol:start -->\n\n| feature | done |\n"));
    CHECK(contains(starter, "## Clients\n"));

    const std::string dir2 = temp_dir();
    code = 1;
    err.clear();
    CHECK(call(dir2, {"example"}, code, err).empty() || code == 0);
    CHECK(code == 0);
    code = 1;
    err.clear();
    const std::string dry = call(dir2, {"render", "--dry-run"}, code, err);
    CHECK(code == 0 && contains(dry, "DRY RUN"));
    CHECK(!fs::exists(dir2 + "/ROADMAP.md"));
    code = 1;
    err.clear();
    call(dir2, {"check"}, code, err);
    CHECK(code == 1 && contains(err, "DRIFT: ROADMAP.md is missing"));
    code = 1;
    err.clear();
    const std::string rendered = call(dir2, {"render"}, code, err);
    CHECK(code == 0 && contains(rendered, "wrote a starter ROADMAP.md"));
    std::string page_txt = read_file(dir2 + "/ROADMAP.md");
    const auto hash = page_txt.find("# Roadmap\n");
    CHECK(hash == 0);
    page_txt.replace(0, std::string("# Roadmap\n").size(), "# My project\n\nWritten by hand.\n");
    write_file(dir2 + "/ROADMAP.md", page_txt);
    code = 1;
    err.clear();
    call(dir2, {"check"}, code, err);
    CHECK_MSG(code == 0, err);
    fs::create_directories(dir2 + "/docs/roadmap-evidence");
    write_file(dir2 + "/docs/roadmap-evidence/ipv6.sexp", "(:id \"t-ipv6\" :state :done :evidence (\"ipv6_test.go: TestIPv6\"))\n");
    code = 1;
    err.clear();
    call(dir2, {"check"}, code, err);
    CHECK(code == 1 && contains(err, "DRIFT: a table in ROADMAP.md differs from what docs/roadmap.sexp renders (areas: protocol); run: nova-roadmap render"));
    CHECK(read_file(dir2 + "/ROADMAP.md") == page_txt);
    code = 1;
    err.clear();
    const std::string spliced_msg = call(dir2, {"render"}, code, err);
    CHECK(code == 0 && contains(spliced_msg, "spliced the tables into ROADMAP.md") && contains(spliced_msg, "1 evidence files, 1 entries"));
    const std::string gotp = read_file(dir2 + "/ROADMAP.md");
    CHECK(gotp.rfind("# My project\n\nWritten by hand.\n", 0) == 0);
    CHECK(contains(gotp, "| IPv6 (later) | \xE2\x9C\x85 |\n| complete | 100% |\n"));
    EQ(hand_written(page_txt), hand_written(gotp));
    code = 1;
    err.clear();
    call(dir2, {"check"}, code, err);
    CHECK(code == 0);
    code = 1;
    err.clear();
    CHECK(contains(call(dir2, {"render"}, code, err), "is up to date"));

    const std::string dir3 = temp_dir();
    code = 1;
    err.clear();
    call(dir3, {"example"}, code, err);
    code = 1;
    err.clear();
    call("", {"render", "--file", dir3 + "/docs/roadmap.sexp", "--out", dir3 + "/ROADMAP.md"}, code, err);
    CHECK_MSG(code == 0, err);
    CHECK(contains(read_file(dir3 + "/ROADMAP.md"), "[Source data](docs/roadmap.sexp)"));
    code = 1;
    err.clear();
    call(dir3, {"check", "--file", "./docs/roadmap.sexp", "--out", "./ROADMAP.md"}, code, err);
    CHECK_MSG(code == 0, err);
    code = 1;
    err.clear();
    call(dir3 + "/docs", {"check", "--file", "roadmap.sexp", "--out", "../ROADMAP.md"}, code, err);
    CHECK_MSG(code == 0, err);

    const std::string dir4 = temp_dir();
    code = 1;
    err.clear();
    call(dir4, {"example"}, code, err);
    write_file(dir4 + "/NOMARKERS.md", "# A page\n");
    write_file(dir4 + "/bad.sexp", "(:schema 2)");
    struct Ref { std::vector<std::string> args; const char* want; };
    const Ref refs[] = {
        {{"frobnicate"}, "\"frobnicate\" is no verb"},
        {{"render", "extra"}, "render takes no arguments"},
        {{"render", "--nope"}, "flag provided but not defined: -nope"},
        {{"check", "--file", "missing.sexp"}, "missing.sexp: open "},
        {{"check", "--file", "bad.sexp"}, "want :schema 1"},
        {{"check", "--evidence", "no-dir"}, "no-dir is not a directory"},
        {{"render", "--out", "NOMARKERS.md"}, "NOMARKERS.md: the page carries marker pairs for []; the data's :page :roadmaps are [\"protocol\" \"clients\"]. Each area needs its own pair of marker lines, each on a line of its own, in this order, wherever its table belongs on the page:\n  <!-- nova-work:protocol:start -->\n  <!-- nova-work:protocol:end -->\n  <!-- nova-work:clients:start -->"},
        {{"example"}, "docs/roadmap.sexp is there already"},
        {{"help", "nothing"}, "help nothing: no such topic"},
        {{"render", "--out", "NOMARKERS.md", "--file", "bad.sexp"}, "want :schema 1"},
    };
    for (const auto& r : refs) {
        code = 0;
        err.clear();
        call(dir4, r.args, code, err);
        CHECK_MSG(code == 2 && contains(err, r.want) && contains(err, "run: nova-roadmap help"), err + " :: " + r.want);
    }
    CHECK(read_file(dir4 + "/NOMARKERS.md") == "# A page\n");

    const std::string dir5 = temp_dir();
    code = 1;
    err.clear();
    const std::string dry_ex = call(dir5, {"example", "--dry-run", "--out", "a/b/roadmap.sexp"}, code, err);
    CHECK(code == 0 && !fs::exists(dir5 + "/a"));
    code = 1;
    err.clear();
    call(dir5, {"example", "--out", "a/b/roadmap.sexp"}, code, err);
    CHECK_MSG(code == 0, err);
    EQ(read_file(dir5 + "/a/b/roadmap.sexp"), roadmap_example_data());
}

static void test_mcp() {
    const std::string data = read_file(g_root + "/testdata/fixture/docs/roadmap.sexp");
    const std::string ev = read_file(g_root + "/testdata/fixture/docs/roadmap-evidence/go.sexp");
    const std::string golden = read_file(g_root + "/testdata/fixture/ROADMAP.golden.md");
    std::string body = "{\"action\":\"render\",\"data\":";
    // Build JSON with proper escaping via the library by calling mcp with a hand-built object.
    auto esc = [](const std::string& s) {
        std::string o;
        for (unsigned char c : s) {
            switch (c) {
            case '\\': o += "\\\\"; break;
            case '"': o += "\\\""; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default: o.push_back(static_cast<char>(c));
            }
        }
        return o;
    };
    body += "\"" + esc(data) + "\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
    std::string out, err;
    int code = roadmap_mcp(body, out, err, "");
    CHECK_MSG(code == 0, err);
    EQ(out, golden);
    const std::string page = "Hand-written introduction.\n" + out;
    body = "{\"action\":\"check\",\"data\":\"" + esc(data) + "\",\"page\":\"" + esc(page) + "\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
    out.clear();
    err.clear();
    code = roadmap_mcp(body, out, err, "");
    CHECK_MSG(code == 0 && out == "Up to date", err + out);

    for (const char* bad : {"{\"action\":\"render\",\"file\":\"docs/roadmap.sexp\"}", "{\"action\":\"check\",\"dataPath\":\"x\",\"project\":\"/\"}"}) {
        out.clear();
        err.clear();
        code = roadmap_mcp(bad, out, err, "");
        CHECK(code == 2 && contains(err, "takes action, topic, data, dataPath"));
    }
    out.clear();
    err.clear();
    code = roadmap_mcp("{\"action\":\"version\"}", out, err, "");
    CHECK(code == 0 && out == "nova-roadmap " + roadmap_version() + "\n");
    out.clear();
    err.clear();
    code = roadmap_mcp("{\"action\":\"help\",\"topic\":\"../private\"}", out, err, "");
    CHECK(code == 2);

    const std::string project = temp_dir();
    fs::create_directories(project + "/docs");
    write_file(project + "/docs/roadmap.sexp", data);
    body = "{\"action\":\"render\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"ROADMAP.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
    out.clear();
    err.clear();
    code = roadmap_mcp(body, out, err, project);
    CHECK_MSG(code == 0 && out.rfind("OK: wrote ROADMAP.md", 0) == 0, err + out);
    EQ(read_file(project + "/ROADMAP.md"), golden);
    body = "{\"action\":\"check\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"ROADMAP.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
    out.clear();
    err.clear();
    code = roadmap_mcp(body, out, err, project);
    CHECK(code == 0 && out == "Up to date");
    body = "{\"action\":\"render\",\"data\":\"" + esc(data) + "\",\"dataPath\":\"docs/roadmap.sexp\"}";
    out.clear();
    err.clear();
    code = roadmap_mcp(body, out, err, project);
    CHECK(code == 2);
    const std::string outside = temp_dir();
    write_file(outside + "/secret.sexp", data);
    std::error_code ec;
    fs::create_symlink(outside + "/secret.sexp", project + "/link.sexp", ec);
    CHECK(!ec);
    const fs::path secret = fs::path(outside) / "secret.sexp";
    const std::string rel_escape = std::string("../") + secret.parent_path().filename().string() + "/secret.sexp";
    for (const std::string& path : {rel_escape, secret.string(), std::string("link.sexp"), std::string(".git/config")}) {
        body = "{\"action\":\"check\",\"dataPath\":\"" + esc(path) + "\"}";
        out.clear();
        err.clear();
        code = roadmap_mcp(body, out, err, project);
        CHECK_MSG(code == 2, path + " " + out);
    }
    body = "{\"action\":\"render\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"../escaped.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
    out.clear();
    err.clear();
    code = roadmap_mcp(body, out, err, project);
    CHECK(code == 2);
    body = "{\"action\":\"check\",\"dataPath\":\"docs/roadmap.sexp\"}";
    out.clear();
    err.clear();
    code = roadmap_mcp(body, out, err, "");
    CHECK(code == 2);

    // Cold-review #1458 fix 1: explicitly passed empty path flags refuse (exit 2) instead of falling back to defaults.
    {
        const fs::path proj_path(project);
        const fs::path empty_dir = proj_path / "empty_flags";
        fs::create_directories(empty_dir);
        std::string co, ce;
        CHECK(roadmap_run(empty_dir.string(), {"example", "--out="}, co, ce) == 2);
        CHECK(!fs::exists(empty_dir / "docs" / "roadmap.sexp"));
        co.clear(); ce.clear();
        CHECK(roadmap_run(project, {"render", "--file="}, co, ce) == 2);
        co.clear(); ce.clear();
        CHECK(roadmap_run(project, {"render", "--out="}, co, ce) == 2);
        co.clear(); ce.clear();
        CHECK(roadmap_run(project, {"check", "--file="}, co, ce) == 2);
    }

    // Cold-review #1458 fix 2: pagePath symlinks inside project are followed, escaping symlinks refused,
    // and dangling in-project symlinks are treated as missing pages (not "is not a file").
    {
        const fs::path proj_path(project);
        const fs::path out_path(outside);
        // (a) In-project symlink to existing file
        const fs::path in_target = proj_path / "docs" / "linked_target.md";
        { std::ofstream f(in_target); f << "<!-- nova-work:wire:start -->\n<!-- nova-work:wire:end -->\n<!-- nova-work:tools:start -->\n<!-- nova-work:tools:end -->\n"; }
        const fs::path in_link = proj_path / "in_project_page.md";
        fs::create_symlink("docs/linked_target.md", in_link);
        body = "{\"action\":\"render\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"in_project_page.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
        out.clear(); err.clear();
        CHECK_MSG(roadmap_mcp(body, out, err, project) == 0, out + " " + err);
        body = "{\"action\":\"check\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"in_project_page.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
        out.clear(); err.clear();
        CHECK_MSG(roadmap_mcp(body, out, err, project) == 0, out + " " + err);

        // (b) Escaping symlink refused (and outside target untouched)
        const fs::path esc_target = out_path / "escaped_page.md";
        { std::ofstream f(esc_target); f << "untouched\n"; }
        const fs::path esc_link = proj_path / "escaping_page.md";
        fs::create_symlink(esc_target, esc_link);
        body = "{\"action\":\"render\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"escaping_page.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
        out.clear(); err.clear();
        CHECK_MSG(roadmap_mcp(body, out, err, project) == 2, out + " " + err);
        {
            std::ifstream f(esc_target);
            std::string line;
            CHECK(std::getline(f, line) && line == "untouched");
        }

        // (c) Dangling in-project symlink treated as missing page (not "is not a file")
        const fs::path dangling_link = proj_path / "dangling_page.md";
        fs::create_symlink("docs/dangling_target.md", dangling_link);
        body = "{\"action\":\"check\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"dangling_page.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
        out.clear(); err.clear();
        code = roadmap_mcp(body, out, err, project);
        CHECK_MSG(code == 2 && err.find("missing") != std::string::npos, "dangling check should report missing page (exit 2), got " + std::to_string(code) + ": " + out + " " + err);
        CHECK_MSG(out.find("is not a file") == std::string::npos && err.find("is not a file") == std::string::npos, out + " " + err);
        body = "{\"action\":\"render\",\"dataPath\":\"docs/roadmap.sexp\",\"pagePath\":\"dangling_page.md\",\"evidence\":{\"go.sexp\":\"" + esc(ev) + "\"}}";
        out.clear(); err.clear();
        CHECK_MSG(roadmap_mcp(body, out, err, project) == 0, out + " " + err);
        CHECK(fs::is_regular_file(proj_path / "docs" / "dangling_target.md"));
    }

    fs::remove_all(project);
    fs::remove_all(outside);
}

int main(int argc, char** argv) {
    g_root = argc > 1 ? argv[1] : ".";
    test_reader();
    test_shape();
    test_evidence();
    test_fixture_and_schema();
    test_cli();
    test_mcp();
    if (g_failed) {
        std::cerr << g_failed << " failed\n";
        return 1;
    }
    std::cout << "ok\n";
    return 0;
}
