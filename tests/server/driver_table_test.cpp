// Unit tests of the drivers file (src/server/driver_table.h): its kinds of line, comments and blank lines, the home
// directory for an AI with none or one starting ~/, every line it does not understand, and what an AI with no
// driver is told, and each AI's choice of driver line (ai-driver) with its refusals. Logic only: the file's text is
// a string.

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
        CHECK(has(t.errors[3], "line 4: \"thing\" is not `driver`, `signin`, `ai` or `ai-driver`"));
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
    CHECK(has(cy.problem, "/d/drivers line 4: \"bad\" is not `driver`, `signin`, `ai` or `ai-driver`."));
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

// The per-AI choice of driver (`ai-driver`, docs/driver-protocol.md "Choosing an AI's driver";
// models/DriverChoice.tla): a named driver line, an AI moved to it and back, and every refusal, each refusing its own
// AI only, with the fix, and never falling back to the harness's own line.
void choice() {
    const std::string lines = "driver codex /bin/rpc {ai} {harness}\n"
                              "driver codex:native /bin/native {ai} {harness}\n"
                              "ai ada codex /w\nai bo codex /w\n";
    // No ai-driver line: the harness's own line, for every AI.
    const DriverTable none = parseDriverTable(lines, "/h");
    CHECK(none.errors.empty() && none.choices.empty());
    const ResolvedDriver adaBefore = resolveDriver(none, "ada", "/d/drivers");
    CHECK(adaBefore.problem.empty() && adaBefore.line == "codex");
    CHECK((adaBefore.command == std::vector<std::string>{"/bin/rpc", "ada", "codex"}));
    // ada moved to the named line: {harness} is still the harness, and bo is untouched.
    const DriverTable moved = parseDriverTable(lines + "ai-driver ada codex:native\n", "/h");
    CHECK(moved.errors.empty() && moved.choiceProblems.empty());
    const ResolvedDriver ada = resolveDriver(moved, "ada", "/d/drivers");
    CHECK(ada.problem.empty() && ada.line == "codex:native" && ada.cwd == "/w");
    CHECK((ada.command == std::vector<std::string>{"/bin/native", "ada", "codex"}));
    const ResolvedDriver bo = resolveDriver(moved, "bo", "/d/drivers");
    CHECK(bo.problem.empty() && bo.line == "codex");
    CHECK((bo.command == std::vector<std::string>{"/bin/rpc", "bo", "codex"}));
    // Back: the same operation, naming the harness's own line (or removing the ai-driver line).
    const ResolvedDriver back =
        resolveDriver(parseDriverTable(lines + "ai-driver ada codex\n", "/h"), "ada", "/d/drivers");
    CHECK(back.problem.empty() && back.line == "codex" && back.command == adaBefore.command);
    // An AI with no ai line takes its harness from its account, and its choice all the same.
    const ResolvedDriver cy = resolveDriver(parseDriverTable(lines + "ai-driver cy codex:native\n", "/h"), "cy",
                                            "/d/drivers", "codex");
    CHECK(cy.problem.empty() && cy.line == "codex:native");
    // The named line alone moves nobody.
    CHECK(resolveDriver(moved, "bo", "/d/drivers").line == "codex");
}

void choiceRefusals() {
    const std::string lines = "driver codex /bin/rpc\ndriver codex:native /bin/native\ndriver claude /bin/node\n"
                              "ai ada codex\nai bo codex\nai cy claude\n";
    auto refused = [&](const std::string& extra, const std::string& ai, const std::string& part) {
        const DriverTable t = parseDriverTable(lines + extra, "/h");
        CHECK(t.errors.empty());   // never the file's errors, which a primary conversation refuses
        const ResolvedDriver r = resolveDriver(t, ai, "/d/drivers");
        CHECK(r.command.empty() && r.line.empty());   // not started, and not on the harness's own line either
        CHECK(has(r.problem, "so the prompt was not sent"));
        if (!has(r.problem, part)) std::fprintf(stderr, "  problem: %s\n", r.problem.c_str());
        CHECK(has(r.problem, part));
        // Every other AI resolves as before.
        CHECK(resolveDriver(t, "bo", "/d/drivers").problem.empty());
        CHECK(resolveDriver(t, "cy", "/d/drivers").problem.empty());
    };
    // An unknown driver name.
    refused("ai-driver ada codex:nope\n", "ada",
            "line 7: `ai-driver ada codex:nope` names no driver line; add `driver codex:nope <program> "
            "[<argument>...]` or remove the ai-driver line");
    // A driver of a different harness than the AI's.
    refused("ai-driver ada claude\n", "ada",
            "ada runs codex, but `ai-driver ada claude` in /d/drivers (line 7) chooses a driver of claude");
    refused("ai-driver ada claude\n", "ada", "Choose `codex` or a `codex:<name>` line, or remove the ai-driver line");
    // A duplicate line, even naming the same driver.
    refused("ai-driver ada codex:native\nai-driver ada codex:native\n", "ada",
            "line 8: a second ai-driver line for ada (the first is line 7); keep one");
    // A line not of the form.
    refused("ai-driver ada\n", "ada", "line 7: an ai-driver line is `ai-driver <ai> <harness>[:<name>]`");
    refused("ai-driver ada codex:native extra\n", "ada", "an ai-driver line is `ai-driver <ai> <harness>[:<name>]`");
    refused("ai-driver ada codex:Bad!\n", "ada", "an ai-driver line is");
    // Lines that do not read and concern no start, or one AI's only: never the file's errors, which refuse the primary
    // conversation (Drivers::resolve). A named driver line not of the form is said, with its fix, by check-ais and
    // once in the log (lineProblems); no AI can choose it, since an ai-driver line naming it does not read either.
    const std::string primary = "primary codex main /w\nprimary-driver codex /bin/rpc\n";
    const DriverTable bad = parseDriverTable(primary + lines +
        "driver codex:Na/me /bin/x\ndriver :x /bin/x\ndriver codex: /bin/x\ndriver claude:next_v2 /bin/x\n"
        "driver codex:Alt /bin/x\nai-driver\nai dee codex:native\n", "/h");
    CHECK(bad.errors.empty());
    CHECK(bad.primary.has_value() && bad.primaryDrivers.contains("codex"));
    CHECK(bad.drivers.size() == 3);   // codex, codex:native, claude: none of the malformed ones
    CHECK(bad.lineProblems.size() == 6);
    if (bad.lineProblems.size() == 6) {
        for (std::size_t i = 0; i < 5; ++i) {
            CHECK(has(bad.lineProblems[i], "line " + std::to_string(9 + i) + ": a named driver line is "
                      "`driver <harness>:<name> <program> [<argument>...]`, its harness and name of lowercase letters, "
                      "digits and -; no AI can choose this one until it reads"));
        }
        CHECK(bad.lineProblems[5] == "line 14: an ai-driver line is `ai-driver <ai> <harness>[:<name>]`, and this one "
                                     "names no AI; complete it or remove it");
    }
    // An ai line naming a named driver refuses that AI only, with the fix.
    const ResolvedDriver dee = resolveDriver(bad, "dee", "/d/drivers");
    CHECK(dee.command.empty() && has(dee.problem, "so the prompt was not sent") &&
          has(dee.problem, "line 15: an ai line names a harness, not a named driver; name the harness here and "
                           "choose its driver with `ai-driver dee codex:native`"));
    for (const char* other : {"ada", "bo", "cy"}) CHECK(resolveDriver(bad, other, "/d/drivers").problem.empty());
    // An unknown AI: nothing changes for anyone, and check-ais says so with the fix.
    const DriverTable stray =
        parseDriverTable(lines + "ai-driver zed codex:native\nai-driver dee codex:native\n", "/h");
    CHECK(stray.errors.empty() && stray.choiceProblems.empty());
    const auto unknown = unknownChoiceAIs(stray, "/d/drivers", [](const std::string& n) { return n == "dee"; });
    CHECK((unknown == std::vector<std::string>{"/d/drivers line 7: `ai-driver zed` names no AI (none in ais.json, no "
                                                "`ai zed` line); fix the name or remove the line"}));
    CHECK(unknownChoiceAIs(stray, "/d/drivers", [](const std::string&) { return true; }).empty());
    CHECK(unknownChoiceAIs(parseDriverTable(lines + "ai-driver ada codex\n", "/h"), "/d/drivers",
                           [](const std::string&) { return false; }).empty());   // ada has an ai line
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
    // An AI's account is its chosen line's (ai-driver), never its harness's own line's; a choice that does not read
    // links it to none.
    const DriverTable chosen = parseDriverTable(
        "driver codex /bin/cx --account main\ndriver codex:alt /bin/alt --account other\n"
        "ai ada codex\nai bo codex\nai cy codex\nai-driver ada codex:alt\nai-driver cy codex:nope\n", "/h");
    const nexus::accounts::Registry c = accountsFromDrivers(chosen, "studio");
    CHECK((c.accounts == std::vector<nexus::accounts::Account>{{"main", "codex"}, {"other", "codex"}}));
    CHECK(c.ais.size() == 3);
    if (c.ais.size() == 3) {
        CHECK(c.ais[0].name == "ada" && c.ais[0].preferred == "other");
        CHECK(c.ais[1].name == "bo" && c.ais[1].preferred == "main");
        CHECK(c.ais[2].name == "cy" && c.ais[2].accounts.empty());
    }
}

} // namespace

int main() {
    lines();
    refusals();
    resolve();
    seed();
    choice();
    choiceRefusals();
    if (failures != 0) {
        std::fprintf(stderr, "driver_table_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("driver_table_test: ok\n");
    return 0;
}
