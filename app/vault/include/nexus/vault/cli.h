#pragma once

#include <array>
#include <cstdint>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace nexus::app::vault {

// I/O streams injected into the C++ vault CLI so unit tests run completely offscreen and deterministically.
struct CliIo {
    std::istream* in = nullptr;
    std::ostream* out = nullptr;
    std::ostream* err = nullptr;
};

// Optional hooks for deterministic unit testing (never exposed via CLI argv flags).
struct CliOptions {
    std::optional<std::array<std::uint8_t, 64>> deterministic_seed;
};

// Runs the C++ vault CLI subcommand (`keygen`, `seal`/`encrypt`, `unseal`/`decrypt`, `inspect`, `rekey`,
// `import-sops`, `import-age`, `help`) replacing legacy Go `nexus-sops` and `nexus-age-keygen`.
// Exit codes: 0 = ok, 1 = runtime/crypto/policy refusal, 2 = usage/argument error.
int run_vault_cli(const std::vector<std::string>& args, CliIo& io, const CliOptions& opts = {});

// Convenience entrypoint wired to std::cin / std::cout / std::cerr.
int run_vault_cli(int argc, char** argv);

} // namespace nexus::app::vault
