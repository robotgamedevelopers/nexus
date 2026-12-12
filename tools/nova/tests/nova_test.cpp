#include "args.h"
#include "capabilities.h"
#include "json.h"
#include "nova.h"
#include "path_util.h"
#include "record.h"
#include "roots.h"
#include "wall.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace nexus::nova;

int gFailures = 0;

void failAt(int line, const std::string& msg) {
    ++gFailures;
    std::cerr << "FAIL line " << line << ": " << msg << "\n";
}

#define CHECK(cond)                                                 \
    do {                                                            \
        if (!(cond)) {                                              \
            failAt(__LINE__, std::string("check failed: ") + #cond); \
        }                                                           \
    } while (0)

#define CHECK_MSG(cond, msg)             \
    do {                                 \
        if (!(cond)) {                   \
            failAt(__LINE__, (msg));     \
        }                                \
    } while (0)

std::string tempBase() {
    const char* t = std::getenv("TMPDIR");
    if (t != nullptr && t[0] != '\0') {
        std::string out(t);
        while (out.size() > 1 && out.back() == '/') {
            out.pop_back();
        }
        return out;
    }
    return "/tmp";
}

void removeTree(const std::string& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR* d = ::opendir(path.c_str());
        if (d != nullptr) {
            while (struct dirent* ent = ::readdir(d)) {
                if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) {
                    continue;
                }
                removeTree(path + "/" + ent->d_name);
            }
            ::closedir(d);
        }
        ::rmdir(path.c_str());
    } else {
        ::unlink(path.c_str());
    }
}

class TempDir {
public:
    TempDir() {
        std::string tmpl = tempBase() + "/nova_test_XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        CHECK_MSG(made != nullptr, std::string("mkdtemp failed: ") + std::strerror(errno));
        if (made != nullptr) {
            path_ = made;
        }
    }
    ~TempDir() {
        if (!path_.empty()) {
            removeTree(path_);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::string& path() const { return path_; }

private:
    std::string path_;
};

void writeFile(const std::string& path, std::string_view content, mode_t mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    CHECK_MSG(fd >= 0, "open for write failed: " + path);
    if (fd < 0) {
        return;
    }
    std::size_t off = 0;
    while (off < content.size()) {
        const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        CHECK_MSG(n >= 0, "write failed: " + path);
        if (n < 0) {
            break;
        }
        off += static_cast<std::size_t>(n);
    }
    ::close(fd);
    ::chmod(path.c_str(), mode);
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool fileExists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0;
}

std::string findRepoRoot(int argc, char** argv) {
    std::vector<std::string> candidates;
    if (argc > 1 && argv[1] != nullptr) {
        candidates.emplace_back(argv[1]);
        candidates.push_back(joinPath(argv[1], "../.."));
    }
    candidates.emplace_back(".");
    candidates.emplace_back("..");
    candidates.emplace_back("../..");
    for (const auto& c : candidates) {
        if (fileExists(joinPath(c, "tests/wall/root-commands.txt"))) {
            return cleanPath(c);
        }
    }
    return {};
}

struct Ran {
    std::string path;
    std::string dir;
    std::vector<std::string> args;
    std::vector<std::string> env;
};

RunnerFn fakeRunner(std::string output, int code, Ran& got) {
    return [output = std::move(output), code, &got](const std::string& path, const std::string& dir,
                                                    const std::vector<std::string>& args,
                                                    const std::vector<std::string>& env, const OutputSink& out,
                                                    std::string& errOut) -> int {
        errOut.clear();
        got = Ran{path, dir, args, env};
        if (out && !output.empty()) {
            out(output);
        }
        return code;
    };
}

RunnerFn neverRunner(const char* why) {
    return [why](const std::string&, const std::string&, const std::vector<std::string>&,
                 const std::vector<std::string>&, const OutputSink&, std::string&) -> int {
        failAt(__LINE__, std::string("unexpected runner invocation: ") + why);
        return 0;
    };
}

std::string makeBin(TempDir& td, const std::vector<std::string>& names) {
    for (const auto& n : names) {
        writeFile(joinPath(td.path(), n), "#!/bin/sh\n", 0755);
    }
    return td.path();
}

std::pair<int, std::string> callHelper(std::string_view tool, const std::vector<std::string>& context,
                                       std::string_view raw, const std::string& self,
                                       const std::vector<std::string>& env, const RunnerFn& run) {
    std::string out;
    const int code = mcpCall(tool, context, raw, self, env, run, [&](std::string_view s) { out.append(s); });
    return {code, out};
}

std::string makeGrants(TempDir& td, std::string_view rows) {
    writeFile(joinPath(td.path(), "tool-grants"), rows, 0600);
    return joinPath(td.path(), "fleet-config");
}

bool containsStr(const std::vector<std::string>& v, std::string_view needle) {
    for (const auto& s : v) {
        if (s == needle) {
            return true;
        }
    }
    return false;
}

int countChar(std::string_view s, char c) {
    int n = 0;
    for (char ch : s) {
        if (ch == c) {
            ++n;
        }
    }
    return n;
}

std::string makeGoCacheDir(TempDir& td) {
    const std::string dir = joinPath(td.path(), "go-build");
    CHECK(::mkdir(dir.c_str(), 0755) == 0);
    const std::string readme = "This directory holds cached build artifacts from the Go build system.\n"
                               "Run \"go clean -cache\" if the directory is getting too large.\n";
    writeFile(joinPath(dir, "README"), readme, 0644);
    return dir;
}

std::optional<std::string> noDisk(const std::string&) { return std::nullopt; }

// ---- Unit tests ----

void testFleetArgumentMapping() {
    TempDir binDir;
    makeBin(binDir, {"nova-fleet"});
    const std::vector<std::string> env = {"PATH=" + binDir.path(), "HOME=/nonexistent"};
    struct Case {
        const char* raw;
        std::vector<std::string> args;
    };
    const Case cases[] = {
        {R"({"action":"plays"})", {"plays"}},
        {R"({"action":"show","args":["tailscale-acl"]})", {"show", "tailscale-acl"}},
        {R"({"action":"check","args":["--runners","https://github.com/o"]})", {"check", "--runners", "https://github.com/o"}},
        {R"({"action":"rented","args":["--json"]})", {"rented", "--json"}},
        {R"({"action":"help","args":["up"]})", {"help", "up"}},
    };
    for (const auto& c : cases) {
        Ran got;
        auto [code, out] = callHelper("fleet", {}, c.raw, "", env, fakeRunner("PLAY RECAP\n", 0, got));
        CHECK_MSG(code == 0 && out == "PLAY RECAP\n" && got.path == joinPath(binDir.path(), "nova-fleet") &&
                      got.args == c.args,
                  std::string("fleet mapping failed for ") + c.raw);
    }
}

void testFleetChangesNeedAdminOrCapability() {
    TempDir binDir;
    makeBin(binDir, {"nova-fleet"});
    const std::vector<std::string> env = {"PATH=" + binDir.path()};
    TempDir grantTd;
    const std::string store = makeGrants(grantTd, "other fleet.run\nbot secrets.exec.x\n");
    const std::vector<std::string> fleetChanges = {
        R"({"action":"health"})",
        R"({"action":"health","args":["--check"]})",
        R"({"action":"join","args":["newbox"]})",
        R"({"action":"up","args":["--check","--tools","v1","box=10.0.0.1"]})",
        R"({"action":"commit-guard","args":["HEAD"]})",
        R"({"action":"plays","args":["--inventory","/tmp/inv"]})",
        R"({"action":"show","args":["--","-e","x=1"]})",
        R"({"action":"show","args":["a","b"]})",
        R"({"action":"check","args":["--runners","http://127.0.0.1/"]})",
        R"({"action":"check","args":["--","-i","/tmp/x"]})",
        R"({"action":"rented","args":["--inventory","/tmp/x"]})",
        R"({"action":"help","args":["-e"]})",
    };
    const std::vector<std::vector<std::string>> ctxs = {{}, {store, "bot"}};
    for (const auto& ctx : ctxs) {
        for (const auto& raw : fleetChanges) {
            auto [code, out] = callHelper("fleet", ctx, raw, "", env, neverRunner("refused fleet call"));
            CHECK_MSG(code == 2 && out.find("fleet.run capability") != std::string::npos && countChar(out, '\n') == 1,
                      "expected refusal for " + raw + ", got: " + out);
            const std::string line = ctx.empty() ? R"("<your AI name> fleet.run")" : R"("bot fleet.run")";
            for (const char* want : {line.c_str(), "tool-grants", "the AI marked admin", "nexus_bus_send"}) {
                CHECK_MSG(out.find(want) != std::string::npos,
                          std::string("refusal lacks ") + want + ": " + out);
            }
        }
    }
}

void testAdminAndGrantedAIRunEveryPlay() {
    TempDir fleetBin;
    makeBin(fleetBin, {"nova-fleet"});
    const std::vector<std::string> env = {"PATH=" + fleetBin.path()};
    TempDir grantTd;
    const std::string store = makeGrants(grantTd, "# the operator's grants\nbot fleet.run\n");
    TempDir selfBin;
    makeBin(selfBin, {"nexus-secrets"});
    const std::string self = joinPath(selfBin.path(), "nexus-nova");

    const std::vector<std::vector<std::string>> ctxs = {{"--admin"}, {"--admin", store, "rowan"}, {store, "bot"}};
    struct Case {
        const char* raw;
        std::vector<std::string> args;
    };
    const Case cases[] = {
        {R"({"action":"health","args":["--check","--diff","--","-l","hetzner2","-e","name=value"]})",
         {"health", "--check", "--diff", "--", "-l", "hetzner2", "-e", "name=value"}},
        {R"({"action":"join","args":["newbox"]})", {"join", "newbox"}},
        {R"({"action":"up","args":["--check","--tools","v1","box=10.0.0.1"]})",
         {"up", "--check", "--tools", "v1", "box=10.0.0.1"}},
        {R"({"action":"plays"})", {"plays"}},
    };
    for (const auto& ctx : ctxs) {
        for (const auto& c : cases) {
            Ran got;
            auto [code, out] = callHelper("fleet", ctx, c.raw, self, env, fakeRunner("PLAY RECAP\n", 0, got));
            std::vector<std::string> args = got.args;
            if (ctx.size() > 1 && c.args[0] != "plays" && args.size() >= c.args.size()) {
                args.erase(args.begin(), args.end() - static_cast<std::ptrdiff_t>(c.args.size()));
            }
            CHECK_MSG(code == 0 && out == "PLAY RECAP\n" && args == c.args,
                      std::string("admin/granted play failed for ") + c.raw);
        }
    }
}

void testRecordVerbsReachRegistry() {
    TempDir fleetBin;
    makeBin(fleetBin, {"nova-fleet"});
    const std::vector<std::string> env = {"PATH=" + fleetBin.path(), "HOME=/nonexistent"};
    TempDir grantTd;
    const std::string store = makeGrants(grantTd, "");
    TempDir selfBin;
    makeBin(selfBin, {"nexus-secrets", "nexus-sops"});
    const std::string self = joinPath(selfBin.path(), "nexus-nova");

    for (const std::vector<std::string>& ctx :
         std::vector<std::vector<std::string>>{{store, "aurora"}, {"--admin", store, "rowan"}}) {
        Ran got;
        auto [code, out] = callHelper(
            "fleet", ctx, R"({"action":"rented","args":["--json"]})", self, env,
            fakeRunner("SECRETS EXEC STARTING seat=studio keys=1 command=sh\nRENTED TOTAL machines=0\n", 0, got));
        CHECK_MSG(code == 0 && out == "RENTED TOTAL machines=0\n", "unexpected output: " + out);
        const std::vector<std::string> want = {
            "exec",
            "--only",
            "NOVA_PG_CONFIG_PASSWORD",
            "--sops",
            joinPath(selfBin.path(), "nexus-sops"),
            "--",
            "/bin/sh",
            "-c",
            R"(NOVA_PG_PASSWORD="$NOVA_PG_CONFIG_PASSWORD"; unset NOVA_PG_CONFIG_PASSWORD; export NOVA_PG_PASSWORD; exec "$@")",
            "sh",
            joinPath(fleetBin.path(), "nova-fleet"),
            "rented",
            "--json",
        };
        CHECK(got.path == joinPath(selfBin.path(), "nexus-secrets"));
        CHECK(got.args == want);
        const std::string& ai = ctx.back();
        CHECK(containsStr(got.env, "NOVA_PG_DSN=postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable"));
        CHECK(containsStr(got.env, "NOVA_ACTOR=" + ai));
    }

    const std::string server = dirName(store);
    writeFile(joinPath(server, "nova-registry.json"),
              R"({"dsn":"postgres://r@10.0.0.2/nova","passwordSecret":"PG_PW"})", 0600);
    Ran got;
    auto [code, out] = callHelper("fleet", {store, "aurora"}, R"({"action":"rented"})", self, env, fakeRunner("", 0, got));
    CHECK(code == 0);
    CHECK(containsStr(got.env, "NOVA_PG_DSN=postgres://r@10.0.0.2/nova"));
    CHECK(got.args.size() > 2 && got.args[2] == "PG_PW");

    for (const char* raw : {R"({"action":"plays"})", R"({"action":"show"})", R"({"action":"help"})",
                            R"({"action":"check"})"}) {
        Ran got2;
        auto [c2, o2] = callHelper("fleet", {store, "aurora"}, raw, self, env, fakeRunner("", 0, got2));
        CHECK(c2 == 0 && got2.path == joinPath(fleetBin.path(), "nova-fleet"));
    }

    TempDir noSecretsDir;
    auto [c3, o3] = callHelper("fleet", {store, "aurora"}, R"({"action":"rented"})",
                               joinPath(noSecretsDir.path(), "nexus-nova"), env, neverRunner("no nexus-secrets"));
    CHECK(c3 == 2 && o3.find("nexus-secrets") != std::string::npos);
}

void testFleetGrantIsOperatorsFileOnly() {
    TempDir fleetBin;
    makeBin(fleetBin, {"nova-fleet"});
    const std::vector<std::string> env = {"PATH=" + fleetBin.path()};
    TempDir looseTd;
    const std::string loose = makeGrants(looseTd, "bot fleet.run\n");
    ::chmod(joinPath(dirName(loose), "tool-grants").c_str(), 0644);
    TempDir tightTd;
    const std::string tight = makeGrants(tightTd, "bot fleet.run\n");

    const std::vector<std::vector<std::string>> badCtxs = {
        {loose, "bot"},
        {tight, "x"},
        {"/srv/nexus/vault", "bot"},
        {"relative/fleet-config", "bot"},
        {"--admin", "/srv/fleet-config"},
        {"/srv/fleet-config", "bot", "--admin"},
    };
    for (const auto& ctx : badCtxs) {
        auto [code, out] = callHelper("fleet", ctx, R"({"action":"health"})", "", env, neverRunner("bad grant ctx"));
        CHECK(code == 2 && countChar(out, '\n') == 1);
    }
}

void testFleetErrorsPassThrough() {
    TempDir fleetBin;
    makeBin(fleetBin, {"nova-fleet"});
    const std::vector<std::string> env = {"PATH=" + fleetBin.path()};
    Ran got;
    auto [c1, o1] = callHelper("fleet", {"--admin"}, R"({"action":"health"})", "", env,
                               fakeRunner("FAILED ansible-playbook exit 2\n", 1, got));
    CHECK(c1 == 1 && o1 == "FAILED ansible-playbook exit 2\n");
    auto [c2, o2] = callHelper("fleet", {"--admin"}, R"({"action":"nonesuch"})", "", env,
                               fakeRunner("nova-fleet: unknown play nonesuch\n", 2, got));
    CHECK(c2 == 2 && o2 == "nova-fleet: unknown play nonesuch\n");
}

void testSandboxArgumentMapping() {
    const std::vector<std::string> wall = {"/srv/nexus/bin/nexus-sandbox"};
    struct Case {
        const char* raw;
        std::vector<std::string> args;
    };
    const Case cases[] = {
        {R"({"action":"check"})", {"check"}},
        {R"({"action":"probe"})", {"probe"}},
        {R"({"action":"help","topic":"check"})", {"help", "check"}},
        {R"({"action":"run","argv":["/bin/echo","hi"]})", {"--", "/bin/echo", "hi"}},
        {R"({"action":"run","read":["/r1","/r2"],"write":["/w"],"netDeny":true,"netAllow":["localhost:5432"],"gpu":true,"env":["TMPDIR"],"argv":["/usr/bin/make","-j4"]})",
         {"--read", "/r1", "--read", "/r2", "--write", "/w", "--net-deny", "--net-allow", "localhost:5432", "--gpu",
          "--env", "TMPDIR", "--", "/usr/bin/make", "-j4"}},
    };
    const std::vector<std::string> env = {"NEXUS_WALL_READ=/r1:/r2:/w", "NEXUS_WALL_WRITE=/w"};
    for (const auto& c : cases) {
        Ran got;
        auto [code, out] = callHelper("sandbox", wall, c.raw, "", env, fakeRunner("WALL grants=none net=open\n", 0, got));
        CHECK_MSG(code == 0 && out == "WALL grants=none net=open\n" && got.path == wall[0] && got.args == c.args,
                  std::string("sandbox mapping failed for ") + c.raw);
    }
    for (int code : {125, 126, 127, 137, 3}) {
        Ran got;
        auto [gotCode, out] =
            callHelper("sandbox", wall, R"({"action":"run","argv":["/bin/x"]})", "", {},
                       fakeRunner("SANDBOX REFUSED landlock\n", code, got));
        CHECK(gotCode == code && out == "SANDBOX REFUSED landlock\n");
    }
}

void testSandboxGrantsStayInsideWall() {
    const std::vector<std::string> wall = {"/srv/nexus/bin/nexus-sandbox"};
    TempDir baseTd;
    const std::string work = joinPath(baseTd.path(), "work");
    const std::string wallTmp = joinPath(baseTd.path(), "walltmp");
    const std::string outside = joinPath(baseTd.path(), "outside");
    CHECK(::mkdir(work.c_str(), 0755) == 0);
    CHECK(::mkdir(wallTmp.c_str(), 0755) == 0);
    CHECK(::mkdir(outside.c_str(), 0755) == 0);
    CHECK(::mkdir(joinPath(work, "sub").c_str(), 0755) == 0);
    CHECK(::symlink(outside.c_str(), joinPath(work, "link").c_str()) == 0);

    const std::vector<std::string> env = {
        "NEXUS_WALL_READ=/usr:/opt/homebrew:" + work + ":" + wallTmp,
        "NEXUS_WALL_WRITE=" + work + ":" + wallTmp,
    };
    auto refused = [&](const std::string& raw, const std::vector<std::string>& e) {
        Ran got;
        auto [code, out] = callHelper("sandbox", wall, raw, "", e, fakeRunner("", 0, got));
        CHECK_MSG(code == 2 && got.path.empty() && startsWith(out, "nexus-nova: sandbox: ") && countChar(out, '\n') == 1,
                  "expected refused before running: " + raw + " -> " + out);
    };
    const std::vector<std::string> badInputs = {
        R"({"action":"run","read":["/Users/glenn","/opt"],"write":["/private/tmp"],"netDeny":true,"argv":["/bin/bash","-lc","find /Users/glenn -maxdepth 4"]})",
        R"({"action":"run","read":["/Users/glenn/Music"],"argv":["/bin/ls"]})",
        R"({"action":"run","read":["/Volumes/nova"],"argv":["/bin/ls"]})",
        R"({"action":"run","read":["/"],"argv":["/bin/ls"]})",
        R"({"action":"run","read":[")" + work + R"(/../.."],"argv":["/bin/ls"]})",
        R"({"action":"run","read":[")" + work + R"(/link"],"argv":["/bin/ls"]})",
        R"({"action":"run","write":["/usr/local"],"argv":["/bin/ls"]})",
        R"({"action":"run","read":["relative"],"argv":["/bin/ls"]})",
    };
    for (const auto& raw : badInputs) {
        refused(raw, env);
    }
    refused(R"({"action":"run","read":[")" + work + R"("],"argv":["/bin/ls"]})", {});
    refused(R"({"action":"run","read":[")" + work + R"("],"argv":["/bin/ls"]})", {"NEXUS_WALL_READ=" + work});

    const std::vector<std::string> okInputs = {
        R"({"action":"run","argv":["/bin/ls"]})",
        R"({"action":"run","read":["/usr/share",")" + work + R"(/sub"],"write":[")" + work + R"(",")" + wallTmp + R"("],"argv":["/bin/ls"]})",
    };
    for (const auto& raw : okInputs) {
        Ran got;
        auto [code, out] = callHelper("sandbox", wall, raw, "", env, fakeRunner("", 0, got));
        CHECK_MSG(code == 0 && got.path == wall[0], "expected allowed: " + raw + " -> " + out);
    }
}

void testWallRootLinkedToRootOrHomeHoldsNothing() {
    const std::vector<std::string> wall = {"/srv/nexus/bin/nexus-sandbox"};
    TempDir workTd;
    TempDir homeTd;
    const std::string& work = workTd.path();
    const std::string& home = homeTd.path();
    CHECK(::mkdir(joinPath(home, ".ssh").c_str(), 0700) == 0);
    CHECK(::mkdir(joinPath(work, "real").c_str(), 0700) == 0);
    const std::string toRoot = joinPath(work, "ai-root");
    const std::string toHome = joinPath(work, "ai-home");
    CHECK(::symlink("/", toRoot.c_str()) == 0);
    CHECK(::symlink(home.c_str(), toHome.c_str()) == 0);

    const std::string roots = toRoot + ":" + toHome + ":" + joinPath(work, "real");
    const std::vector<std::string> env = {"HOME=" + home, "NEXUS_WALL_READ=" + roots, "NEXUS_WALL_WRITE=" + roots};
    const std::vector<std::string> badInputs = {
        R"({"action":"run","read":["/usr/bin"],"argv":["/bin/ls"]})",
        R"({"action":"run","write":[")" + home + R"(/.ssh"],"argv":["/bin/ls"]})",
        R"({"action":"run","read":[")" + home + R"("],"argv":["/bin/ls"]})",
        R"({"action":"run","read":[")" + toRoot + R"(/usr"],"argv":["/bin/ls"]})",
        R"({"action":"run","write":[")" + toHome + R"(/.ssh"],"argv":["/bin/ls"]})",
    };
    for (const auto& raw : badInputs) {
        Ran got;
        auto [code, out] = callHelper("sandbox", wall, raw, "", env, fakeRunner("", 0, got));
        CHECK_MSG(code == 2 && got.path.empty() && out.find("outside the process wall") != std::string::npos,
                  "expected outside wall refusal: " + raw + " -> " + out);
    }
    Ran got;
    auto [code, out] =
        callHelper("sandbox", wall, R"({"action":"run","write":[")" + work + R"(/real"],"argv":["/bin/ls"]})", "", env,
                   fakeRunner("", 0, got));
    CHECK(code == 0 && got.path == wall[0]);
}

void testSandboxGetsCheckedGrantsAndWall() {
    const std::vector<std::string> wall = {"/srv/nexus/bin/nexus-sandbox"};
    TempDir rootTd;
    auto resolvedRoot = diskRealpath(rootTd.path());
    CHECK(resolvedRoot.has_value());
    const std::string work = joinPath(*resolvedRoot, "work");
    CHECK(::mkdir(work.c_str(), 0755) == 0);
    CHECK(::mkdir(joinPath(work, "real").c_str(), 0755) == 0);
    CHECK(::symlink(joinPath(work, "real").c_str(), joinPath(work, "link").c_str()) == 0);

    const std::string readEnv = "NEXUS_WALL_READ=/usr:" + work;
    const std::string writeEnv = "NEXUS_WALL_WRITE=" + work;
    Ran got;
    auto [code, out] = callHelper(
        "sandbox", wall,
        R"({"action":"run","read":[")" + work + R"(/link"],"write":[")" + work + R"(/./real/"],"argv":["/bin/ls","--read","x"]})",
        "", {"HOME=/h", "PATH=/usr/bin", readEnv, writeEnv}, fakeRunner("", 0, got));
    const std::vector<std::string> wantArgs = {"--read", work + "/real", "--write", work + "/real", "--", "/bin/ls",
                                               "--read", "x"};
    const std::vector<std::string> wantEnv = {"HOME=/h", "PATH=/usr/bin", readEnv, writeEnv};
    CHECK(code == 0 && got.args == wantArgs);
    CHECK(got.env == wantEnv);
}

void testSandboxIsNeverGrantedKeepOut() {
    const std::vector<std::string> wall = {"/srv/nexus/bin/nexus-sandbox"};
    TempDir rootTd;
    auto resolvedRoot = diskRealpath(rootTd.path());
    CHECK(resolvedRoot.has_value());
    const std::string work = joinPath(*resolvedRoot, "work");
    const std::string keep = joinPath(work, "keep");
    CHECK(::mkdir(work.c_str(), 0755) == 0);
    CHECK(::mkdir(keep.c_str(), 0755) == 0);
    CHECK(::mkdir(joinPath(keep, "in").c_str(), 0755) == 0);
    CHECK(::symlink(keep.c_str(), joinPath(work, "alias").c_str()) == 0);

    const std::vector<std::string> env = {
        "HOME=/h", "PATH=/usr/bin", "NEXUS_WALL_READ=/usr:" + work, "NEXUS_WALL_WRITE=" + work, "NEXUS_WALL_DENY=" + keep,
    };
    for (const std::string& grant : {keep, keep + "/in", work + "/alias", work + "/alias/in"}) {
        auto [code, out] = callHelper("sandbox", wall,
                                      R"({"action":"run","read":[")" + grant + R"("],"argv":["/bin/ls"]})", "", env,
                                      neverRunner("kept out grant"));
        CHECK_MSG(code == 2 && out.find("kept out") != std::string::npos, "grant " + grant + ": " + out);
    }
    Ran got;
    auto [code, out] = callHelper("sandbox", wall, R"({"action":"run","write":[")" + work + R"("],"argv":["/bin/ls"]})",
                                  "", env, fakeRunner("", 0, got));
    const std::vector<std::string> wantArgs = {"--deny", keep, "--write", work, "--", "/bin/ls"};
    CHECK(code == 0 && got.args == wantArgs && got.dir == work);
}

void testGoCacheCleanMapping() {
    TempDir binTd;
    makeBin(binTd, {"nova-go-cache-clean"});
    const std::vector<std::string> env = {"PATH=" + binTd.path(), "SECRET_TOKEN=x"};
    TempDir cacheTd;
    const std::string cache = makeGoCacheDir(cacheTd);

    Ran got;
    auto [c1, o1] = callHelper(
        "go-cache-clean", {},
        R"({"action":"dry-run","cache":")" + cache + R"(","ageMinutes":60,"pressedMinutes":10,"warnPercent":90})", "",
        env, fakeRunner("WOULD-DONE\n", 0, got));
    const std::vector<std::string> wantEnv = {
        "PATH=" + dirName(got.path), "DISK_CLEAN_CACHE=" + cache, "DISK_CLEAN_DRY=1", "DISK_CLEAN_AGE_MIN=60",
        "DISK_CLEAN_PRESSED_MIN=10", "DISK_WARN_PCT=90", "TZ=UTC",
    };
    CHECK(c1 == 0 && got.args.empty() && got.env == wantEnv && o1 == "WOULD-DONE\n");

    auto [c2, o2] = callHelper("go-cache-clean", {}, R"({"action":"clean","cache":")" + cache + R"(/"} )", "", env,
                               fakeRunner("CLEAN-DONE\n", 0, got));
    CHECK(c2 == 0 && !containsStr(got.env, "DISK_CLEAN_DRY=1") && containsStr(got.env, "DISK_CLEAN_CACHE=" + cache) &&
          o2 == "CLEAN-DONE\n");
}

void testGoCacheCleanTakesOnlyGoBuildCache() {
    TempDir binTd;
    makeBin(binTd, {"nova-go-cache-clean"});
    const std::vector<std::string> env = {"PATH=" + binTd.path()};
    TempDir plainTd;
    TempDir otherTd;
    writeFile(joinPath(otherTd.path(), "README"), "Notes for this project.\n", 0644);

    const std::vector<std::string> badCaches = {
        plainTd.path(), otherTd.path(), joinPath(plainTd.path(), "missing"), "go-build", "", "/",
    };
    for (const auto& cache : badCaches) {
        for (const char* action : {"clean", "dry-run"}) {
            const std::string raw =
                std::string(R"({"action":")") + action + R"(","cache":)" + encodeJsonString(cache) + "}";
            auto [code, out] = callHelper("go-cache-clean", {}, raw, "", env, neverRunner("bad cache"));
            CHECK_MSG(code == 2 && startsWith(out, "nexus-nova: go-cache-clean: cache: "), raw + " -> " + out);
        }
    }
}

void testEnvironmentIsCommandsOwnOnly() {
    const std::vector<std::string> got = commandEnv(
        {"HOME=/h", "PATH=/p", "NOVA_SECRETS_STORE=/s", "ANTHROPIC_API_KEY=k", "SSH_AUTH_SOCK=/a",
         "AWS_SECRET_ACCESS_KEY=z"},
        {"X=1"});
    const std::vector<std::string> want = {"HOME=/h", "PATH=/p", "NOVA_SECRETS_STORE=/s", "SSH_AUTH_SOCK=/a", "X=1"};
    CHECK(got == want);
}

void testCommandsPathHasNoStandIns() {
    const std::vector<std::string> got =
        commandEnv({"PATH=/stand-ins:/usr/bin:/stand-ins-not", "NEXUS_NOVA_STAND_INS=/stand-ins"}, {});
    const std::vector<std::string> want = {"PATH=/usr/bin:/stand-ins-not"};
    CHECK(got == want);
}

void testResolveSkipsStandInsAndPrefersPinned() {
    TempDir standTd, realTd, pinnedTd;
    const std::string standIns = makeBin(standTd, {"nova-fleet"});
    const std::string real = makeBin(realTd, {"nova-fleet"});
    const std::string pinned = makeBin(pinnedTd, {"nova-fleet"});
    const std::vector<std::string> env = {"PATH=" + standIns + ":" + real, "NEXUS_NOVA_STAND_INS=" + standIns,
                                          "HOME=/nonexistent"};
    std::string p, err;
    CHECK(resolveProgram("nova-fleet", "", env, p, err) && p == joinPath(real, "nova-fleet"));
    CHECK(resolveProgram("nova-fleet", joinPath(pinned, "nexus-nova"), env, p, err) &&
          p == joinPath(pinned, "nova-fleet"));

    TempDir homeTd;
    const std::string localBin = joinPath(homeTd.path(), ".local/bin");
    CHECK(::mkdir(joinPath(homeTd.path(), ".local").c_str(), 0755) == 0);
    CHECK(::mkdir(localBin.c_str(), 0755) == 0);
    writeFile(joinPath(localBin, "nova-fleet"), "", 0755);
    CHECK(resolveProgram("nova-fleet", "", {"HOME=" + homeTd.path(), "PATH=" + real}, p, err) &&
          p == joinPath(localBin, "nova-fleet"));
    CHECK(!resolveProgram("nova-fleet", "", {"PATH=" + standIns, "NEXUS_NOVA_STAND_INS=" + standIns}, p, err));
}

void testRefusalsAreOneLineAndExitTwo() {
    TempDir binTd;
    makeBin(binTd, {"nova-fleet", "nova-go-cache-clean"});
    const std::vector<std::string> env = {"PATH=" + binTd.path()};
    struct Case {
        const char* tool;
        const char* raw;
        std::vector<std::string> ctx;
    };
    const Case cases[] = {
        {"fleet", R"({"action":"../../bin/sh"})", {}},
        {"fleet", R"({"action":"--inventory"})", {}},
        {"fleet", R"({"action":"plays","extra":1})", {}},
        {"fleet", R"(not json)", {}},
        {"fleet", R"({"action":"plays"})", {"/x"}},
        {"sandbox", R"({"action":"run"})", {"/w"}},
        {"sandbox", R"({"action":"check","argv":["/bin/sh"]})", {"/w"}},
        {"sandbox", R"({"action":"probe","read":["/"]})", {"/w"}},
        {"sandbox", R"({"action":"run","argv":["/bin/sh"]})", {}},
        {"sandbox", R"({"action":"delete"})", {"/w"}},
        {"go-cache-clean", R"({"action":"clean"})", {}},
        {"go-cache-clean", R"({"action":"wipe","cache":"/c/go-build"})", {}},
        {"go-cache-clean", R"({"action":"clean","cache":"/c/go-build","ageMinutes":-1})", {}},
        {"nope", R"({})", {}},
    };
    for (const auto& c : cases) {
        auto [code, out] = callHelper(c.tool, c.ctx, c.raw, "", env, neverRunner("refused call"));
        CHECK_MSG(code == 2 && startsWith(out, std::string("nexus-nova: ") + c.tool + ": ") &&
                      countChar(out, '\n') == 1,
                  std::string(c.tool) + " " + c.raw + " -> " + out);
    }
    auto [code, out] = callHelper("fleet", {}, R"({"action":"plays"})", "", {"PATH=/nonexistent", "HOME=/nonexistent"},
                                  neverRunner("missing nova-fleet"));
    CHECK(code == 2 && out.find("no nova-fleet on this host") != std::string::npos);
}

void testSandboxRunsInFirstGrantedDir() {
    const std::vector<std::string> wall = {"/srv/nexus/bin/nexus-sandbox"};
    const std::vector<std::string> env = {"NEXUS_WALL_READ=/usr:/w:/r", "NEXUS_WALL_WRITE=/w"};
    struct Case {
        const char* raw;
        const char* wantDir;
    };
    const Case cases[] = {
        {R"({"action":"run","read":["/r"],"write":["/w/sub"],"argv":["/usr/bin/make"]})", "/w/sub"},
        {R"({"action":"run","read":["/r","/usr"],"argv":["/usr/bin/make"]})", "/r"},
        {R"({"action":"run","argv":["/usr/bin/true"]})", ""},
        {R"({"action":"check"})", ""},
    };
    for (const auto& c : cases) {
        Ran got;
        auto [code, out] = callHelper("sandbox", wall, c.raw, "", env, fakeRunner("", 0, got));
        CHECK_MSG(code == 0 && got.dir == c.wantDir, std::string(c.raw) + " ran in " + got.dir + ": " + out);
    }
}

void testSandboxEnvHasNoAgentOrFleetSettings() {
    const std::vector<std::string> wall = {"/srv/nexus/bin/nexus-sandbox"};
    const std::vector<std::string> env = {
        "HOME=/h", "PATH=/usr/bin", "TMPDIR=/t", "SSH_AUTH_SOCK=/private/tmp/agent",
        "NOVA_SECRETS_STORE=/s", "NOVA_BUS_REDIS=127.0.0.1:1", "NEXUS_WALL_READ=/w", "NEXUS_WALL_WRITE=/w",
    };
    Ran got;
    auto [code, out] = callHelper("sandbox", wall,
                                  R"({"action":"run","env":["SSH_AUTH_SOCK","NOVA_SECRETS_STORE"],"argv":["/bin/ls"]})",
                                  "", env, fakeRunner("", 0, got));
    const std::vector<std::string> wantSandboxEnv = {"HOME=/h", "PATH=/usr/bin", "TMPDIR=/t", "NEXUS_WALL_READ=/w",
                                                     "NEXUS_WALL_WRITE=/w"};
    CHECK(code == 0 && got.env == wantSandboxEnv);
    const std::vector<std::string> fleet = commandEnv(env, {});
    CHECK(fleet.size() >= 5 && fleet[3] == "SSH_AUTH_SOCK=/private/tmp/agent" &&
          fleet[4] == "NOVA_SECRETS_STORE=/s");
}

void testHintsNameToolAndTimesAreUTC() {
    TempDir binTd;
    makeBin(binTd, {"nova-fleet", "nova-go-cache-clean"});
    const std::vector<std::string> env = {"PATH=" + binTd.path(), "HOME=/nonexistent"};
    Ran got;
    auto [code, out] = callHelper(
        "fleet", {}, R"({"action":"plays"})", "", env,
        fakeRunner("audit  checks the benches\nnext: nova-fleet show audit\nlast line, no newline; run: nova-sandbox probe",
                   0, got));
    const std::string want =
        "audit  checks the benches\n"
        R"(next: nexus_fleet {"action":"show","args":["audit"]})" "\n"
        R"(last line, no newline; run: nexus_sandbox {"action":"probe"})";
    CHECK_MSG(code == 0 && out == want, "got:\n" + out + "\nwant:\n" + want);
    CHECK(containsStr(got.env, "TZ=UTC"));
}

void testCapabilitiesHintsCorpus() {
    struct Case {
        const char* in;
        const char* want;
    };
    const Case cases[] = {
        {"queue empty\nnext: nova-sprint next --as emma\n",
         "queue empty\nnext: nexus_sprint {\"action\":\"next\"}\n"},
        {"CHECK OK backend=x\nnext: nova-sandbox probe\n",
         "CHECK OK backend=x\nnext: nexus_sandbox {\"action\":\"probe\"}\n"},
        {"the queue is empty\nnext: nova-sprint show <card>",
         "the queue is empty\nnext: nexus_sprint {\"action\":\"show\",\"args\":[\"<card>\"]}"},
        {"refused; run: nova-fleet rented",
         "refused; run: nexus_fleet {\"action\":\"rented\"}"},
        {"ADDED box\nnext: nova-fleet join box\n",
         "ADDED box\nnext: nexus_fleet {\"action\":\"join\",\"args\":[\"box\"]}\n"},
        {"gone; run: nova-config machine list --actor rowan",
         "gone; run: nexus_registry {\"args\":[\"machine\",\"list\"]}"},
        {"next: nova-config schema | psql \"$DSN\"", "next: nova-config schema | psql \"$DSN\""},
        {"next: nova-sandbox run --read /x -- make", "next: nova-sandbox run --read /x -- make"},
        {"next: nova-roadmap render --file X.md", "next: nova-roadmap render --file X.md"},
        {"see nova-sprint next --as emma", "see nova-sprint next --as emma"},
        {"next: nova-sprint --as emma", "next: nova-sprint --as emma"},
    };
    for (const auto& c : cases) {
        const std::string got = nexusHints(c.in);
        CHECK_MSG(got == c.want, std::string("hint mismatch: ") + got + " vs " + c.want);
    }
}

void testCapabilitiesRefusalCorpus(const std::string& repoRoot) {
    const std::string raw = readFile(joinPath(repoRoot, "tests/policy/refusal_cases.json"));
    CHECK(!raw.empty());
    JsonValue j;
    std::string err;
    CHECK_MSG(parseJson(raw, j, err), "refusal_cases.json parse error: " + err);
    const JsonValue* cases = j.find("cases");
    CHECK(cases != nullptr && cases->kind == JsonValue::Kind::Array);
    int wayOutCount = 0;
    int toolGrantsCount = 0;
    for (const auto& c : cases->array) {
        const JsonValue* site = c.find("site");
        const JsonValue* line = c.find("line");
        CHECK(site != nullptr && line != nullptr);
        if (site->text == "way-out") {
            const JsonValue* how = c.find("how");
            const JsonValue* what = c.find("what");
            CHECK(how != nullptr && what != nullptr);
            CHECK_MSG(wayOut(how->text, what->text) == line->text, "way-out mismatch");
            ++wayOutCount;
        } else if (site->text == "tool-grants") {
            const JsonValue* dir = c.find("dir");
            const JsonValue* principal = c.find("principal");
            const JsonValue* cap = c.find("capability");
            CHECK(dir != nullptr && principal != nullptr && cap != nullptr);
            CHECK_MSG(refusal(dir->text, principal->text, cap->text) == line->text, "tool-grants mismatch");
            ++toolGrantsCount;
        }
    }
    CHECK(wayOutCount > 0 && toolGrantsCount > 0);
}

// ---- Root rule tests ----

constexpr std::string_view kCorpusHome = "/home/person";
constexpr std::string_view kCorpusAI = "/home/person/NexusWorkspaces/ai";

void testRootRuleAnswersSharedCorpus(const std::string& repoRoot) {
    const std::string text = readFile(joinPath(repoRoot, "tests/wall/root-commands.txt"));
    CHECK(!text.empty());
    int cases = 0;
    std::size_t pos = 0;
    int lineNo = 0;
    while (pos <= text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::size_t end = (nl == std::string::npos) ? text.size() : nl;
        ++lineNo;
        const std::string row = text.substr(pos, end - pos);
        if (!row.empty() && row[0] != '#') {
            const std::size_t t1 = row.find('\t');
            const std::size_t t2 = (t1 == std::string::npos) ? std::string::npos : row.find('\t', t1 + 1);
            CHECK_MSG(t1 != std::string::npos && t2 != std::string::npos,
                      "line " + std::to_string(lineNo) + " malformed");
            const std::string verdict = row.substr(0, t1);
            std::string cwd = row.substr(t1 + 1, t2 - t1 - 1);
            const std::string cmd = row.substr(t2 + 1);
            CHECK(verdict == "refuse" || verdict == "allow");
            if (cwd == "AI") {
                cwd = std::string(kCorpusAI);
            } else if (cwd == "SUB") {
                cwd = std::string(kCorpusAI) + "/work/bench";
            }
            ++cases;
            const std::string why = rootRefusal(cmd, cwd, kCorpusAI, kCorpusHome, noDisk);
            if (verdict == "refuse") {
                CHECK_MSG(startsWith(why, kRootRule),
                          "line " + std::to_string(lineNo) + " must be refused: " + cmd);
            } else {
                CHECK_MSG(why.empty(),
                          "line " + std::to_string(lineNo) + " must be allowed: " + cmd + " (" + why + ")");
            }
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    CHECK_MSG(cases >= 60, "expected >= 60 corpus cases, got " + std::to_string(cases));
}

void testRootRuleResolvesLinksAndFirmlink() {
    RealpathFn links = [](const std::string& p) -> std::optional<std::string> {
        if (p == std::string(kCorpusAI) + "/up") {
            return std::string("/");
        }
        if (p == std::string(kCorpusAI) + "/data") {
            return std::string("/System/Volumes/Data") + std::string(kCorpusHome);
        }
        return std::nullopt;
    };
    CHECK(!rootRefusal("ls up", kCorpusAI, kCorpusAI, kCorpusHome, links).empty());
    CHECK(!rootRefusal("find data -name x", kCorpusAI, kCorpusAI, kCorpusHome, links).empty());
    CHECK(rootRefusal("ls src", kCorpusAI, kCorpusAI, kCorpusHome, links).empty());
}

void testRootRuleHereDocumentsAndQuotes() {
    auto got = simpleCommands("cat <<'EOF' > f\nfind / -name x\nEOF\nls");
    const std::vector<std::vector<std::string>> want1 = {{"cat", ">", "f"}, {"ls"}};
    CHECK(got == want1);

    got = simpleCommands("echo \"a / b\" && ls /tmp");
    const std::vector<std::vector<std::string>> want2 = {{"echo", "a / b"}, {"ls", "/tmp"}};
    CHECK(got == want2);
}

void testRootRuleReadsRunsArgv() {
    const std::vector<std::vector<std::string>> bad = {
        {"/usr/bin/find", "/", "-name", "x"},
        {"/bin/sh", "-c", "cd / && find ."},
        {"bash", "-lc", "ls ~"},
        {"mdfind", "x"},
    };
    for (const auto& argv : bad) {
        CHECK(!argvRefusal(argv, kCorpusAI, kCorpusAI, kCorpusHome, noDisk).empty());
    }
    const std::vector<std::vector<std::string>> ok = {
        {"go", "test", "./..."},
        {"/bin/sh", "-c", "ls src && grep -rn /Users ."},
    };
    for (const auto& argv : ok) {
        CHECK(argvRefusal(argv, kCorpusAI, kCorpusAI, kCorpusHome, noDisk).empty());
    }
}

void testRootRuleMatchesClaudeDriverWordForWord(const std::string& repoRoot) {
    const std::string s = readFile(joinPath(repoRoot, "drivers/claude/src/roots.ts"));
    CHECK(!s.empty());
    const std::size_t at = s.find("export const kRootRuleText = ");
    CHECK(at != std::string::npos);
    const std::size_t end = s.find(";\n", at);
    CHECK(end != std::string::npos);
    const std::string body = s.substr(at, end - at);

    std::string words;
    std::size_t pos = 0;
    while (pos < body.size()) {
        const std::size_t nl = body.find('\n', pos);
        const std::size_t lineEnd = (nl == std::string::npos) ? body.size() : nl;
        const std::string_view line = std::string_view(body).substr(pos, lineEnd - pos);
        const std::size_t q1 = line.find('\'');
        if (q1 != std::string_view::npos) {
            const std::size_t q2 = line.find('\'', q1 + 1);
            if (q2 != std::string_view::npos) {
                words.append(line.substr(q1 + 1, q2 - q1 - 1));
            }
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    CHECK_MSG(words == kRootRule, "root rule differs from roots.ts:\n" + words + "\nvs\n" + std::string(kRootRule));
}

// ---- Functional runner test (real /bin/sh inside TempDir) ----

void testExecRunnerKeepsExitAndOutput() {
    struct Case {
        const char* script;
        int code;
        const char* out;
    };
    const Case cases[] = {
        {"echo out; echo err >&2; exit 0", 0, "out\nerr\n"},
        {"echo nova-fleet: no such play >&2; exit 2", 2, "nova-fleet: no such play\n"},
        {"exit 125", 125, ""},
        {"kill -9 $$", 137, ""},
    };
    TempDir td;
    for (const auto& c : cases) {
        std::string out;
        std::string err;
        const int code = execRunner("/bin/sh", td.path(), {"-c", c.script}, {"PATH=/usr/bin:/bin"},
                                    [&](std::string_view s) { out.append(s); }, err);
        CHECK_MSG(err.empty() && code == c.code && out == c.out,
                  std::string(c.script) + ": exit " + std::to_string(code) + " out=" + out + " err=" + err);
    }
}

void testExecRunnerReportsMissingExecutable() {
    TempDir td;
    std::string out;
    std::string err;
    const int code = execRunner(joinPath(td.path(), "no-such-binary"), td.path(), {}, {"PATH=/usr/bin:/bin"},
                                [&](std::string_view s) { out.append(s); }, err);
    CHECK(code < 0 && !err.empty());
}

}  // namespace

int main(int argc, char** argv) {
    const std::string repoRoot = findRepoRoot(argc, argv);
    CHECK_MSG(!repoRoot.empty(), "could not locate repository root (pass repo path as argv[1])");

    testFleetArgumentMapping();
    testFleetChangesNeedAdminOrCapability();
    testAdminAndGrantedAIRunEveryPlay();
    testRecordVerbsReachRegistry();
    testFleetGrantIsOperatorsFileOnly();
    testFleetErrorsPassThrough();
    testSandboxArgumentMapping();
    testSandboxGrantsStayInsideWall();
    testWallRootLinkedToRootOrHomeHoldsNothing();
    testSandboxGetsCheckedGrantsAndWall();
    testSandboxIsNeverGrantedKeepOut();
    testGoCacheCleanMapping();
    testGoCacheCleanTakesOnlyGoBuildCache();
    testEnvironmentIsCommandsOwnOnly();
    testCommandsPathHasNoStandIns();
    testResolveSkipsStandInsAndPrefersPinned();
    testRefusalsAreOneLineAndExitTwo();
    testSandboxRunsInFirstGrantedDir();
    testSandboxEnvHasNoAgentOrFleetSettings();
    testHintsNameToolAndTimesAreUTC();
    testCapabilitiesHintsCorpus();

    if (!repoRoot.empty()) {
        testCapabilitiesRefusalCorpus(repoRoot);
        testRootRuleAnswersSharedCorpus(repoRoot);
        testRootRuleMatchesClaudeDriverWordForWord(repoRoot);
    }
    testRootRuleResolvesLinksAndFirmlink();
    testRootRuleHereDocumentsAndQuotes();
    testRootRuleReadsRunsArgv();
    testExecRunnerKeepsExitAndOutput();
    testExecRunnerReportsMissingExecutable();

    if (gFailures != 0) {
        std::cerr << gFailures << " test failure(s)\n";
        return 1;
    }
    std::cout << "nova_test: ALL PASSED\n";
    return 0;
}
