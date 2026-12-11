#pragma once

#include <array>
#include <cstdint>
#include <functional>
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
    // Optional environment lookup hook for deterministic origin-guard unit tests (defaults to std::getenv).
    std::function<std::string(const char*)> getenv_fn;
};

// Runs the C++ vault CLI subcommand (`keygen`, `seal`/`encrypt`, `unseal`/`decrypt`, `inspect`, `rekey`,
// `import-sops`, `import-age`, `help`), providing the standalone C++ vault CLI surface (legacy Go
// `nexus-sops` / `nexus-age-keygen` remain until cutover).
//
// Standalone-file vs live store: `rekey` operates on standalone `.nv2` files; live seat-store rotation
// with registry/key-file updates goes through `VaultStore::rekey_seat(...)`.
//
// Operator-stdout exception (`OutputAlwaysRedacted` / `PrivateKeysStayInVault`): `keygen` without `-o`
// writes the newly generated private identity to operator stdout, and `unseal --format kv|json|raw` writes
// decrypted secret bytes to operator stdout when explicitly requested by the human operator. The vault
// CLI is an operator-only command and is never exposed to walled AI tools or logged to bus/transcripts.
//
// Exit codes: 0 = ok, 1 = runtime/crypto/policy refusal, 2 = usage/argument error.
int run_vault_cli(const std::vector<std::string>& args, CliIo& io, const CliOptions& opts = {});

// Convenience entrypoint wired to std::cin / std::cout / std::cerr.
int run_vault_cli(int argc, char** argv);

} // namespace nexus::app::vault
