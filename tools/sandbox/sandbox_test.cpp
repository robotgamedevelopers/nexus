#include "sandbox.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef __linux__
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/netlink.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#endif

namespace fs = std::filesystem;
using namespace sandbox;

namespace {

int g_failed = 0;
std::string g_repo_root = "../..";

void fail(const char* file, int line, const std::string& msg) {
    std::cerr << file << ":" << line << " " << msg << "\n";
    ++g_failed;
}

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) fail(__FILE__, __LINE__, std::string("check failed: ") + #cond); \
    } while (0)

#define CHECK_MSG(cond, msg)                      \
    do {                                          \
        if (!(cond)) fail(__FILE__, __LINE__, msg); \
    } while (0)

template <typename T, typename U>
void check_eq(const char* file, int line, const T& got, const U& want, const std::string& what) {
    if (!(got == want)) {
        std::cerr << file << ":" << line << " " << what << " mismatch\n";
        ++g_failed;
    }
}

void check_eq_str(const char* file, int line, const std::string& got, const std::string& want,
                  const std::string& what) {
    if (got != want) {
        std::cerr << file << ":" << line << " " << what << "\n got:  " << got << "\n want: " << want << "\n";
        ++g_failed;
    }
}

#define EQ(got, want) check_eq(__FILE__, __LINE__, (got), (want), #got)
#define EQ_STR(got, want) check_eq_str(__FILE__, __LINE__, (got), (want), #got)

bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

template <typename T>
bool vec_contains(const std::vector<T>& v, const T& item) {
    return std::find(v.begin(), v.end(), item) != v.end();
}

bool starts_with(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const auto n = in.tellg();
    in.seekg(0);
    std::string s(static_cast<std::size_t>(n), '\0');
    if (n > 0) in.read(s.data(), n);
    return s;
}

void write_file_mode(const std::string& path, const std::string& data, int mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    CHECK(fd >= 0);
    if (fd >= 0) {
        if (!data.empty()) {
            const ssize_t n = ::write(fd, data.data(), data.size());
            CHECK(n == static_cast<ssize_t>(data.size()));
        }
        ::close(fd);
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::error_code ec;
        std::string tmpl = (fs::temp_directory_path(ec) / "nova-sandbox-test-XXXXXX").string();
        if (::mkdtemp(tmpl.data()) == nullptr) {
            fail(__FILE__, __LINE__, "mkdtemp failed");
            return;
        }
        if (auto r = eval_symlinks(tmpl)) {
            path = *r;
        } else {
            path = tmpl;
        }
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

std::vector<std::string> reasons(const std::vector<Refusal>& bad) {
    std::vector<std::string> out;
    out.reserve(bad.size());
    for (const auto& r : bad) out.push_back(r.reason);
    return out;
}

std::pair<std::string, std::string> make_ab(const TempDir& td) {
    const std::string a = td.path + "/a";
    const std::string b = td.path + "/b";
    CHECK(::mkdir(a.c_str(), 0700) == 0);
    CHECK(::mkdir(b.c_str(), 0700) == 0);
    return {a, b};
}

std::string make_dir(const std::string& parent, const std::string& name) {
    const std::string d = parent + "/" + name;
    CHECK(::mkdir(d.c_str(), 0700) == 0);
    return d;
}

// --- spec_test.go ---

void test_parse_args() {
    std::vector<Refusal> bad;
    Spec s = parse_args({"--read", "/r", "--read", "/r2", "--write", "/w", "--net-deny",
                         "--net-allow", "localhost:1", "--gpu", "--env", "TMPDIR", "--", "ls", "--read", "-l"},
                        bad);
    CHECK(bad.empty());
    EQ(s.reads, (std::vector<std::string>{"/r", "/r2"}));
    EQ(s.writes, (std::vector<std::string>{"/w"}));
    EQ(s.net_allow, (std::vector<std::string>{"localhost:1"}));
    CHECK(s.net_deny);
    CHECK(s.gpu);
    EQ(s.pass_env, (std::vector<std::string>{"TMPDIR"}));
    EQ(s.argv, (std::vector<std::string>{"ls", "--read", "-l"}));

    struct Case {
        std::vector<std::string> args;
        std::vector<std::string> want;
    };
    const std::vector<Case> cases = {
        {{"--write", "/w", "--bogus", "--", "ls"}, {"bad_flag"}},
        {{"--cwd", "/w", "--", "ls"}, {"bad_flag", "bad_flag"}},
        {{"--unix", "--", "ls"}, {"bad_flag"}},
        {{"--write", "/w", "ls"}, {"bad_flag", "no_command"}},
        {{"--write"}, {"bad_flag", "no_command"}},
        {{"--write", "/w", "--"}, {"no_command"}},
        {{}, {"no_command"}},
    };
    for (const auto& c : cases) {
        std::vector<Refusal> b;
        parse_args(c.args, b);
        EQ(reasons(b), c.want);
    }
}

void test_build() {
    TempDir td;
    auto [a, b] = make_ab(td);
    Spec s;
    s.reads = {a};
    s.writes = {b};
    s.net_deny = true;
    s.net_allow = {"127.0.0.1:8080", "localhost:9"};
    s.argv = {"/bin/sh", "-c", "true"};
    std::vector<Refusal> bad;
    auto w = build(s, "linux", bad);
    CHECK(bad.empty());
    CHECK(w.has_value());
    if (w) {
        EQ(w->reads, (std::vector<std::string>{a}));
        EQ(w->writes, (std::vector<std::string>{b}));
        EQ(w->net_ports, (std::vector<std::uint16_t>{8080, 9}));
        CHECK(!w->command.empty() && w->command[0] == '/');
        EQ(w->argv, (std::vector<std::string>{"/bin/sh", "-c", "true"}));
    }

    Spec ro;
    ro.argv = {"/bin/sh"};
    std::vector<Refusal> bad2;
    auto w2 = build(ro, "linux", bad2);
    CHECK(bad2.empty());
    CHECK(w2.has_value());
}

void test_build_refusals() {
    TempDir td;
    auto [a, _] = make_ab(td);
    (void)_;
    const std::string file = a + "/f";
    write_file_mode(file, "", 0600);
    const std::string script = a + "/x.sh";
    write_file_mode(script, "#!/bin/sh\n", 0700);

    struct Case {
        std::string name;
        std::string os;
        Spec s;
        std::string reason;
    };
    std::vector<Case> cases;
    {
        Case c{"relative read", "linux", {}, "bad_read"};
        c.s.reads = {"rel"};
        cases.push_back(c);
    }
    {
        Case c{"missing write", "linux", {}, "bad_write"};
        c.s.writes = {a + "/none"};
        cases.push_back(c);
    }
    {
        Case c{"write is a file", "linux", {}, "bad_write"};
        c.s.writes = {file};
        cases.push_back(c);
    }
    {
        Case c{"net-allow not loopback", "linux", {}, "bad_net"};
        c.s.net_deny = true;
        c.s.net_allow = {"example.com:80"};
        cases.push_back(c);
    }
    {
        Case c{"net-allow no port", "linux", {}, "bad_net"};
        c.s.net_deny = true;
        c.s.net_allow = {"localhost"};
        cases.push_back(c);
    }
    {
        Case c{"net-allow port 0", "linux", {}, "bad_net"};
        c.s.net_deny = true;
        c.s.net_allow = {"localhost:0"};
        cases.push_back(c);
    }
    {
        Case c{"net-allow without net-deny", "linux", {}, "bad_net"};
        c.s.net_allow = {"localhost:1"};
        cases.push_back(c);
    }
    {
        Case c{"gpu off macOS", "linux", {}, "bad_gpu"};
        c.s.gpu = true;
        cases.push_back(c);
    }
    {
        Case c{"command not found", "linux", {}, "not_found"};
        c.s.argv = {"no-such-command-here"};
        cases.push_back(c);
    }
    {
        Case c{"command not executable", "linux", {}, "not_executable"};
        c.s.argv = {file};
        cases.push_back(c);
    }
    {
        Case c{"command outside every grant", "linux", {}, "bad_read"};
        c.s.argv = {script};
        cases.push_back(c);
    }
    {
        Case c{"profile metacharacter", "darwin", {}, "bad_read"};
        c.s.reads = {make_dir(a, "q\"uote")};
        cases.push_back(c);
    }
    {
        Case c{"read inside a deny", "darwin", {}, "bad_read"};
        c.s.reads = {a};
        c.s.denies = {td.path};
        cases.push_back(c);
    }
    {
        Case c{"write inside a deny", "linux", {}, "bad_write"};
        c.s.writes = {a};
        c.s.denies = {a};
        cases.push_back(c);
    }
    {
        Case c{"relative deny", "darwin", {}, "bad_deny"};
        c.s.denies = {"rel"};
        cases.push_back(c);
    }
    {
        Case c{"relative deny-sockets", "darwin", {}, "bad_deny_sockets"};
        c.s.deny_sockets = {"rel"};
        cases.push_back(c);
    }
    {
        Case c{"deny-sockets of the root", "darwin", {}, "bad_deny_sockets"};
        c.s.deny_sockets = {"/"};
        cases.push_back(c);
    }
    {
        Case c{"deny of the root", "darwin", {}, "bad_deny"};
        c.s.denies = {"/"};
        cases.push_back(c);
    }
    {
        Case c{"deny inside a grant on Linux", "linux", {}, "deny_inside"};
        c.s.writes = {a};
        c.s.denies = {a + "/keep"};
        cases.push_back(c);
    }
    {
        Case c{"deny inside a system root on Linux", "linux", {}, "deny_inside"};
        c.s.denies = {"/usr/keep"};
        cases.push_back(c);
    }

    for (auto& c : cases) {
        if (c.s.argv.empty()) c.s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        auto w = build(c.s, c.os, bad);
        CHECK_MSG(!w.has_value(), c.name + ": expected nullopt");
        CHECK_MSG(vec_contains(reasons(bad), c.reason), c.name + ": expected reason " + c.reason);
    }

    Spec ok;
    ok.reads = {a};
    ok.argv = {script};
    std::vector<Refusal> bad;
    auto w = build(ok, "linux", bad);
    CHECK(bad.empty());
    CHECK(w.has_value());
    if (w) EQ_STR(w->command, script);
}

void test_bad_path() {
    for (const char* p : {"/a\"b", "/a(b)", "/a\\b"}) {
        CHECK_MSG(!bad_path("darwin", p).empty(), p);
    }
    CHECK(bad_path("linux", "/a(b)\\\"").empty());
    CHECK(!bad_path("linux", "/a\nb").empty());
}

void test_exit_codes() {
    const std::vector<std::string> env = {"PATH=/usr/bin:/bin"};
    auto exit_call = [&](const std::vector<std::string>& args) {
        std::string out, err;
        const int code = sandbox_run(
            args, [&](const std::string& s) { out += s; }, [&](const std::string& s) { err += s; }, env);
        return std::tuple<int, std::string, std::string>{code, out, err};
    };

    {
        auto [code, out, errs] = exit_call({"help"});
        EQ(code, 0);
        CHECK(contains(out, "--net-allow"));
        CHECK(errs.empty());
    }
    for (const char* v_c : {"check", "probe"}) { const std::string v(v_c); {
        for (const auto& form : std::vector<std::vector<std::string>>{{v, "-h"}, {v, "--help"}, {"help", v}}) {
            auto [code, out, errs] = exit_call(form);
            EQ(code, 0);
            CHECK(contains(out, "nova-sandbox " + v + ":"));
            CHECK(errs.empty());
        }
    } }
    {
        auto [code, out, _] = exit_call({"--write", "/w", "--help", "--", "ls"});
        (void)_;
        EQ(code, 0);
        CHECK(contains(out, "nova-sandbox check"));
    }

    auto one_line = [&](const std::string& prefix, const std::vector<std::string>& args) {
        auto [code, out, errs] = exit_call(args);
        EQ(code, 2);
        CHECK(out.empty());
        EQ(std::count(errs.begin(), errs.end(), '\n'), 1);
        CHECK(starts_with(errs, prefix + ": "));
        CHECK(ends_with(errs, "; run: " + prefix + " -h\n"));
        return errs;
    };

    CHECK(contains(one_line("nova-sandbox check", {"check", "--no-such-flag"}), "--no-such-flag"));
    CHECK(contains(one_line("nova-sandbox probe", {"probe", "x"}), "x"));
    CHECK(contains(one_line("nova-sandbox help", {"help", "nope"}), "nope"));
    {
        const std::string errs = one_line("nova-sandbox", {"no-such-verb"});
        CHECK(contains(errs, "unknown verb no-such-verb"));
        CHECK(contains(errs, "check probe help (see nova-sandbox help)"));
    }
    {
        auto [code, out, errs] = exit_call({});
        EQ(code, 0);
        CHECK(contains(out, "nova-sandbox check"));
        CHECK(errs.empty());
    }
    struct SwallowedCase {
        std::vector<std::string> args;
        std::string want;
    };
    const std::vector<SwallowedCase> swallowed = {
        {{"--write", "/w", "--read", "--", "true"},
         "nova-sandbox: bad_value: --read wants an absolute path, got \"--\"; run: nova-sandbox -h\n"},
        {{"--write", "--net-deny", "--", "true"},
         "nova-sandbox: bad_value: --write wants an absolute path, got \"--net-deny\"; run: nova-sandbox -h\n"},
        {{"--net-deny", "--net-allow", "--", "true"},
         "nova-sandbox: bad_value: --net-allow wants host:port, got \"--\"; run: nova-sandbox -h\n"},
        {{"--env", "--", "true"},
         "nova-sandbox: bad_value: --env wants a name, got \"--\"; run: nova-sandbox -h\n"},
    };
    for (const auto& c : swallowed) {
        auto [code, out, errs] = exit_call(c.args);
        EQ(code, 2);
        CHECK(out.empty());
        EQ_STR(errs, c.want);
    }

    CHECK(contains(one_line("nova-sandbox", {"--bogus", "--", "ls"}), "bad_flag: unknown flag --bogus"));
    {
        const std::string errs = one_line("nova-sandbox", {"--env", "NO_SUCH", "--read", "rel", "--", "true"});
        CHECK(contains(errs, "bad_env"));
        CHECK(contains(errs, "NO_SUCH"));
        CHECK(contains(errs, "bad_read"));
    }
    {
        const std::string errs = one_line("nova-sandbox", {"--write", "rel", "--", "no-such-command-here"});
        CHECK(contains(errs, "bad_write"));
        CHECK(contains(errs, "not_found"));
    }
    {
        TempDir td;
        const std::string errs = one_line("nova-sandbox", {"--read", td.path + "/missing"});
        CHECK(contains(errs, "--read"));
        CHECK(contains(errs, "no_command"));
    }
    for (const auto& form : std::vector<std::vector<std::string>>{{"help", "-h"}, {"help", "--help"}}) {
        auto [code, out, errs] = exit_call(form);
        EQ(code, 0);
        CHECK(contains(out, "--env <name>"));
        CHECK(errs.empty());
    }

    {
        auto [code, _, errs] = exit_call({"--", "no-such-command-here"});
        (void)_;
        EQ(code, 127);
        CHECK(contains(errs, "SANDBOX REFUSED reason=not_found"));
    }
    {
        auto [code, _, errs] = exit_call({"--", "./no-such-file-here"});
        (void)_;
        (void)errs;
        EQ(code, 127);
    }
    {
        TempDir td;
        const std::string nox = td.path + "/noexec";
        write_file_mode(nox, "x", 0600);
        auto [code, _, errs] = exit_call({"--", nox});
        (void)_;
        (void)errs;
        EQ(code, 126);
    }
}

void test_passed_env() {
    const std::vector<std::string> env = {
        "TOKEN=secret", "PATH=/bin", "TMPDIR=/tmp", "HOME=/h", "PATH=/later", "LANG=C", "TERM=xterm", "ODD",
    };
    const auto got = passed_env(env, {"TMPDIR", "TMPDIR"});
    EQ(got, (std::vector<std::string>{"PATH=/bin", "TMPDIR=/tmp", "HOME=/h", "LANG=C", "TERM=xterm"}));
    CHECK(!vec_contains(got, std::string("TOKEN=secret")));
    CHECK(passed_env({}, {"NO_SUCH"}).empty());

    const auto counts = passed_env(
        {"PATH=/bin", "NOVA_RESERVE_CPUS=4", "GOMAXPROCS=16", "CARGO_BUILD_JOBS=2",
         "RAYON_NUM_THREADS=1", "CMAKE_BUILD_PARALLEL_LEVEL=8"},
        {});
    EQ(counts, (std::vector<std::string>{
                   "PATH=/bin", "NOVA_RESERVE_CPUS=4", "GOMAXPROCS=16", "CARGO_BUILD_JOBS=2",
                   "RAYON_NUM_THREADS=1", "CMAKE_BUILD_PARALLEL_LEVEL=8"}));

    EQ(passed_env({"PATH=/bin", "NOVA_RESERVE_CPUS=0", "GOMAXPROCS=04", "CARGO_BUILD_JOBS=-2",
                   "RAYON_NUM_THREADS=", "CMAKE_BUILD_PARALLEL_LEVEL=4;id"},
                  {}),
       (std::vector<std::string>{"PATH=/bin"}));

    EQ(passed_env({"GOMAXPROCS=notanint"}, {"GOMAXPROCS"}),
       (std::vector<std::string>{"GOMAXPROCS=notanint"}));

    {
        std::string out, errb;
        const int code = sandbox_run(
            {"--env", "NO_SUCH", "--", "true"},
            [&](const std::string& s) { out += s; }, [&](const std::string& s) { errb += s; },
            {"PATH=/usr/bin:/bin"});
        EQ(code, 2);
        CHECK(out.empty());
        CHECK(contains(errb, "bad_env"));
        CHECK(contains(errb, "NO_SUCH"));
        CHECK(contains(errb, "run: nova-sandbox -h"));
    }
    {
        std::string out, errb;
        const int code = sandbox_run(
            {"--env", "NOT-A-NAME", "--", "true"},
            [&](const std::string& s) { out += s; }, [&](const std::string& s) { errb += s; },
            {"PATH=/usr/bin:/bin"});
        EQ(code, 2);
        CHECK(out.empty());
        CHECK(contains(errb, "bad_env"));
        CHECK(contains(errb, "letters, digits and underscores"));
    }
}

void test_report() {
    std::string b;
    const int code = report([&](const std::string& s) { b += s; }, "",
                            {refuse("net_unenforceable", "x"), refuse("no_seccomp", "y")});
    EQ(code, 125);
    EQ_STR(b, "SANDBOX REFUSED reason=net_unenforceable: x\nSANDBOX REFUSED reason=no_seccomp: y\n");
}

void test_wall_cwd_mkdir_and_signal_text() {
    EQ_STR(wall_line(Wall{}), "WALL grants=none net=open");
    {
        Wall w;
        w.net_deny = true;
        EQ_STR(wall_line(w), "WALL grants=none net=denied");
    }
    {
        Wall w;
        w.reads = {"/a", "/b"};
        w.writes = {"/c"};
        w.net_deny = true;
        EQ_STR(wall_line(w), "WALL read=/a,/b write=/c net=denied");
    }
    {
        Wall w;
        w.writes = {"/c"};
        EQ_STR(wall_line(w), "WALL write=/c net=open");
    }

    {
        Wall w;
        w.writes = {"/granted"};
        auto r = outside_cwd("/work", w, "linux");
        CHECK(r.has_value());
        if (r) {
            EQ_STR(r->reason, "cwd");
            EQ_STR(r->text, "/work is outside the wall; cd /granted or add --read /work");
        }
    }
    CHECK(!outside_cwd("/usr/bin", Wall{}, "linux").has_value());
    {
        Wall w;
        w.reads = {"/granted"};
        CHECK(!outside_cwd("/granted/sub", w, "linux").has_value());
    }
    {
        auto r = outside_cwd("/work", Wall{}, "darwin");
        CHECK(r.has_value());
        if (r) CHECK(contains(r->text, "cd a granted directory or add --read /work"));
    }
    EQ_STR(signal_text(9), "nova-sandbox: command killed by signal 9 (exit 137)");

    TempDir td;
    {
        Spec s;
        s.writes = {td.path + "/none"};
        s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        build(s, "linux", bad);
        CHECK(!bad.empty());
        if (!bad.empty()) CHECK(contains(bad[0].text, "mkdir -p " + td.path + "/none"));
    }
    const std::string f = td.path + "/f";
    write_file_mode(f, "", 0600);
    {
        Spec s;
        s.writes = {f};
        s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        build(s, "linux", bad);
        CHECK(!bad.empty());
        if (!bad.empty()) CHECK(!contains(bad[0].text, "mkdir"));
    }
    {
        Spec s;
        s.reads = {td.path + "/none"};
        s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        build(s, "linux", bad);
        CHECK(!bad.empty());
        if (!bad.empty()) CHECK(!contains(bad[0].text, "mkdir"));
    }

    {
        TempDir td2;
        const std::string noop = td2.path + "/noop";
        write_file_mode(noop, "#!/bin/sh\nexit 0\n", 0700);
        std::string out, errb;
        const int code = sandbox_run(
            {"--write", td.path, "--read", td2.path, "--", noop},
            [&](const std::string& s) { out += s; }, [&](const std::string& s) { errb += s; },
            {"PATH=/usr/bin:/bin"});
        EQ(code, 125);
        CHECK(out.empty());
        CHECK(contains(errb, " write="));
        CHECK(contains(errb, "net=open"));
        CHECK(contains(errb, "SANDBOX REFUSED reason=cwd"));
        CHECK(contains(errb, "or add --read"));
        CHECK(!contains(errb, "; run:"));
    }
    {
        std::string help, errs;
        const int code = sandbox_run(
            {"check", "-h"}, [&](const std::string& s) { help += s; }, [&](const std::string& s) { errs += s; }, {});
        EQ(code, 0);
        CHECK(errs.empty());
        CHECK(contains(help, "next: nova-sandbox probe"));
    }
}

void test_deny_beside_a_grant() {
    TempDir td;
    auto [a, b] = make_ab(td);
    {
        Spec s;
        s.writes = {a};
        s.denies = {b};
        s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        build(s, "linux", bad);
        CHECK(bad.empty());
    }
    {
        Spec s;
        s.writes = {a};
        s.denies = {a + "/keep"};
        s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        auto w = build(s, "darwin", bad);
        CHECK(bad.empty());
        CHECK(w.has_value());
        if (w) EQ(w->denies, (std::vector<std::string>{a + "/keep"}));
    }
    EQ(report([](const std::string&) {}, "", {refuse("bad_deny", "x")}), 2);
    EQ(report([](const std::string&) {}, "", {refuse("deny_inside", "x")}), 125);
}

// --- outer_test.go ---

void test_outer_wall() {
    TempDir td;
    auto [work, outside] = make_ab(td);
    const std::string home = td.path;
    const std::string inside = make_dir(work, "build");
    const std::vector<std::string> env = {
        "HOME=" + home,
        "NEXUS_WALL_READ=/usr:" + work,
        "NEXUS_WALL_WRITE=" + work,
    };
    auto build_reasons = [&](const std::string& flag, const std::string& dir) {
        std::vector<std::string> pass;
        std::vector<Refusal> bad;
        parse_and_build({flag, dir, "--", "/bin/sh"}, env, pass, bad, "linux");
        return reasons(bad);
    };
    CHECK(build_reasons("--write", inside).empty());
    CHECK(build_reasons("--read", inside).empty());

    CHECK(::rmdir(inside.c_str()) == 0);
    CHECK(::symlink(outside.c_str(), inside.c_str()) == 0);
    EQ(build_reasons("--write", inside), (std::vector<std::string>{"bad_write"}));
    EQ(build_reasons("--read", inside), (std::vector<std::string>{"bad_read"}));
    EQ(build_reasons("--write", outside), (std::vector<std::string>{"bad_write"}));

    {
        std::vector<std::string> pass;
        std::vector<Refusal> bad;
        parse_and_build({"--write", outside, "--", "/bin/sh"}, {"HOME=" + home}, pass, bad, "linux");
        CHECK(bad.empty());
    }
    for (const std::string& root : std::vector<std::string>{"/", home, fs::path(home).parent_path().string()}) {
        std::vector<std::string> pass;
        std::vector<Refusal> bad;
        parse_and_build({"--write", work, "--", "/bin/sh"},
                        {"HOME=" + work, "NEXUS_WALL_READ=" + root, "NEXUS_WALL_WRITE=" + root},
                        pass, bad, "linux");
        EQ(reasons(bad), (std::vector<std::string>{"bad_write"}));
    }

    const std::vector<std::string> e2 = {"PATH=/usr/bin", "NEXUS_WALL_READ=/r", "NEXUS_WALL_WRITE=/w", "SECRET=x"};
    EQ(outer_env(e2), (std::vector<std::string>{"NEXUS_WALL_READ=/r", "NEXUS_WALL_WRITE=/w"}));
    EQ(passed_env(e2, {}), (std::vector<std::string>{"PATH=/usr/bin"}));
}

// --- rules_test.go ---

Wall test_wall() {
    Wall w;
    w.reads = {"/r/one"};
    w.writes = {"/w/job", "/w/data"};
    return w;
}

const Rule* find_rule(const Ruleset& rs, const std::string& path) {
    for (const auto& r : rs.rules) {
        if (r.path == path) return &r;
    }
    return nullptr;
}

void test_rules() {
    {
        const Ruleset rs = build_ruleset(test_wall(), 6, "");
        EQ(rs.fs, handled_fs(6));

        const Rule* r = find_rule(rs, "/usr");
        CHECK(r != nullptr);
        if (r) {
            EQ(r->mask, kReadMask);
            CHECK(!r->must);
        }

        r = find_rule(rs, "/r/one");
        CHECK(r != nullptr);
        if (r) {
            EQ(r->mask, kReadMask);
            CHECK(r->must);
        }

        r = find_rule(rs, "/w/data");
        CHECK(r != nullptr);
        if (r) {
            EQ(r->mask, rs.fs);
            CHECK(r->must);
        }

        r = find_rule(rs, "/dev/null");
        CHECK(r != nullptr);
        if (r) {
            EQ(r->mask, file_mask(6));
            EQ(r->mask & kFsReadDir, 0ULL);
        }

        r = find_rule(rs, "/dev/urandom");
        CHECK(r != nullptr);
        if (r) EQ(r->mask, kFsReadFile);

        r = find_rule(rs, "/dev/shm");
        CHECK(r != nullptr);
        if (r) {
            EQ(r->mask, rs.fs & ~kFsReadDir);
            EQ(r->mask & kFsReadDir, 0ULL);
            CHECK(!r->must);
        }
    }

    {
        std::vector<std::string> named;
        for (const auto& s : linux_read_files()) named.push_back(s);
        for (const auto& s : linux_write_files()) named.push_back(s);
        for (const auto& s : linux_write_dirs()) named.push_back(s);
        for (const auto& r : build_ruleset(test_wall(), 6, "").rules) {
            CHECK(r.path != "/opt");
            CHECK(!starts_with(r.path, "/opt/"));
            CHECK(r.path != "/dev");
            if (starts_with(r.path, "/dev/")) {
                CHECK(vec_contains(named, r.path));
            }
        }
    }

    for (int abi = 1; abi < 6; ++abi) {
        std::vector<Refusal> bad;
        auto p = plan_linux(test_wall(), LinuxHost{true, abi, true, ""}, bad);
        CHECK(!p.has_value());
        CHECK(vec_contains(reasons(bad), std::string("abi_too_old")));
    }
    for (int abi : {6, 7}) {
        std::vector<Refusal> bad;
        auto p = plan_linux(test_wall(), LinuxHost{true, abi, true, ""}, bad);
        CHECK(bad.empty());
        CHECK(p.has_value());
        if (p) {
            EQ(p->rs.scope, kScopeAbstractUnix | kScopeSignal);
            EQ(p->abi, 6);
        }
    }

    {
        const Ruleset rs = build_ruleset(test_wall(), 6, "");
        for (const char* d : {"/home", "/root", "/tmp", "/var", "/mnt", "/w"}) {
            CHECK(find_rule(rs, d) == nullptr);
        }
        EQ(rs.rules.size(),
           linux_read_roots().size() + linux_read_files().size() + linux_write_files().size() +
               linux_write_dirs().size() + 3);
    }

    {
        const Ruleset rs = build_ruleset(test_wall(), 6, "/mnt/wsl");
        const Rule* r = find_rule(rs, "/mnt/wsl");
        CHECK(r != nullptr);
        if (r) EQ(r->mask, kReadMask);
    }

    {
        EQ(handled_fs(1) & (kFsRefer | kFsTruncate | kFsIoctlDev), 0ULL);
        CHECK((handled_fs(2) & kFsRefer) != 0);
        EQ(handled_fs(2) & kFsTruncate, 0ULL);
        CHECK((handled_fs(3) & kFsTruncate) != 0);
        CHECK((handled_fs(5) & kFsIoctlDev) != 0);

        Wall w = test_wall();
        Ruleset rs = build_ruleset(w, 6, "");
        EQ(rs.net, 0ULL);
        EQ(rs.scope, kScopeAbstractUnix | kScopeSignal);
        w.net_deny = true;
        rs = build_ruleset(w, 6, "");
        EQ(rs.net, kNetBindTCP | kNetConnectTCP);
        rs = build_ruleset(w, 3, "");
        EQ(rs.net, 0ULL);
        EQ(rs.scope, 0ULL);
    }

    {
        Wall w = test_wall();
        w.net_deny = true;
        w.net_ports = {11434};
        EQ(build_ruleset(w, 6, "").connect_ports, (std::vector<std::uint16_t>{11434}));
        CHECK(build_ruleset(w, 3, "").connect_ports.empty());
    }
}

// --- bpf_test.go ---

struct SeccompData {
    std::uint32_t arch = 0, nr = 0, arg0 = 0, arg1 = 0, arg2 = 0, arg3 = 0;
};

std::uint32_t verdict(const std::vector<SockFilter>& p, const SeccompData& d) {
    const std::map<std::uint32_t, std::uint32_t> field = {
        {kOffArch, d.arch}, {kOffNr, d.nr}, {kOffArg0, d.arg0},
        {kOffArg1, d.arg1}, {kOffArg2, d.arg2}, {kOffArg3, d.arg3},
    };
    std::uint32_t a = 0;
    for (std::size_t pc = 0; pc < p.size();) {
        const SockFilter& in = p[pc];
        std::size_t next = pc + 1;
        switch (in.code) {
            case kBpfLdWAbs: {
                const auto it = field.find(in.k);
                CHECK(it != field.end());
                if (it == field.end()) return 0;
                a = it->second;
                break;
            }
            case kBpfAndK:
                a &= in.k;
                break;
            case kBpfJeqK:
            case kBpfJgeK: {
                const bool hit = (in.code == kBpfJgeK) ? (a >= in.k) : (a == in.k);
                next += hit ? in.jt : in.jf;
                break;
            }
            case kBpfJmpJA:
                next += in.k;
                break;
            case kBpfRetK:
                return in.k;
            default:
                fail(__FILE__, __LINE__, "unknown bpf opcode");
                return 0;
        }
        CHECK(next < p.size());
        if (next >= p.size()) return 0;
        pc = next;
    }
    fail(__FILE__, __LINE__, "ran off the end of bpf program");
    return 0;
}

void test_seccomp_filter() {
    constexpr std::uint32_t kSockDgram = 2;
    constexpr std::uint32_t kSockRaw = 3;
    constexpr std::uint32_t kSockSeqpacket = 5;
    constexpr std::uint32_t kSockNonblock = 0x800U;
    constexpr std::uint32_t kSockCloexec = 0x80000U;
    constexpr std::uint32_t kAfPacket = 17;
    constexpr std::uint32_t kAfAlg = 38;
    constexpr std::uint32_t kAfVsock = 40;
    constexpr std::uint32_t kAfSmc = 43;
    constexpr std::uint32_t kIpprotoICMP = 1;
    constexpr std::uint32_t kIpprotoUDP = 17;
    constexpr std::uint32_t kIpprotoSCTP = 132;
    constexpr std::uint32_t kIpprotoMPTCP = 262;
    constexpr std::uint32_t kSysGetpid = 39;

    constexpr std::uint32_t A = kSecRetAllow;
    constexpr std::uint32_t E = kSecRetErrnoEPERM;
    constexpr std::uint32_t K = kSecRetKill;

    const std::vector<FilterOpts> all_opts = {
        FilterOpts{NetRule::Open}, FilterOpts{NetRule::Closed}, FilterOpts{NetRule::TCPOnly},
    };

    for (const auto& arch_name : known_arches()) {
        const ArchNums* arch = find_arch(arch_name);
        CHECK(arch != nullptr);
        std::vector<std::vector<SockFilter>> progs(all_opts.size());
        for (std::size_t i = 0; i < all_opts.size(); ++i) {
            progs[i] = build_filter(*arch, all_opts[i]);
        }
        auto sock = [&](std::uint32_t fam, std::uint32_t typ, std::uint32_t proto) {
            return SeccompData{arch->audit, arch->socket, fam, typ, proto, 0};
        };
        auto pair_d = [&](std::uint32_t fam, std::uint32_t typ) {
            return SeccompData{arch->audit, arch->socketpair, fam, typ, 0, 0};
        };
        struct Case {
            std::string name;
            SeccompData d;
            std::uint32_t want[3];
        };
        const std::vector<Case> cases = {
            {"wrong arch", {arch->audit ^ 1U, kSysGetpid, 0, 0, 0, 0}, {K, K, K}},
            {"x32 nr", {arch->audit, kX32Bit | arch->socket, kAfInet, 0, 0, 0}, {K, K, K}},
            {"getpid", {arch->audit, kSysGetpid, 0, 0, 0, 0}, {A, A, A}},
            {"ptrace", {arch->audit, arch->ptrace, 0, 0, 0, 0}, {E, E, E}},
            {"io_uring_setup", {arch->audit, arch->uring_setup, 0, 0, 0, 0}, {E, E, E}},
            {"io_uring_enter", {arch->audit, arch->uring_enter, 0, 0, 0, 0}, {E, E, E}},
            {"io_uring_register", {arch->audit, arch->uring_register, 0, 0, 0, 0}, {E, E, E}},
            {"socket unix stream", sock(kAfUnix, kSockStream, 0), {E, E, E}},
            {"socket unix dgram", sock(kAfUnix, kSockDgram, 0), {E, E, E}},
            {"socket netlink", sock(kAfNetlink, kSockRaw | kSockCloexec, 0), {A, A, A}},
            {"socket inet tcp", sock(kAfInet, kSockStream, 0), {A, E, A}},
            {"socket inet tcp explicit", sock(kAfInet, kSockStream | kSockNonblock | kSockCloexec, kIpprotoTCP), {A, E, A}},
            {"socket inet6 tcp", sock(kAfInet6, kSockStream | kSockCloexec, 0), {A, E, A}},
            {"socket inet udp", sock(kAfInet, kSockDgram, 0), {A, E, E}},
            {"socket inet6 udp", sock(kAfInet6, kSockDgram | kSockNonblock, kIpprotoUDP), {A, E, E}},
            {"socket inet icmp ping", sock(kAfInet, kSockDgram, kIpprotoICMP), {A, E, E}},
            {"socket inet raw", sock(kAfInet, kSockRaw, kIpprotoUDP), {A, E, E}},
            {"socket inet sctp stream", sock(kAfInet, kSockStream, kIpprotoSCTP), {A, E, E}},
            {"socket inet sctp seqpacket", sock(kAfInet6, kSockSeqpacket, kIpprotoSCTP), {A, E, E}},
            {"socket inet mptcp", sock(kAfInet, kSockStream, kIpprotoMPTCP), {A, E, E}},
            {"socket packet", sock(kAfPacket, kSockRaw, 0x0300), {A, E, E}},
            {"socket smc", sock(kAfSmc, kSockStream, 0), {A, E, E}},
            {"socket vsock", sock(kAfVsock, kSockStream, 0), {A, E, E}},
            {"socket alg", sock(kAfAlg, 5, 0), {A, E, E}},
            {"socket netlink sock_diag", sock(kAfNetlink, kSockRaw, 4), {A, E, E}},
            {"socket netlink uevent", sock(kAfNetlink, kSockDgram, 15), {A, E, E}},
            {"sendto", {arch->audit, arch->sendto, 0, 0, 0, 0x40}, {A, A, A}},
            {"sendto fastopen", {arch->audit, arch->sendto, 0, 0, 0, kMsgFastopen | 0x40}, {A, A, E}},
            {"sendto fastopen in arg2 only", {arch->audit, arch->sendto, 0, 0, kMsgFastopen, 0}, {A, A, A}},
            {"sendmsg", {arch->audit, arch->sendmsg, 0, 0, 0x4000, 0}, {A, A, A}},
            {"sendmsg fastopen", {arch->audit, arch->sendmsg, 0, 0, kMsgFastopen, 0}, {A, A, E}},
            {"sendmmsg fastopen", {arch->audit, arch->sendmmsg, 0, 0, 0, kMsgFastopen}, {A, A, E}},
            {"sendmmsg", {arch->audit, arch->sendmmsg, 0, 0, kMsgFastopen, 0}, {A, A, A}},
            {"listen", {arch->audit, arch->listen, 0, 0, 0, 0}, {A, A, E}},
            {"accept", {arch->audit, arch->accept, 0, 0, 0, 0}, {A, A, E}},
            {"accept4", {arch->audit, arch->accept4, 0, 0, 0, 0}, {A, A, E}},
            {"pair unix stream", pair_d(kAfUnix, kSockStream | kSockCloexec), {A, A, A}},
            {"pair unix seqpacket", pair_d(kAfUnix, kSockSeqpacket | kSockNonblock), {E, E, E}},
            {"pair unix dgram", pair_d(kAfUnix, kSockDgram), {E, E, E}},
            {"pair inet", pair_d(kAfInet, kSockStream), {A, E, E}},
        };
        for (const auto& c : cases) {
            for (std::size_t i = 0; i < all_opts.size(); ++i) {
                const std::uint32_t got = verdict(progs[i], c.d);
                CHECK_MSG(got == c.want[i], arch_name + " " + c.name + " opt " + std::to_string(i));
            }
        }
    }

    std::vector<std::string> open_names, closed_names, tcp_names;
    build_filter(*find_arch("amd64"), FilterOpts{NetRule::Open}, &open_names);
    EQ(open_names,
       (std::vector<std::string>{
           "kill: another architecture's syscall (i386, x32 compat)",
           "kill: an x32 syscall number",
           "eperm: ptrace",
           "eperm: io_uring_setup, io_uring_enter, io_uring_register",
           "eperm: socket(AF_UNIX)",
           "eperm: socketpair(AF_UNIX) unless SOCK_STREAM",
           "allow: everything else",
       }));
    build_filter(*find_arch("amd64"), FilterOpts{NetRule::Closed}, &closed_names);
    CHECK(vec_contains(closed_names, std::string("eperm: socket(AF_UNIX)")));
    CHECK(vec_contains(closed_names,
                       std::string("eperm: socket of every family but AF_UNIX and AF_NETLINK (no TCP, UDP, raw or packet socket)")));
    CHECK(vec_contains(closed_names, std::string("eperm: socketpair of any family but AF_UNIX")));
    CHECK(vec_contains(closed_names, std::string("eperm: socketpair(AF_UNIX) unless SOCK_STREAM")));
    build_filter(*find_arch("arm64"), FilterOpts{NetRule::TCPOnly}, &tcp_names);
    CHECK(vec_contains(tcp_names,
                       std::string("eperm: socket(AF_INET or AF_INET6) unless SOCK_STREAM with protocol 0 or IPPROTO_TCP (no UDP, raw, ICMP, SCTP or MPTCP)")));

    CHECK(filter_opts_of(Wall{}) == (FilterOpts{NetRule::Open}));
    {
        Wall w;
        w.net_deny = true;
        CHECK(filter_opts_of(w) == (FilterOpts{NetRule::Closed}));
        w.net_ports = {8080};
        CHECK(filter_opts_of(w) == (FilterOpts{NetRule::TCPOnly}));
    }

    bool threw = false;
    try {
        assemble({{"", kBpfJmpJA, 0, "nowhere", ""}});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        assemble({{"back", kBpfRetK, 0, "", ""}, {"", kBpfJmpJA, 0, "back", ""}});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

// --- profile_test.go ---

std::vector<std::string> profile_lines(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t nl = s.find('\n', start);
        const std::string line = (nl == std::string::npos) ? s.substr(start) : s.substr(start, nl - start);
        if (!line.empty() && !starts_with(line, ";;")) {
            out.push_back(line);
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

Wall darwin_wall() {
    Wall w;
    w.reads = {"/r/one"};
    w.writes = {"/w/job", "/w/data"};
    w.opt_roots = {"/Applications/Xcode.app/Contents"};
    return w;
}

void test_profile() {
    {
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(darwin_wall(), text, params, err));
        CHECK(err.empty());
        const auto got = profile_lines(text);
        CHECK(vec_contains(got, std::string("(allow file-read* (subpath (param \"READ0\")))")));
        CHECK(vec_contains(got, std::string("(allow file-read* file-write* (subpath (param \"WRITE1\")))")));
        CHECK(vec_contains(got, std::string("(allow network-outbound (subpath (param \"WRITE0\")))")));
        CHECK(vec_contains(got, std::string("(allow file-read* (subpath \"/Applications/Xcode.app/Contents\"))")));
        CHECK(vec_contains(got, std::string("(allow file-read-metadata (literal \"/w\"))")));
        CHECK(vec_contains(got, std::string("(allow file-read-metadata (literal \"/Applications\"))")));
        CHECK(vec_contains(got, std::string("(allow network-outbound (remote ip) (literal \"/private/var/run/mDNSResponder\"))")));
        CHECK(!vec_contains(got, std::string("(allow network*)")));
        EQ(params, (std::vector<std::string>{"READ0=/r/one", "WRITE0=/w/job", "WRITE1=/w/data"}));
        for (const auto& l : got) {
            CHECK(!contains(l, "@@"));
            CHECK(!contains(l, "/w/job"));
        }
        CHECK(!contains(text, "AGXDeviceUserClient"));
    }

    {
        Wall w = darwin_wall();
        w.net_deny = true;
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(w, text, params, err));
        CHECK(!contains(text, "mDNSResponder"));
        CHECK(!contains(text, "(remote ip)"));
        w.net_ports = {11434};
        CHECK(darwin_profile(w, text, params, err));
        CHECK(vec_contains(profile_lines(text), std::string("(allow network-outbound (remote ip \"localhost:11434\"))")));
    }

    {
        Wall w = darwin_wall();
        w.gpu = true;
        w.link_spellings = {"/w/alias"};
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(w, text, params, err));
        CHECK(contains(text, "(iokit-user-client-class \"AGXDeviceUserClient\" \"IOSurfaceRootUserClient\")"));
        CHECK(contains(text, "\"com.apple.MTLCompilerService\""));
        CHECK(vec_contains(profile_lines(text), std::string("(allow file-read* (literal \"/w/alias\"))")));
    }

    {
        Wall w;
        w.reads = {"/r/nb\xc2\xa0sp/a"};
        w.opt_roots = {"/o/x\xe2\x80\xafy"};
        w.link_spellings = {"/l/nb\xc2\xa0link"};
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(w, text, params, err));
        const auto got = profile_lines(text);
        CHECK(vec_contains(got, std::string("(allow file-read-metadata (literal \"/r/nb\xc2\xa0sp\"))")));
        CHECK(vec_contains(got, std::string("(allow file-read* (subpath \"/o/x\xe2\x80\xafy\"))")));
        CHECK(vec_contains(got, std::string("(allow file-read* (literal \"/l/nb\xc2\xa0link\"))")));
        CHECK(!contains(text, "\\u"));
        EQ(params, (std::vector<std::string>{"READ0=/r/nb\xc2\xa0sp/a"}));
    }

    {
        TempDir td;
        const std::string app = td.path + "/Xcode (16.2).app/Contents";
        fs::create_directories(app + "/Developer");
        const std::string link = td.path + "/xcode_select_link";
        CHECK(::symlink((app + "/Developer").c_str(), link.c_str()) == 0);
        Wall w;
        w.opt_roots = developer_dir(link);
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(w, text, params, err));
        CHECK(vec_contains(profile_lines(text), "(allow file-read* (subpath \"" + app + "\"))"));
    }

    {
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(Wall{}, text, params, err));
        const auto got = profile_lines(text);
        for (const auto& r : darwin_roots()) {
            CHECK(vec_contains(got, "(allow file-read* (subpath \"" + r + "\"))"));
        }
        const std::string tmpl = darwin_sb_template();
        CHECK(contains(tmpl, "(deny default (with no-report))"));
        const std::string tmpl_disk = read_file(g_repo_root + "/tools/sandbox/darwin.sb.tmpl");
        CHECK(!tmpl_disk.empty());
        EQ_STR(tmpl, tmpl_disk);
    }

    EQ(ancestors({"/a/b/c", "/a/b/"}), (std::vector<std::string>{"/a", "/a/b"}));
    CHECK(ancestors({"/a"}).empty());

    {
        TempDir td;
        const std::string job = make_ab(td).first;
        auto prof_for = [&](const std::vector<std::string>& env) {
            std::vector<std::string> pass;
            std::vector<Refusal> bad;
            auto w = parse_and_build({"--write", job, "--", "/bin/sh"}, env, pass, bad, "darwin");
            CHECK(bad.empty());
            CHECK(w.has_value());
            std::string text, err;
            std::vector<std::string> params;
            CHECK(darwin_profile(*w, text, params, err));
            return text;
        };
        const std::string walled = prof_for({"HOME=/nowhere", "NEXUS_WALL_READ=" + job, "NEXUS_WALL_WRITE=" + job});
        const auto wlines = profile_lines(walled);
        CHECK(vec_contains(wlines, std::string("(allow file-read* file-write* (subpath (param \"WRITE0\")))")));
        for (const auto& l : wlines) {
            CHECK(!contains(l, "network-outbound (subpath"));
            CHECK(!contains(l, "unix-socket"));
        }
        const std::string open = prof_for({"HOME=/nowhere"});
        CHECK(vec_contains(profile_lines(open), std::string("(allow network-outbound (subpath (param \"WRITE0\")))")));
    }

    {
        TempDir td;
        auto [job, other] = make_ab(td);
        const std::string keep = make_dir(job, "keep");
        const std::string link = other + "/keep-link";
        CHECK(::symlink(keep.c_str(), link.c_str()) == 0);
        Spec s;
        s.writes = {job};
        s.denies = {keep, link};
        s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        auto w = build(s, "darwin", bad);
        CHECK(bad.empty());
        CHECK(w.has_value());
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(*w, text, params, err));
        const auto got = profile_lines(text);
        EQ_STR(got.back(), "(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY1\")))");
        CHECK(vec_contains(got, std::string("(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY0\")))")));
        CHECK(vec_contains(params, "DENY0=" + keep));
        CHECK(vec_contains(params, "DENY1=" + link));
        CHECK(vec_contains(params, "WRITE0=" + job));
        EQ(w->denies.size(), 2U);
    }

    {
        TempDir td;
        Spec s;
        s.writes = {td.path};
        s.deny_sockets = {td.path};
        s.argv = {"/bin/sh"};
        std::vector<Refusal> bad;
        auto w = build(s, "darwin", bad);
        CHECK(bad.empty());
        std::string text, err;
        std::vector<std::string> params;
        CHECK(darwin_profile(*w, text, params, err));
        const auto got = profile_lines(text);
        EQ_STR(got.back(), "(deny network-outbound (subpath (param \"NOSOCK0\")))");
        CHECK(vec_contains(got, std::string("(allow file-read* file-write* (subpath (param \"WRITE0\")))")));
        CHECK(vec_contains(params, "NOSOCK0=" + td.path));
    }

    {
        const std::string mc = read_file(g_repo_root + "/models/MCProcessWall.tla");
        CHECK(!mc.empty());
        const std::size_t at = mc.find("MCSystemRoots == {");
        CHECK(at != std::string::npos);
        const std::size_t end = (at != std::string::npos) ? mc.find('}', at) : std::string::npos;
        CHECK(end != std::string::npos);
        const std::string body = (at != std::string::npos && end != std::string::npos)
                                     ? mc.substr(at + 18, end - (at + 18))
                                     : std::string();
        std::vector<std::string> model_roots;
        std::size_t pos = 0;
        while (true) {
            const std::size_t q1 = body.find('"', pos);
            if (q1 == std::string::npos) break;
            const std::size_t q2 = body.find('"', q1 + 1);
            CHECK(q2 != std::string::npos);
            model_roots.push_back(body.substr(q1 + 1, q2 - q1 - 1));
            pos = q2 + 1;
        }
        auto sorted_model = model_roots;
        auto sorted_code = darwin_roots();
        std::sort(sorted_model.begin(), sorted_model.end());
        std::sort(sorted_code.begin(), sorted_code.end());
        EQ(sorted_code, sorted_model);

        const std::vector<std::string> forbidden = {
            "/", "/System", "/Library", "/Users", "/Volumes", "/private", "/System/Volumes/Data", "/Applications",
        };
        const std::vector<std::string> user_roots = {"/Users", "/Volumes", "/System/Volumes/Data"};
        for (const auto& r : darwin_roots()) {
            CHECK(!vec_contains(forbidden, r));
            CHECK(!under_any(r, user_roots));
        }
    }
}

// --- closefds_test.go & probe_paths_test.go ---

void test_closefds_and_probe_paths() {
    TempDir td;
    std::string err;
    CHECK(!close_inherited_fds(td.path + "/missing", err));
    CHECK(!err.empty());

    const std::string probe_src = read_file(g_repo_root + "/tools/sandbox/probe.cpp");
    CHECK(!probe_src.empty());
    const std::regex path_re("\"(/[^\"\\n]*|~[^\"\\n]*)\"");
    for (std::sregex_iterator it(probe_src.begin(), probe_src.end(), path_re), end; it != end; ++it) {
        const std::string lit = (*it)[1].str();
        CHECK_MSG(lit == "/bin/sh" || lit == "/", "probe.cpp names unexpected path: " + lit);
    }
    for (const char* word : {"UserHomeDir", "\"HOME\"", "Music", "Pictures", "Documents", "Library", "/Volumes", "/Users"}) {
        CHECK_MSG(!contains(probe_src, word), std::string("probe.cpp names ") + word);
    }
    CHECK(contains(probe_src, "nova-sandbox-probe-"));
}

#ifdef __linux__
void test_linux_headers_and_stillat() {
    const ArchNums* a = native_arch();
    if (a != nullptr) {
#if defined(__x86_64__)
        EQ(a->audit, static_cast<std::uint32_t>(AUDIT_ARCH_X86_64));
#elif defined(__aarch64__)
        EQ(a->audit, static_cast<std::uint32_t>(AUDIT_ARCH_AARCH64));
#endif
        EQ(a->socket, static_cast<std::uint32_t>(SYS_socket));
        EQ(a->socketpair, static_cast<std::uint32_t>(SYS_socketpair));
        EQ(a->ptrace, static_cast<std::uint32_t>(SYS_ptrace));
        EQ(a->uring_setup, static_cast<std::uint32_t>(SYS_io_uring_setup));
        EQ(a->uring_enter, static_cast<std::uint32_t>(SYS_io_uring_enter));
        EQ(a->uring_register, static_cast<std::uint32_t>(SYS_io_uring_register));
        EQ(a->sendto, static_cast<std::uint32_t>(SYS_sendto));
        EQ(a->sendmsg, static_cast<std::uint32_t>(SYS_sendmsg));
        EQ(a->sendmmsg, static_cast<std::uint32_t>(SYS_sendmmsg));
        EQ(a->listen, static_cast<std::uint32_t>(SYS_listen));
        EQ(a->accept, static_cast<std::uint32_t>(SYS_accept));
        EQ(a->accept4, static_cast<std::uint32_t>(SYS_accept4));
        EQ(kMsgFastopen, static_cast<std::uint32_t>(MSG_FASTOPEN));
        EQ(kNetlinkRoute, static_cast<std::uint32_t>(NETLINK_ROUTE));
        EQ(kAfUnix, static_cast<std::uint32_t>(AF_UNIX));
        EQ(kAfInet, static_cast<std::uint32_t>(AF_INET));
        EQ(kAfInet6, static_cast<std::uint32_t>(AF_INET6));
        EQ(kAfNetlink, static_cast<std::uint32_t>(AF_NETLINK));
        EQ(kSockStream, static_cast<std::uint32_t>(SOCK_STREAM));
        EQ(kIpprotoTCP, static_cast<std::uint32_t>(IPPROTO_TCP));
        EQ(kSecRetErrnoEPERM & 0xffffU, static_cast<std::uint32_t>(EPERM));
        EQ(sizeof(struct sock_filter), sizeof(SockFilter));
    }

    TempDir td;
    auto [dir, other] = make_ab(td);
    const int fd1 = ::open(dir.c_str(), O_PATH | O_CLOEXEC);
    CHECK(fd1 >= 0);
    std::string err;
    CHECK(still_at(fd1, dir, err));
    ::close(fd1);

    CHECK(::rmdir(dir.c_str()) == 0);
    CHECK(::symlink(other.c_str(), dir.c_str()) == 0);
    const int fd2 = ::open(dir.c_str(), O_PATH | O_CLOEXEC);
    CHECK(fd2 >= 0);
    CHECK(!still_at(fd2, dir, err));
    ::close(fd2);
}
#endif

}  // namespace

void test_differential_regressions() {
    // 1. bad_deny_sockets reports SANDBOX REFUSED and exits 125 (not malformed exit 2).
    for (const char* bad_ds : {"rel", "/"}) {
        std::string out, errb;
        const int code = sandbox_run(
            {"--deny-sockets", bad_ds, "--", "/bin/sh"},
            [&](const std::string& s) { out += s; }, [&](const std::string& s) { errb += s; },
            {"PATH=/usr/bin:/bin"});
        EQ(code, 125);
        CHECK(out.empty());
        CHECK(contains(errb, "SANDBOX REFUSED reason=bad_deny_sockets:"));
        CHECK(!contains(errb, "; run:"));
    }

    // 2. parse_and_build returns partial Wall when build() itself succeeds despite parse_args() errors,
    //    so outside-cwd refusal is reported alongside bad_flag / no_command.
    {
        TempDir td;
        std::vector<std::string> pass;
        std::vector<Refusal> bad;
        auto w = parse_and_build({"--bogus", "--", "/bin/sh"}, {}, pass, bad, "linux");
        CHECK(w.has_value());
        EQ(reasons(bad), (std::vector<std::string>{"bad_flag"}));
    }

    // 3. ENOTDIR/EACCES on command path produces not_executable (exit 126), while ENOENT produces not_found (127).
    {
        TempDir td;
        const std::string reg = td.path + "/regfile";
        write_file_mode(reg, "x", 0755);
        std::string out, errb;
        const int code = sandbox_run(
            {"--read", td.path, "--", reg + "/sub"},
            [&](const std::string& s) { out += s; }, [&](const std::string& s) { errb += s; },
            {"PATH=/usr/bin:/bin"});
        EQ(code, 126);
        CHECK(contains(errb, "SANDBOX REFUSED reason=not_executable:"));
    }

    // 4. IPv4-mapped IPv6 loopback [::ffff:127.0.0.1]:8080 is accepted under --net-deny --net-allow.
    {
        std::vector<std::string> pass;
        std::vector<Refusal> bad;
        auto w = parse_and_build({"--net-deny", "--net-allow", "[::ffff:127.0.0.1]:8080", "--", "/bin/sh"},
                                 {}, pass, bad, "linux");
        CHECK(bad.empty());
        CHECK(w.has_value());
        if (w) {
            EQ(w->net_ports, (std::vector<std::uint16_t>{8080}));
        }
    }
}

int main(int argc, char** argv) {
    if (argc >= 2) {
        g_repo_root = argv[1];
    } else {
        for (const char* cand : {".", "..", "../.."}) {
            struct stat st {};
            if (::stat((std::string(cand) + "/models/MCProcessWall.tla").c_str(), &st) == 0 &&
                ::stat((std::string(cand) + "/tools/sandbox/darwin.sb.tmpl").c_str(), &st) == 0) {
                g_repo_root = cand;
                break;
            }
        }
    }
    test_parse_args();
    test_build();
    test_build_refusals();
    test_bad_path();
    test_exit_codes();
    test_passed_env();
    test_report();
    test_wall_cwd_mkdir_and_signal_text();
    test_deny_beside_a_grant();
    test_outer_wall();
    test_rules();
    test_seccomp_filter();
    test_profile();
    test_closefds_and_probe_paths();
    test_differential_regressions();
#ifdef __linux__
    test_linux_headers_and_stillat();
#endif
    if (g_failed > 0) {
        std::cerr << "FAILED " << g_failed << " checks\n";
        return 1;
    }
    std::cout << "sandbox_test: all unit tests passed\n";
    return 0;
}
