// Unit tests of setup's text and decisions (src/server/setup.h): the record, the drivers file, ctest's summary and the
// build tree's refusals. No real time, sockets, network or processes.
//
// Usage: setup_test <group>

#include <algorithm>
#include <cstdio>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <sstream>
#include <sys/wait.h>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "accounts/registry.h"
#include "server/driver_table.h"
#include "server/setup.h"
#include "server/sha256.h"
#include "model.h"
#include "sync/sessions.h"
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
                        "/h/.nexus/server/current/drivers/claude/dist/src/main.js", "/h/.local/bin/claude"};
    const std::string text = driversText(o, "/h/NexusWorkspaces/claude", p);
    // The server reads it: one primary conversation for claude on main, its driver through the launcher, running the
    // person's own claude (--claude), never one the driver would bring.
    const DriverTable t = parseDriverTable(text, "/h");
    CHECK(t.errors.empty());
    CHECK(t.primary && t.primary->harness == "claude" && t.primary->account == "main" &&
          t.primary->cwd == "/h/NexusWorkspaces/claude");
    CHECK(t.primaryDrivers.count("claude") == 1);
    const auto& cmd = t.primaryDrivers.at("claude");
    CHECK(cmd.size() == 10 && cmd[0] == p.python && cmd[3] == "nexus_policy" && cmd[4] == "primary-driver" &&
          cmd[6] == p.node && cmd[7] == p.claudeMain && cmd[8] == "--claude" && cmd[9] == p.binary);
    CHECK(t.drivers.count("claude") == 1 && has(text, "--account main"));
    const auto& line = t.drivers.at("claude");
    CHECK(line.size() >= 4 && line[2] == "--claude" && line[3] == p.binary);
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

    // The Mock provider (docs/mock.md, "The Mock provider"): its driver and its sign-in are verbs of the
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

// The Claude setup names in the drivers file: it must run and be no older than the version nexus measured its walls on
// (the driver refuses an older one too: drivers/claude/src/claude.ts). Each refusal is one line with its fix.
void claude() {
    const std::string at = "/h/.local/bin/claude";
    std::string version;
    CHECK(claudeRefusal(Run{0, std::string(kMeasuredClaude) + " (Claude Code)\n"}, at, &version).empty());
    CHECK(version == kMeasuredClaude);
    CHECK(claudeRefusal(Run{0, "2.1.1000 (Claude Code)\n"}, at, &version).empty() && version == "2.1.1000");
    CHECK(claudeRefusal(Run{0, "3.0.0 (Claude Code)\n"}, at, &version).empty() && version == "3.0.0");
    version.clear();
    const std::string old = claudeRefusal(Run{0, "2.1.289 (Claude Code)\n"}, at, &version);
    CHECK(has(old, "Claude Code 2.1.322 or newer") && has(old, "is 2.1.289") && has(old, "`" + at + " update`"));
    CHECK(version.empty());
    CHECK(has(claudeRefusal(Run{0, "2.0.999\n"}, at, &version), "or newer"));
    const std::string broken = claudeRefusal(Run{127, ""}, at, &version);
    CHECK(has(broken, "exited 127") && has(broken, "claude.ai/install.sh"));
    CHECK(has(claudeRefusal(Run{-1, ""}, at, &version), "did not run"));
    for (const char* unreadable : {"", "Claude Code 2.1.322\n", "2.1\n", "2.1.322.4\n", "v2.1.322\n"})
        CHECK(has(claudeRefusal(Run{0, unreadable}, at, &version), "printed no version"));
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
    // ctest's -j: the cores this process may use, never the machine's when a mask allows fewer.
    CHECK(testJobs(64, 12) == 12);   // a container or `taskset -c 0-11` on a 64-core machine
    CHECK(testJobs(8, 0) == 8);      // macOS: no mask
    CHECK(testJobs(8, 8) == 8);
    CHECK(testJobs(4, 16) == 4);     // a mask naming offline cores
    CHECK(testJobs(-1, 6) == 6);
    CHECK(testJobs(-1, 0) == 4);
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
    CHECK(has(help(), "--dry-run") && has(help(), "--no-login-item") && has(help(), "--sandboxed"));
    // --auto-sign-in is the Mock's alone: refused for a real provider before any step.
    CHECK(command(ctx, {"--auto-sign-in"}, r) == kExitUsage && has(joined(r.err), "--harness mock"));
    // The Mock provider is for testing nexus itself: the help an installing AI reads never offers it (Glenn, 2026-12-03:
    // "A new user you should NEVER see that"; docs/mock.md).
    CHECK(!has(help(), "mock") && !has(help(), "Mock") && !has(help(), "--auto-sign-in"));

    // A directory whose socket path does not fit is refused before any step runs (no port is called).
    Context deep = ctx;
    deep.serverDir = "/h/" + std::string(120, 'd');
    Ports none;
    Options o;
    CHECK(run(deep, o, none, r) == kExitUsage && has(joined(r.err), "longer than a Unix socket"));
}

// Admin or sandboxed (docs/setup.md): the installing AI is admin by default, its drivers file's `primary-admin` line,
// so its primary conversation starts with no sandbox and unlimited; --sandboxed leaves the line out, and it is
// sandboxed and limited to its workspace. An AI added later is sandboxed, whatever the primary's line. The choice is
// the drivers file's alone: the accounts and AIs a server makes from it are the same either way, so it never writes
// or rewrites ais.json, and an admin is never on an API-billed account.
void admin() {
    const DriverPaths p{"/h/v/bin/python", "/opt/homebrew/bin/node", "/h/main.js", "/usr/local/bin/claude"};
    accounts::Registry registry;
    registry.accounts.push_back({"main", "claude"});
    const auto primaryOf = [](const DriverTable& t) {
        return nexus::sync::SessionInfo{std::string(nexus::kPrimaryChat), t.primary->harness, t.primary->account, {}, {},
                                        t.primary->instance()};
    };

    // The first AI: admin by default.
    Options o;
    CHECK(!o.sandboxed);
    const std::string asAdmin = driversText(o, "/h/NexusWorkspaces/claude", p);
    CHECK(has(asAdmin, "\nprimary-admin\n"));
    const DriverTable a = parseDriverTable(asAdmin, "/h");
    CHECK(a.errors.empty() && a.primary && a.primary->admin);
    if (!a.primary) return;
    CHECK(isAdmin(a, &registry, primaryOf(a)));
    // Never on an API-billed account, an account the files do not hold, or with no files held (deny-leaning).
    accounts::Registry api = registry;
    api.accounts.front().billing = accounts::Billing::Api;
    CHECK(!isAdmin(a, &api, primaryOf(a)));
    const accounts::Registry empty;
    CHECK(!isAdmin(a, &empty, primaryOf(a)));
    CHECK(!isAdmin(a, nullptr, primaryOf(a)));
    // A drivers file with an error, or another conversation's binding, is not the admin's.
    const DriverTable broken = parseDriverTable(asAdmin + "nonsense\n", "/h");
    CHECK(broken.primary && broken.primary->admin && !isAdmin(broken, &registry, primaryOf(a)));
    auto elsewhere = primaryOf(a);
    elsewhere.instance = "another";
    CHECK(!isAdmin(a, &registry, elsewhere));
    // A primary-admin line with words, or a second one, is an error, never read as admin.
    CHECK(!parseDriverTable(asAdmin + "primary-admin\n", "/h").errors.empty());
    CHECK(!parseDriverTable(asAdmin + "primary-admin yes\n", "/h").errors.empty());

    // The first AI when the person chose sandboxed: no line, sandboxed.
    o.sandboxed = true;
    const std::string asSandboxed = driversText(o, "/h/NexusWorkspaces/claude", p);
    CHECK(!has(asSandboxed, "primary-admin"));
    const DriverTable sb = parseDriverTable(asSandboxed, "/h");
    CHECK(sb.errors.empty() && sb.primary && !sb.primary->admin);
    if (!sb.primary) return;
    CHECK(sb.primary->instance() == a.primary->instance());   // the mark is not the conversation's identity
    CHECK(!isAdmin(sb, &registry, primaryOf(sb)));
    // The Mock's drivers file takes the same choice.
    Options mock;
    mock.harness = "mock";
    mock.account = "mock";
    CHECK(has(driversText(mock, "/h/w", p), "\nprimary-admin\n"));
    mock.sandboxed = true;
    CHECK(!has(driversText(mock, "/h/w", p), "primary-admin"));

    // A later AI: added to ais.json with no fields of its own, it is sandboxed and limited, even beside an admin primary.
    accounts::Registry later = registry;
    accounts::AI ada;
    ada.name = "ada";
    ada.accounts = {"main"};
    ada.preferred = "main";
    later.ais.push_back(ada);
    CHECK(accounts::problems(later).empty());
    CHECK(accounts::limitedFor(&later, "ada", "main") && !accounts::adminFor(&later, "ada", "main"));
    const nexus::sync::SessionInfo adaSession{"ada", "claude", "main", {}, {}, {}};
    CHECK(!isAdmin(a, &later, adaSession));
    // ais.json written back holds no admin for it.
    CHECK(!has(accounts::aisText(later), "\"admin\""));

    // ais.json is never written or rewritten by the choice: the accounts and AIs a server makes from the drivers file
    // are the same with the line or without (no AI for the primary conversation), and an ais.json already held is
    // read as it is, its AIs' marks untouched by the primary's.
    CHECK(accountsFromDrivers(a, "studio") == accountsFromDrivers(sb, "studio"));
    for (const auto& ai : accountsFromDrivers(a, "studio").ais) CHECK(!ai.admin);
    CHECK(accountsFromDrivers(a, "studio").ais.empty());
    const std::string held = accounts::aisText(later);
    accounts::Registry reread = registry;
    accounts::readAIs(held, "/h/ais.json", &reread);
    CHECK(accounts::aisText(reread) == held);
    CHECK(accounts::limitedFor(&reread, "ada", "main") && !accounts::adminFor(&reread, "ada", "main"));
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
    // Linux: no desktop session check; the login item is a systemd user unit instead. A systemctl whose user manager
    // does not answer (a container, su, a machine booted without systemd) is refused before anything is written,
    // naming --no-login-item; --no-login-item asks nothing.
    ctx.macos = false;
    ctx.self = "/nowhere-h/build/nexus";
    o.loginItem = true;
    ports.which = [](const std::string& program) {
        return program == "systemctl" ? std::string("/usr/bin/systemctl") : std::string();
    };
    Run manager{1, "Failed to connect to bus: No medium found\n"};
    ports.run = [&](const std::vector<std::string>& argv, const std::string&, bool) {
        asked.push_back(argv);
        return manager;
    };
    asked.clear();
    CHECK(run(ctx, o, ports, r) == kExitRefused && r.out.empty() && !has(joined(r.err), "desktop session"));
    CHECK(asked.size() == 1 && asked[0] == (std::vector<std::string>{"/usr/bin/systemctl", "--user", "show-environment"}));
    CHECK(has(joined(r.err), "no systemd user manager") && has(joined(r.err), "No medium found") &&
          has(joined(r.err), "--no-login-item"));
    // A dry run is refused the same way: it would fail at the login item.
    o.dryRun = true;
    CHECK(run(ctx, o, ports, r) == kExitRefused && has(joined(r.err), "no systemd user manager"));
    o.dryRun = false;
    // A user manager that answers: past the check, to the next one (this is not a build tree).
    manager = Run{0, "HOME=/nowhere-h\n"};
    asked.clear();
    CHECK(run(ctx, o, ports, r) == kExitRefused && asked.size() == 1 && !has(joined(r.err), "user manager") &&
          has(joined(r.err), "CMakeCache.txt"));
    // --no-login-item, and WSL with no systemd (no login item for the server there): nothing asked.
    manager = Run{1, ""};
    asked.clear();
    o.loginItem = false;
    CHECK(run(ctx, o, ports, r) == kExitRefused && asked.empty() && has(joined(r.err), "CMakeCache.txt"));
    o.loginItem = true;
    ctx.wsl = true;
    ctx.systemd = false;
    CHECK(run(ctx, o, ports, r) == kExitRefused && asked.empty() && has(joined(r.err), "CMakeCache.txt"));
}

// KDE Plasma's kglobalaccel, faked as the busctl calls setup makes of it: each action's key sequences, by its component
// and name, as KWin 6 ships them (Meta-` and Alt-` walk through an application's windows; Meta-~ and Alt-~ back), and
// `rm` of a file. The undo line setup prints is run through the same fake, word by word, as a shell would split it.
struct FakeKglobalaccel {
    using Keys = std::vector<std::vector<long long>>;
    std::map<std::string, Keys> keys = {
        {"kwin/Walk Through Windows of Current Application", {{0x10000060, 0, 0, 0}, {0x08000060, 0, 0, 0}}},
        {"kwin/Walk Through Windows of Current Application (Reverse)", {{0x1000007e, 0, 0, 0}, {0x0800007e, 0, 0, 0}}},
    };
    std::set<std::string> present;   // actions marked live (setShortcutKeys' SetPresent)
    bool answers = true;
    std::string refuse;              // a method that fails
    int sets = 0;                    // calls that change anything
    std::vector<std::string> methods;

    static std::string text(const Keys& k) {
        std::string out = "a(ai) " + std::to_string(k.size());
        for (const auto& s : k) {
            out += " " + std::to_string(s.size());
            for (const long long c : s) out += " " + std::to_string(c);
        }
        return out + "\n";
    }

    Run operator()(const std::vector<std::string>& argv) {
        if (argv.size() >= 3 && argv[0] == "rm" && argv[1] == "-f") {
            ++sets;
            std::remove(argv[2].c_str());
            return Run{0, ""};
        }
        // busctl --user call org.kde.kglobalaccel /kglobalaccel org.kde.KGlobalAccel METHOD SIGNATURE 4 comp action ...
        if (!answers || argv.size() < 13 || argv[1] != "--user" || argv[3] != "org.kde.kglobalaccel" || argv[7].empty())
            return Run{1, "Failed to connect to bus"};
        const std::string& method = argv[6];
        methods.push_back(method);
        if (method == refuse) return Run{1, "Call failed: refused"};
        CHECK(argv[8] == "4");
        const std::string id = argv[9] + "/" + argv[10];
        std::size_t at = 13;
        const auto readKeys = [&] {
            Keys k;
            const long long n = std::stoll(argv.at(at++));
            for (long long i = 0; i < n; ++i) {
                const long long length = std::stoll(argv.at(at++));
                std::vector<long long> s;
                for (long long j = 0; j < length; ++j) s.push_back(std::stoll(argv.at(at++)));
                k.push_back(s);
            }
            return k;
        };
        if (method == "shortcutKeys") return Run{0, text(keys.count(id) ? keys[id] : Keys{})};
        ++sets;
        if (method == "doRegister") {
            keys.emplace(id, Keys{});
            return Run{0, ""};
        }
        if (method == "unRegister") {
            keys.erase(id);
            present.erase(id);
            return Run{0, ""};
        }
        if (!keys.count(id)) return Run{0, method == "setShortcutKeys" ? "a(ai) 0\n" : ""};
        Keys wanted = readKeys();
        // A key one shortcut holds is given to no other, as kglobalaccel does.
        for (const auto& [other, held] : keys)
            if (other != id)
                for (const auto& s : held)
                    wanted.erase(std::remove(wanted.begin(), wanted.end(), s), wanted.end());
        keys[id] = wanted;
        if (method == "setShortcutKeys") {
            CHECK(argv.size() == at + 1 && argv[at] == "6");
            present.insert(id);
            return Run{0, text(wanted)};
        }
        return Run{0, ""};
    }
};

// A shell line `a b 'c d' && e` as its commands, each as its words (single quotes, and '\'' inside them).
std::vector<std::vector<std::string>> shellCommands(const std::string& line) {
    std::vector<std::vector<std::string>> commands(1);
    std::string word;
    bool inWord = false, quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (c == '\'') quoted = false;
            else word += c;
        } else if (c == '\'') {
            quoted = inWord = true;
        } else if (c == '\\' && i + 1 < line.size()) {
            word += line[++i];
            inWord = true;
        } else if (c == ' ') {
            if (inWord) commands.back().push_back(word);
            word.clear();
            inWord = false;
        } else if (c == '&' && i + 1 < line.size() && line[i + 1] == '&') {
            commands.emplace_back();
            ++i;
        } else {
            word += c;
            inWord = true;
        }
    }
    if (inWord) commands.back().push_back(word);
    return commands;
}

std::string readAll(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return "";
    std::string out;
    char buf[4096];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
    std::fclose(f);
    return out;
}

// KDE's hotkey step (kdeHotkey), against the fake kglobalaccel and a fake HOME in the test's working directory: Plasma's
// defaults lose Alt-` and Alt-~ only, Nexus's shortcut gets Alt-` and its desktop entry is written; the undo line puts
// every shortcut and file back as it was; a second run changes nothing; a KWin already moved off Alt-` is left alone;
// no kglobalaccel changes nothing; a refusal is said.
void kde() {
    namespace fs = std::filesystem;
    const std::string home = fs::absolute("setup-kde-home").string();
    fs::remove_all(home);
    fs::create_directories(home);
    const std::string file = home + "/.local/share/applications/nexus-toggle.desktop";
    const std::string toggle = home + "/.nexus/server/current/bin/nexus --toggle";
    const std::string walk = "kwin/Walk Through Windows of Current Application";
    const std::string reverse = walk + " (Reverse)";
    const std::string ours = "nexus-toggle.desktop/_launch";
    using Keys = FakeKglobalaccel::Keys;
    const long long altGrave = 0x08000060, metaGrave = 0x10000060, metaTilde = 0x1000007e;

    FakeKglobalaccel bus;
    const FakeKglobalaccel before = bus;
    const auto run = [&bus](const std::vector<std::string>& argv) {
        std::vector<std::string> words = argv;
        if (!words.empty() && words[0] == "/usr/bin/busctl") words[0] = "busctl";
        return bus(words);
    };
    KdeHotkey k = kdeHotkey("/usr/bin/busctl", home, toggle, run);
    std::fprintf(stderr, "first:\n%sundo: %s\nfail: %s\n", joined(k.did).c_str(), k.undo.c_str(), k.fail.c_str());
    CHECK(k.reached && k.fail.empty());
    CHECK(bus.keys[walk] == (Keys{{metaGrave, 0, 0, 0}}));
    CHECK(bus.keys[reverse] == (Keys{{metaTilde, 0, 0, 0}}));
    CHECK(bus.keys[ours] == (Keys{{altGrave, 0, 0, 0}}) && bus.present.count(ours));
    CHECK(bus.keys.size() == 3);   // nothing else touched
    CHECK(readAll(file) == kdeDesktopEntry(toggle));
    CHECK(has(readAll(file), "Exec=" + toggle + "\n") && has(readAll(file), "NoDisplay=true\n") &&
          has(readAll(file), "StartupNotify=false\n"));
    CHECK(k.did.size() == 3);
    CHECK(has(joined(k.did), "took Alt-` from KWin's \"Walk Through Windows of Current Application\" and Alt-~ from "
                             "\"Walk Through Windows of Current Application (Reverse)\""));
    CHECK(has(joined(k.did), "wrote " + file));
    CHECK(has(joined(k.did), "bound Alt-` in KDE to `" + toggle + "`"));
    // The undo: one line, which frees Alt-` from Nexus, gives KWin back exactly what it had, and removes the file.
    CHECK(has(k.undo, "busctl --user call org.kde.kglobalaccel /kglobalaccel org.kde.KGlobalAccel unRegister as 4 "
                      "nexus-toggle.desktop _launch Nexus 'Show or hide nexus' && "));
    CHECK(has(k.undo, "setForeignShortcutKeys 'asa(ai)' 4 kwin 'Walk Through Windows of Current Application' KWin "
                      "'Walk Through Windows of Current Application' 2 4 268435552 0 0 0 4 134217824 0 0 0"));
    CHECK(has(k.undo, "&& rm -f " + file));
    const auto commands = shellCommands(k.undo);
    CHECK(commands.size() == 4);

    // A second run: nothing changes, nothing to undo.
    const int sets = bus.sets;
    KdeHotkey again = kdeHotkey("/usr/bin/busctl", home, toggle, run);
    CHECK(again.reached && again.did.empty() && again.undo.empty() && again.fail.empty() && bus.sets == sets);

    // The undo line run: every shortcut as before setup, Nexus's gone, the file gone.
    for (const auto& argv : commands) CHECK(run(argv).code == 0);
    CHECK(bus.keys == before.keys);
    CHECK(!fs::exists(file));

    // The person had moved KWin's walk off Alt-` (and its reverse off Alt-~): KWin is left as it is.
    bus.keys[walk] = Keys{{metaGrave, 0, 0, 0}};
    bus.keys[reverse] = Keys{{metaTilde, 0, 0, 0}};
    const auto kwinBefore = std::pair{bus.keys[walk], bus.keys[reverse]};
    KdeHotkey moved = kdeHotkey("/usr/bin/busctl", home, toggle, run);
    CHECK(moved.reached && moved.fail.empty() && moved.did.size() == 2 && !has(joined(moved.did), "took"));
    CHECK((std::pair{bus.keys[walk], bus.keys[reverse]}) == kwinBefore);
    CHECK(bus.keys[ours] == (Keys{{altGrave, 0, 0, 0}}));
    CHECK(!has(moved.undo, "setForeignShortcutKeys") && has(moved.undo, "unRegister"));
    for (const auto& argv : shellCommands(moved.undo)) CHECK(run(argv).code == 0);
    CHECK(!bus.keys.count(ours) && !fs::exists(file));

    // No kglobalaccel (no Plasma session on this bus), or no busctl: nothing changed, nothing written.
    bus = before;
    bus.answers = false;
    KdeHotkey away = kdeHotkey("/usr/bin/busctl", home, toggle, run);
    CHECK(!away.reached && away.did.empty() && away.undo.empty() && away.fail.empty() && !fs::exists(file));
    bus.answers = true;
    KdeHotkey none = kdeHotkey("", home, toggle, run);
    CHECK(!none.reached && bus.methods.empty() && !fs::exists(file));

    // kglobalaccel refuses Nexus's shortcut: said, with the undo of what was done before it.
    bus = before;
    bus.refuse = "setShortcutKeys";
    KdeHotkey refused = kdeHotkey("/usr/bin/busctl", home, toggle, run);
    CHECK(refused.reached && has(refused.fail, "kglobalaccel refused setShortcutKeys"));
    CHECK(has(refused.undo, "setForeignShortcutKeys") && !has(refused.undo, "unRegister"));
    CHECK(has(refused.undo, "&& rm -f " + file));   // the entry it wrote goes too
    for (const auto& argv : shellCommands(refused.undo)) CHECK(run(argv).code == 0);
    CHECK(bus.keys[walk] == before.keys.at(walk) && !fs::exists(file));
    // Another shortcut holds Alt-` (not KWin's walk): Nexus does not get it, and that is said.
    bus = before;
    bus.keys["other/thing"] = Keys{{altGrave, 0, 0, 0}};
    KdeHotkey held = kdeHotkey("/usr/bin/busctl", home, toggle, run);
    CHECK(has(held.fail, "did not give Alt-` to nexus"));
    CHECK(bus.keys["other/thing"] == (Keys{{altGrave, 0, 0, 0}}));

    // The desktop entry's Exec, quoted where the path needs it ("Desktop Entry Specification", Exec key).
    CHECK(has(kdeDesktopEntry("/home/a b/.nexus/server/current/bin/nexus --toggle"),
              "Exec=\"/home/a b/.nexus/server/current/bin/nexus\" --toggle\n"));
    CHECK(has(kdeDesktopEntry("/home/a$b/nexus --toggle"), "Exec=\"/home/a\\\\$b/nexus\" --toggle\n"));
    CHECK(has(kdeDesktopEntry("/home/100%/nexus --toggle"), "Exec=/home/100%%/nexus --toggle\n"));
    fs::remove_all(home);
}

// The harnesses whose vendor program nexus fetches for itself (harness_fetch.py): Grok, Antigravity and Muse, by the
// drivers' Python into the server directory's harness-binaries; Claude Code, Codex and the Mock are never fetched.
void fetch() {
    for (const char* h : {"grok", "antigravity", "muse"}) CHECK(fetchesHarness(h));
    for (const char* h : {"claude", "codex", "mock", ""}) CHECK(!fetchesHarness(h));
    CHECK((fetchCommand("/h/.nexus/server/venv/bin/python", "antigravity", "/h/.nexus/server") ==
           std::vector<std::string>{"/h/.nexus/server/venv/bin/python", "-I", "-m", "nexus_rpc.harness_fetch",
                                    "antigravity", "/h/.nexus/server/harness-binaries"}));
}

// The drivers' Python (audit r2, supply): what setup installs from the network comes from policy/requirements.lock,
// each a wheel held by its sha256, and nothing else is fetched: nexus's own two packages are built with what the lock
// put there (no build isolation, which fetched an unpinned setuptools>=68 and ran it) and add no dependency of their own.
void python() {
    const std::string lock = "/src/policy/requirements.lock";
    const std::vector<std::string> recordStep = {"/s/venv/bin/python", "-I", "-S", "-c", venvRecordScript()};
    const std::vector<std::string> check = {"/s/venv/bin/python", "-I", "-c", venvCheckScript()};
    const auto uvSteps = pythonSteps("/bin/uv", "", "/s/venv", "/s/venv/bin/python", false, "/src");
    CHECK((uvSteps == std::vector<std::vector<std::string>>{
        {"/bin/uv", "venv", "--link-mode", "copy", "--no-cache", "--prompt", "venv", "--python", "3.12", "/s/venv"},
        {"/bin/uv", "pip", "install", "--link-mode", "copy", "--no-cache", "--python", "/s/venv/bin/python",
         "--require-hashes", "--only-binary", ":all:", "-r", lock},
        {"/bin/uv", "pip", "install", "--link-mode", "copy", "--no-cache", "--python", "/s/venv/bin/python",
         "--no-build-isolation", "--no-deps", "/src/policy", "/src/drivers/rpc"},
        recordStep,
        check}));
    // Every uv step copies and keeps no cache past itself: with uv's Linux default (hard links into its cache) a
    // write to the live venv is a write to the cache, and the next venv built from it would carry it.
    for (const auto& step : uvSteps) {
        if (step[0] != "/bin/uv") continue;
        const auto mode = std::find(step.begin(), step.end(), "--link-mode");
        CHECK(mode != step.end() && mode + 1 != step.end() && *(mode + 1) == "copy");
        CHECK(std::find(step.begin(), step.end(), "--no-cache") != step.end());
    }
    // A venv already there is not made again (the two installs and the two checks).
    CHECK(pythonSteps("/bin/uv", "", "/s/venv", "/s/venv/bin/python", true, "/src").size() == 4);
    const auto pipSteps = pythonSteps("", "/usr/bin/python3", "/s/venv", "/s/venv/bin/python", false, "/src");
    CHECK((pipSteps == std::vector<std::vector<std::string>>{
        {"/usr/bin/python3", "-m", "venv", "--prompt", "venv", "/s/venv"},
        {"/s/venv/bin/python", "-m", "pip", "install", "--quiet", "--require-hashes", "--only-binary", ":all:", "-r",
         lock},
        {"/s/venv/bin/python", "-m", "pip", "install", "--quiet", "--no-build-isolation", "--no-deps", "/src/policy",
         "/src/drivers/rpc"},
        recordStep,
        check}));
    // The checks: files against their RECORD first, importing nothing; then every module nexus runs, inside the venv.
    const std::string script = venvCheckScript();
    for (const char* m : kVenvModules) CHECK(has(script, std::string("'") + m + "'"));
    CHECK(has(script, "startswith(prefix)") && has(script, "sys.exit(1"));
    const std::string records = venvRecordScript();
    CHECK(has(records, "does not match its RECORD") && has(records, "sys.exit(1") && !has(records, "import_module"));
    CHECK(has(records, "is not named in any RECORD") && has(records, "os.walk(sp)"));
    // The lock itself: every requirement pinned with == and held by at least one sha256, and it names what the two
    // packages need: starlark (policy/pyproject.toml's dependency) and setuptools (their build backend).
    std::ifstream in(NEXUS_SOURCE_DIR "/policy/requirements.lock");
    CHECK(in.good());
    std::string line, all;
    std::set<std::string> pinned;
    while (std::getline(in, line)) {
        all += line + "\n";
        if (line.empty() || line[0] == '#' || line[0] == ' ') continue;
        const auto eq = line.find("==");
        CHECK(eq != std::string::npos);
        if (eq != std::string::npos) pinned.insert(line.substr(0, eq));
    }
    CHECK(pinned == (std::set<std::string>{"setuptools", "starlark"}));
    std::size_t hashes = 0;
    for (std::size_t at = all.find("--hash=sha256:"); at != std::string::npos; at = all.find("--hash=sha256:", at + 1))
        ++hashes;
    CHECK(hashes >= pinned.size());
}

// The drivers' Python is made again when the lock changes: its marker names the hash of the lock it was made from, and
// a venv whose marker is missing or names another hash is not ready. A fake checkout and a fake venv, files only.
void venvLock() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("setup_test_venvlock." + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    const std::string source = (root / "src").string(), venv = (root / "venv").string();
    fs::create_directories(source + "/policy");
    fs::create_directories(venv + "/bin");
    const auto put = [](const std::string& path, const std::string& text) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    };
    // No lock: no hash, and nothing matches it, not even an empty marker.
    CHECK(lockHash(source).empty());
    put(venv + "/" + kVenvLockMarker, "\n");
    CHECK(!venvMatchesLock(venv, lockHash(source)));
    fs::remove(venv + "/" + kVenvLockMarker);

    put(source + "/policy/requirements.lock", "starlark==0.6.0 \\\n    --hash=sha256:" + std::string(64, 'a') + "\n");
    const std::string first = lockHash(source);
    CHECK(first.size() == 64);
    CHECK(first == sha256Hex("starlark==0.6.0 \\\n    --hash=sha256:" + std::string(64, 'a') + "\n"));
    // A venv from before the marker (setup older than this): not ready, so made again.
    CHECK(!venvMatchesLock(venv, first));
    // Made from this lock: ready (the line's newline is no part of the hash).
    std::string why;
    CHECK(writeFile(venv + "/" + kVenvLockMarker, first + "\n", 0644, &why));
    CHECK(venvMatchesLock(venv, first));
    // The lock bumped (a version and its hash): the venv made from the old one is not ready.
    put(source + "/policy/requirements.lock", "starlark==0.6.1 \\\n    --hash=sha256:" + std::string(64, 'b') + "\n");
    const std::string second = lockHash(source);
    CHECK(second.size() == 64 && second != first);
    CHECK(!venvMatchesLock(venv, second));
    CHECK(writeFile(venv + "/" + kVenvLockMarker, second + "\n", 0644, &why));
    CHECK(venvMatchesLock(venv, second) && !venvMatchesLock(venv, first));
    fs::remove_all(root, ec);
}

// The fresh venv goes in place of the old: what was in the old one (a package file changed at the same version, a stray
// file) does not survive, nothing is left beside it, and a venv not there yet is a plain rename. Files only.
void venvSwap() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("setup_test_venvswap." + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    const std::string live = (root / "venv").string(), fresh = live + kVenvFreshSuffix;
    const auto put = [](const std::string& path, const std::string& text) {
        fs::create_directories(fs::path(path).parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    };
    const auto get = [](const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    std::string why;
    for (const bool exchange : {true, false}) {
        fs::remove_all(live, ec);
        // None there yet.
        put(fresh + "/lib/starlark.py", "first\n");
        CHECK(replaceDir(fresh, live, &why, exchange));
        CHECK(get(live + "/lib/starlark.py") == "first\n" && !fs::exists(fresh));
        // One there, changed at the same version and with a stray file: replaced whole.
        put(live + "/lib/starlark.py", "tampered\n");
        put(live + "/stray", "x\n");
        put(fresh + "/lib/starlark.py", "second\n");
        CHECK(replaceDir(fresh, live, &why, exchange));
        CHECK(get(live + "/lib/starlark.py") == "second\n");
        CHECK(!fs::exists(live + "/stray") && !fs::exists(fresh) && !fs::exists(live + kVenvOldSuffix));
        // A fresh one that is not there: refused with why, the old one untouched.
        why.clear();
        CHECK(!replaceDir(fresh, live, &why, exchange) && !why.empty());
        CHECK(get(live + "/lib/starlark.py") == "second\n");
    }
    fs::remove_all(root, ec);
}

// After the swap the venv names no venv.new where it matters: each console script's #! line, the activate scripts and
// pyvenv.cfg's `command` are rewritten to the final path before the swap; a symlink and a binary are left alone.
void venvRewrite() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("setup_test_venvrewrite." + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    const std::string live = (root / "venv").string(), fresh = live + kVenvFreshSuffix;
    const auto put = [](const std::string& path, const std::string& text) {
        fs::create_directories(fs::path(path).parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    };
    const auto get = [](const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    put(fresh + "/bin/pip", "#!" + fresh + "/bin/python3\nimport sys\n");
    fs::permissions(fresh + "/bin/pip", fs::perms::owner_all);
    put(fresh + "/bin/activate", "VIRTUAL_ENV='" + fresh + "'\nexport PATH=\"" + fresh + "/bin:$PATH\"\n");
    put(fresh + "/pyvenv.cfg", "home = /usr/bin\ncommand = /usr/bin/python3 -m venv " + fresh + "\n");
    const std::string binary = std::string("\x7f" "ELF\0", 5) + fresh;
    put(fresh + "/bin/native", binary);
    fs::create_symlink("/usr/bin/python3", fresh + "/bin/python", ec);
    std::string why;
    CHECK(rewriteVenvPaths(fresh, live, &why));
    CHECK(replaceDir(fresh, live, &why));
    CHECK(get(live + "/bin/pip") == "#!" + live + "/bin/python3\nimport sys\n");
    CHECK((fs::status(live + "/bin/pip").permissions() & fs::perms::owner_exec) != fs::perms::none);
    CHECK(get(live + "/bin/activate") == "VIRTUAL_ENV='" + live + "'\nexport PATH=\"" + live + "/bin:$PATH\"\n");
    CHECK(get(live + "/pyvenv.cfg") == "home = /usr/bin\ncommand = /usr/bin/python3 -m venv " + live + "\n");
    CHECK(get(live + "/bin/native") == binary);
    CHECK(fs::read_symlink(live + "/bin/python", ec) == "/usr/bin/python3");
    // No text file that matters names venv.new.
    for (const std::string& file : {live + "/bin/pip", live + "/bin/activate", live + "/pyvenv.cfg"})
        CHECK(get(file).find(kVenvFreshSuffix) == std::string::npos);
    fs::remove_all(root, ec);
}

// The RECORD check with a real Python on a venv made by hand: one distribution, `demo`, its RECORD naming demo.py and
// its METADATA by sha256. A file under site-packages that no RECORD names is refused (a dropped .pth, which site would
// run at the next import; an unlisted .py; a pyc whose source no RECORD names; an unhashed entry other than RECORD),
// and none of them runs during the check. A pyc in __pycache__ for a listed source is what Python itself writes: it
// passes, and is removed, so the first import compiles from the checked source. Skipped (77) with no Python 3.11+.
std::string b64url(const std::array<std::uint8_t, 32>& d) {
    static const char* const k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    std::size_t i = 0;
    for (; i + 3 <= d.size(); i += 3) {
        const std::uint32_t v = (std::uint32_t(d[i]) << 16) | (std::uint32_t(d[i + 1]) << 8) | d[i + 2];
        for (int s = 18; s >= 0; s -= 6) out += k[(v >> s) & 63];
    }
    if (d.size() - i == 2) {
        const std::uint32_t v = (std::uint32_t(d[i]) << 16) | (std::uint32_t(d[i + 1]) << 8);
        for (int s = 18; s >= 6; s -= 6) out += k[(v >> s) & 63];
    } else if (d.size() - i == 1) {
        const std::uint32_t v = std::uint32_t(d[i]) << 16;
        for (int s = 18; s >= 12; s -= 6) out += k[(v >> s) & 63];
    }
    return out;
}

std::string shellOut(const std::string& command) {
    std::string out;
    FILE* p = ::popen(command.c_str(), "r");
    if (!p) return out;
    char buf[4096];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, p)) > 0;) out.append(buf, n);
    ::pclose(p);
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}

bool recordAllow() {
    namespace fs = std::filesystem;
    const std::string python = shellOut("command -v python3 2>/dev/null");
    if (python.empty()) return false;
    const std::string facts =
        shellOut("'" + python + "' -I -S -c 'import sys; v = sys.version_info; print(\"%d.%d %d %s\" % "
                 "(v[0], v[1], v[:2] >= (3, 11), sys.implementation.cache_tag))'");
    std::istringstream in(facts);
    std::string version, recent, tag;
    in >> version >> recent >> tag;
    if (recent != "1" || tag.empty()) return false;
    const fs::path root = fs::temp_directory_path() / ("setup_test_recordallow." + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    const std::string venv = (root / "venv").string(), site = venv + "/lib/python" + version + "/site-packages";
    fs::create_directories(venv + "/bin");
    fs::create_directories(site + "/demo-1.0.dist-info");
    fs::create_symlink(python, venv + "/bin/python");
    const auto put = [](const std::string& path, const std::string& text) {
        fs::create_directories(fs::path(path).parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    };
    const auto entry = [](const std::string& name, const std::string& text) {
        Sha256 h;
        h.update(text);
        return name + ",sha256=" + b64url(h.digest()) + "," + std::to_string(text.size()) + "\n";
    };
    put(venv + "/pyvenv.cfg", "home = " + fs::path(python).parent_path().string() + "\n");
    const std::string demo = "X = 1\n", metadata = "Metadata-Version: 2.1\nName: demo\nVersion: 1.0\n";
    put(site + "/demo.py", demo);
    put(site + "/demo-1.0.dist-info/METADATA", metadata);
    const std::string record = entry("demo.py", demo) + entry("demo-1.0.dist-info/METADATA", metadata) +
                               "demo-1.0.dist-info/RECORD,,\n";
    put(site + "/demo-1.0.dist-info/RECORD", record);
    put((root / "check.py").string(), venvRecordScript());
    const std::string ran = (root / "ran").string();
    const auto check = [&]() {
        const std::string command = "'" + venv + "/bin/python' -I -S '" + (root / "check.py").string() + "'";
        const int status = std::system(command.c_str());
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    };
    // Green: what the install put there, and nothing else.
    CHECK(check() == 0);
    // A pyc for a listed source, as Python writes it: passes, and is gone after (it is never trusted).
    const std::string cached = site + "/__pycache__/demo." + tag + ".pyc";
    put(cached, "not a real pyc");
    CHECK(check() == 0);
    CHECK(!fs::exists(cached));
    // Red: each of these, alone, is refused, and the .pth did not run.
    const std::vector<std::pair<std::string, std::string>> dropped = {
        {site + "/zz-evil.pth", "import os; open('" + ran + "', 'w').close()\n"},
        {site + "/evil.py", "import os\n"},
        {site + "/sitecustomize.py", "import os\n"},
        {site + "/__pycache__/ghost." + tag + ".pyc", "a pyc of no listed source"},
        {site + "/legacy.pyc", "a sourceless pyc"},
    };
    for (const auto& [path, text] : dropped) {
        put(path, text);
        CHECK(check() == 1);
        CHECK(!fs::exists(ran));
        fs::remove(path, ec);
    }
    CHECK(check() == 0);
    // An entry with no hash other than RECORD itself (INSTALLER here) is refused.
    put(site + "/demo-1.0.dist-info/INSTALLER", "uv\n");
    put(site + "/demo-1.0.dist-info/RECORD", record + "demo-1.0.dist-info/INSTALLER,,\n");
    CHECK(check() == 1);
    put(site + "/demo-1.0.dist-info/RECORD", record + entry("demo-1.0.dist-info/INSTALLER", "uv\n"));
    CHECK(check() == 0);
    // A symlinked directory no install makes is refused.
    fs::create_directory_symlink("/tmp", site + "/elsewhere", ec);
    CHECK(check() == 1);
    fs::remove(site + "/elsewhere", ec);
    // A listed file changed is refused (as before).
    put(site + "/demo.py", "X = 2\n");
    CHECK(check() == 1);
    fs::remove_all(root, ec);
    return true;
}

} // namespace

// The confirm waits for SERVING, not draining, as handover's and install's do: a server still draining at the deadline
// is not taken as serving (setup would print SERVING and exit 0 while it hands over or stops). Time is the fake clock.
void confirm() {
    std::uint64_t now = 0;
    int polls = 0;
    ServerSeen seen;
    Ports ports;
    ports.nowMs = [&] { return now; };
    ports.sleepMs = [&](std::uint64_t ms) { now += ms; };
    ports.status = [&] {
        ++polls;
        return seen;
    };
    ports.confirmMs = 1000;
    ServerSeen last;

    seen.serving = true;
    seen.draining = true;
    seen.build = "ab12";
    CHECK(!confirmServing(ports, &last));
    CHECK(last.serving && last.draining);
    CHECK(now >= ports.confirmMs);

    // Draining, then serving within the deadline: confirmed.
    now = 0;
    polls = 0;
    ports.status = [&] {
        ++polls;
        ServerSeen s = seen;
        s.draining = polls < 3;
        return s;
    };
    CHECK(confirmServing(ports, &last));
    CHECK(last.serving && !last.draining && last.build == "ab12" && polls == 3);

    // Not serving at all: not confirmed.
    now = 0;
    ports.status = [] { return ServerSeen{}; };
    CHECK(!confirmServing(ports, &last));
    CHECK(!last.serving);
}

// writeFile: a file it cannot finish (fchmod or fsync fails, faked here) is closed and the file beside it removed,
// as one it cannot write is; the file it was to replace stays as it was.
int gFinishFd = -1;
void writeFails() {
    namespace fs = std::filesystem;
    const std::string dir = fs::absolute("setup-write").string();
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string path = dir + "/config";
    std::string why;
    CHECK(writeFile(path, "first\n", 0600, &why));
    for (const bool failFchmod : {true, false}) {
        FinishCalls calls;
        if (failFchmod) {
            calls.fchmod = [](int fd, mode_t) {
                gFinishFd = fd;
                errno = EPERM;
                return -1;
            };
        } else {
            calls.fsync = [](int fd) {
                gFinishFd = fd;
                errno = EIO;
                return -1;
            };
        }
        gFinishFd = -1;
        why.clear();
        CHECK(!writeFile(path, "second\n", 0600, &why, calls));
        CHECK(has(why, "cannot finish " + path + ".setup-tmp"));
        CHECK(gFinishFd >= 0);
        CHECK(::fcntl(gFinishFd, F_GETFD) == -1 && errno == EBADF);   // closed, not leaked
        CHECK(!fs::exists(path + ".setup-tmp"));
        std::string text;
        std::ifstream in(path);
        std::getline(in, text);
        CHECK(text == "first");
    }
    fs::remove_all(dir);
}

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "";
    if (group == "record") record();
    else if (group == "drivers") drivers();
    else if (group == "ctest") ctest();
    else if (group == "claude") claude();
    else if (group == "tree") tree();
    else if (group == "usage") usage();
    else if (group == "name") name();
    else if (group == "wsl1") wsl1();
    else if (group == "desktop") desktop();
    else if (group == "kde") kde();
    else if (group == "fetch") fetch();
    else if (group == "admin") admin();
    else if (group == "confirm") confirm();
    else if (group == "write") writeFails();
    else if (group == "python") python();
    else if (group == "venvlock") venvLock();
    else if (group == "venvswap") venvSwap();
    else if (group == "venvrewrite") venvRewrite();
    else if (group == "recordallow") {
        if (!recordAllow()) {
            std::fprintf(stderr, "skipped: no python3 3.11 or newer\n");
            return 77;
        }
    }
    else {
        std::fprintf(stderr, "usage: setup_test record|drivers|claude|ctest|tree|usage|name|wsl1|desktop|kde|fetch|admin|confirm|write|python|venvlock|venvswap|venvrewrite|recordallow\n");
        return 2;
    }
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
