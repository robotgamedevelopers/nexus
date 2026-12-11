// Each AI as its own Unix user (src/server/ai_user.h, docs/ai-users.md): the launch's fixed argv, the environment's
// allow-list, the spec and the launcher's refusals, the runtime's rewrite, the login's seeding, the switch-over's
// plan and refusals, the sudo rule, and ais.json's "unix_user". Unit: no files, no clock, no sockets, no processes.

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "server/ai_health.h"
#include "server/ai_user.h"

using namespace nexus;
using namespace nexus::server;
using namespace nexus::server::aiuser;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::vector<std::string>& lines, const std::string& part) {
    for (const std::string& l : lines)
        if (l.find(part) != std::string::npos) return true;
    return false;
}

const std::string kHome = "/Users/p";
const std::string kRoot = "/Users/Shared/nexus-p";

// A fake disk: directories and files by path, links by path to their target.
struct Disk {
    std::set<std::string> dirs, files;
    std::map<std::string, std::string> links;
    Look look() const {
        return Look{[this](const std::string& p) { return dirs.count(resolve(p)) != 0; },
                    [this](const std::string& p) { return dirs.count(p) || files.count(p) || links.count(p); },
                    [this](const std::string& p) { return resolve(p); }};
    }
    std::string resolve(const std::string& p) const {
        for (const auto& [from, to] : links)
            if (p == from || p.rfind(from + "/", 0) == 0) return to + p.substr(from.size());
        return p;
    }
};

void testLaunchArgv() {
    CHECK((launchArgv(kRoot, "stella") == std::vector<std::string>{"/usr/bin/sudo", "-n", "-C", "5", "-u", "stella",
           "--", kRoot + "/bin/nexus", "server", "ai-launch", "stella"}));
    CHECK(runtimeRoot("glenn", true) == "/Users/Shared/nexus-glenn");
    CHECK(runtimeRoot("glenn", false) == "/var/lib/nexus-glenn");
    CHECK(runtimeRoot("../x", true).empty());
    CHECK(runtimeRoot("root", true).empty());
}

void testEnv() {
    std::vector<std::string> dropped;
    const auto kept = allowedEnv({"NEXUS_WALL_READ=/a", "HOME=/Users/p", "SSH_AUTH_SOCK=/tmp/agent", "PATH=/bin",
                                  "NEXUS_TOOL_ANSWER=1", "LANG=en_US.UTF-8", "NEXUS_WALL_READ=/again",
                                  "DYLD_INSERT_LIBRARIES=/evil", "NOEQUALS", "NEXUS_SOCKET_ROOT=/var/tmp"},
                                 &dropped);
    CHECK((kept == std::vector<std::string>{"NEXUS_WALL_READ=/a", "NEXUS_TOOL_ANSWER=1", "LANG=en_US.UTF-8"}));
    for (const char* name : {"HOME", "SSH_AUTH_SOCK", "PATH", "DYLD_INSERT_LIBRARIES", "NOEQUALS", "NEXUS_SOCKET_ROOT"})
        CHECK(std::find(dropped.begin(), dropped.end(), name) != dropped.end());
    CHECK(allowedEnvName("NEXUS_WALL_WRITE"));
    CHECK(!allowedEnvName("LD_PRELOAD"));
    CHECK(!allowedEnvName("HOME"));
}

Spec goodSpec() {
    Spec s;
    s.user = "stella";
    s.argv = {kRoot + "/mirror/Users/p/.nexus/server/policy-runtime/bin/python", "-I", "-m", "x"};
    s.env = {"NEXUS_WALL_READ=/a:/b"};
    s.cwd = "/Volumes/ai/stella";
    s.provider = "codex";
    s.account = "codex-main";
    s.logins = {{".codex/auth.json", std::string("{\"t\":\"\x01\x02\xff\n\"}", 13)}, {kReceipt, "codex\n"}};
    return s;
}

void testSpec() {
    const Spec s = goodSpec();
    Spec back;
    std::string why;
    CHECK(decodeSpec(encodeSpec(s), &back, &why));
    CHECK(back == s);
    CHECK(specRefusals(s, "stella", kRoot).empty());
    // Cut before its end, a line nexus never writes, no version: refused whole.
    const std::string text = encodeSpec(s);
    CHECK(!decodeSpec(text.substr(0, text.size() - 4), &back, &why) && why.find("cut") != std::string::npos);
    CHECK(!decodeSpec("nexus-ai-launch 1\nshell 2f62696e\nend\n", &back, &why));
    CHECK(!decodeSpec("user 00\nend\n", &back, &why));
    CHECK(!decodeSpec("nexus-ai-launch 1\narg zz\nend\n", &back, &why));

    auto refused = [](Spec x, const std::string& part) { return has(specRefusals(x, "stella", kRoot), part); };
    Spec x = s;
    x.user = "johnny";
    CHECK(refused(x, "runs as stella"));
    x = s;
    x.argv = {"/bin/sh", "-c", "cat ~/.ssh/id"};
    CHECK(refused(x, "not under"));
    x.argv = {kRoot + "/../../../bin/sh"};
    CHECK(refused(x, "not under"));
    x.argv = {kRoot + "-other/bin/nexus"};
    CHECK(refused(x, "not under"));
    x.argv = {};
    CHECK(refused(x, "no program"));
    x = s;
    x.env.push_back("LD_PRELOAD=/x.so");
    CHECK(refused(x, "LD_PRELOAD"));
    x = s;
    x.provider = "claude";
    CHECK(refused(x, "claude"));
    x.provider = "mystery";
    CHECK(refused(x, "does not know where"));
    x = s;
    x.account = "../accounts";
    CHECK(refused(x, "not a name"));
    x = s;
    x.logins.push_back({"../../.ssh/id_ed25519", "k"});
    CHECK(refused(x, "not a codex login file"));
    x = s;
    x.logins[0].content.assign(kMaxLogin + 1, 'a');
    CHECK(refused(x, "larger"));
    x = s;
    x.cwd = "relative";
    CHECK(refused(x, "absolute"));
}

void testLines() {
    Line l;
    CHECK(parseLine(backLine(".codex/auth.json", "a b\nc"), &l) && l.kind == "back" && l.rel == ".codex/auth.json" &&
          l.value == "a b\nc");
    CHECK(parseLine(okLine("r", "0123"), &l) && l.kind == "ok" && l.value == "0123");
    CHECK(parseLine(noLine("r", "why"), &l) && l.kind == "no");
    CHECK(!parseLine("back 7", &l));
    CHECK(!parseLine("run 2f 2f", &l));
    CHECK(stamp("a") != stamp("b") && stamp("a") == stamp("a") && stamp("").size() == 16);
}

void testLoginFiles() {
    CHECK((loginFiles("codex") == std::vector<std::string>{".codex/auth.json"}));
    CHECK((loginFiles("grok") == std::vector<std::string>{".grok/auth.json"}));
    CHECK((loginFiles("muse") == std::vector<std::string>{".config/muse/auth.json"}));
    CHECK((loginFiles("antigravity") == std::vector<std::string>{".gemini/antigravity-cli/antigravity-oauth-token"}));
    CHECK(loginFiles("claude").empty() && loginFiles("mock").empty());
    CHECK(providerRefusal("codex").empty() && !providerRefusal("claude").empty() && !providerRefusal("x").empty());
}

void testSeed() {
    const std::string s1 = stamp("t1"), left2 = "t2", left1 = "t1";
    // Nothing left: the server's copy.
    CHECK(seedDecision(s1, nullptr, nullptr) == Seed::Take);
    // A renewal left by a cut launch, the server's copy as it seeded it: kept (and sent back).
    CHECK(seedDecision(s1, &left2, &s1) == Seed::Keep);
    // The file as seeded: the server's copy (the same).
    CHECK(seedDecision(s1, &left1, &s1) == Seed::Take);
    // The server's copy changed since (a sign-in): it wins over whatever lies there.
    const std::string s3 = stamp("t3");
    CHECK(seedDecision(s3, &left2, &s1) == Seed::Take);
    // A file with no record of its seeding: never trusted over the server's.
    CHECK(seedDecision(s1, &left2, nullptr) == Seed::Take);
    CHECK(takeAway(stamp("t2"), stamp("t2")));
    CHECK(!takeAway(stamp("t2"), stamp("t1")));
    CHECK(!takeAway(stamp("t2"), ""));
}

void testRewrite() {
    Disk d;
    d.dirs = {"/Users/p/.nexus/server/policy-runtime", "/Users/p/.nexus/server/policy-runtime/bin",
              "/Users/p/.nexus/server/builds/h1/drivers/rpc", "/Users/p/.nexus/server/builds/h1/drivers/rpc/bin",
              "/Users/p/.nexus/studio/profile", "/Users/p/.nexus/server/harness-binaries/codex-1",
              "/Users/p/.nexus/server/accounts/x", "/Users/p/.nexus/server/harness/codex/codex-main"};
    d.files = {"/Users/p/.nexus/studio/profile/policy.star", "/Users/p/.nexus/server/policy-runtime/pyvenv.cfg",
               "/Users/p/.nexus/server/policy-runtime/bin/python",
               "/Users/p/.nexus/server/builds/h1/drivers/rpc/pyvenv.cfg",
               "/Users/p/.nexus/server/builds/h1/drivers/rpc/bin/python",
               "/Users/p/.nexus/server/harness-binaries/codex-1/codex"};
    d.links = {{"/Users/p/.nexus/server/current", "/Users/p/.nexus/server/builds/h1"},
               {"/Users/p/bin/agy", "/opt/homebrew/bin/agy"}};
    const Rewrite r = rewriteArgv({"/Users/p/.nexus/server/policy-runtime/bin/python", "-I", "-m", "nexus_policy",
        "ai-driver", "/Users/p/.nexus/studio/profile", "stella", "codex",
        "/Users/p/.nexus/server/current/drivers/rpc/bin/python", "-m", "nexus_rpc.driver", "codex", "--binary",
        "/Users/p/.nexus/server/harness-binaries/codex-1/codex", "--account", "codex-main", "--cwd", "/Volumes/ai/s",
        "--keep-out", "/opt/x", "/Users/p/bin/agy"}, kHome, kRoot, d.look());
    CHECK(r.refusals.empty());
    CHECK(r.argv[0] == kRoot + "/mirror/Users/p/.nexus/server/policy-runtime/bin/python");
    CHECK(r.argv[5] == kRoot + "/mirror/Users/p/.nexus/studio/profile");
    CHECK(r.argv[8] == kRoot + "/mirror/Users/p/.nexus/server/builds/h1/drivers/rpc/bin/python");
    CHECK(r.argv[13] == kRoot + "/mirror/Users/p/.nexus/server/harness-binaries/codex-1/codex");
    CHECK(r.argv[15] == "codex-main" && r.argv[17] == "/Volumes/ai/s" && r.argv[19] == "/opt/x");
    CHECK(r.argv[20] == "/opt/homebrew/bin/agy");   // a link out of the home: its target, published by nobody
    CHECK((r.units == std::vector<std::string>{"/Users/p/.nexus/server/policy-runtime", "/Users/p/.nexus/studio/profile",
           "/Users/p/.nexus/server/builds/h1/drivers/rpc", "/Users/p/.nexus/server/harness-binaries/codex-1"}));
    // The AI's data under the person's home: refused (the switch moves it out first).
    CHECK(has(rewriteArgv({kRoot + "/bin/x", "--memory-dir", "/Users/p/.nexus/server/ais/s/memory"}, kHome, kRoot,
                          d.look()).refusals, "--memory-dir"));
    CHECK(has(rewriteArgv({kRoot + "/bin/x", "--cwd", "/Users/p/work"}, kHome, kRoot, d.look()).refusals, "--cwd"));
    CHECK(has(rewriteArgv({kRoot + "/bin/x", "--write-dir", "/Users/p/out"}, kHome, kRoot, d.look()).refusals,
              "--write-dir"));
    // Logins, keys and the person's config are never published, whatever names them.
    CHECK(has(rewriteArgv({"/Users/p/.nexus/server/accounts/x"}, kHome, kRoot, d.look()).refusals, "never publishes"));
    CHECK(has(rewriteArgv({"/Users/p/.nexus/server/harness/codex/codex-main"}, kHome, kRoot, d.look()).refusals,
              "never publishes"));
    CHECK(has(rewriteArgv({"/Users/p/.ssh/config"}, kHome, kRoot, d.look()).refusals, "never publishes"));
    // A unit that holds a secret place is refused for that, before it could be called too wide.
    CHECK(has(rewriteArgv({"/Users/p/.nexus/x"}, kHome, kRoot, d.look()).refusals, "never publishes"));
    CHECK(has(rewriteArgv({"/Users/p/notes.txt"}, kHome, kRoot, d.look()).refusals, "not a program's directory"));
    // A path under the home in no program's directory (a note a flag names): refused, never published for every AI
    // user to read.
    d.dirs.insert("/Users/p/notes");
    CHECK(has(rewriteArgv({kRoot + "/bin/x", "--prompt-file", "/Users/p/notes/p.md"}, kHome, kRoot, d.look()).refusals,
              "not a program's directory nexus publishes"));
    CHECK(unitRefusal("/Users/p/.nexus", kHome).size() > 0);   // holds accounts/ inside it
    CHECK(dataFlag("--memory-dir") && dataFlag("--cwd") && !dataFlag("--binary"));
    CHECK(under("/a/b", "/a") && under("/a", "/a") && !under("/ab", "/a") && under("/x", "/"));
}

accounts::Registry registry() {
    accounts::Registry r;
    for (auto [name, provider] : std::vector<std::pair<std::string, std::string>>{
             {"codex-main", "codex"}, {"claude-main", "claude"}, {"grok-main", "grok"}}) {
        accounts::Account a;
        a.name = name;
        a.provider = provider;
        r.accounts.push_back(a);
    }
    accounts::AI stella;
    stella.name = "stella";
    stella.accounts = {"codex-main"};
    stella.instances.push_back({"studio", "studio", "/Volumes/ai/stella"});
    stella.memory = "/Volumes/ai/stella-memory";
    stella.oldHomes = {"/Volumes/ai/old-stella"};
    r.ais.push_back(stella);
    accounts::AI rowan;
    rowan.name = "rowan";
    rowan.admin = true;
    rowan.limit = false;
    rowan.accounts = {"claude-main"};
    rowan.instances.push_back({"studio", "studio", "/Users/p/rowan"});
    r.ais.push_back(rowan);
    accounts::AI johnny;
    johnny.name = "johnny";
    johnny.accounts = {"grok-main"};
    johnny.instances.push_back({"studio", "studio", "/Volumes/ai/johnny"});
    r.ais.push_back(johnny);
    return r;
}

SwitchLook look(std::set<std::string> users = {"stella", "johnny", "p"}, std::set<std::string> unreachable = {},
               std::string linked = {}) {
    return SwitchLook{[users](const std::string& u) { return users.count(u) != 0; },
                      [users](const std::string& u, const std::string& g) { return g == kGroup && users.count(u); },
                      [](const std::string& d) { return d.rfind("/Volumes/", 0) == 0 || d.rfind("/Users/p/", 0) == 0; },
                      [](const std::string& d) { return d == "/Volumes/ai/taken"; },
                      [unreachable](const std::string& d, const std::string&) { return !unreachable.count(d); },
                      [linked](const std::string& d) { return d == "/Volumes/ai/stella" ? linked : std::string(); }};
}

// sudo -n nexus-server server ai-tree <op> <user> <person> [<group>] <d>: the walk by descriptor (server/ai_tree.h).
std::vector<std::string> tree(const std::string& op, const std::string& user, const std::string& d,
                              const std::string& group = {}) {
    std::vector<std::string> c = {"/usr/bin/sudo", "-n", "nexus-server", "server", "ai-tree", op, user, "p"};
    if (!group.empty()) c.push_back(group);
    c.push_back(d);
    return c;
}

void testSwitch() {
    const accounts::Registry r = registry();
    const SwitchPlan p = planSwitch(r, "stella", "stella", "p", kHome, "studio", "", {}, look(), true);
    CHECK(p.refusals.empty());
    CHECK((p.folders == std::vector<std::string>{"/Volumes/ai/stella", "/Volumes/ai/stella-memory"}));
    CHECK((p.reads == std::vector<std::string>{"/Volumes/ai/old-stella"}));
    CHECK(p.after.aiNamed("stella")->unixUser == "stella");
    // Held first (nothing of the AI runs while its folders are walked); per folder one walk (the person's ACL, then
    // the owner, then nothing for others, object by object); the reads after; then ais.json, then let go.
    CHECK(p.commands.size() == 3);
    CHECK(p.commands[0] == tree("give", "stella", "/Volumes/ai/stella"));
    CHECK(p.commands[1] == tree("give", "stella", "/Volumes/ai/stella-memory"));
    CHECK(p.commands[2] == tree("read", "stella", "/Volumes/ai/old-stella"));
    using K = SwitchPlan::Stage::Kind;
    CHECK(p.stages.size() == 7 && p.stages[0].kind == K::Hold && p.stages[1].kind == K::EndUser &&
          (p.stages[1].argv == std::vector<std::string>{"/usr/bin/sudo", "-n", "/usr/bin/pkill", "-KILL", "-u",
                                                         "stella"}) &&
          p.stages[2].kind == K::Run && p.stages[2].argv == p.commands[0] && p.stages[4].kind == K::Run &&
          p.stages[5].kind == K::Apply && p.stages[6].kind == K::Release);
    // A folder that is, holds or sits inside a place not the AI's alone: refused, each.
    auto withFolder = [&](const std::string& d) {
        accounts::Registry x = r;
        x.aiNamed("stella")->instances[0].dir = d;
        return planSwitch(x, "stella", "stella", "p", kHome, "studio", "", {}, look(), true);
    };
    CHECK(has(withFolder("/Volumes/ai/johnny").refusals, "johnny's folder"));
    CHECK(has(withFolder("/Volumes/ai/johnny/sub").refusals, "johnny's folder"));
    CHECK(has(withFolder("/Volumes/ai").refusals, "volume's root"));
    CHECK(has(withFolder("/Volumes").refusals, "volume's root"));
    CHECK(has(withFolder("/").refusals, "root of the file system"));
    CHECK(has(withFolder("/Users/Shared/nexus-p").refusals, "/Users/Shared"));
    CHECK(has(withFolder("/Users/Shared/nexus-p/bin").refusals, "runtime root") ||
          has(withFolder("/Users/Shared/nexus-p/bin").refusals, "/Users/Shared"));
    CHECK(has(withFolder("/Users").refusals, "holds the home"));
    for (const char* sys : {"/opt", "/usr", "/Library", "/Applications", "/System", "/private", "/Users/Shared"}) {
        CHECK(has(withFolder(sys).refusals, "a place of the system's"));
        CHECK(has(withFolder(std::string(sys) + "/x").refusals, "a place of the system's"));
    }
    accounts::Registry memoryHome = r;
    memoryHome.aiNamed("stella")->memory.clear();
    CHECK(has(planSwitch(memoryHome, "stella", "stella", "p", kHome, "studio", "/usr/local/m", {}, look(), true)
                  .refusals, "--memory /usr/local/m is, holds or sits inside /usr"));
    // The memory's own folder (stella's) is no other AI's: a folder holding johnny's is.
    accounts::Registry holder = r;
    holder.aiNamed("johnny")->instances[0].dir = "/Volumes/ai/stella/johnny";
    CHECK(has(planSwitch(holder, "stella", "stella", "p", kHome, "studio", "", {}, look(), true).refusals,
              "johnny's folder"));
    // Linux: not built yet (its ACLs), refused, saying so.
    CHECK(has(planSwitch(r, "stella", "stella", "p", kHome, "studio", "", {}, look(), false).refusals, "macOS only"));

    auto refused = [&](const SwitchPlan& x, const std::string& part) { return has(x.refusals, part); };
    CHECK(refused(planSwitch(r, "nobody", "stella", "p", kHome, "studio", "", {}, look(), true), "no AI named"));
    CHECK(refused(planSwitch(r, "rowan", "rowan", "p", kHome, "studio", "", {}, look({"rowan", "p"}), true), "admin"));
    CHECK(refused(planSwitch(r, "rowan", "rowan", "p", kHome, "studio", "", {}, look({"rowan", "p"}), true), "claude"));
    CHECK(refused(planSwitch(r, "stella", "Stella!", "p", kHome, "studio", "", {}, look(), true), "not a Unix user"));
    CHECK(refused(planSwitch(r, "stella", "root", "p", kHome, "studio", "", {}, look(), true), "not a Unix user"));
    CHECK(refused(planSwitch(r, "stella", "p", "p", kHome, "studio", "", {}, look(), true), "the person who runs"));
    CHECK(refused(planSwitch(r, "stella", "ghost", "p", kHome, "studio", "", {}, look(), true), "no user ghost"));
    CHECK(refused(planSwitch(r, "stella", "stella", "p", kHome, "studio", "", {}, look({"stella"}), true),
                  "p is not in the group"));
    accounts::Registry taken = r;
    taken.aiNamed("johnny")->unixUser = "stella";
    CHECK(refused(planSwitch(taken, "stella", "stella", "p", kHome, "studio", "", {}, look(), true), "johnny's user"));
    Busy b;
    b.signInWaiting = true;
    CHECK(refused(planSwitch(r, "stella", "stella", "p", kHome, "studio", "", b, look(), true), "sign-in is waiting"));
    b = {};
    b.working = {"session 7"};
    CHECK(refused(planSwitch(r, "stella", "stella", "p", kHome, "studio", "", b, look(), true), "session 7"));
    CHECK(refused(planSwitch(r, "stella", "stella", "p", kHome, "studio", "", {}, look({"stella", "p"},
                  {"/Volumes/ai/stella"}), true), "cannot pass through"));
    // A hard link in a folder: refused (the switch never changes such a file).
    CHECK(refused(planSwitch(r, "stella", "stella", "p", kHome, "studio", "", {}, look({"stella", "johnny", "p"}, {},
                  "/Volumes/ai/stella/.venv/lib/x.py"), true), "hard link"));
    // An account shared with an AI of another user: refused, here and by ais.json's check.
    accounts::Registry shared = r;
    shared.aiNamed("johnny")->accounts.push_back(shared.aiNamed("stella")->accounts.front());
    CHECK(refused(planSwitch(shared, "stella", "stella", "p", kHome, "studio", "", {}, look(), true), "also johnny's"));
    shared.aiNamed("stella")->unixUser = "stella";
    bool sharedProblem = false;
    for (const std::string& pr : accounts::problems(shared))
        if (pr.find("two users' hands") != std::string::npos) sharedProblem = true;
    CHECK(sharedProblem);
    accounts::Registry inHome = r;
    inHome.aiNamed("stella")->instances[0].dir = "/Users/p/stella";
    CHECK(refused(planSwitch(inHome, "stella", "stella", "p", kHome, "studio", "", {}, look(), true), "move it out"));
    // The memory in nexus's own place, under the person's home: refused, or copied with --memory.
    accounts::Registry ownMemory = r;
    ownMemory.aiNamed("stella")->memory.clear();
    CHECK(refused(planSwitch(ownMemory, "stella", "stella", "p", kHome, "studio", "", {}, look(), true), "--memory"));
    const SwitchPlan moved = planSwitch(ownMemory, "stella", "stella", "p", kHome, "studio", "/Volumes/ai/s-mem", {},
                                        look(), true);
    CHECK(moved.refusals.empty());
    CHECK(moved.copyMemoryFrom == "/Users/p/.nexus/server/ais/stella/memory" && moved.copyMemoryTo == "/Volumes/ai/s-mem");
    CHECK((moved.commands[0] == std::vector<std::string>{"/bin/cp", "-pR", "/Users/p/.nexus/server/ais/stella/memory",
                                                          "/Volumes/ai/s-mem"}));
    CHECK(moved.after.aiNamed("stella")->memory == "/Volumes/ai/s-mem");
    CHECK(refused(planSwitch(ownMemory, "stella", "stella", "p", kHome, "studio", "/Users/p/m", {}, look(), true),
                  "outside it"));
    CHECK(refused(planSwitch(ownMemory, "stella", "stella", "p", kHome, "studio", "/Volumes/ai/taken", {}, look(), true),
                  "there already"));
    // Switched already.
    accounts::Registry done = r;
    done.aiNamed("stella")->unixUser = "stella";
    CHECK(refused(planSwitch(done, "stella", "stella", "p", kHome, "studio", "", {}, look(), true), "already"));
    // A folder on another machine is not this one's to change.
    accounts::Registry elsewhere = r;
    elsewhere.aiNamed("stella")->instances[0].machine = "mini";
    CHECK((planSwitch(elsewhere, "stella", "stella", "p", kHome, "studio", "", {}, look(), true).folders ==
           std::vector<std::string>{"/Volumes/ai/stella-memory"}));
}

void testBack() {
    accounts::Registry r = registry();
    r.aiNamed("stella")->unixUser = "stella";
    const SwitchPlan p = planBack(r, "stella", "p", "staff", kHome, "studio", {}, look(), true);
    CHECK(p.refusals.empty() && p.user == "stella");
    CHECK(p.after.aiNamed("stella")->unixUser.empty());
    // Held, every process of the user ended (until none), the folders taken back, then ais.json, then let go.
    using K = SwitchPlan::Stage::Kind;
    CHECK(p.stages.size() == 7 && p.stages[0].kind == K::Hold);
    CHECK(p.stages[1].kind == K::EndUser &&
          (p.stages[1].argv == std::vector<std::string>{"/usr/bin/sudo", "-n", "/usr/bin/pkill", "-KILL", "-u", "stella"}));
    // ais.json before the walks: a back stopped half way leaves the AI running as the person (TurnCanWrite).
    CHECK(p.stages[2].kind == K::Apply);
    CHECK(p.stages[3].argv == tree("take", "stella", "/Volumes/ai/stella", "staff"));
    CHECK(p.stages[5].argv == tree("unread", "stella", "/Volumes/ai/old-stella"));
    CHECK(p.stages[6].kind == K::Release);
    // --finish: a back stopped half way, the AI already the person's in ais.json, its folders taken from the user.
    const SwitchPlan fin = planBack(registry(), "stella", "p", "staff", kHome, "studio", {}, look(), true, "stella");
    CHECK(fin.refusals.empty() && fin.user == "stella" && fin.stages.size() == 7 &&
          fin.stages[3].argv == tree("take", "stella", "/Volumes/ai/stella", "staff"));
    CHECK(has(planBack(r, "stella", "p", "staff", kHome, "studio", {}, look(), true, "johnny").refusals, "not johnny"));
    CHECK(has(planBack(registry(), "stella", "p", "staff", kHome, "studio", {}, look(), true, "p").refusals,
              "not an AI's Unix user"));
    CHECK(has(planBack(r, "stella", "p", "staff", kHome, "studio", {}, look(), false).refusals, "macOS only"));
    CHECK(has(planBack(registry(), "stella", "p", "staff", kHome, "studio", {}, look(), true).refusals, "already"));
    Busy b;
    b.working = {"session 2"};
    CHECK(has(planBack(r, "stella", "p", "staff", kHome, "studio", b, look(), true).refusals, "at work"));
    CHECK(has(planBack(r, "x", "p", "staff", kHome, "studio", {}, look(), true).refusals, "no AI named"));
}

void testSudoers() {
    const std::string t = sudoersText("glenn", "/Users/Shared/nexus-glenn", {"stella", "johnny"});
    CHECK(t.find("Cmnd_Alias NEXUS_AI_LAUNCH = /Users/Shared/nexus-glenn/bin/nexus server ai-launch stella, \\\n"
                 "    /Users/Shared/nexus-glenn/bin/nexus server ai-launch johnny\n") != std::string::npos);
    CHECK(t.find("Defaults!NEXUS_AI_LAUNCH env_reset, closefrom_override, !use_pty, !log_output, !lecture\n") !=
          std::string::npos);
    CHECK(t.find("glenn ALL = (stella) NOPASSWD: /Users/Shared/nexus-glenn/bin/nexus server ai-launch stella\n") !=
          std::string::npos);
    CHECK(t.find("glenn ALL = (johnny) NOPASSWD: /Users/Shared/nexus-glenn/bin/nexus server ai-launch johnny\n") !=
          std::string::npos);
    // Nothing wider in the rules (the comments may name what is left out): no ALL command, no SETENV, no shell.
    std::string rules;
    for (std::size_t at = 0; at < t.size();) {
        const std::size_t end = t.find('\n', at);
        const std::string line = t.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!line.empty() && line[0] != '#') rules += line + "\n";
        at = end == std::string::npos ? t.size() : end + 1;
    }
    CHECK(!rules.empty());
    CHECK(rules.find("NOPASSWD: ALL") == std::string::npos && rules.find("SETENV") == std::string::npos &&
          rules.find("/bin/sh") == std::string::npos && rules.find("(ALL)") == std::string::npos);
}

void testRegistry() {
    accounts::Registry r = registry();
    r.aiNamed("stella")->unixUser = "stella";
    const std::string text = accounts::aisText(r);
    CHECK(text.find("\"unix_user\": \"stella\"") != std::string::npos);
    accounts::Registry back;
    back.accounts = r.accounts;
    const auto read = accounts::readAIs(text, "ais.json", &back);
    CHECK(read.ok);
    CHECK(back.aiNamed("stella") != nullptr && back.aiNamed("stella")->unixUser == "stella");
    CHECK(back.aiNamed("johnny")->unixUser.empty());
    CHECK(accounts::changes(registry(), r) == std::vector<std::string>{
        "AI stella runs as the person -> the Unix user stella"});
    CHECK(accounts::problems(r).empty());
    accounts::Registry bad = r;
    bad.aiNamed("rowan")->unixUser = "rowan";
    CHECK(has(accounts::problems(bad), "\"admin\": true and \"unix_user\""));
    bad = r;
    bad.aiNamed("johnny")->unixUser = "stella";
    CHECK(has(accounts::problems(bad), "both run as the Unix user \"stella\""));
    accounts::Registry wrong;
    const auto refused = accounts::readAIs("{\"version\": 2, \"ais\": [{\"name\": \"s\", \"unix_user\": \"Root!\", "
                                           "\"accounts\": [], \"default\": null, \"instances\": []}]}", "ais.json",
                                           &wrong);
    CHECK(!refused.ok);
    CHECK(accounts::isUnixUser("_ai") && accounts::isUnixUser("stella-2") && !accounts::isUnixUser("") &&
          !accounts::isUnixUser("root") && !accounts::isUnixUser("9x") && !accounts::isUnixUser(std::string(32, 'a')));
}

void testTable() {
    using health::Row;
    std::vector<Row> rows{Row{"stella", "codex", "ready", "", "", "", "stella"}, Row{"rowan", "claude", "ready", "", "", "", "p"}};
    const std::string t = health::table(rows);
    CHECK(t.find("runs as") != std::string::npos);
    CHECK(t.find("stella  codex    stella   ready") != std::string::npos);
    rows[0].user.clear();
    rows[1].user.clear();
    CHECK(health::table(rows).find("runs as") == std::string::npos);   // as before, when no row says
}

} // namespace

// The fleet's template (tools/fleet/nexus-ai.sudoers.j2) holds the same rules as sudoersText: its Defaults line and
// its per-user rule, with the template's variables for the person, the root and the user.
void testSudoersTemplate() {
    std::ifstream in(NEXUS_SOURCE_DIR "/tools/fleet/nexus-ai.sudoers.j2");
    std::stringstream text;
    text << in.rdbuf();
    const std::string j2 = text.str();
    CHECK(!j2.empty());
    const std::string t = sudoersText("{{ nexus_person }}", "{{ nexus_runtime_root }}", {"{{ u }}"});
    int checked = 0;
    for (std::size_t at = 0; at < t.size();) {
        const std::size_t end = t.find('\n', at);
        const std::string line = t.substr(at, end - at);
        at = end + 1;
        if (line.empty() || line[0] == '#' || line.rfind("Cmnd_Alias", 0) == 0) continue;
        if (j2.find(line + "\n") == std::string::npos) std::fprintf(stderr, "  the template lacks: %s\n", line.c_str());
        CHECK(j2.find(line + "\n") != std::string::npos);
        ++checked;
    }
    CHECK(checked == 2);
    CHECK(j2.find("Cmnd_Alias NEXUS_AI_LAUNCH = {% for u in nexus_ai_users %}{{ nexus_runtime_root }}/bin/nexus server "
                  "ai-launch {{ u }}") != std::string::npos);
}

// The runtime's places: the root a published program runs from (a bundle's or bin/'s), and the only part of the
// server's directory ever published.
void testRuntimePlaces() {
    CHECK(bundleOf("/Users/Shared/nexus-p/Nexus.app/Contents/MacOS/Nexus") == "/Users/Shared/nexus-p/Nexus.app");
    CHECK(bundleOf("/Users/Shared/nexus-p/bin/nexus").empty());
    CHECK(bundleOf("/x/Nexus.app/Contents/MacOS/").empty() && bundleOf("Nexus.app/Contents/MacOS/Nexus").empty());
    CHECK(runtimeRootOf("/Users/Shared/nexus-p/Nexus.app/Contents/MacOS/Nexus") == "/Users/Shared/nexus-p");
    CHECK(runtimeRootOf("/Users/Shared/nexus-p/bin/nexus") == "/Users/Shared/nexus-p");
    const std::string h = "/Users/p";
    CHECK(serverProgramDir("/Users/p/.nexus/server/builds/h1/drivers/rpc", h));
    CHECK(serverProgramDir("/Users/p/.nexus/server/harness-binaries/codex-1", h));
    CHECK(serverProgramDir("/Users/p/.nexus/server/policy-runtime/bin", h));
    CHECK(!serverProgramDir("/Users/p/.nexus/server/builds", h));
    CHECK(!serverProgramDir("/Users/p/.nexus/server/signin-helpers/x", h));
    CHECK(!serverProgramDir("/Users/p/.nexus/server/ai-ssh/stella", h));
    CHECK(!serverProgramDir("/Users/p/.nexus/server/fleet-ssh", h));
    CHECK(!serverProgramDir("/Users/p/.nexus/server", h));
}

int main() {
    testRuntimePlaces();
    testLaunchArgv();
    testEnv();
    testSpec();
    testLines();
    testLoginFiles();
    testSeed();
    testRewrite();
    testSwitch();
    testBack();
    testSudoers();
    testSudoersTemplate();
    testRegistry();
    testTable();
    if (failures != 0) {
        std::fprintf(stderr, "ai_user_test: %d failed\n", failures);
        return 1;
    }
    std::printf("ai_user_test: ok\n");
    return 0;
}
