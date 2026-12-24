# v1 parity fixture: PORTS row 70 (renderer update library validation)

PORTS row 70: v1.0.72, PR #1778 (main commit `7a0e67300`, read at main `01058c7a`; the same at v1.0.80, `6f6b54693`). Behaviour: team-signed
renderer updates require macOS library validation. The mapped CodeDirectory is checked before activation, and an
unvalidated reload is refused. v2 home: A1 `app/runtime/loader.cpp` and `core/cmake/macos_signing.cmake`. Done
check: a reload of a module signed by another team, or with validation off, is refused and the old module stays.

All data here is synthetic. Team `ABCDE12345` is the made-up team id v1's own test uses
(`tests/model/client_signing.cmake` line 47). `synthetic-team-signer` and `synthetic-local-signer` are placeholder
identity names. Nothing is signed and no keychain, certificate or key is read. Signature blobs are hand-built bytes.

## Files and the v1 source lines behind them

All paths are `git show 01058c7a:<path>`; the cited code is the same at release v1.0.80.

- `reload-cases.tsv`: 9 cases, the reload gate's decision table. Sources:
  - `src/client_module_checks.h` 46-53 (`attemptModule`): a team build with no verified hash is refused before anything
    is opened. `check()` runs before and after `open()`. A team build then requires the mapped hash to equal the
    verified one. Only then does `activate()` run.
  - `src/client_reload.mm` 269-273: `expected` is the module's CodeDirectory hash, verified for the host's team
    (`verifiedHash`, 120-134). `check` is the pinned file's identity (device, inode, size, mtime and ctime with ns,
    `PinnedModule::matches` 106-110) plus, on team builds only, live library validation (`libraryValidation`,
    113-118: `csops` status flags must include `CS_VALID | kSecCodeSignatureRuntime | kSecCodeSignatureLibraryValidation`).
  - `src/client_reload.mm` 297-301: any outcome other than Loaded closes the new library. Activation never ran, so
    `ready` and `revisions` still hold the previous module ("previous_module = stays").
  - `tests/model/reload_attempts_test.cpp` 75-103 (`onlyTheVerifiedCopy`) covers cases 1-8. `local-file-swapped-inode`
    follows from the same lines: the file check applies without a team too.
  - `opens` and `activations` count `dlopen` and entry-point calls. On a refused team reload with validation off or no
    verified hash, nothing is opened.
- `code-directory.tsv`: 72 cases for the bounded parse of the embedded signature that yields the primary SHA-256
  CodeDirectory, which is hashed and compared with the verified hash. Source: `src/client_module_checks.h` 21-43
  (`moduleDirectory`). The valid blob, the 64 truncations, `directory-size-past-blob` and `blob-length-past-bytes` are
  v1's `boundedSignature` test (`tests/model/reload_attempts_test.cpp` 105-121). The other five cases (wrong blob magic,
  wrong directory magic, SHA-1 hash type, hash size 20, directory offset inside the index) each hit one clause of
  lines 27, 36 and 38. They were checked against a line-by-line transcription of `moduleDirectory`. Hex is lowercase.
  `-` means zero bytes. Expected `20:44` is the directory's offset and size inside the blob.
- `signing.tsv`: the packaging rule. Source: `cmake/package_client_module.cmake` 40-49. With a team, the renderer
  module and the containing app (host) are both signed with `--options runtime,library`. Local and ad hoc builds
  have no `--options`. `tests/model/client_signing.cmake` 19-28: no `--entitlements` (in particular, no
  `disable-library-validation`). The module is signed before the app (lines 29-37). `docs/builds.md` 391-394
  (after #1778): this covers the server too, which runs from the same executable.
- `sections.tsv`: the renderer layout check run before signing. Source: `cmake/package_client_module.cmake` 16-38
  (`otool -arch all -l` over every slice, then `nexus_renderer_layout_error`). Team builds stop with `FATAL_ERROR`. Local
  and ad hoc builds get a `WARNING`. Messages are v1's exact text. `tests/model/client_signing.cmake` 59-68.
- `messages.tsv`: v1's exact stderr lines. Sources: `src/client_reload.mm` 256 and 301.

## Mapping to v2

v1's renderer is `nexus-client-<rev>.bundle`, hot-reloaded by the window (`src/client_reload.mm`). In v2 the
hot-reloaded module is `application.dylib`, loaded by `AppModule::load` (`app/runtime/loader.cpp`) and signed by
`nexus_core_sign_program` (`core/cmake/macos_signing.cmake`, called from `app/CMakeLists.txt` for `application`,
`nexus-engine` and `nexus_unified_client_app`). "Host" in `signing.tsv` means the v2 programs that load it.
