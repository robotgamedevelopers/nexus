// The attachment upload's command (src/command.h receiveCommand): which program reaches nexus-receive on the server.
// Pure logic: no process runs.

#include <cstdio>
#include <string>
#include <vector>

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

const std::string kReceive = "exec \"$HOME/.local/bin/nexus-receive\"";

// macOS and Linux: a server on this machine is reached with no ssh; any other over ssh.
void withoutWsl() {
    const Command here = receiveCommand("localhost", true, "");
    CHECK(here.program == "/bin/sh");
    CHECK((here.arguments == std::vector<std::string>{"-c", kReceive}));
    const Command there = receiveCommand("box", false, "");
    CHECK(there.program == "ssh");
    CHECK((there.arguments == std::vector<std::string>{"-T", "-o", "BatchMode=yes", "--", "box", kReceive}));
}

// Windows: through wsl.exe as the link's relay is. "localhost" is the server in WSL2 beside the window, reached with no
// ssh (whether or not the window marked it local); another host is reached with ssh from WSL2, with WSL2's keys. Never
// ssh run on Windows itself. Plant: drop the wsl branch, and "localhost" becomes ssh from Windows to its own sshd.
void throughWsl() {
    const std::string wsl = "C:\\Windows\\system32\\wsl.exe";
    for (const bool local : {false, true}) {
        const Command here = receiveCommand("localhost", local, wsl);
        CHECK(here.program == wsl);
        CHECK((here.arguments == std::vector<std::string>{"-e", "/bin/sh", "-c", kReceive}));
    }
    const Command there = receiveCommand("box", false, wsl);
    CHECK(there.program == wsl);
    CHECK((there.arguments == std::vector<std::string>{"-e", "ssh", "-T", "-o", "BatchMode=yes", "--", "box", kReceive}));
}

} // namespace

int main() {
    withoutWsl();
    throughWsl();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("receive command unit tests passed\n");
    return 0;
}
