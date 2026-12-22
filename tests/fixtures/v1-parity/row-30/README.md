# v1 parity fixture: PORTS row 30, the UI comes from the server

Row (PORTS-sync.md, 30): v1.0.70-1.0.72, #1701, #1703, #1707. Every linked window runs the server's client bundle
(stamped in Hello, carried per link once the stamp differs); a hidden window takes it on the link's thread; loaded
policy is validated while hidden. v2 home: A10 `app/sync/server_sync.cpp`, `app/sync/window_sync.cpp`; A13 Starlark
live reload of `scripts/views`. Done check: a remote window with an old stamp receives the bundle while hidden, and a bad
bundle is refused with the last good kept.

Source: release v1.0.80 (`6f6b54693`), the same as `main` at 01058c7a (v1.0.73), where the lines are cited. PR commits: #1701 62b4a1900, #1703 5d1bb768c, #1707 5ce6f4e99. All data here is
synthetic: invented stamps (`1111`, `L`, `S`...) and tiny made-up bundles. Nothing secret; only UI policy rides this
path in v1 (docs/ui-configuration.md:129-130, "no grant, identity, account, credential or client config").

In v2 the bundle is `scripts/views` Starlark rather than v1's JSON policy bundle, so the bundles here are opaque bytes for
A10 (stamp, carry, decide) and one Starlark module (`scripts/views/fixture_row30.star`) for A13's validator.

## Files and where each case comes from (paths at 01058c7a, the same at v1.0.80)

| File | Cases | v1 source |
|---|---|---|
| `bundles/*.bin` | 8 synthetic bundles | - |
| `stamps.tsv` | S1-S8: stamp of each bundle | `src/sync/ui_bundle.cpp:7-19` (FNV-1a 64, offset 0xcbf29ce484222325, prime 0x100000001b3, 16 lowercase hex, empty bytes give empty: no bundle); `tests/sync/ui_bundle_test.cpp` `stamps()` (S1 `"a"` = `af63dc4c8601ec8c`, S2, S3/S4 differ) |
| `link_carries.tsv` | L1-L5: the server's decision per link | `src/sync/ui_bundle.cpp:28-31` `UiBundleLink::carries` (sticky once stamps differ; nothing to a window without the `ui-bundle` capability, `src/sync/formats.h:134`; nothing when the server has none); `ui_bundle_test.cpp` `serverDecision()` (L1-L4); L5 from the same lines: `sent` stays set when the server's bundle goes, nothing is carried while it is empty, and the next deploy is carried |
| `window_steps.tsv` | W1-W3 (16 steps): the window's decision | `src/sync/ui_bundle.cpp:33-62` `UiBundleWindow::connected/got/checked`, step names `in-sync`/`refused`/`kept`/`check`; `ui_bundle_test.cpp` `windowDecision()` (W1, W2); W3 from the arm order at `ui_bundle.cpp:37-41` (a file already equal to the server's is in sync even after that stamp was refused) |
| `hidden_link.tsv` | H1-H7: server and window over one link, the window hidden | #1703: `tests/window/client_bundle_functional.cpp` (hidden: nothing polls the link, no frame) and `src/link/client.h:50-54` (`uiBundleStamp` asked before each bootstrap, `uiBundleArrived` on the link's thread); taken/refused/kept: `src/client_bundle.cpp:45-91` (`takeServerBundle`, validator before any write, refused never written), `tests/window/client_bundle_test.cpp`; carries: `tests/link/link_e2e.cpp` (`link_e2e_ui_bundle`, #1701: carried to windows whose Hello differs, again at each deploy and a deploy back, never to an older window); log lines `src/client_bundle.cpp:140-147`. Refused bundles log nothing again (H7 third settle), `client_bundle.cpp:138-147` logs only Check and Kept |
| `views_reload.tsv` | V1 (3 loads): refused bundle, last good kept | v1: `tests/window/client_bundle_test.cpp` ("refused: never written; the window's file stays"); v2 A13 equivalent `scripts/views/host/views_host.h` `load_from_sources`/`live_generation`/`rejected_reloads` |
| `hidden_verdict.tsv` | P1 (8 events): policy checked while hidden | #1707: `tests/window/live_policy_test.cpp` hidden block and `beforeReveal` (one verdict per loaded generation from the desktop policy timer, refusal rolls back to the last good program, a second tick or the first frame writes no second verdict); `docs/ui-configuration.md:106-117`; `models/UiBundleLive.tla` |
| `client_log.tsv` | 3 exact log formats | `src/client_bundle.cpp:140-147` |

Case count: 8 stamps + 5 link + 3 window walks (16 steps) + 7 hidden-link + 1 reload walk (3 loads) + 1 hidden-verdict walk
(8 events) + 3 log formats = 28 cases.

The test that drives these is `tests/behaviour/v1-parity/row-30/`.
