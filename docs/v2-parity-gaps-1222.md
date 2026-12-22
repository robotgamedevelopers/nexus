# v1 parity gaps on origin/v2 e78f32ba9

Ran on amd-1 (fleet Linux, not Studio) at `/home/johnny/v2-parity-1222`, commit `e78f32ba98948f0b0ae853639ad224782285612a`.

Configure: `-DNEXUS_V1_PARITY_TESTS=ON -DNEXUS_STARLARK_CARGO_OFFLINE=OFF -DCMAKE_BUILD_TYPE=Release`. Cargo 1.98.1 from `/opt/nova/sdk`. Offline cargo is the default and cannot see `allocative`; fetching crates.io was required to link restart and ui. That flag is not a tree change.

Command: `ctest --no-tests=error -V -R '^v1_parity_(registry|restart|ui)$'`

Result: 0 of 3 passed. No product code was changed. These rows stay red until Rowan picks which v1 strings and schemas v2 should still match.

## v1_parity_registry

79 cases, 17 differ. 83 checks, 17 failed.

- `tools/list nexus_config description`: got "Watch nexus friend configuration changes via nova-config." The v1 text is the long query/capability description.
- `tools/list nexus_config inputSchema`: got `action`, `args`, `waitSeconds`. v1 also requires `action` and lists `kind`, `name`, `reason`, `since`, `runId`, `fields`, `after`, `waitSeconds` (0..8), `dryRun`, `limit`.
- inventory that is not JSON: got "invalid JSON". v1 says "invalid character 'g' looking for beginning of value".
- capability refusals name "the server's tool-grants" instead of the fixture path under `/tmp/nexus-v1-parity-registry-.../server/tool-grants`. Rows: machine set studio, machine add box, service remove bus, friend set wren, rented set box, another op's capability, another AI's grant, a tool-grants others can read, one malformed line voids every grant.
- `admin runs as given: machine list --pg`: v2 refuses (`--pg`, `--actor` and `--output` are set by nexus) and does not run nova-config. v1 expected the stub to run with `isError` false.
- `nexus_config` local helper: got "local config helper is not configured" for a write without its capability, the admin mark, `registry.*` is not `config.*`, and inventory of records with no machine. v1 expected the capability sentence or "nexus's own records hold no machines".

## v1_parity_restart

8 passed, 6 failed, 24 listed as fixture-only (no v2 seam). Listed rows are not failures.

- `answer-idle`, `answer-no-driver-yet`, `two-sessions-only-this-ai`, `whitespace-around`: v2 says this clears queued person prompts and self-wakes, and peer mail stays held. v1 says everything else goes: queued work, wakes and timers, and declarations.
- `answer-mid-turn`: v2 waits for open turns to stop. v1 says the work that ran is stopped and the driver ends with its child agents.
- `words-after`: v2 says use `/restart` on its own. v1 also offers `/restart window`.

## v1_parity_ui

54 of 60 v1 cases pass.

- `T01-tools-list`: v2 says use unset to restore a default, or undo to revert the last change. v1 says undo, or deleting `~/.nexus/client/ui-layer.json`, restores the defaults.
- `C03-show-key-not-in-config` and `C20-show-unknown-field`: the note names `scripts/views/theme.star`. v1 names `client/window.star`.
- `C13-server-key` and `C21-show-server-key`: the unknown-key refusal lists 24 v2 settings (`client_lock` through `window_keys`). v1 lists the longer client set, starting at `account_auto_label`.
- `D02-show-all`: the effective layer includes v2 `tab_style`, `theme_mode`, and `transcript_style`. v1's effective object is the smaller overlay and `ui_colors` fixture, and the locked reasons differ.
