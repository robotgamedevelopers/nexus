// Unit tests of what a terminal tab's label reads of the process in its shell's foreground, the pure parts
// (src/foreground.h, src/wsl_foreground.h): a /proc stat line's terminal group, a cmdline's arguments, and the life of
// the WSL2 helper that reads them on Windows, with time as an argument and the helper's output handed in. No process,
// no time, no file.

#include <cstdio>
#include <string>
#include <vector>

#include "foreground.h"
#include "wsl_foreground.h"

namespace {

using namespace nexus;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

using Strings = std::vector<std::string>;
using State = WslForeground::State;
using Answer = WslForeground::Answer;

// The eighth field, after the command name, however strange the name.
void statLineGivesTheTerminalGroup() {
    CHECK(terminalGroupOfStat("2077584 (bash) S 2077580 2077584 2077584 34816 2077592 4194560 1 0") == 2077592);
    CHECK(terminalGroupOfStat("17 (a b) c) d) S 1 17 17 34817 99 0") == 99);
    CHECK(terminalGroupOfStat("17 ((x)) R 1 17 17 34817 4321") == 4321);
    // No terminal: tpgid is -1.
    CHECK(terminalGroupOfStat("2077580 (script) S 1 2077578 2077578 0 -1 4194304 182") == -1);
    // Not a stat line.
    CHECK(terminalGroupOfStat("") == -1);
    CHECK(terminalGroupOfStat("17 bash S 1 17 17 0 5") == -1);
    CHECK(terminalGroupOfStat("17 (bash) S 1 17 17 0") == -1);
    CHECK(terminalGroupOfStat("17 (bash) S 1 17 17 0 x5") == -1);
    CHECK(terminalGroupOfStat("17 (bash) S 1 17 17 0 99999999999") == -1);
    CHECK(terminalGroupOfStat("17 (bash) S 1 17 17 0 0") == -1);
}

void cmdlineGivesTheArguments() {
    CHECK(argumentsOfCmdline(std::string("ssh\0-p\0" "2222\0studio\0", 19)) == (Strings{"ssh", "-p", "2222", "studio"}));
    CHECK(argumentsOfCmdline(std::string("ssh\0studio", 10)) == (Strings{"ssh", "studio"}));
    CHECK(argumentsOfCmdline(std::string("a\0\0b\0", 5)) == (Strings{"a", "", "b"}));
    CHECK(argumentsOfCmdline("").empty());
}

void markIsTheProcessAndTheShell() {
    CHECK(wslShellMark(4242, 7) == "4242-7");
    CHECK(wslShellMark(1, 2) != wslShellMark(12, 0));
#if defined(_WIN32)
    CHECK(!terminalMark(3).empty());
#else
    CHECK(terminalMark(3).empty());
#endif
}

// Off, launched, ready on its "ready" line, asked and answered, one request at a time.
void helperAnswersWhatIsAsked() {
    WslForeground h;
    CHECK(h.state() == State::Off && h.shouldLaunch(0));
    h.launched(10);
    CHECK(h.state() == State::Starting && !h.shouldLaunch(10));
    CHECK(h.ask("fg", "1-1", 10).empty());           // not ready: nothing is asked
    h.received("rea");
    CHECK(h.state() == State::Starting && !h.overdue(10));
    h.received("dy\n");
    CHECK(h.state() == State::Ready && !h.asking());
    CHECK(h.ask("fg", "4242-7", 11) == "fg 4242-7\n");
    CHECK(h.asking());
    CHECK(h.ask("args", "5", 11).empty());           // one at a time
    std::string bytes = "stale";
    CHECK(h.take(&bytes) == Answer::Waiting && bytes.empty());
    h.received("1");
    CHECK(h.take(&bytes) == Answer::Waiting);
    h.received("1\nhello");
    CHECK(h.take(&bytes) == Answer::Waiting);        // 11 bytes asked, 5 come
    h.received(" world");
    CHECK(h.take(&bytes) == Answer::Value && bytes == "hello world" && !h.asking());
    CHECK(h.ask("args", "5", 12) == "args 5\n");
    h.received(std::string("4\na\0b\0", 6));
    CHECK(h.take(&bytes) == Answer::Value && bytes == std::string("a\0b\0", 4) && !h.overdue(12));
    CHECK(h.ask("args", "6", 12) == "args 6\n");
    h.received("-1\n");
    CHECK(h.take(&bytes) == Answer::None && bytes.empty() && !h.asking());
    CHECK(h.ask("fg", "x", 12) == "fg x\n");
    h.received("0\n");
    CHECK(h.take(&bytes) == Answer::Value && bytes.empty());
    CHECK(!h.overdue(1000));                          // nothing asked: no deadline
}

// A helper slow to start, or to answer, is overdue; ended, it is launched again no sooner than kRetrySeconds.
void slowHelperIsEndedAndLaunchedAgainLater() {
    WslForeground h;
    h.launched(0);
    CHECK(!h.overdue(WslForeground::kStartSeconds));
    CHECK(h.overdue(WslForeground::kStartSeconds + 0.001));
    h.ended(WslForeground::kStartSeconds + 0.001);
    CHECK(h.state() == State::Off);
    CHECK(!h.shouldLaunch(WslForeground::kStartSeconds + 1));
    const double again = WslForeground::kStartSeconds + 0.001 + WslForeground::kRetrySeconds;
    CHECK(h.shouldLaunch(again));
    h.launched(again);
    h.received("ready\n");
    CHECK(h.ask("fg", "1-1", 100) == "fg 1-1\n");
    CHECK(!h.overdue(100 + WslForeground::kReplySeconds));
    CHECK(h.overdue(100 + WslForeground::kReplySeconds + 0.001));
    h.ended(100.5);
    CHECK(h.state() == State::Off && !h.asking());
    // What the ended helper says late is not taken: it is gone with its pipe, and nothing it said is kept.
    h.received("5\nlate!");
    std::string bytes;
    CHECK(h.take(&bytes) == Answer::Waiting);
    CHECK(h.shouldLaunch(100.5 + WslForeground::kRetrySeconds));
    h.launched(200);
    h.received("ready\n");
    CHECK(h.ask("fg", "1-1", 200) == "fg 1-1\n");
    h.received("2\nok");
    CHECK(h.take(&bytes) == Answer::Value && bytes == "ok");
}

void helperThatCannotStartIsTriedAgainLater() {
    WslForeground h;
    h.launchFailed(3);
    CHECK(h.state() == State::Off && !h.shouldLaunch(3 + WslForeground::kRetrySeconds - 0.1));
    CHECK(h.shouldLaunch(3 + WslForeground::kRetrySeconds));
}

// What is not an answer makes the helper overdue at once: it is ended rather than read out of step.
void garbledHelperIsOverdue() {
    {
        WslForeground h;
        h.launched(0);
        h.received("Welcome to Ubuntu\n");             // a profile's greeting where "ready" belongs
        CHECK(h.state() == State::Starting && h.overdue(0));
    }
    auto ready = [](WslForeground& h) {
        h.launched(0);
        h.received("ready\n");
    };
    std::string bytes;
    {
        WslForeground h;
        ready(h);
        h.received("3\nabc");                          // nothing was asked
        CHECK(h.overdue(0));
    }
    {
        WslForeground h;
        ready(h);
        h.ask("fg", "1-1", 0);
        h.received("x\n");
        CHECK(h.take(&bytes) == Answer::Waiting && h.overdue(0));
    }
    {
        WslForeground h;
        ready(h);
        h.ask("fg", "1-1", 0);
        h.received("123456789");                       // no line feed where a length's would be
        CHECK(h.take(&bytes) == Answer::Waiting && h.overdue(0));
    }
    {
        WslForeground h;
        ready(h);
        h.ask("fg", "1-1", 0);
        h.received("99999999\n");                      // past kWslMaxAnswer
        CHECK(h.take(&bytes) == Answer::Waiting && h.overdue(0));
    }
    {
        WslForeground h;
        ready(h);
        h.ask("fg", "1-1", 0);
        h.received("2\nok3\nabc");                     // more than one answer to one request
        CHECK(h.take(&bytes) == Answer::Value && bytes == "ok" && h.overdue(0));
        CHECK(h.ask("fg", "1-1", 0).empty());          // nothing more is asked of it
        h.ended(0);
        CHECK(h.state() == State::Off && !h.overdue(0));
    }
}

// The script answers the two requests the window makes, and finds the shell by the variable the launch line sets.
void scriptAnswersTheWindowsRequests() {
    const std::string script = kWslForegroundScript;
    CHECK(script.find("printf 'ready\\n'") != std::string::npos);
    CHECK(script.find("    fg)") != std::string::npos);
    CHECK(script.find("    args)") != std::string::npos);
    CHECK(script.find(std::string(kWslMarkVariable) + "=$2") != std::string::npos);
    // No command substitution, $( but for arithmetic's $((: nothing forks.
    for (std::size_t at = script.find("$("); at != std::string::npos; at = script.find("$(", at + 2)) {
        CHECK(script.compare(at, 3, "$((") == 0);
    }
    CHECK(!script.empty() && script.back() == '\n');
}

} // namespace

int main() {
    statLineGivesTheTerminalGroup();
    cmdlineGivesTheArguments();
    markIsTheProcessAndTheShell();
    helperAnswersWhatIsAsked();
    slowHelperIsEndedAndLaunchedAgainLater();
    helperThatCannotStartIsTriedAgainLater();
    garbledHelperIsOverdue();
    scriptAnswersTheWindowsRequests();
    if (failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("foreground_unit: all passed\n");
    return 0;
}
