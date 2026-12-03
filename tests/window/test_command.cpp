// Functional tests of runCommand (src/command.h): real child processes and a real clock, so not unit tests. The
// children are this program again (`--child exit3` or `--child sleep`), not /bin/sh, so the same cases run on Windows,
// which has no /bin/sh (every one failed there: the program was not found).

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "command.h"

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

// This program, as main found it.
std::string self;

Command child(const char* what) {
    return Command{self, {"--child", what}, std::string("nexus_command_tests --child ") + what};
}

void exitStatusAndOutput() {
    CommandResult r = runCommand(child("exit3"), 5);
    CHECK(r.end == CommandResult::End::Exited);
    CHECK(r.code == 3);
    CHECK(r.out == "out");
    CHECK(r.err == "err");
}

void missingProgram() {
    CommandResult r = runCommand(Command{"/nonexistent/nexus-test-program", {}, "x"}, 5);
    CHECK(r.end == CommandResult::End::NotFound || r.end == CommandResult::End::NotStarted);
}

void timeout() {
    CommandResult r = runCommand(child("sleep"), 1);
    CHECK(r.end == CommandResult::End::TimedOut);
}

} // namespace

int main(int argc, char** argv) {
    // The children the cases run: "out" on standard output, "err" on standard error, status 3; or 30 seconds asleep.
    if (argc == 3 && std::string(argv[1]) == "--child") {
        const std::string what = argv[2];
        if (what == "exit3") {
            std::fputs("out", stdout);
            std::fputs("err", stderr);
            return 3;
        }
        if (what == "sleep") {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            return 0;
        }
        std::fprintf(stderr, "--child %s: give exit3 or sleep\n", argv[2]);
        return 2;
    }
    if (argc != 1 || argv[0] == nullptr) {
        std::fprintf(stderr, "usage: nexus_command_tests\n");
        return 2;
    }
    self = argv[0];
    exitStatusAndOutput();
    missingProgram();
    timeout();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("command functional tests passed\n");
    return 0;
}
