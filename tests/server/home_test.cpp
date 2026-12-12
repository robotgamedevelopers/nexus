// Unit tests of nexus-server's home and config (src/server/home.h): the home under HOME, no HOME, the old layout
// refused, and the server's config over the settings files' parsing, whose own lines are tested with the window's code
// (tests/window/test_config.cpp). Logic only: the files' text is a string, what is on disk is a set, and HOME is an
// argument.

#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "server/home.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

void home() {
    std::string resolved;
    std::string top;
    std::string dir;
    std::string why;
    CHECK(serverHome("/home/me", &resolved, &top, &dir, &why));
    CHECK(resolved == "/home/me" && top == "/home/me/.nexus" && dir == "/home/me/.nexus/server");
    CHECK(serverHome("/home/me//", &resolved, &top, &dir, &why));
    CHECK(resolved == "/home/me" && top == "/home/me/.nexus" && dir == "/home/me/.nexus/server");
    CHECK(serverHome("/", &resolved, &top, &dir, &why));
    CHECK(resolved == "/" && top == "/.nexus" && dir == "/.nexus/server");
    CHECK(!serverHome(nullptr, &resolved, &top, &dir, &why) && has(why, "HOME is not set"));
    why.clear();
    CHECK(!serverHome("", &resolved, &top, &dir, &why) && has(why, "HOME is not set"));
}

void serverConfig() {
    std::vector<std::string> warnings;
    std::string why;
    ServerSettings s;
    // None is fine, an unknown key a warning, a malformed line an error.
    CHECK(readServerConfig("# nothing yet\n", "/s/config", &s, &warnings, &why) && warnings.empty() && why.empty());
    CHECK(s.machine.empty() && s.busLauncher.empty());
    CHECK(readServerConfig("bus-launcher /opt/nexus local/bin/bus\n", "/s/config", &s, &warnings, &why));
    CHECK(s.busLauncher == "/opt/nexus local/bin/bus");
    for (const auto* invalid : {"bus", "~/bus", "/", "/bin/", "/apps/../bin/bus", "/bin/./bus", "/bin/\tbus"}) {
        CHECK(!readServerConfig("bus-launcher " + std::string(invalid) + "\n", "/s/config", &s, &warnings, &why));
        CHECK(s.busLauncher.empty() && has(why, "absolute executable path"));
    }
    // bus-names: the repo's default (bare, until the fleet has the nova-bus that takes nexus/<name>), or as set.
    CHECK(readServerConfig("# nothing yet\n", "/s/config", &s, &warnings, &why) && !s.prefixedBusNames);
    CHECK(!kPrefixedBusNamesDefault);
    CHECK(readServerConfig("bus-names prefixed\n", "/s/config", &s, &warnings, &why) && s.prefixedBusNames);
    CHECK(warnings.empty());
    CHECK(readServerConfig("bus-names bare\n", "/s/config", &s, &warnings, &why) && !s.prefixedBusNames);
    CHECK(!readServerConfig("bus-names nexus\n", "/s/config", &s, &warnings, &why) && !s.prefixedBusNames);
    CHECK(has(why, "bus-names nexus is neither bare") && has(why, "prefixed (nexus/<name>)"));
    // mock-provider: off unless the config says on, so a person's server (no config, or one without the line) never
    // serves the Mock provider (docs/mock.md); anything but on or off is refused.
    {
        ServerSettings m;
        CHECK(!ServerSettings{}.mockProvider);
        CHECK(readServerConfig("# nothing yet\n", "/s/config", &m, &warnings, &why) && !m.mockProvider);
        CHECK(readServerConfig("claude /usr/bin/claude\n", "/s/config", &m, &warnings, &why) && !m.mockProvider);
        CHECK(readServerConfig("mock-provider on\n", "/s/config", &m, &warnings, &why) && m.mockProvider &&
              warnings.empty());
        CHECK(readServerConfig("mock-provider off\n", "/s/config", &m, &warnings, &why) && !m.mockProvider);
        CHECK(!readServerConfig("mock-provider yes\n", "/s/config", &m, &warnings, &why) && !m.mockProvider);
        CHECK(has(why, "mock-provider yes is neither on"));
    }
    // retire-at-idle: not given, the default harnesses (server/drivers.h); a list; none; a bad name refused.
    {
        ServerSettings r;
        CHECK(readServerConfig("# nothing yet\n", "/s/config", &r, &warnings, &why) && !r.retireAtIdle);
        CHECK(readServerConfig("retire-at-idle codex fake\n", "/s/config", &r, &warnings, &why) && r.retireAtIdle &&
              (*r.retireAtIdle == std::vector<std::string>{"codex", "fake"}) && warnings.empty());
        ServerSettings n;
        CHECK(readServerConfig("retire-at-idle none\n", "/s/config", &n, &warnings, &why) && n.retireAtIdle &&
              n.retireAtIdle->empty());
        ServerSettings bad;
        CHECK(!readServerConfig("retire-at-idle Codex\n", "/s/config", &bad, &warnings, &why));
        CHECK(has(why, "retire-at-idle Codex is not a harness name"));
    }
    CHECK(readServerConfig("port 9\n", "/s/config", &s, &warnings, &why));
    CHECK(warnings.size() == 1 && has(warnings[0], "/s/config line 1:"));
    CHECK(!readServerConfig("\nport\n", "/s/config", &s, &warnings, &why));   // malformed, whatever the key: an error
    CHECK(warnings.empty() && has(why, "/s/config line 2:") && has(why, "no value"));
    CHECK(!readServerConfig("machine a\nmachine b\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "/s/config line 2:") && has(why, "set again"));
    // machine: this machine's name in the fleet, a host name.
    CHECK(readServerConfig("machine studio\n", "/s/config", &s, &warnings, &why) && s.machine == "studio");
    CHECK(!readServerConfig("machine me@studio\n", "/s/config", &s, &warnings, &why) && has(why, "not a host name"));
    CHECK(s.machine.empty());

    // dashboard: none by default; one line each, `<url> <name>`, kept in order, the name the rest of the line.
    CHECK(readServerConfig("machine studio\n", "/s/config", &s, &warnings, &why) && s.dashboards.empty());
    CHECK(readServerConfig("dashboard http://100.64.0.10:8080/ Dashboard\n", "/s/config", &s, &warnings, &why));
    CHECK((warnings.empty() && s.dashboards == std::vector<sync::Dashboard>{{"Dashboard", "http://100.64.0.10:8080/"}}));
    CHECK(readServerConfig("dashboard https://b.example/x Build farm\n# a note\ndashboard http://a:1/ Dashboard\n"
                           "dashboard http://c:2/  Third  one \n", "/s/config", &s, &warnings, &why));
    CHECK(s.dashboards == (std::vector<sync::Dashboard>{{"Build farm", "https://b.example/x"},
                              {"Dashboard", "http://a:1/"}, {"Third  one", "http://c:2/"}}));
    // Server config and the window use the same address check. Keep the exact spelling of local and remote links.
    for (const std::string url : {"http://localhost:80", "https://[::1]:65535/a%20b?x=1#today",
                                  "http://127.0.0.1/", "http://0x7f.example/", "https://[2001:db8::1]/",
                                  "http://build-farm.local./", "https://example.org?x=1"}) {
        CHECK(readServerConfig("dashboard " + url + " A\n", "/s/config", &s, &warnings, &why));
        CHECK(sync::boardAddress(s.dashboards) == url);
    }
    for (const std::string url : {"file:///tmp/a", "data:text/plain,x", "//local", "http://?q", "https://#f",
                                  "https://user@host", "https://a..b", "http://[bad]", "http://::1/",
                                  "http://[fe80::1%en0]/", "http://[fe80::1%25en0]/",
                                  "http://0177.0.0.1/", "http://0x7f.1/", "http://0x7f000001/",
                                  "http://build.123/", "https://site.0XCAFE./", "http://127.1/",
                                  "http://999.0.0.1/", "https://a:", "https://a:0", "http://a:65536",
                                  "http://a:9x", "http://a\\b", "https://a/invalid%2"}) {
        CHECK(!readServerConfig("machine studio\ndashboard " + url + " A\ndashboard https://b B\n",
                                "/s/config", &s, &warnings, &why));
        CHECK(has(why, "/s/config line 2:") && !has(why, url));
        CHECK(s.machine == "studio" && s.dashboards.size() == 1 && sync::boardAddress(s.dashboards) == "https://b");
        CHECK(sync::boardAddress({{"A", url}, {"B", "https://b"}}) == "https://b");
    }
    CHECK(readServerConfig("dashboard id=sprint https://board.test/ Work queue\n"
                           "dashboard https://other.test/ Dashboard id=plain\n", "/s/config", &s, &warnings, &why));
    CHECK((s.dashboards == std::vector<sync::Dashboard>{{"Work queue", "https://board.test/", "sprint"},
        {"Dashboard id=plain", "https://other.test/"}}));
    CHECK(!readServerConfig("dashboard id= https://plain.test/ Name\n", "/s/config", &s, &warnings, &why));
    CHECK(!readServerConfig("dashboard id=x/y https://plain.test/ Name\n", "/s/config", &s, &warnings, &why));
    CHECK(!readServerConfig("dashboard id=work https://first.test/ Name\ndashboard https://other.test/ work\n",
        "/s/config", &s, &warnings, &why) && has(why, "given twice"));
    // Each bad line is an error naming its line, and the good lines stand.
    CHECK(!readServerConfig("dashboard http://a:1/\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "/s/config line 1:") && has(why, "dashboard <url> <name>") && s.dashboards.empty());
    CHECK(!readServerConfig("dashboard ftp://a/ A\ndashboard http://b:1/ B\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "line 1:") && has(why, "not http:// or https://"));
    CHECK((s.dashboards == std::vector<sync::Dashboard>{{"B", "http://b:1/"}}));
    CHECK(!readServerConfig("dashboard http:// A\n", "/s/config", &s, &warnings, &why) && has(why, "no host"));
    CHECK(!readServerConfig("dashboard http://a:1/ A\ndashboard http://b:1/ A\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "line 2:") && has(why, "given twice") && s.dashboards.size() == 1);
    CHECK(!readServerConfig("dashboard http://a:1/ " + std::string(sync::kDashboardNameMax + 1, 'n') + "\n",
        "/s/config", &s, &warnings, &why) && has(why, "1 to 64 bytes"));
    CHECK(!readServerConfig("dashboard http://a:1/ A\x01" "B\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "control character"));
    CHECK(!readServerConfig("dashboard http://a/" + std::string(sync::kDashboardUrlMax, 'x') + " A\n", "/s/config", &s,
        &warnings, &why) && has(why, "longer than"));
    std::string many;
    for (std::size_t i = 0; i <= sync::kDashboardsMax; ++i)
        many += "dashboard http://h:1/ D" + std::to_string(i) + "\n";
    CHECK(!readServerConfig(many, "/s/config", &s, &warnings, &why) && has(why, "more than 16 dashboards"));
    CHECK(s.dashboards.size() == sync::kDashboardsMax);

    // The server's machine: the config's, else the host name cut short; none when gethostname failed. An instance's
    // machine matches it in any case, and never an empty one.
    CHECK(serverMachine("studio", "Mac-Studio-2.local") == "studio");
    CHECK(serverMachine("", "Mac-Studio.local") == "Mac-Studio");
    CHECK(serverMachine("", "").empty());
    CHECK(sameMachine("studio", "studio") && sameMachine("Studio", "STUDIO"));
    CHECK(!sameMachine("studio", "studio-2") && !sameMachine("", "") && !sameMachine("studio", ""));
    // The full host name matches too, in any case: an instance may name `studio.local` or `studio`.
    CHECK(sameMachine("studio.local", "studio", "studio.local"));
    CHECK(sameMachine("Studio.Local", "studio", "studio.local"));
    CHECK(sameMachine("studio", "studio", "studio.local") && !sameMachine("studio.lan", "studio", "studio.local"));
    CHECK(!sameMachine("studio.local", "studio") && !sameMachine("", "studio", "") && !sameMachine("x", "", ""));

    // The logins: under HOME, whatever --dir says.
    CHECK(accountsDir("/h") == "/h/.nexus/server/accounts" && accountsDir("/h//") == "/h/.nexus/server/accounts");

    // The sandbox's tools: beside the server, from its own path only; nothing from a path that is not absolute.
    CHECK(sandboxBinOf("/opt/nexus/build/nexus-server") == "/opt/nexus/build/sandbox");
    CHECK(sandboxBinOf("/nexus-server") == "/sandbox");
    CHECK(sandboxBinOf("").empty() && sandboxBinOf("nexus-server").empty() && sandboxBinOf("build/nexus-server").empty());
    CHECK(sandboxBinOf("/opt/nexus/build/").empty());
    // The one program inside the macOS application: its helpers (and the sandbox among them) are in bin/ beside
    // Nexus.app, in a placed build and (through the tree's bin -> . link) in a build tree; bin/nexus's are beside it.
    CHECK(helperDirOf("/h/.nexus/server/builds/abc/Nexus.app/Contents/MacOS/Nexus") == "/h/.nexus/server/builds/abc/bin");
    CHECK(helperDirOf("/opt/nexus/build/Nexus.app/Contents/MacOS/Nexus") == "/opt/nexus/build/bin");
    // A build tree whose bundle folder kept an older case (macOS's case-insensitive disk): the same application.
    CHECK(helperDirOf("/opt/nexus/build/nexus.app/Contents/MacOS/Nexus") == "/opt/nexus/build/bin");
    CHECK(helperDirOf("/srv/builds/abc/bin/nexus") == "/srv/builds/abc/bin");
    CHECK(helperDirOf("/srv/builds/abc/bin/nexus-server") == "/srv/builds/abc/bin");
    CHECK(helperDirOf("/opt/nexus/build/nexus") == "/opt/nexus/build");
    CHECK(helperDirOf("/Applications/Other.app/Contents/MacOS/Nexus") == "/Applications/Other.app/Contents/MacOS");
    CHECK(helperDirOf("").empty() && helperDirOf("Nexus.app/Contents/MacOS/Nexus").empty() &&
          helperDirOf("/opt/x/").empty());
    CHECK(sandboxBinOf("/b/Nexus.app/Contents/MacOS/Nexus") == "/b/bin/sandbox");
    // What a server process the server starts runs: this program with the server word.
    CHECK((serverCommand("/b/Nexus.app/Contents/MacOS/Nexus") ==
           std::vector<std::string>{"/b/Nexus.app/Contents/MacOS/Nexus", "server"}));
    CHECK(std::string(kSandboxBinVariable) == "NEXUS_SANDBOX_BIN");
}

} // namespace

// An AI's memory (docs/accounts.md, "Where an AI's memory lives"): one directory per AI, whatever its account; ais.json's
// "memory" when it names one, else nexus's own place under HOME. The Claude and RPC drivers are given it.
void memory() {
    CHECK(aiMemoryDir("/Users/me", nullptr, "rowan") == "/Users/me/.nexus/server/ais/rowan/memory");
    CHECK(aiMemoryDir("/Users/me/", nullptr, "rowan") == "/Users/me/.nexus/server/ais/rowan/memory");
    CHECK(aiMemoryDir("", nullptr, "rowan").empty() && aiMemoryDir("rel", nullptr, "rowan").empty());
    CHECK(aiMemoryDir("/Users/me", nullptr, "../x").empty());
    accounts::Registry r;
    accounts::AI rowan{"rowan", {"work", "home"}, "work"};
    rowan.memory = "/Volumes/nova/ai/rowan/memory";
    r.ais = {rowan, accounts::AI{"emma", {"work"}, "work"}};
    CHECK(aiMemoryDir("/Users/me", &r, "rowan") == "/Volumes/nova/ai/rowan/memory");
    CHECK(aiMemoryDir("/Users/me", &r, "emma") == "/Users/me/.nexus/server/ais/emma/memory");
    // The same whatever the account: the account is no part of it.
    std::vector<std::string> onWork{"/node", "/main.js", "--account", "work"};
    std::vector<std::string> onHome{"/node", "/main.js", "--account", "home"};
    addMemoryDir(&onWork, "claude", aiMemoryDir("/Users/me", &r, "rowan"));
    addMemoryDir(&onHome, "claude", aiMemoryDir("/Users/me", &r, "rowan"));
    CHECK(onWork.size() == 6 && onWork[4] == "--memory-dir" && onWork[5] == "/Volumes/nova/ai/rowan/memory");
    CHECK(onHome[4] == onWork[4] && onHome[5] == onWork[5]);
    // Given again, replaced, never twice. The RPC drivers take it too: their shell writes it (Johnny, 2026-12-02).
    addMemoryDir(&onWork, "claude", "/elsewhere");
    CHECK(onWork.size() == 6 && onWork[5] == "/elsewhere");
    for (const char* harness : {"codex", "grok", "antigravity", "muse"}) {
        std::vector<std::string> rpc{"/py", "-m", "nexus_rpc.driver", harness};
        addMemoryDir(&rpc, harness, "/m");
        CHECK(rpc.size() == 6 && rpc[4] == "--memory-dir" && rpc[5] == "/m");
    }
    // A harness that takes none, an empty directory or no command: nothing added.
    std::vector<std::string> codex{"/py", "-m", "nexus_rpc.driver", "codex"};
    addMemoryDir(&codex, "fleet", "/m");
    CHECK(codex.size() == 4);
    std::vector<std::string> none;
    addMemoryDir(&none, "claude", "/m");
    CHECK(none.empty());
    addMemoryDir(&codex, "claude", "");
    CHECK(codex.size() == 4);
}

// The layout from before ~/.nexus/server is refused, never moved: each of its paths alone refuses, naming every path
// found, the release that still moves it and the move by hand; the current layout (and an explicit --dir, with no
// top) passes. `exists` is a set: no files.
void oldLayout() {
    const std::string top = "/home/me/.nexus";
    const std::string dir = top + "/server";
    std::set<std::string> disk{top + "/client", top + "/client/config", dir, dir + "/store", dir + "/config",
                               dir + "/drivers", dir + "/server.log", dir + "/server.sock"};
    const auto on = [&disk](const std::string& path) { return disk.count(path) != 0; };
    CHECK(oldLayoutRefusal(top, dir, on).empty());
    CHECK(oldLayoutRefusal("", "/elsewhere", [](const std::string&) { return true; }).empty());
    for (const std::string& old : {top + "/store", top + "/drivers", top + "/config", top + "/server.log",
                                   top + "/server.sock", dir + "/.migrating"}) {
        disk.insert(old);
        const std::string why = oldLayoutRefusal(top, dir, on);
        CHECK(has(why, "(" + old + ")") && has(why, "old layout") && has(why, "0.2.17") && has(why, "into " + dir));
        disk.erase(old);
    }
    disk.insert(top + "/store");
    disk.insert(top + "/config");
    const std::string both = oldLayoutRefusal(top, dir, on);
    CHECK(has(both, "(" + top + "/store, " + top + "/config)") && both.find('\n') == std::string::npos);
}

// One home (docs/one-home.md): every AI's home is <home_root>/<name>, the root one value (ais.json "home_root", else
// ~/nexus), never in ~/.nexus; the old homes the AI said it is done with are no longer granted; a nexus session's notes
// in the AI's own Cairn store are the session nexus-<id>.
void oneHome() {
    CHECK(aiHomeRoot("/Users/me", nullptr) == "/Users/me/nexus");
    CHECK(aiHomeRoot("/Users/me/", nullptr) == "/Users/me/nexus");
    CHECK(aiHomeRoot("", nullptr).empty() && aiHomeRoot("rel", nullptr).empty());
    CHECK(aiHomeDir("/Users/me", nullptr, "emma") == "/Users/me/nexus/emma");
    CHECK(aiHomeDir("/Users/me", nullptr, "../x").empty() && aiHomeDir("", nullptr, "emma").empty());
    accounts::Registry r;
    r.homeRoot = "/Volumes/nexus/homes/";
    CHECK(aiHomeRoot("/Users/me", &r) == "/Volumes/nexus/homes/");
    CHECK(aiHomeDir("/Users/me", &r, "emma") == "/Volumes/nexus/homes/emma");
    // The root is never HOME, above it, or in ~/.nexus: "nexus" and ".nexus" are different places.
    CHECK(homeRootRefusal("/Users/me/nexus", "/Users/me").empty());
    CHECK(homeRootRefusal("/Users/me/nexus/", "/Users/me/").empty());
    CHECK(!homeRootRefusal("/Users/me", "/Users/me").empty());
    CHECK(!homeRootRefusal("/Users", "/Users/me").empty());
    CHECK(!homeRootRefusal("/", "/Users/me").empty());
    CHECK(!homeRootRefusal("nexus", "/Users/me").empty());
    CHECK(homeRootRefusal("/Users/me/.nexus", "/Users/me").find("~/.nexus") != std::string::npos);
    CHECK(homeRootRefusal("/Users/me/.nexus/server/homes", "/Users/me").find("~/.nexus") != std::string::npos);
    CHECK(homeRootRefusal("/Users/me/.nexusish", "/Users/me").empty());
    // Old homes still granted: the file's list less the lines the AI wrote, compared whole.
    const std::vector<std::string> old{"/Users/me/emma-working", "/Users/me/NexusWorkspaces/emma"};
    CHECK(oldHomesGranted(old, "") == old);
    CHECK(oldHomesGranted(old, "  /Users/me/emma-working/  \n") ==
          std::vector<std::string>{"/Users/me/NexusWorkspaces/emma"});
    CHECK(oldHomesGranted(old, "/Users/me/emma-working\n/Users/me/NexusWorkspaces/emma").empty());
    CHECK(oldHomesGranted(old, "/Users/me/emma\n/Users/me/emma-working/sub\n/elsewhere\n") == old);
    CHECK(oldHomesGranted({}, "/Users/me/emma-working").empty());
    // The AI's own Cairn store, and the session's name in it.
    CHECK(aiCairnsDir(nullptr, "emma").empty() && aiCairnsDir(&r, "emma").empty());
    accounts::AI emma{"emma", {}, ""};
    emma.cairns = "/Users/me/nexus/emma/cairns";
    r.ais = {emma};
    CHECK(aiCairnsDir(&r, "emma") == "/Users/me/nexus/emma/cairns");
    CHECK(cairnSessionName(42) == "nexus-42");
}

// No memory (docs/one-home.md, "No memory"): "memory": false for an AI, or at the top of ais.json for every AI that does
// not say otherwise, gives its driver --no-memory and no directory; the default, and "memory": true, give one.
void noMemory() {
    accounts::Registry r;
    accounts::AI claude{"Claude", {"work"}, "work"};
    accounts::AI kept{"kept", {"work"}, "work"};
    kept.memory = "/Users/me/nexus/kept/working-memory";
    r.ais = {claude, kept};
    auto told = [&](const std::string& name, const std::string& harness = "claude") {
        std::vector<std::string> c{"/node", "/main.js", "--account", "work"};
        addMemory(&c, harness, "/Users/me", &r, name);
        return std::vector<std::string>(c.begin() + 4, c.end());
    };
    // A new install: each AI has an empty memory directory of its own (it may use it or not).
    CHECK(r.memoryOn("Claude"));
    CHECK((told("Claude") == std::vector<std::string>{"--memory-dir", "/Users/me/.nexus/server/ais/Claude/memory"}));
    r.ais[0].memoryOn = false;
    CHECK((told("Claude") == std::vector<std::string>{"--no-memory"}));
    // Every harness's driver takes it (drivers/rpc driver.py --no-memory), and --read-dir for its old homes; a harness
    // no driver of which takes a memory directory is told neither.
    for (const char* harness : {"claude", "codex", "grok", "antigravity", "muse"}) {
        CHECK((told("Claude", harness) == std::vector<std::string>{"--no-memory"}));
        CHECK(takesNoMemory(harness) && takesReadDirs(harness));
    }
    CHECK(told("Claude", "other").empty());
    CHECK(!takesNoMemory("other") && !takesReadDirs("other") && !takesNoMemory("") && !takesReadDirs("Codex"));
    r.ais[0].memoryOn.reset();
    r.memoryDefault = false;
    CHECK((told("Claude") == std::vector<std::string>{"--no-memory"}));
    // A directory named, or "memory": true, is on whatever the top says.
    CHECK((told("kept") == std::vector<std::string>{"--memory-dir", "/Users/me/nexus/kept/working-memory"}));
    r.ais[0].memoryOn = true;
    CHECK((told("Claude") == std::vector<std::string>{"--memory-dir", "/Users/me/.nexus/server/ais/Claude/memory"}));
    // Off replaces a --memory-dir the drivers file's line gives, and is said once.
    r.ais[0].memoryOn = false;
    std::vector<std::string> c{"/node", "/main.js", "--memory-dir", "/x"};
    addMemory(&c, "claude", "/Users/me", &r, "Claude");
    addMemory(&c, "claude", "/Users/me", &r, "Claude");
    CHECK((c == std::vector<std::string>{"/node", "/main.js", "--no-memory"}));
}

// How many sub-agents an AI runs at once (docs/accounts.md, "How many sub-agents an AI runs"): every real harness's
// driver is given --max-subagents, 1024 unless ais.json says, the AI's own value over the file's; a value the command
// gives already is replaced, once.
void maxSubagents() {
    accounts::Registry r;
    accounts::AI claude{"Claude", {"work"}, "work"};
    r.ais = {claude};
    auto told = [&](const std::string& name, const std::string& harness, const accounts::Registry* reg) {
        std::vector<std::string> c{"/node", "/main.js", "--account", "work"};
        addMaxSubagents(&c, harness, reg, name);
        return std::vector<std::string>(c.begin() + 4, c.end());
    };
    CHECK(accounts::kDefaultMaxSubagents == 1024);
    for (const char* harness : {"claude", "codex", "grok", "antigravity", "muse"}) {
        CHECK(takesMaxSubagents(harness));
        CHECK((told("Claude", harness, &r) == std::vector<std::string>{"--max-subagents", "1024"}));
        CHECK((told("Claude", harness, nullptr) == std::vector<std::string>{"--max-subagents", "1024"}));
    }
    CHECK(told("Claude", "other", &r).empty() && !takesMaxSubagents("other") && !takesMaxSubagents(""));
    r.maxSubagentsDefault = 12;
    CHECK(r.maxSubagents("Claude") == 12 && r.maxSubagents("nobody") == 12);
    CHECK((told("Claude", "codex", &r) == std::vector<std::string>{"--max-subagents", "12"}));
    r.ais[0].maxSubagents = 64;
    CHECK(r.maxSubagents("Claude") == 64);
    CHECK((told("Claude", "grok", &r) == std::vector<std::string>{"--max-subagents", "64"}));
    std::vector<std::string> c{"/node", "/main.js", "--max-subagents", "3"};
    addMaxSubagents(&c, "claude", &r, "Claude");
    addMaxSubagents(&c, "claude", &r, "Claude");
    CHECK((c == std::vector<std::string>{"/node", "/main.js", "--max-subagents", "64"}));
}

void pushGuard() {
    const std::string place = "/home/me/.nexus/server/push-guard";
    CHECK(pushGuardNotice(place, [](const std::string&) { return true; }).empty());
    const std::string said = pushGuardNotice(place, [&](const std::string& p) { return p != place; });
    CHECK(has(said, "no push guard is installed at " + place) && has(said, "git-hooks/"));
    CHECK(said.find('\n') == std::string::npos);
}

int main() {
    pushGuard();
    home();
    oldLayout();
    memory();
    oneHome();
    noMemory();
    maxSubagents();
    serverConfig();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("home_test: all checks passed\n");
    return 0;
}
