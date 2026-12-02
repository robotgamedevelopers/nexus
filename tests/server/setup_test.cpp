// Unit tests of setup's text and decisions (src/server/setup.h): the record, the drivers file, ctest's summary and the
// build tree's refusals. No real time, sockets, network or processes.
//
// Usage: setup_test <group>

#include <cstdio>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "server/driver_table.h"
#include "server/setup.h"
#include "wsl_version.h"

using namespace nexus::server;
using namespace nexus::server::setup;
using nexus::isWsl1;
namespace accounts = nexus::accounts;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
std::string joined(const std::vector<std::string>& lines) {
    std::string all;
    for (const std::string& line : lines) all += line + "\n";
    return all;
}

void record() {
    const Record r{"ab12", "claude", "main", "/Users/me/NexusWorkspaces/claude"};
    Record back;
    CHECK(readRecord(recordText(r), &back));
    CHECK(back.build == r.build && back.harness == r.harness && back.account == r.account &&
          back.workspace == r.workspace);
    // A workspace with spaces reads back whole.
    const Record spaced{"ab12", "codex", "work", "/Users/me/My Work"};
    CHECK(readRecord(recordText(spaced), &back) && back.workspace == "/Users/me/My Work");
    // Cut short, another header, a missing field: not a record.
    CHECK(!readRecord("nexus-setup 1\nbuild ab12\n", &back));
    CHECK(!readRecord("nexus-build 1\nend\n", &back));
    CHECK(!readRecord("nexus-setup 1\nbuild ab12\nharness claude\naccount main\nend\n", &back));
}

void drivers() {
    Options o;
    const DriverPaths p{"/h/.nexus/server/venv/bin/python", "/opt/homebrew/bin/node",
                        "/h/.nexus/server/current/drivers/claude/dist/src/main.js", ""};
    const std::string text = driversText(o, "/h/NexusWorkspaces/claude", p);
    // The server reads it: one primary conversation for claude on main, its driver through the launcher.
    const DriverTable t = parseDriverTable(text, "/h");
    CHECK(t.errors.empty());
    CHECK(t.primary && t.primary->harness == "claude" && t.primary->account == "main" &&
          t.primary->cwd == "/h/NexusWorkspaces/claude");
    CHECK(t.primaryDrivers.count("claude") == 1);
    const auto& cmd = t.primaryDrivers.at("claude");
    CHECK(cmd.size() == 8 && cmd[0] == p.python && cmd[3] == "nexus_policy" && cmd[4] == "primary-driver" &&
          cmd[6] == p.node && cmd[7] == p.claudeMain);
    CHECK(t.drivers.count("claude") == 1 && has(text, "--account main"));
    CHECK(t.signins.empty());

    // Another harness: the RPC driver with its program, and its sign-in helper.
    o.harness = "codex";
    o.account = "work";
    const DriverPaths q{"/h/v/bin/python", "", "", "/usr/local/bin/codex"};
    const DriverTable c = parseDriverTable(driversText(o, "/h/w", q), "/h");
    CHECK(c.errors.empty());
    CHECK(c.primary && c.primary->harness == "codex" && c.primary->account == "work");
    CHECK(c.signins.count("codex") == 1 && c.signins.at("codex").back() == "/usr/local/bin/codex");
    CHECK(c.drivers.count("codex") == 1);

    // A path with a space: the primary lines (JSON) still read, the space-split driver line is left out.
    o.harness = "claude";
    const DriverPaths spaced{"/Users/My Name/.nexus/server/venv/bin/python", "/opt/homebrew/bin/node",
                             "/Users/My Name/.nexus/server/current/drivers/claude/dist/src/main.js", ""};
    const DriverTable sp = parseDriverTable(driversText(o, "/Users/My Name/NexusWorkspaces/claude", spaced), "/h");
    CHECK(sp.errors.empty());
    CHECK(sp.primary && sp.primary->cwd == "/Users/My Name/NexusWorkspaces/claude");
    CHECK(sp.primaryDrivers.at("claude")[0] == spaced.python);
    CHECK(sp.drivers.empty());

    // The Mock provider (docs/setup.md, "Testing without an AI account"): its driver and its sign-in are verbs of the
    // placed program, with no launcher; the primary's replies name it Mock (or its --name), an added AI's its own.
    o.harness = "mock";
    o.account = "mock";
    const DriverPaths m{"/h/v/bin/python", "", "", "/h/.nexus/server/current/bin/nexus-server"};
    const DriverTable mk = parseDriverTable(driversText(o, "/h/w", m), "/h");
    CHECK(mk.errors.empty());
    CHECK(mk.primary && mk.primary->harness == "mock" && mk.primary->account == "mock");
    CHECK((mk.primaryDrivers.at("mock") == std::vector<std::string>{m.binary, "mock-driver", "--ai", "Mock"}));
    CHECK((mk.drivers.at("mock") == std::vector<std::string>{m.binary, "mock-driver", "--ai", "{ai}", "--account",
                                                              "mock"}));
    CHECK((mk.signins.at("mock") == std::vector<std::string>{m.binary, "mock-signin"}));
    // Seeded from it, the Mock account is shown as mock@localhost, never a real address.
    const accounts::Registry seeded = accountsFromDrivers(mk, "");
    CHECK(seeded.account("mock") != nullptr && seeded.account("mock")->email == "mock@localhost");
    // --auto-sign-in: the sign-in completes with no click; --name: the primary's replies use it.
    o.autoSignIn = true;
    o.name = "Ida";
    const DriverTable ma = parseDriverTable(driversText(o, "/h/w", m), "/h");
    CHECK((ma.signins.at("mock") == std::vector<std::string>{m.binary, "mock-signin", "--auto"}));
    CHECK(ma.primaryDrivers.at("mock").back() == "Ida");
}

// The installing AI's name (docs/setup.md, "Your name"; docs/accounts.md, "An AI's name"): with --name, the drivers
// file says it (primary-name) and the server reads it as the tab's label, never as part of the conversation's
// identity; without, no line, and the tab is the harness's product. A bad primary-name line is an error, never ignored.
void name() {
    const DriverPaths p{"/h/v/bin/python", "/opt/homebrew/bin/node", "/h/main.js", "/usr/local/bin/codex"};
    Options o;
    CHECK(tabLine(o) == "tab: Claude (no name given)");
    const std::string plain = driversText(o, "/h/NexusWorkspaces/claude", p);
    CHECK(!has(plain, "primary-name"));
    const DriverTable t = parseDriverTable(plain, "/h");
    CHECK(t.errors.empty() && t.primary && t.primary->name.empty());
    o.harness = "codex";
    CHECK(tabLine(o) == "tab: ChatGPT (no name given)");
    o.harness = "antigravity";
    CHECK(tabLine(o) == "tab: Gemini (no name given)");
    o.harness = "claude";
    o.name = "Rowan";
    CHECK(tabLine(o) == "tab: Rowan");
    const std::string named = driversText(o, "/h/NexusWorkspaces/claude", p);
    CHECK(has(named, "\nprimary-name Rowan\n"));
    const DriverTable n = parseDriverTable(named, "/h");
    CHECK(n.errors.empty() && n.primary && n.primary->name == "Rowan" && n.primary->shownName() == "Rowan");
    CHECK(t.primary->shownName() == "Claude");   // check-ais's "primary conversation: Claude (claude) ..."
    // A rename keeps the conversation: the name is not in its instance.
    CHECK(n.primary->instance() == t.primary->instance());
    // A primary-name that is not a name, or a second one: an error with its line.
    const DriverTable bad = parseDriverTable(plain + "primary-name My Name\n", "/h");
    CHECK(!bad.errors.empty() && has(bad.errors.front(), "primary-name <name>"));
    const DriverTable twice = parseDriverTable(named + "primary-name Ash\n", "/h");
    CHECK(!twice.errors.empty());

    // On the command line: a name AI names take, else a usage error saying the rule; nothing runs either way.
    Context ctx;
    ctx.home = "/h";
    ctx.serverDir = "/h/.nexus/server";
    Result r;
    CHECK(command(ctx, {"--name", "My Name"}, r) == kExitUsage && has(joined(r.err), "an AI's name is 1 to 64"));
    CHECK(command(ctx, {"--name", ".hidden"}, r) == kExitUsage);
    CHECK(command(ctx, {"--name"}, r) == kExitUsage);
    CHECK(has(help(), "--name NAME"));
}

void ctest() {
    std::string why;
    CHECK(testsPassed("...\n100% tests passed, 0 tests failed out of 276\n", &why) == 276);
    CHECK(testsPassed("...\n100% tests passed out of 12\n\nTotal Test time (real) = 1 sec\n", &why) == 12);
    // A failure, nothing run, or no summary: never a pass.
    why.clear();
    CHECK(testsPassed("98% tests passed, 3 tests failed out of 150\n", &why) == 0 && !why.empty());
    why.clear();
    CHECK(testsPassed("No tests were found!!!\n", &why) == 0 && !why.empty());
    why.clear();
    CHECK(testsPassed("100% tests passed out of 0\n", &why) == 0 && has(why, "no test"));
}

void tree() {
    std::string build, source, why;
    // Not a build tree's program: an installed build, or anything else.
    CHECK(!buildTreeOf("/h/.nexus/server/builds/ab/bin/nexus-server", false, &build, &source, &why));
    CHECK(has(why, "build/nexus-server setup"));
    why.clear();
    CHECK(!buildTreeOf("/nowhere/x/Nexus.app/Contents/MacOS/Nexus", true, &build, &source, &why));
    CHECK(has(why, "CMakeCache.txt"));
    why.clear();
    CHECK(!buildTreeOf("/nowhere/x/nexus", false, &build, &source, &why) && has(why, "CMakeCache.txt"));
}

void usage() {
    Context ctx;
    ctx.home = "/h";
    ctx.serverDir = "/h/.nexus/server";
    Result r;
    CHECK(command(ctx, {"--frobnicate"}, r) == kExitUsage && !r.err.empty());
    CHECK(command(ctx, {"help"}, r) == kExitOk && !r.out.empty());
    CHECK(has(help(), "--dry-run") && has(help(), "--no-login-item"));
    // --auto-sign-in is the Mock's alone: refused for a real provider before any step.
    CHECK(command(ctx, {"--auto-sign-in"}, r) == kExitUsage && has(joined(r.err), "--harness mock"));
    CHECK(has(help(), "--harness mock") && has(help(), "--auto-sign-in"));

    // A directory whose socket path does not fit is refused before any step runs (no port is called).
    Context deep = ctx;
    deep.serverDir = "/h/" + std::string(120, 'd');
    Ports none;
    Options o;
    CHECK(run(deep, o, none, r) == kExitUsage && has(joined(r.err), "longer than a Unix socket"));
}

// Windows needs WSL2 (src/wsl_version.h): WSL1's kernel release is told from WSL2's and a Linux machine's, and setup
// inside WSL1 is refused before any step, with the fix named (no port is called: they are all empty).
void wsl1() {
    CHECK(isWsl1("4.4.0-26100-Microsoft"));
    CHECK(isWsl1("4.4.0-19041-Microsoft\n"));
    CHECK(!isWsl1("6.6.87.2-microsoft-standard-WSL2"));
    CHECK(!isWsl1("5.15.153.1-microsoft-standard-WSL2\n"));
    CHECK(!isWsl1("6.8.0-49-generic"));
    CHECK(!isWsl1(""));

    Context ctx;
    ctx.home = "/home/kim";
    ctx.serverDir = "/home/kim/.nexus/server";
    ctx.wsl = true;
    ctx.wsl1 = true;
    ctx.distro = "Ubuntu";
    Ports none;
    Options o;
    o.window = "C:\\src\\nexus\\build\\Release\\nexus.exe";
    Result r;
    CHECK(run(ctx, o, none, r) == kExitRefused);
    CHECK(r.err.size() == 1 && has(joined(r.err), "WSL2") && has(joined(r.err), "wsl --set-version Ubuntu 2"));
    CHECK(r.out.empty());
    // A dry run is refused the same way, and an unknown distribution is named as a placeholder.
    o.dryRun = true;
    ctx.distro.clear();
    CHECK(run(ctx, o, none, r) == kExitRefused && has(joined(r.err), "wsl --set-version <distro> 2"));
}

// macOS: setup's login items load only into the person's own desktop (Aqua) session, so outside it setup is refused
// before anything is written, naming both ways on; --no-login-item asks nothing. The launchctl runner is the fake
// below (no launchctl runs), and every other port is empty, so a step past the check that reached one would throw.
void desktop() {
    Context ctx;
    ctx.home = "/nowhere-h";
    ctx.serverDir = "/nowhere-h/.nexus/server";
    ctx.self = "/nowhere-h/build/Nexus.app/Contents/MacOS/Nexus";
    ctx.macos = true;
    std::string session = "Background";
    std::vector<std::vector<std::string>> asked;
    Ports ports;
    ports.run = [&](const std::vector<std::string>& argv, const std::string&, bool) {
        asked.push_back(argv);
        return argv == std::vector<std::string>{"/bin/launchctl", "managername"} ? Run{0, session + "\n"} : Run{1, ""};
    };
    Options o;
    Result r;
    // Over ssh (Background): refused, exit 3, nothing written or done, both ways on named.
    CHECK(run(ctx, o, ports, r) == kExitRefused);
    CHECK(asked.size() == 1 && asked[0] == (std::vector<std::string>{"/bin/launchctl", "managername"}));
    CHECK(r.out.empty() && r.err.size() == 1);
    CHECK(has(joined(r.err), "desktop session") && has(joined(r.err), "\"Background\""));
    CHECK(has(joined(r.err), "--no-login-item") && has(joined(r.err), "/nowhere-h/.nexus/server/current/Nexus.app"));
    // A dry run is refused the same way: it would fail at the login items.
    o.dryRun = true;
    CHECK(run(ctx, o, ports, r) == kExitRefused && has(joined(r.err), "desktop session"));
    o.dryRun = false;
    // launchctl that does not answer: refused.
    ports.run = [&](const std::vector<std::string>& argv, const std::string&, bool) {
        asked.push_back(argv);
        return Run{-1, ""};
    };
    CHECK(run(ctx, o, ports, r) == kExitRefused && has(joined(r.err), "desktop session"));
    // In the desktop session (Aqua): past the check, to the next one (this is not a build tree).
    ports.run = [&](const std::vector<std::string>& argv, const std::string&, bool) {
        asked.push_back(argv);
        return Run{0, "Aqua\n"};
    };
    asked.clear();
    CHECK(run(ctx, o, ports, r) == kExitRefused && asked.size() == 1 && !has(joined(r.err), "desktop session") &&
          has(joined(r.err), "CMakeCache.txt"));
    // --no-login-item: nothing asked of launchctl, and no refusal for the session.
    session = "Background";
    ports.run = [&](const std::vector<std::string>& argv, const std::string&, bool) {
        asked.push_back(argv);
        return Run{0, session + "\n"};
    };
    asked.clear();
    o.loginItem = false;
    CHECK(run(ctx, o, ports, r) == kExitRefused && asked.empty() && !has(joined(r.err), "desktop session") &&
          has(joined(r.err), "CMakeCache.txt"));
    // Linux: no such check.
    o.loginItem = true;
    ctx.macos = false;
    ctx.self = "/nowhere-h/build/nexus";
    CHECK(run(ctx, o, ports, r) == kExitRefused && asked.empty() && !has(joined(r.err), "desktop session"));
}

} // namespace

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "";
    if (group == "record") record();
    else if (group == "drivers") drivers();
    else if (group == "ctest") ctest();
    else if (group == "tree") tree();
    else if (group == "usage") usage();
    else if (group == "name") name();
    else if (group == "wsl1") wsl1();
    else if (group == "desktop") desktop();
    else {
        std::fprintf(stderr, "usage: setup_test record|drivers|ctest|tree|usage|name|wsl1|desktop\n");
        return 2;
    }
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
