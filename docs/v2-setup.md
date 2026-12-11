# Set up nexus v2 on a fresh Mac

> **Current `v2` status (truthful snapshot):** `v2` is under active development toward the Patrick L1–L6 delivery milestones ([ROADMAP.md](ROADMAP.md)).
> - **Working today on `v2`:** Kernel (`core/` L1–L9), engine libraries (`app/` A1–A13), Starlark game layer (`game/` S1–S9), explicit pinned app-signing trust root (`core trust-key` / `core install --trusted-keys`, zero TOFU), and mock-backed verification harnesses.
> - **Still in progress (marked explicitly in steps below):** Config-driven roster & owner identity (L2), live window-to-server `WindowSync` and real Claude/Codex CLI turns with sign-in (L3), real interactive `Nexus.app` window & hotkey overlay (L4), automated TCC reset/preflight & install audit fixes (L5b), and cold-start acceptance (L6).
> - To install the current working interactive v1 app today, use branch `main` and follow [docs/setup.md](setup.md).

You are the AI setting up `v2` on a fresh Apple Silicon Mac. Follow each step in order and verify every check before moving on.

## 1. Prerequisites

Check that the machine has:
- Apple Silicon macOS (macOS 15+ / 26 recommended)
- Xcode Command Line Tools (`xcode-select -p`)
- CMake 3.28+, Ninja, and Rust/Cargo (`command -v cmake ninja cargo`)
- At least one harness CLI installed for L3(b)+ real turns (`command -v claude` or `command -v codex`)

## 2. Build nexus v2

Clone or open the repository on branch `v2` and configure a Release build:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Verify the core and engine unit tests pass:

```sh
ctest --test-dir build --output-on-failure -L unit
```

## 3. Pin the app-signing trust root (explicit trust, no TOFU)

`nexus-core` **refuses** unsigned or unpinned application modules (`trusted_keys missing ...; refusing unsigned/unpinned builds`) and **never** trusts a signing key on first use from a CLI argument (`whole.md` H8).

Pin the public key file (`KEY_ID ED25519_PK_HEX MLDSA65_PK_HEX`, one key per line) explicitly from outside any live nexus session:

```sh
./build/core/nexus-core trust-key --root "$HOME/.nexus/core" --key-file /path/to/trusted_keys.pub
```

Or pass `--trusted-keys /path/to/trusted_keys.pub` directly to `nexus-core install`:

```sh
./build/core/nexus-core install   --root "$HOME/.nexus/core"   --executable ./build/core/nexus-core   --install-boot   --trusted-keys /path/to/trusted_keys.pub   --app ./build/app/application.dylib   --signature /path/to/application.sig   --write-service
```

Check that `$HOME/.nexus/core/trusted_keys` exists and matches your pinned public key file before placing or activating any application build.

## 4. macOS code signing & TCC privacy grants

- **Persistent local signer:** `core/cmake/macos_signing.cmake` signs macOS binaries with the persistent `"Nexus Local Signer"` identity so privacy grants survive upgrades.
- **TCC grants *(L5b — in progress)*:** Upgrading from ad-hoc signing to a persistent signer requires resetting per-folder TCC grants and naming `AssociatedBundleIdentifiers` in the LaunchAgent (`t-v2-macos-tcc-reset`), and preflighting guarded folders (`Documents`, `Desktop`, `Downloads`, external/network volumes) before opening an AI workspace (`t-v2-tcc-preflight`). Until L5b lands, grant Terminal/Nexus access only to its own workspace directory.

## 5. Configuration (`ais.json`, `accounts.json`, owner & role)

*(L2 — in progress: removing hard-coded roster defaults in `app/engine/engine.cpp`.)*

Once L2 lands, configure:
1. **Owner:** set the human owner in the server config (never hard-coded).
2. **Roster (`ais.json` / `accounts.json`):** list each AI, its harness (`claude`, `codex`, etc.), and its role:
   - First AI (installer) defaults to **admin** (`"admin": true`, runs as your login).
   - Every additional AI defaults to **sandboxed** (walled to its workspace, credentials held in the server vault).

## 6. First interactive launch & Claude turn

*(L3(a)/(b), L4, L6 — in progress.)*

1. Launch `Nexus.app` (L4 real interactive core + app window with `⌘-~` hotkey overlay).
2. Sign in to your Claude/Codex account inside the nexus window (L3(b)).
3. Select the first AI tab from the roster, send a prompt, and verify a real Claude turn completes and persists across restart (L6 acceptance).
