// Local desktop terminal preferences. Neither the server nor a UI bundle can choose a command.
#pragma once

#include <cstdint>
#include <string>

namespace nexus {

struct TerminalConfig {
    static constexpr uint32_t maxScrollback = 1000000;  // checked against Prax in terminals.cpp
    std::string directory;       // new tabs only; empty for home
    uint32_t scrollback = 0;     // zero internally selects Prax's default
    bool prewarm = true;         // POSIX only
    bool wslPlainXterm = false;  // TERM=xterm instead of xterm-256color
};

} // namespace nexus
