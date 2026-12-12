// Unit tests of the drivers file (src/server/driver_table.h): its two kinds of line, comments and blank lines, the home
// directory for an AI with none or one starting ~/, every line it does not understand, and what an AI with no
// driver is told. Logic only: the file's text is a string.

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "server/driver_table.h"

namespace {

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

void lines() {
    const DriverTable t = parseDriverTable("# the drivers\n\n  driver claude /bin/drv --model x\r\n"
                                           "ai ada claude /work\nai bo claude\n\tai cy claude ~/src\n"
                                           "ai dee claude ~\nai eve claude ~other", "/home/me");
    CHECK(t.errors.empty());
    CHECK(t.drivers.size() == 1);
    CHECK((t.drivers.at("claude") == std::vector<std::string>{"/bin/drv", "--model", "x"}));
    CHECK(t.ais.at("ada").harness == "claude");
    CHECK(t.ais.at("ada").cwd == "/work");
    CHECK(t.ais.at("bo").cwd == "/home/me");
    CHECK(t.ais.at("cy").cwd == "/home/me/src");
    CHECK(t.ais.at("dee").cwd == "/home/me");
    CHECK(t.ais.at("eve").cwd == "~other");     // only ~ and ~/ are the home directory
    // A later line for the same name replaces the earlier one.
    const DriverTable again = parseDriverTable("ai ada a\nai ada b\ndriver a x\ndriver a y", "/h");
    CHECK(again.ais.at("ada").harness == "b");
    CHECK((again.drivers.at("a") == std::vector<std::string>{"y"}));
    const auto enroll = parseDriverTable("signin codex /bin/login --device\nsignin grok relative\n", "/h");
    CHECK((enroll.signins.at("codex") == std::vector<std::string>{"/bin/login", "--device"}));
    CHECK(enroll.signins.size() == 1 && enroll.errors.size() == 1);
    CHECK(parseDriverTable("", "/h").ais.empty());
    // A drivers file from before the friend names became AI: its lines and its argument read as `ai` and `{ai}`.
    const DriverTable older = parseDriverTable("driver engine /program {friend} {harness}\nfriend cy engine /work\n", "/h");
    CHECK(older.errors.empty() && older.ais.at("cy").harness == "engine");
    const ResolvedDriver olderCy = resolveDriver(older, "cy", "/h/drivers");
    CHECK(olderCy.problem.empty() && (olderCy.command == std::vector<std::string>{"/program", "cy", "engine"}));
    // ... and each old name is named for the log, never read silently.
    const DriverTable launcher = parseDriverTable("driver claude /py -m nexus_policy friend-driver /p {friend} claude\n"
                                                  "friend cy claude\nai dee claude\n", "/h");
    CHECK((launcher.oldNames == std::vector<std::string>{"line 1: `friend-driver` is `ai-driver` now",
                                                         "line 1: `{friend}` is `{ai}` now",
                                                         "line 2: `friend` is `ai` now"}));
    CHECK(oldNamesNotice(launcher, "/h/drivers") == "/h/drivers uses names from before nexus called its AIs AIs, read "
          "for one release; rename them: line 1: `friend-driver` is `ai-driver` now; line 1: `{friend}` is `{ai}` now; "
          "line 2: `friend` is `ai` now.");
    CHECK(older.oldNames.size() == 2);
    // The new names alone: nothing to say.
    const DriverTable current = parseDriverTable("driver claude /py -m nexus_policy ai-driver /p {ai} claude\nai cy claude\n", "/h");
    CHECK(current.oldNames.empty() && oldNamesNotice(current, "/h/drivers").empty());
}

void refusals() {
    const DriverTable t = parseDriverTable("driver claude\nai ada\nai ada a b c\nthing x\n", "/h");
    CHECK(t.errors.size() == 4);
    if (t.errors.size() == 4) {
        CHECK(has(t.errors[0], "line 1: a driver line is `driver <harness> <program>"));
        CHECK(has(t.errors[1], "line 2: an ai line is `ai <name> <harness> [<directory>]`"));
        CHECK(has(t.errors[2], "line 3: an ai line"));
        CHECK(has(t.errors[3], "line 4: \"thing\" is not `driver`, `signin` or `ai`"));
    }
    CHECK(t.drivers.empty() && t.ais.empty());
}

void resolve() {
    const DriverTable t = parseDriverTable("driver claude /bin/drv\nai ada claude /w\nai bo codex\nbad\n", "/h");
    const ResolvedDriver ada = resolveDriver(t, "ada", "/d/drivers");
    CHECK(ada.problem.empty());
    CHECK(ada.command == std::vector<std::string>{"/bin/drv"});
    CHECK(ada.cwd == "/w");
    // An AI the file does not name: the cause, then the two lines that fix it, and the file's own errors.
    const ResolvedDriver cy = resolveDriver(t, "cy", "/d/drivers");
    CHECK(cy.command.empty());
    CHECK(has(cy.problem, "cy has no driver, so the prompt was not sent"));
    CHECK(has(cy.problem, "`ai cy <harness> [<directory>]` in /d/drivers"));
    CHECK(has(cy.problem, "`driver <harness> <program> [<argument>...]`"));
    CHECK(has(cy.problem, "/d/drivers line 4: \"bad\" is not `driver`, `signin` or `ai`."));
    // An AI whose harness has no driver.
    const ResolvedDriver bo = resolveDriver(t, "bo", "/d/drivers");
    CHECK(bo.command.empty());
    CHECK(has(bo.problem, "bo's harness, codex, has no driver, so the prompt was not sent"));
    CHECK(has(bo.problem, "`driver codex <program> [<argument>...]` to /d/drivers"));
    const auto templated = parseDriverTable("driver engine /program {ai} {harness}\nai cy engine /work\n", "/h");
    CHECK((resolveDriver(templated, "cy", "/d/drivers").command ==
        std::vector<std::string>{"/program", "cy", "engine"}));
    // No file at all is an empty table.
    CHECK(has(resolveDriver(parseDriverTable("", "/h"), "ada", "/d/drivers").problem, "ada has no driver"));
}

// The accounts and AIs the drivers file implies, for a server that had none: each line's --account, its AIs
// linked to it, and each AI's one instance, on this machine in its directory.
void seed() {
    const DriverTable t = parseDriverTable(
        "driver claude /bin/drv --account work --model x\n"
        "driver codex /bin/cx\n"
        "driver odd /bin/odd --account -rf\n"
        "ai ada claude\nai bo claude /w/bo\nai cy codex\nai dee odd\n", "/h");
    using nexus::accounts::AI;
    using nexus::accounts::Instance;
    const nexus::accounts::Registry r = accountsFromDrivers(t, "studio");
    CHECK((r.accounts == std::vector<nexus::accounts::Account>{{"work", "claude"}}));
    // Each AI not limited, as it ran before accounts and AIs (docs/accounts.md, "limit").
    CHECK((r.ais == std::vector<AI>{
        {"ada", {"work"}, "work", {Instance{"studio", "studio", "/h"}}, false},
        {"bo", {"work"}, "work", {Instance{"studio", "studio", "/w/bo"}}, false},
        {"cy", {}, "", {Instance{"studio", "studio", "/h"}}, false},
        {"dee", {}, "", {Instance{"studio", "studio", "/h"}}, false}}));
    CHECK(nexus::accounts::problems(r).empty());
    CHECK(accountsFromDrivers(parseDriverTable("", "/h"), "studio") == nexus::accounts::Registry{});
    // A host name that is not a machine's: no instances, the accounts as before.
    const nexus::accounts::Registry odd = accountsFromDrivers(t, "");
    CHECK(odd.ais.size() == 2 && odd.ais[0].instances.empty());
}

} // namespace

// The drivers-file line a driver starts on gives it its own write directories, chosen by the line's key as
// resolveDriver chose it, never by its words: the documented line (docs/policy.md) has {ai} and --account, which the
// start substitutes and adds to, so its words never begin the start's argv.
void lineWrites() {
    const DriverTable t = parseDriverTable(
        "driver claude /usr/local/bin/node /x/driver.js --ai {ai} --account main --write-dir /D --write-dir=/E\n"
        "driver codex /x/rpc --ai {ai} --harness {harness} --write-dir /F\n"
        "primary claude main /work/primary\nprimary-driver claude /x/primary --write-dir /P\n"
        "ai ada claude /work/ada\nai bo codex /work/bo\n", "/home/me");
    CHECK(t.errors.empty());
    const ResolvedDriver ada = resolveDriver(t, "ada", "/drivers");
    CHECK(ada.harness == "claude" && !ada.primary);
    CHECK((ada.command == std::vector<std::string>{"/usr/local/bin/node", "/x/driver.js", "--ai", "ada", "--account",
        "main", "--write-dir", "/D", "--write-dir=/E"}));
    // Its words do not begin the start's argv ({ai} became ada): matched by words, the line was never found.
    const std::vector<std::string>& raw = t.drivers.at("claude");
    CHECK(!std::equal(raw.begin(), raw.end(), ada.command.begin()));
    std::vector<std::string> own, others;
    lineWriteDirs(t, LineOf{ada.harness, ada.primary}, &own, &others);
    CHECK((own == std::vector<std::string>{"/D", "/E"}));
    CHECK((others == std::vector<std::string>{"/F", "/P"}));
    own.clear();
    others.clear();
    lineWriteDirs(t, LineOf{"claude", true}, &own, &others);
    CHECK((own == std::vector<std::string>{"/P"}));
    CHECK((others == std::vector<std::string>{"/D", "/E", "/F"}));
    own.clear();
    others.clear();
    lineWriteDirs(t, LineOf{"muse", false}, &own, &others);
    CHECK(own.empty() && others.size() == 4);
}

int main() {
    lines();
    lineWrites();
    refusals();
    resolve();
    seed();
    if (failures != 0) {
        std::fprintf(stderr, "driver_table_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("driver_table_test: ok\n");
    return 0;
}
