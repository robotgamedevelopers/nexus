// nexus core: the terminal behind the rescue view. See terminal.h.
#include "rescue/terminal.h"

#include <cstddef>
#include <utility>

namespace nexus::core::rescue {

platform::SpawnOptions build_shell_spawn_options(const std::string& root, const std::string& core_id,
                                                 const std::string& env_shell, const std::string& env_path,
                                                 const std::vector<std::string>& env_entries,
                                                 platform::native_handle terminal_handle) {
    std::string shell = (!env_shell.empty() && env_shell[0] == '/') ? env_shell : "/bin/sh";
    std::string path = env_path;
    if (!core_id.empty()) {
        path = root + "/cores/" + core_id + (path.empty() ? "" : ":" + path);
    }
    platform::SpawnOptions sp{};
    sp.argv = {std::move(shell), "-i"};
    sp.inherit_environment = false;
    for (const std::string& entry : env_entries) {
        const std::string name = entry.substr(0, entry.find('='));
        if (name != "TERM" && name != "PATH" && name != "NEXUS_CORE_ROOT") {
            sp.environment.push_back(entry);
        }
    }
    sp.environment.push_back("TERM=xterm");
    sp.environment.push_back("PATH=" + path);
    sp.environment.push_back("NEXUS_CORE_ROOT=" + root);
    sp.directory = root;
    sp.handles = {{0, terminal_handle}, {1, terminal_handle}, {2, terminal_handle}};
    sp.terminal = true;
    return sp;
}

ShellTerminal::ShellTerminal(std::string root, std::string core_id)
    : root_(std::move(root)), core_id_(std::move(core_id)) {}

platform::Status ShellTerminal::start(std::uint16_t cols, std::uint16_t rows) {
#if defined(_WIN32)
    std::string command;
    if (auto s = platform::system_command_processor(command); !s.ok()) return s;
    platform::SpawnOptions sp{};
    sp.argv = {command, "/D", "/Q"};
    sp.directory = root_;
    sp.inherit_environment = false;
    for (const std::string& entry : platform::environment_entries()) {
        std::string name = entry.substr(0, entry.find('='));
        for (char& c : name) {
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        }
        if (name != "PATH" && name != "TERM" && name != "NEXUS_CORE_ROOT")
            sp.environment.push_back(entry);
    }
    std::string path;
    (void)platform::environment_value("PATH", path);
    if (!core_id_.empty())
        path = root_ + "\\cores\\" + core_id_ + (path.empty() ? "" : ";" + path);
    sp.environment.push_back("PATH=" + path);
    sp.environment.push_back("TERM=xterm");
    sp.environment.push_back("NEXUS_CORE_ROOT=" + root_);
    return console_.start(cols, rows, sp, shell_);
#else
    platform::Handle controller, terminal;
    if (platform::Status s = platform::open_terminal(controller, terminal, cols, rows); !s.ok()) {
        return s;
    }
    std::string shell;
    (void)platform::environment_value("SHELL", shell);
    std::string path;
    (void)platform::environment_value("PATH", path);
    platform::SpawnOptions sp = build_shell_spawn_options(root_, core_id_, shell, path,
                                                          platform::environment_entries(), terminal.get());
    if (platform::Status s = platform::Process::spawn(sp, shell_); !s.ok()) {
        return s;
    }
    controller_ = std::move(controller);
    return platform::Status{};
#endif
}

bool ShellTerminal::running() {
    if (!shell_.running()) {
        return false;
    }
    bool ended = false;
    platform::ExitStatus status{};
    if (!shell_.poll(ended, status).ok() || ended) {
#if defined(_WIN32)
        shell_ = platform::Process{};
        console_.close();
#else
        controller_.reset();
#endif
        return false;
    }
    return true;
}

void ShellTerminal::read(std::vector<std::uint8_t>& out) {
    std::uint8_t buf[4096];
    for (int i = 0; i < 16; ++i) {
        std::size_t got = 0;
#if defined(_WIN32)
        const auto status = console_.read(buf, sizeof buf, got);
#else
        if (!controller_.valid()) return;
        const auto status = platform::read_terminal(controller_, buf, sizeof buf, got);
#endif
        if (!status.ok() || got == 0) {
            return;
        }
        out.insert(out.end(), buf, buf + got);
    }
}

platform::Status ShellTerminal::write(const std::vector<std::uint8_t>& bytes) {
#if defined(_WIN32)
    return console_.write(bytes.data(), bytes.size());
#else
    return platform::write_all(controller_, bytes.data(), bytes.size());
#endif
}

}  // namespace nexus::core::rescue
