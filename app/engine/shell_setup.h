// What an AI's project_shell finds on its PATH, and what its wall must read to run it (v1.0.80,
// drivers/rpc/nexus_rpc/project_tools.py login_path, developer_bin, toolchain_reads): the PATH the person's own shell
// startup gives, each folder of it, and the toolchain each program in it leads to.
//
// It runs the login shell (ten seconds at most) and reads folders: for a worker thread, never the engine's loop.
#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace nexus::app::engine {

// The PATH a shell gets when the person's own shell startup gives none.
extern const char* const kShellSystemPath;

// The absolute folders of `said` (what the login shell printed after its mark) and then the system's, each once.
std::string shell_path_from(const std::string& said);

// Runs `shell` for its PATH, started in /, with `home` as its HOME; empty when it gives none, or not in `timeout_ms`.
// `login`: with -l, its startup files a login's (.zprofile, .profile), as v1's window started nexus-server in one. It is not
// an interactive shell: a PATH set only in .zshrc is not heard. csh and tcsh take no -l beside -c, and read .cshrc anyway.
std::string login_shell_path(const std::string& shell, const std::string& home, const std::string& user,
                             const std::atomic<bool>& cancel, int timeout_ms = 10000, bool login = false);

// macOS: `path` with the active developer directory's usr/bin just before /usr/bin. /usr/bin's python3, git and make
// there are shims that start xcodebuild when they find no cache, which the wall denies its watchers.
std::string with_developer_bin(const std::string& path, const std::string& developer_dir);

// What a shell must read to run what is on `path`: each folder, and the toolchain each link in one leads to
// (sdk/bin/go -> sdk/go1.26.10). Never one for which `granted` says no, the root, a volume or a user's home whole, or
// what the wall reads anyway (`system`).
std::vector<std::string> toolchain_reads(const std::string& path, const std::vector<std::string>& system,
                                         const std::function<bool(const std::string&)>& granted);

// The person's shell PATH, worked out once for the server (each folder by its real path, the developer directory in
// its place). Any worker may ask; the first works it out and the others wait for it.
class ShellPath {
public:
    // `fixed`: the PATH to give without running anything (tests); empty: the login shell's.
    explicit ShellPath(std::string fixed = {}) : path_(std::move(fixed)) {}
    std::string get(const std::atomic<bool>& cancel);

private:
    std::mutex mu_;
    std::string path_;
    int failed_ = 0;  // a shell too slow once is asked again; one that fails three times is asked no more
};

}  // namespace nexus::app::engine
