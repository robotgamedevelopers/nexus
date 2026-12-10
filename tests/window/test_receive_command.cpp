// The attachment upload's command (src/command.h receiveCommand): which program reaches nexus-receive on the server.
// Pure logic: no process runs.

#include <algorithm>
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
    CHECK(there.program == "/usr/bin/ssh");  // never ssh found on PATH (launch_paths.h)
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

// A remote server's private sign-in page (command.h signInForwardCommand): ssh -L port to port on macOS and Linux,
// and the same ssh inside WSL2 on Windows, never ssh run on Windows itself. Plant: drop the wsl branch, and Windows runs
// /usr/bin/ssh, which it has not, and the sign-in fails as "check SSH".
void signInForward() {
    const std::string wsl = "C:\\Windows\\system32\\wsl.exe";
    Command here;
    CHECK(signInForwardCommand("box", 4321, false, "", &here));
    CHECK(here.program == "/usr/bin/ssh");
    const std::vector<std::string> tail{"-L", "127.0.0.1:4321:127.0.0.1:4321", "--", "box", "exec cat >/dev/null"};
    CHECK(here.arguments.size() > tail.size() &&
          std::vector<std::string>(here.arguments.end() - long(tail.size()), here.arguments.end()) == tail);
    CHECK(here.arguments.front() == "-T");
    Command there;
    CHECK(signInForwardCommand("box", 4321, false, wsl, &there));
    CHECK(there.program == wsl);
    CHECK(there.arguments.size() == here.arguments.size() + 2 && there.arguments[0] == "-e" &&
          there.arguments[1] == "ssh" &&
          std::vector<std::string>(there.arguments.begin() + 2, there.arguments.end()) == here.arguments);
    // Codex's callback on 1455, both loopback families when IPv6 loopback is available, IPv4-only otherwise.
    Command codex;
    CHECK(signInForwardCommand("box", 4321, true, wsl, &codex));
    const auto has = [&](const Command& cmd, const std::string& word) {
        return std::find(cmd.arguments.begin(), cmd.arguments.end(), word) != cmd.arguments.end();
    };
    const auto at = [&](const Command& cmd, const std::string& word) {
        return std::find(cmd.arguments.begin(), cmd.arguments.end(), word) - cmd.arguments.begin();
    };
    CHECK(at(codex, "127.0.0.1:1455:127.0.0.1:1455") < at(codex, "--"));
    CHECK(has(codex, "[::1]:1455:127.0.0.1:1455") == ipv6LoopbackAvailable());
    Command codexNoV6;
    CHECK(signInForwardCommand("box", 4321, true, wsl, &codexNoV6, false));
    CHECK(at(codexNoV6, "127.0.0.1:1455:127.0.0.1:1455") < at(codexNoV6, "--"));
    CHECK(!has(codexNoV6, "[::1]:1455:127.0.0.1:1455"));
    Command codexV6;
    CHECK(signInForwardCommand("box", 4321, true, wsl, &codexV6, true));
    CHECK(at(codexV6, "127.0.0.1:1455:127.0.0.1:1455") < at(codexV6, "--") &&
          at(codexV6, "[::1]:1455:127.0.0.1:1455") < at(codexV6, "--"));
    // Refused: a privileged port, no host, a host ssh would read as an option.
    Command none;
    CHECK(!signInForwardCommand("box", 80, false, wsl, &none));
    CHECK(!signInForwardCommand("", 4321, false, wsl, &none));
    CHECK(!signInForwardCommand("-oProxyCommand=x", 4321, false, wsl, &none));
}

} // namespace

int main() {
    withoutWsl();
    throughWsl();
    signInForward();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("receive command unit tests passed\n");
    return 0;
}
