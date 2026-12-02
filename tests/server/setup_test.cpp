// Unit tests of setup's text and decisions (src/server/setup.h): the record, the drivers file, ctest's summary and the
// build tree's refusals. No real time, sockets, network or processes.
//
// Usage: setup_test <group>

#include <cstdio>
#include <string>

#include "server/driver_table.h"
#include "server/setup.h"

using namespace nexus::server;
using namespace nexus::server::setup;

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
                        "/h/.nexus/server/current/drivers/claude/dist/src/main.js", "",
                        "/h/.nexus/server/current/bin/nexus-server"};
    const std::string text = driversText(o, "/h/NexusWorkspaces/claude", p);
    // The server reads it: one primary conversation for claude on main, its driver through the launcher.
    const DriverTable t = parseDriverTable(text, "/h");
    CHECK(t.errors.empty());
    CHECK(t.primary && t.primary->harness == "claude" && t.primary->account == "main" &&
          t.primary->cwd == "/h/NexusWorkspaces/claude");
    CHECK(t.primaryDrivers.count("claude") == 1);
    const auto& cmd = t.primaryDrivers.at("claude");
    // The one program's launcher (docs/launcher.md), not Python's.
    CHECK(cmd.size() == 6 && cmd[0] == p.launcher && cmd[1] == "launch" && cmd[2] == "primary-driver" &&
          cmd[3] == "claude" && cmd[4] == p.node && cmd[5] == p.claudeMain);
    CHECK(!has(text, "nexus_policy"));
    // With no launcher given, the Python one, as setup wrote before the one program had it: the text a second run
    // recognises as its own.
    DriverPaths py = p;
    py.launcher.clear();
    const DriverTable pt = parseDriverTable(driversText(o, "/h/NexusWorkspaces/claude", py), "/h");
    CHECK(pt.errors.empty() && pt.primaryDrivers.count("claude") == 1);
    if (pt.primaryDrivers.count("claude") == 1) {
        const auto& pc = pt.primaryDrivers.at("claude");
        CHECK(pc.size() == 8 && pc[0] == p.python && pc[1] == "-I" && pc[2] == "-m" && pc[3] == "nexus_policy" &&
              pc[4] == "primary-driver" && pc[5] == "claude" && pc[6] == p.node && pc[7] == p.claudeMain);
    }
    CHECK(t.drivers.count("claude") == 1 && has(text, "--account main"));
    CHECK(t.signins.empty());

    // Another harness: the RPC driver with its program, and its sign-in helper.
    o.harness = "codex";
    o.account = "work";
    const DriverPaths q{"/h/v/bin/python", "", "", "/usr/local/bin/codex", "/h/.nexus/server/current/bin/nexus-server"};
    const DriverTable c = parseDriverTable(driversText(o, "/h/w", q), "/h");
    CHECK(c.errors.empty());
    CHECK(c.primary && c.primary->harness == "codex" && c.primary->account == "work");
    CHECK(c.signins.count("codex") == 1 && c.signins.at("codex").back() == "/usr/local/bin/codex");
    CHECK(c.drivers.count("codex") == 1);

    // A path with a space: the primary lines (JSON) still read, the space-split driver line is left out.
    o.harness = "claude";
    const DriverPaths spaced{"/Users/My Name/.nexus/server/venv/bin/python", "/opt/homebrew/bin/node",
                             "/Users/My Name/.nexus/server/current/drivers/claude/dist/src/main.js", "",
                             "/Users/My Name/.nexus/server/current/bin/nexus-server"};
    const DriverTable sp = parseDriverTable(driversText(o, "/Users/My Name/NexusWorkspaces/claude", spaced), "/h");
    CHECK(sp.errors.empty());
    CHECK(sp.primary && sp.primary->cwd == "/Users/My Name/NexusWorkspaces/claude");
    CHECK(sp.primaryDrivers.at("claude")[0] == spaced.launcher);
    CHECK(sp.drivers.empty());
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

    // A directory whose socket path does not fit is refused before any step runs (no port is called).
    Context deep = ctx;
    deep.serverDir = "/h/" + std::string(120, 'd');
    Ports none;
    Options o;
    CHECK(run(deep, o, none, r) == kExitUsage && has(joined(r.err), "longer than a Unix socket"));
}

} // namespace

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "";
    if (group == "record") record();
    else if (group == "drivers") drivers();
    else if (group == "ctest") ctest();
    else if (group == "tree") tree();
    else if (group == "usage") usage();
    else {
        std::fprintf(stderr, "usage: setup_test record|drivers|ctest|tree|usage\n");
        return 2;
    }
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
