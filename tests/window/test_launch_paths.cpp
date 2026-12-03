// Where the window finds the programs it starts (src/launch_paths.h, roadmap t-edge-17): /usr/bin/ssh, and wsl.exe in
// Windows' system directory, never a bare name found on PATH; a missing one is a loud error naming the path. Pure
// logic: the directory and the file check are injected, so no file is looked at and no process runs. It runs on every
// platform, so the Windows choice is checked on macOS and Linux too.

#include <cstdio>
#include <set>
#include <string>

#include "command.h"
#include "launch_paths.h"
#include "terminal_launch.h"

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

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// An injected file check: only the paths named are files.
IsFile files(std::set<std::string> present) {
    return [present = std::move(present)](const std::string& path) { return present.contains(path); };
}

// wsl.exe is the one in the system directory Windows gives, with or without its trailing separator. Plant: return
// kWslFile for an unknown directory, and the bare name is back on PATH.
void wslFromTheSystemDirectory() {
    CHECK(wslIn("C:\\Windows\\System32") == "C:\\Windows\\System32\\wsl.exe");
    CHECK(wslIn("C:\\Windows\\System32\\") == "C:\\Windows\\System32\\wsl.exe");
    CHECK(wslIn("D:/Win/System32") == "D:/Win/System32\\wsl.exe");
    // Unknown or not a full path: no program at all, never the bare name.
    CHECK(wslIn("").empty());
    CHECK(wslIn("System32").empty());
    CHECK(wslIn("\\Windows\\System32").empty());
}

// ssh is /usr/bin/ssh, in the upload and in the sign-in page's forward alike. Plant: "ssh" in receiveCommand.
void sshByFullPath() {
    CHECK(std::string(kSystemSsh) == "/usr/bin/ssh");
    CHECK(receiveCommand("box", false, "").program == kSystemSsh);
    Command forward;
    CHECK(signInForwardCommand("box", 4321, false, "", &forward));
    CHECK(forward.program == kSystemSsh);
    // Through WSL2 on Windows: the wsl.exe given, which is System32's.
    const std::string wsl = wslIn("C:\\Windows\\System32");
    CHECK(receiveCommand("box", false, wsl).program == wsl);
}

// The check before a start: a present program is started; a missing one is said, by its path and what to install.
// Plant: return {} for a missing file, and the start fails as a bare "not found" or not at all.
void missingProgramsAreLoud() {
    const IsFile here = files({"/usr/bin/ssh", "C:\\Windows\\System32\\wsl.exe", "/bin/sh"});
    const IsFile none = files({});
    CHECK(missingProgram("/usr/bin/ssh", here).empty());
    CHECK(missingProgram("C:\\Windows\\System32\\wsl.exe", here).empty());
    CHECK(missingProgram("/bin/sh", here).empty());

    const std::string ssh = missingProgram("/usr/bin/ssh", none);
    CHECK(has(ssh, "/usr/bin/ssh") && has(ssh, "OpenSSH"));
    const std::string wsl = missingProgram("C:\\Windows\\System32\\wsl.exe", none);
    CHECK(has(wsl, "C:\\Windows\\System32\\wsl.exe") && has(wsl, "wsl --install"));
    CHECK(has(missingProgram("/opt/x/tool", none), "/opt/x/tool"));
    // No system directory: said, not tried on PATH.
    CHECK(has(missingProgram(wslIn(""), here), "system directory"));
    // A bare name is refused even when a file by that name would be found.
    const std::string bare = missingProgram("ssh", files({"ssh"}));
    CHECK(has(bare, "full path") && has(bare, "`ssh`"));
    CHECK(!missingProgram("wsl.exe", files({"wsl.exe"})).empty());
}

// Full paths, POSIX and Windows; nothing else.
void fullPaths() {
    CHECK(isFullPath("/usr/bin/ssh"));
    CHECK(isFullPath("C:\\Windows"));
    CHECK(isFullPath("c:/Windows"));
    CHECK(!isFullPath(""));
    CHECK(!isFullPath("ssh"));
    CHECK(!isFullPath("C:"));
    CHECK(!isFullPath("C:wsl.exe"));
    CHECK(!isFullPath("1:\\x"));
}

// The terminal tab's shell and its probe on Windows start the same wsl.exe the window finds (systemWsl): System32's
// there, and none on macOS and Linux, which have no system directory to give.
void terminalUsesSystemWsl() {
    CHECK(terminalLaunch(ShellHost::Wsl2, "", "").program == systemWsl());
    CHECK(wsl2Probe("").program == systemWsl());
#if defined(_WIN32)
    CHECK(isFullPath(systemDirectory()));
    CHECK(systemWsl() == wslIn(systemDirectory()));
    CHECK(missingProgram(systemWsl(), isFileHere).empty());
#else
    CHECK(systemDirectory().empty());
    CHECK(systemWsl().empty());
#endif
}

} // namespace

int main() {
    wslFromTheSystemDirectory();
    sshByFullPath();
    missingProgramsAreLoud();
    fullPaths();
    terminalUsesSystemWsl();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("launch paths unit tests passed\n");
    return 0;
}
