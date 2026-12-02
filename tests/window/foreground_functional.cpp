// The foreground process of a real terminal (src/foreground.h), on macOS (sysctl) and Linux (/proc): an interactive bash
// on a pseudoterminal of its own starts `sleep 30`, and the shell's terminal's foreground group becomes sleep's
// with sleep's arguments. A functional test: real processes and real time.

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "foreground.h"

int main() {
    int master = -1;
    const pid_t shell = forkpty(&master, nullptr, nullptr, nullptr);
    if (shell < 0) {
        std::perror("forkpty");
        return 1;
    }
    if (shell == 0) {
        // -i: an interactive shell, with job control, so that sleep runs in a process group of its own, given the
        // terminal, as at a tab's prompt; `; true` keeps bash from running sleep in its own place.
        execl("/bin/bash", "bash", "--noprofile", "--norc", "-i", "-c", "sleep 30; true", static_cast<char*>(nullptr));
        _exit(127);
    }
    int failures = 0;
    std::vector<std::string> args;
    int group = -1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        group = nexus::foregroundGroup(shell);
        args = nexus::processArguments(group);
        if (group > 0 && group != shell && args == std::vector<std::string>{"sleep", "30"}) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::printf("shell %d, foreground group %d:", int(shell), group);
    for (const std::string& a : args) {
        std::printf(" [%s]", a.c_str());
    }
    std::printf("\n");
    if (!(group > 0 && group != shell && args == std::vector<std::string>{"sleep", "30"})) {
        std::fprintf(stderr, "FAIL: the foreground group is not sleep's, with its arguments\n");
        ++failures;
    }
    if (nexus::foregroundArguments(shell) != args) {
        std::fprintf(stderr, "FAIL: foregroundArguments is not processArguments(foregroundGroup)\n");
        ++failures;
    }
    // A process that is gone has no foreground and no arguments.
    if (group > 0) {
        kill(-group, SIGKILL);
    }
    kill(shell, SIGKILL);
    int status = 0;
    waitpid(shell, &status, 0);
    close(master);
    if (nexus::foregroundGroup(shell) != -1 || !nexus::processArguments(shell).empty()) {
        std::fprintf(stderr, "FAIL: a reaped shell still has a foreground or arguments\n");
        ++failures;
    }
    if (nexus::foregroundGroup(0) != -1 || nexus::foregroundGroup(-5) != -1 || !nexus::processArguments(0).empty()) {
        std::fprintf(stderr, "FAIL: no process is not -1 and nothing\n");
        ++failures;
    }
    if (failures != 0) {
        return 1;
    }
    std::printf("foreground_functional: all passed\n");
    return 0;
}
