// Where the window finds the programs it starts on its own: never by bare name on a search path, where whatever a
// PATH finds first would run in their place (roadmap t-edge-17). ssh on macOS and Linux is /usr/bin/ssh; wsl.exe on
// Windows is the one in Windows' system directory (System32, from GetSystemDirectoryW). Each is checked before it is
// started, and a missing one is a loud error that names the path and what to install.
//
// The decisions are pure and take their lookups as arguments (a directory, a file check), so tests inject them; this
// machine's lookups are systemDirectory() and isFileHere().
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <system_error>

namespace nexus {

// ssh on macOS and Linux: the system's OpenSSH client.
constexpr const char* kSystemSsh = "/usr/bin/ssh";
// wsl.exe's file name, in Windows' system directory.
constexpr const char* kWslFile = "wsl.exe";

using IsFile = std::function<bool(const std::string&)>;

// This machine's file check: a regular file at `path`, links followed, never an exception.
inline bool isFileHere(const std::string& path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

// A full path: POSIX (/...) or a Windows drive's (X:\... or X:/...).
inline bool isFullPath(const std::string& path) {
    if (!path.empty() && path.front() == '/') return true;
    return path.size() > 2 && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

// wsl.exe in `systemDirectory` (Windows' system directory, as GetSystemDirectoryW gives it), or empty when the
// directory is unknown (empty) or not a full path: never the bare name.
inline std::string wslIn(const std::string& systemDirectory) {
    if (!isFullPath(systemDirectory)) return {};
    std::string path = systemDirectory;
    if (path.back() != '\\' && path.back() != '/') path += '\\';
    return path + kWslFile;
}

// Empty when `program` is a full path that `isFile` finds; else why the window cannot start it, as one sentence that
// names the path and what to do (for the caller to show, not to swallow).
inline std::string missingProgram(const std::string& program, const IsFile& isFile) {
    if (program.empty())
        return "nexus could not find the system's wsl.exe: Windows did not say where its system directory is";
    if (!isFullPath(program))
        return "nexus starts programs by full path only, and `" + program + "` is not one";
    if (isFile(program)) return {};
    if (program == kSystemSsh)
        return std::string("nexus starts ssh as ") + kSystemSsh + ", and there is no file there; install the OpenSSH "
            "client so that " + kSystemSsh + " exists";
    const std::string name = program.substr(program.find_last_of("\\/") + 1);
    if (name == kWslFile)
        return "nexus starts WSL2 through " + program + ", and there is no file there; install WSL with `wsl "
            "--install` in PowerShell and restart Windows";
    return "nexus starts " + program + ", and there is no file there";
}

// This machine's: Windows' system directory (GetSystemDirectoryW, in UTF-8), empty elsewhere or when Windows does not
// give it; and wsl.exe in it (wslIn), empty when there is none to name.
std::string systemDirectory();
std::string systemWsl();

} // namespace nexus
