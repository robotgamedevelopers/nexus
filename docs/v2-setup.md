# Setting up nexus v2 on a fresh Mac (in progress)

> **Truthful `v2` status:** `v2` is under active development toward the Patrick L1–L6 delivery milestones ([ROADMAP.md](ROADMAP.md)).
> - **Implemented on `v2` today:** `core/` kernel targets, `app/` engine libraries, `game/` Starlark modules, explicit pinned app-signing (`nexus-core keygen`, `sign-app`, `trust-key`, `install --trusted-keys`, zero TOFU), and unit/mock-backed verification tests.
> - **Still in progress (marked below):** Config-driven roster & owner identity (L2), live window-to-server `WindowSync` and real Claude/Codex CLI turns with sign-in (L3), real interactive `Nexus.app` window & hotkey overlay (L4), automated TCC reset/preflight & install audit fixes (L5b), and cold-start acceptance (L6).

### 1. Prerequisites

Check that the fresh Apple Silicon Mac has:
- Xcode Command Line Tools (`xcode-select -p`)
- CMake 3.28+, Ninja, and Rust/Cargo (`command -v cmake ninja cargo`)
- At least one harness CLI installed for L3(b)+ real turns (`command -v claude` or `command -v codex`)

### 2. Build nexus v2

On a fresh `$HOME` with an empty Cargo cache, either pre-fetch Rust crates (`cargo fetch --manifest-path app/starlark/rust/Cargo.toml`) or pass `-DNEXUS_CARGO_OFFLINE=OFF` so offline builds do not fail resolving crates such as `allocative`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DNEXUS_CARGO_OFFLINE=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure -L unit
```

### 3. Generate a signing key, pin the trust root, and sign the app (no TOFU)

`nexus-core` **refuses** unsigned or unpinned application modules (`trusted_keys missing ...`) and **never** trusts a signing key on first use from a CLI argument (`whole.md` H8). Overwriting an existing different trust root is also refused unless `--replace` is passed (which prints and logs old and new SHA-256 fingerprints).

Run these steps from outside any live nexus session:

```sh
# 1. Generate an Ed25519 + ML-DSA-65 signing keypair (private key written 0600; keep it offline/owner-only)
./build/core/nexus-core keygen --id local-mac --out-key "$HOME/.nexus/signing.key" --out-pub "$HOME/.nexus/signing.pub"

# 2. Sign ./build/application.dylib to a signature file
./build/core/nexus-core sign-app --key "$HOME/.nexus/signing.key" --app ./build/application.dylib --out ./build/application.sig

# 3. Pin the public key explicitly as the trust root (creates ~/.nexus/core if missing)
./build/core/nexus-core trust-key --root "$HOME/.nexus/core" --key-file "$HOME/.nexus/signing.pub"

# 4. Install core + boot launcher + signed application.dylib
./build/core/nexus-core install \
  --root "$HOME/.nexus/core" \
  --executable ./build/core/nexus-core \
  --install-boot \
  --trusted-keys "$HOME/.nexus/signing.pub" \
  --app ./build/application.dylib \
  --signature-file ./build/application.sig \
  --write-service
```

Check that `$HOME/.nexus/core/trusted_keys` exists and matches `$HOME/.nexus/signing.pub`.

### 4. macOS code signing & TCC privacy grants *(L5b — in progress)*

- `core/cmake/macos_signing.cmake` uses `"Nexus Local Signer"` when present in the login keychain (falling back to ad-hoc signing otherwise).
- Automated TCC grant reset on upgrade from ad-hoc signing (`t-v2-macos-tcc-reset`) and privacy preflight before opening guarded folders (`t-v2-tcc-preflight`) are tracked under L5b.

### 5. Configuration & first Claude turn *(L2, L3, L4, L6 — in progress)*

- **L2 (in progress):** Configure human owner and AI roster (`ais.json` / `accounts.json`: first AI admin, additional AIs sandboxed).
- **L3–L4 (in progress):** Launch real interactive `Nexus.app` (hotkey overlay), sign in to Claude/Codex, and run live turns.
- **L6 (acceptance):** Fresh macOS login follows these steps cold and completes a real Claude turn.
