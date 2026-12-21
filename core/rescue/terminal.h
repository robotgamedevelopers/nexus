// nexus core: the terminal behind the rescue view (layer 9, docs/design/nexus-2.md).
// Split out of core/supervisor/ (t-n2-core-rescue-terminal-split): RescueTerminal is the interface the daemon
// drives while rescue shows, and ShellTerminal backs it with the person's interactive shell on a pseudo-terminal.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "platform/platform.h"

namespace nexus::core::rescue {

// The terminal behind the rescue view: a shell on a pseudo-terminal (ShellTerminal), so a person at the window can
// recover by hand (`core status`, `core rollback`, `core swap`, ...). A test or a walk gives a fake.
class RescueTerminal {
public:
    virtual ~RescueTerminal() = default;
    virtual platform::Status start(std::uint16_t cols, std::uint16_t rows) = 0;
    // Whether the shell runs; false once it has ended (it is started again while rescue shows).
    virtual bool running() = 0;
    // What the shell wrote since the last call, appended to `out`.
    virtual void read(std::vector<std::uint8_t>& out) = 0;
    virtual platform::Status write(const std::vector<std::uint8_t>& bytes) = 0;
};

// Pure builder for ShellTerminal's spawn options (unit-tested without spawning a process):
// - uses `env_shell` when it is an absolute path, otherwise falls back to "/bin/sh";
// - prepends `<root>/cores/<core_id>` to PATH when `core_id` is non-empty;
// - strips prior TERM/PATH/NEXUS_CORE_ROOT entries from `env_entries` and sets TERM=xterm, PATH, NEXUS_CORE_ROOT;
// - binds stdin/stdout/stderr to `terminal_handle` with `terminal = true` and `inherit_environment = false`.
platform::SpawnOptions build_shell_spawn_options(const std::string& root, const std::string& core_id,
                                                 const std::string& env_shell, const std::string& env_path,
                                                 const std::vector<std::string>& env_entries,
                                                 platform::native_handle terminal_handle);

// The person's shell ($SHELL, else /bin/sh), interactive, in the root, with TERM=xterm, NEXUS_CORE_ROOT set and this
// core build's directory first on PATH, so `core status "$NEXUS_CORE_ROOT"` runs this core. Windows uses the system
// command processor with AutoRun disabled and a private pseudoconsole.
class ShellTerminal final : public RescueTerminal {
public:
    ShellTerminal(std::string root, std::string core_id);
    platform::Status start(std::uint16_t cols, std::uint16_t rows) override;
    bool running() override;
    void read(std::vector<std::uint8_t>& out) override;
    platform::Status write(const std::vector<std::uint8_t>& bytes) override;

private:
    std::string root_, core_id_;
#if defined(_WIN32)
    platform::PseudoConsole console_;
#else
    platform::Handle controller_;
#endif
    platform::Process shell_;
};

}  // namespace nexus::core::rescue
