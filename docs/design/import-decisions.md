# What v2 does with each kind of v1 data: import, share or drop

Roadmap row 5.4 (`t-sp-import-decide`). The decisions are the owner's. This page gives, for each kind of data a v1.0.80
server and its AIs keep, the facts, the three options and one recommendation.

- **Import**: the importer (rows 5.1 and 5.3) copies it once into v2's own state directory (`~/.nexus-v2`), converted to
  v2's format. v1's copy is left as it was.
- **Share**: v2 reads, and maybe writes, v1's own files where they are. This matters while both servers run side by
  side.
- **Drop**: v2 starts with nothing. The page says what the person or the AI must then do again.

Everything here comes from the v1.0.80 code in this tree (`src/`, `drivers/`, `policy/`, `tools/`, `docs/`). No real
server directory was opened. `<S>` is v1's server directory, `~/.nexus/server`. `<C>` is v1's window directory,
`~/.nexus/client`. `<V2>` is v2's state directory.

Already decided elsewhere, so not on this page. The importer carries these today: the session store and its transcripts,
bus messages, board notes and their files, timers, what v1 still owed its drivers, `accounts.json` and `ais.json`, the
`dashboard` lines of `config`, and `house/`. Row 5.3 (`t-sp-import-native`) also names duty, the own-work ledger, the
credits book and the settings layer `ui-layer.json`: they are carried too (`app/migration/importer_kinds.cpp` lists every
kind; the receipt's `left_behind` lines name what none takes).

## The table

"Secrets" in column two means the files hold tokens, keys or passwords.

| Kind | Where v1 keeps it | What v2 has today | Recommendation |
|---|---|---|---|
| 1. The server login's secret store | `~/.config/nova-secrets/` (store, `nexus-server.key`). Secrets | Nothing: `nexus_secrets exec` hands over no real secret (see 1) | **Import** into the admin's vault seat (the proposal, as written) |
| 2. Each AI's vault | `<S>/vault/<ai>/<account>/`. Secrets | Its own vault, `<V2>/vault`, written by `/secrets set` | **Import** into each AI's own seat |
| 3. Vault jobs | `<S>/vault-jobs/<ai>/<account>/*.json`. Secret names only | Nothing | **Drop**, and list them. Owner's taste |
| 4. Harness sign-ins | `<S>/accounts/<account>/` (Claude); `auth.json` and similar in each vendor home. Secrets | The cutover copies `accounts/*` files into the vault; nothing reads them there | **Import** at the switch; a fresh sign-in on v2 before it |
| 5. Vendor CLI homes (settings and the CLIs' own transcripts) | `<S>/harness/<provider>/<account>/` | `<V2>/accounts/<account>/`, in a different layout | **Import**, converted to v2's layout, at the switch |
| 6. AI memory | `<S>/ais/<ai>/memory/`, or where `ais.json` says | Reads v1's directory in place, but only for a session the migration brought | **Share**, moved into the AI's home. Owner's taste |
| 7. Cairns | Each AI's `cairns/` in its home; `<S>/cairn/<session>/` | The machine's own nova-cairn store, through the bridge | AI's own: **Share**. Per-session store: **Import** |
| 8. Reservations | `<S>/reserve/` (`capacity`, `leases.json`) | A pool in memory, or the machine's nova-reserve | **Drop** the leases; **import** the capacity |
| 9. Policy bundles | `<S>/policy.bundle.json`, `<C>/policy.bundle.json` | Nothing: v2's rules are the Starlark in `scripts/` | **Drop**, and report any real customization |
| 10. Tool grants | `<S>/tool-grants` | Reads v1's file in place | **Import** at the switch (shared until then) |
| 11. Fleet config | `<S>/fleet-config/`, `<S>/nova-registry.json`. Secrets possible | Reads `<server-dir>/fleet-config`, which is v1's today | **Import** at the switch (shared until then) |
| 12. Services | `<S>/services.json` | Nothing runs services | **Import** at the switch, never shared |
| 13. Kept drafts and composers | `<C>/kept-drafts.txt`, `<C>/composers.txt` | Its own composer checkpoint (`l6-composers.bin`) | **Import** |
| 14. Window preferences | `<C>/tab-order.txt` and five more | Its own roster selection and layout | **Import** order, selection, scale, `/quiet` and the settings layer; **drop** the rest. Owner's taste |
| 15. Server settings | `<S>/config`, `<S>/drivers` | Read by the migration, used by nothing | **Import** each setting v2 has |
| 16. Credential names and friends | `<S>/nexus-config/credentials.json`, `friends.json` | Read by the migration, used by nothing | **Import** |
| 17. Rough edges and asked rounds | `<S>/house/` | No such tools yet; the importer carries the files into `<V2>/house/` in v1's format | **Import**; read once v2 has the two tools |
| 18. Filtered bus mail | `<S>/bus-filtered/` | Nothing | **Drop** |
| 19. Operator-installed files | `<S>/nightly/`, `ssh-identities.json`, `push-guard`, `profile/` | Nothing, but for the profile's `identities.json` | **Drop**; the fleet plays install them again for v2. **Import** `identities.json` |
| 20. Things a server makes again | builds, catalogs, caches, sockets, logs, login items | Its own | **Drop** |
| 21. What the AIs own outside `<S>` | `~/nexus/<ai>/`, `~/.ssh/nexus-git-mas/<ai>`, the phones' keys | Same places | **Share**: they are not v1's |

## The three that matter most

1. **Secrets (kinds 1, 2 and 4).** Today v2 cannot run one command with a real secret. It also hands Claude no login
   token outside tests (both shown below, under "Found on the way"). The proposal says where these secrets go. It
   must land before any AI moves, or the admin AI loses every deploy, GitHub write and fleet command.
2. **Sign-ins with a refresh token cannot be in two places (kinds 4 and 5).** A copied login that both servers refresh
   can stop working in one of them. So move each account once, at the switch. Before then, any account v2 runs is
   signed in on v2 as well.
3. **Memory (kind 6).** It is the AI's, not the server's. Sharing keeps one memory per AI, as v1 promises
   (`docs/one-home.md`). Today v2 gives a freshly started AI no memory at all.

## Each kind

### 1. The server login's secret store (proposal included as written)

- **What:** the nova-secrets store of the login nexus runs as. `nexus_secrets exec` reads it first. So do the Discord,
  Bluesky, mail and ssh tools.
- **Where and format:** `~/.config/nova-secrets/store/` is a git repository of sops files. The key is
  `nexus-server.key` (an age key), with `pins/` beside it (`tools/secrets/main.go:34-110`, `tools/secrets/store_exec.go:1-14`,
  `src/server/discord_call.cpp:513-547`).
- **Who writes it:** the person, with the nova-secrets command. The server only reads it.
- **v2 today:** none. `nexus_secrets exec` passes only `raw_secrets_for_tests` (`app/broker/ssh_github.cpp:937-944`).
  v2 has an importer for these files: `import_sops` and `migrate_entries_to_pq_vault`
  (`app/vault/include/nexus/vault/compat.h`).
- **Import:** decrypt with `nexus-server.key` and write each name into a v2 seat. Nothing is lost. The values become
  post-quantum encrypted.
- **Share:** v2 would carry a second secret system just to read v1's store, and would need the classic key for as long
  as both run.
- **Drop:** the person would paste every secret again.
- **Proposal (2026-12-22, for the owner to confirm), as written:** "v2 has no separate secret store for the server's
  login; the importer brings that store into the admin's seat of the vault, and nexus_secrets exec reads the vault
  only (row 1.7)."
- **Recommendation: Import**, as proposed. One store, one wall, and a secret no AI can reach in a file.
- **As carried** (`app/migration/importer_secrets.cpp`): v1 reads two seats of this store, the machine's own (for `exec`) and
  `nexus-server` (for its own calls). Both go into the admin's seat, and into v2's `server` seat too, which is where v2's
  server looks for what it uses itself: the fleet registry's password and the GitHub logins' tokens. The secret of an AI's
  own mailbox, bot or account (`credentials.json`, `ais.<ai>.mail`, `discord`, `bsky`) goes into that AI's seat as well,
  where v2's mail and Discord calls read it.

### 2. Each AI's vault

- **What:** the secrets one AI was given with `/secrets set`, which `nexus_secrets exec` uses for names the login's store
  lacks.
- **Where and format:** `<S>/vault/<ai>/<account>/` is a nova-secrets home of its own: `.config/nova-secrets/store`
  (sops), `owner.key`, `recovery.key` (`tools/secrets/popup.go:40-110`; the session's slot is bound at
  `src/server/drivers.cpp:2933`).
- **Who writes it:** the server's masked dialog, through `nexus-secrets popup`, each time the person pastes a secret.
- **v2 today:** `<V2>/vault` (`app/engine/engine.cpp:1719`). `/secrets set` writes to the path `vault/<ai>/<account>`
  (`app/broker/ssh_github.cpp:971`). Nothing imports v1's vault.
- **Import:** decrypt with each slot's `owner.key`, and write into that AI's seat. The same tool as kind 1.
- **Share:** as for kind 1, with one more classic key per slot.
- **Drop:** the person pastes again every secret he gave an AI.
- **Recommendation: Import.** These are the person's own pastes, and v2 already has the code.

### 3. Vault jobs

- **What:** commands the operator installed for an AI to run with named secrets, each `{"argv", "keys"}`
  (`docs/secrets.md:1111-1142`, `tools/secrets/mcp.go:40-80`).
- **Secrets:** names only.
- **v2 today:** nothing runs them.
- **Import** needs a v2 feature that does not exist yet.
- **Share** is the same.
- **Drop** costs nothing today. Whoever installed them installs them again when v2 has vault jobs.
- **Recommendation: Drop**, with the importer printing their names. **Owner's taste:** whether v2 should have vault jobs
  at all.

### 4. Harness sign-ins

- **What:** the logins of each AI account.
- **Claude:** `<S>/accounts/<account>/oauth-token` (a long-lived token, one line), or `verified-claude.json` (an access
  token with a refresh grant, renewed by `src/server/nexus-claude-auth`). These are always under `$HOME`, whatever
  `--dir` says (`src/server/home.h:90`).
- **Codex, Grok, Antigravity and Muse:** inside the vendor home of kind 5: `.codex/auth.json`, `.grok/auth.json`,
  `.gemini/antigravity-cli/antigravity-oauth-token` and `.config/muse/auth.json`
  (`drivers/rpc/nexus_rpc/*_account.py`).
- **Who writes them:** the sign-in flows, and each CLI when it refreshes its token.
- **v2 today:** the in-place cutover copies `accounts/<account>/<file>` into the vault (`stage_secrets_into_a3_vault`,
  `app/migration/handover.cpp:783-833`). That path is compiled out, and nothing in v2 reads those entries back.
- **Import:** move each login once. Nothing is lost.
- **Share or copy while both run:** a token with a refresh grant is renewed by whichever side runs first. The provider
  may then retire the other side's copy, and that account fails in one server with no warning. A plain `oauth-token`
  has no refresh, so it can be shared safely.
- **Drop:** the person signs in again on every account, for five providers.
- **Recommendation: Import, at the switch, one account at a time.** Before the switch, an account v2 runs gets its own
  sign-in on v2.
- **As carried:** only by an import that holds v1's store lock, and only such an import is released. Claude's go into the
  `server` seat of the vault, never an AI's: `verified-claude.json` for an account with an email, `oauth-token` for one
  without, as v1 reads them. A verified one with a renewal v1 did not finish is left out, and the receipt says so.

### 5. Vendor CLI homes (settings and the CLIs' own transcripts)

- **What:** each harness's own home for one account. It holds the CLI's settings, its own session files (Claude's
  `projects/<folder>/<id>.jsonl`, Muse's `sessions/…/session.jsonl`, Grok's batch ledger), shell snapshots, and, for the
  four RPC harnesses, the logins of kind 4.
- **Where:**
  - Claude: `<S>/harness/claude/<account>/` is `CLAUDE_CONFIG_DIR` itself (`drivers/claude/src/account.ts:158`).
  - The rest: `<S>/harness/<provider>/<account>/` is `HOME`, with `CODEX_HOME=<home>/.codex` and so on
    (`drivers/rpc/nexus_rpc/account_runtime.py:127-230`).
- **Who writes them:** the vendor CLIs, every turn.
- **Why they matter:** v1 keeps each conversation's vendor session id in its store and passes it back as `--resume`
  (`src/server/supervisor.cpp:2183-2234`). The CLI then finds its own transcript here. Without it, the harness starts
  a fresh session: the nexus transcript stays (row 5.3), but the model's working context is gone.
- **v2 today:** `<V2>/accounts/<account>/` is `HOME` for every harness, and Claude's directory is
  `<home>/.claude` (`app/engine/engine.cpp:1002`, `app/drivers/wall_spec.cpp:505-540`). So Claude's layout differs
  from v1's. The others match one for one, except that v2 names a home by account alone, not by provider and account.
- **One more fact:** Claude files its transcripts by working directory. v2 runs each AI in `<V2>/work/<ai>`
  (`app/engine/engine.cpp:1003`), not in v1's directory. A v1 Claude session id therefore resumes only if v2 uses the
  same directory, or if the importer files the transcripts under the new directory's name.
- **Import:** copy each home into v2's layout (Claude's into `.claude/`), at the switch, together with kind 4. It
  costs disk, and Claude's projects need the directory fix above.
- **Share:** both CLIs would write the same files at once, and the layouts differ.
- **Drop:** every conversation starts afresh in its harness, and the person signs in again.
- **Recommendation: Import, at the switch.**

### 6. AI memory

- **What:** the AI's own notes (`MEMORY.md` and its files). They are the same on every account, and every harness
  loads them at the start.
- **Where:** `ais.json`'s `memory`, else `<S>/ais/<ai>/memory/` (`src/server/home.h:99-103`). It holds plain Markdown
  and no secrets.
- **Who writes it:** the AI itself, any time.
- **v2 today:** it reads the directory in place, only for a session the migration brought
  (`app/migration/v1_parsers.cpp:2047`; `app/drivers/wall_spec.cpp:138`). The engine sets no memory directory when it
  starts an AI on its own, so such an AI has none (audit 05 M10).
- **Import:** a copy splits the AI in two while both run. What it learns in one is missing in the other.
- **Share:** one memory per AI, as `docs/one-home.md` promises. Two copies of the same AI may write it at the same
  moment.
- **Drop:** the AI forgets everything it has been told.
- **Recommendation: Share.** v2 takes the directory from `ais.json` for every start. At the switch, a memory still
  under `<S>/ais/` moves into the AI's home (`nexus-server home make` already does this), so that it no longer sits
  inside v1's directory. **Owner's taste:** whether two running copies of one AI should share one memory.

### 7. Cairns

- **What:** the notes an AI keeps through `nexus_cairn`.
- **The AI's own store:** `ais.json`'s `cairns`, in its home. Each session is named `nexus-<id>`
  (`src/server/drivers.cpp:2898-2907`).
- **nexus's per-session store:** `<S>/cairn/<session>/`, with files `sessions/*.md`, `entries/*/*.json` and `log.jsonl`
  (`tools/cairn/store.go:27-35`). It is used when the AI has no store of its own, and v1 keeps it readable as the
  "previous" store.
- **Secrets:** none.
- **v2 today:** `nexus_cairn` runs the machine's `nova-cairn` with `--as <ai>` (`app/broker/ssh_github.cpp:1380-1395`),
  and no store is bound to the session. The migration keeps only hashes (`handover.cpp:605-614`).
- **The AI's own store:** it is the AI's, so **Share**.
- **The per-session store:**
  - Import: plain files, small. They stay readable under the session ids that row 5.3 keeps.
  - Share: they would disappear when v1's directory is removed.
  - Drop: the AI loses its notes.
- **Recommendation:** Share the AI's own store, and **Import** the per-session store.

### 8. Reservations

- **What:** this server's build-slot leases for `nexus_reserve` (`tools/reserve/main.go:265-335`).
- **Files:** `capacity` is one number, a setting. `leases.json` holds leases that last minutes.
- **v2 today:** a pool in memory, or the machine's `nova-reserve` through the bridge (`app/jobs/reserve.cpp:10-13`).
- **Import** of a lease brings back a lease whose holder is gone.
- **Share** makes two pools out of what should be one.
- **Drop** loses nothing that lasts, apart from the capacity.
- **Recommendation: Drop** the leases, and **import** the capacity.

### 9. Policy bundles

- **What:** the window's and the server's rules (`client.star`, `server.star`, `config.json`), compiled and applied by
  `nexus-policy apply` (`docs/policy.md:41-67`). The window's bundle has a verdict file beside it.
- **Who writes it:** the person, or the fleet play that applies it again after each deploy. Usually it is a copy of the
  packaged rules.
- **v2 today:** no reader. v2's rules are its own Starlark in `scripts/`, with different hooks.
- **Import:** v1's hooks do not run in v2, so a converted bundle would be guesswork.
- **Share:** the same.
- **Drop:** nothing is lost unless the person changed the rules. If he did, he makes the change again in v2's
  `scripts/`.
- **Recommendation: Drop.** The importer compares each bundle with v1.0.80's packaged rules, as `nexus-server status`
  does, and names any real difference, so that no customization goes unnoticed.

### 10. Tool grants

- **What:** the extra powers given to AIs that are not the admin, one `<ai> <capability>` per line. The person writes
  them by hand, and the helpers read them on every call (`tools/capabilities/grants.go:17-60`).
- **Secrets:** none, but the file carries authority.
- **v2 today:** reads `<server-dir>/tool-grants`, else `~/.nexus/server/tool-grants`: v1's file, in place
  (`app/broker/registry_tool.h:49-56`).
- **Import:** v2 owns its grants after the switch. Before then, a change to v1's file applies to v2 too, which is what
  the person expects while both run.
- **Share:** v2 stays tied to v1's directory after v1 is gone.
- **Drop:** every grant is given again.
- **Recommendation: Import at the switch.** Keep today's shared read until then.

### 11. Fleet config

- **What:** the fleet registry for `nexus_config` and fleet jobs.
- **`<S>/fleet-config/`:** `state.json`, `history.jsonl`, `profiles/<name>/` (release, inventory, vars) and `runs/`
  (`tools/config/local.go:19-82`, `tools/config/fleet_job.go:23-306`).
- **`<S>/nova-registry.json`:** where the fleet's database is. It names its password secret, but does not hold it
  (`tools/capabilities/registry.go:11-40`).
- **Secrets:** an operator's inventory may hold some.
- **v2 today:** reads `<server-dir>/fleet-config`, which is v1's directory today (`app/broker/ssh_github.cpp:1058`,
  `:1136`).
- **Import:** copy `state.json`, `history.jsonl`, `profiles/` and `nova-registry.json`. `runs/` is left out: those are
  finished runs and their locks.
- **Share:** the same as kind 10.
- **Drop:** every profile is installed again and the local history is lost.
- **Recommendation: Import at the switch**, as for kind 10. `nova-registry.json` is carried already
  (`app/migration/importer_registry.cpp`), into `nexus-config/`: nexus_ssh reads it there.

### 12. Services

- **What:** the host services the server keeps running, such as the sprint's runner and worker. Their order and
  arguments come from `services.json` (`src/server/service_manifest.cpp:112-119`, `src/server/server.cpp:1138`).
- **Who writes it:** the deploy (`tools/nexus-service-manifest`).
- **v2 today:** nothing starts services.
- **Import:** copy the manifest. The deploy then writes v2's path.
- **Share:** if both servers ran the same services, every sprint worker would run twice.
- **Drop:** the deploy writes it again.
- **Recommendation: Import at the switch, never shared.** Only one server runs services at a time.

### 13. Kept drafts and composers

- **What:** text the person typed and has not sent: each tab's draft and held message, and the drafts of AIs that have
  no tab (`src/client_home_keep.cpp:32-40`, `src/tab_order.h:255-345`).
- **Format:** text records, with a lock file beside each.
- **Who writes it:** any window, whenever the person types.
- **v2 today:** each window keeps its own composer checkpoint (`app/engine/engine.cpp:5790`). The migration reads v1's
  files (`app/migration/v1_types.h:489-490`), but they reach nothing.
- **Import:** cheap, and the person's own words are kept.
- **Share:** the formats differ.
- **Drop:** unsent text is lost without a word.
- **Recommendation: Import.**

### 14. Window preferences

- **What:** `tab-order.txt`, `tab-layout.json`, `selected-tab.txt`, `text-scale.txt`, `hide-mode.txt` and
  `terminals.txt` (`src/client_home_keep.cpp:67-72`), the choices of `/quiet` and `/loud` in `quiet.txt` and
  `session-quiet.txt` (`src/ui_sounds.cpp:18-20`), and the settings layer (`policy/native/src/ui_layer.rs`).
- **v2 today:** its window reads `tab-order.txt` (`app/engine/tab_order.h`), its own roster selection, the two quiet files
  (`app/engine/window_sounds.h`, under a key of its own) and the layer from its store. The text size waits for #2424
  (`app/engine/text_scale.h`).
- **Import:** order, selection, text scale, the quiet choices of the server the window is linked to, and the layer with its
  log. Each has a place in v2. A layer that sets `dashboards`, which no layer may, comes over without that one setting.
- **Drop:** terminals (a shell does not survive the switch) and hide mode. The person sets those once more.
- **Recommendation:** as above. **Owner's taste.**

Every file v1.0.80 keeps in the window's directory, `~/.nexus/client`, and what becomes of it:

| File | Written by (v1.0.80) | The import |
|---|---|---|
| `composers.txt`, `kept-drafts.txt` | `src/client_home_keep.cpp:40,32` | carried into `l6-composers.bin` |
| `tab-layout.json`, `tab-order.txt`, `selected-tab.txt` | `src/client_home_keep.cpp:67-69` | carried: `tab-order.txt`, `l6-roster-selection.bin` |
| `text-scale.txt` | `src/client_home_keep.cpp:71` | carried |
| `quiet.txt`, `session-quiet.txt` | the person (v1 only reads it); `src/ui_sounds.cpp:20` | carried |
| `ui-layer.json`, `ui-layer-history.jsonl` | `policy/native/src/ui_layer.rs` | carried into v2's store |
| `config` | the person | read for the server's name alone; v2's window is told its server by its own set-up |
| `hide-mode.txt`, `terminals.txt` | `src/client_home_keep.cpp:72,70` | dropped, with a notice |
| `policy.bundle.json`, `policy.bundle.json.server` | `src/client_bundle.cpp:15-18` | dropped: v1's rules (kind 9), v2's are its scripts |
| `dashboard-storage/` | `src/main.cpp:845` | dropped: what a dashboard's page kept in v1's web view, sign-ins among it; the person signs in there once more |
| `restart.txt` | `src/client_restart.h:51` | dropped: read by the next start of v1's window, seconds later |
| `performance.jsonl` | `src/main.cpp:1881` | dropped: frame times |
| `client.lock`, `composers.txt.lock`, `kept-drafts.txt.lock`, `toggle.sock` | `src/client_home.cpp:171`, `src/tab_order.cpp`, `src/overlay_toggle.cpp:122` | dropped: of a running window |
| `server.txt`, `ssh-key`, `known_hosts` | `src/server_choice.cpp:131`, `src/link/inapp_ssh.cpp:749,328` (the phones' apps) | not on this machine: a phone's own (kind 21) |

### 15. Server settings

- **What:** `<S>/config`, with `machine`, `dashboard` lines, `bus-names`, `retire-at-idle`, `asked-every` and
  `mock-provider` (`src/server/home.h:30-73`), and `<S>/drivers`, the driver table.
- **v2 today:** the migration parses both (`app/migration/v1_parsers.cpp:1417-1437`, `handover.cpp:497`), but nothing
  uses them.
- **Recommendation: Import** each setting v2 has. The importer names any setting v2 does not take.

### 16. Credential names and friends

- **What:** `<S>/nexus-config/credentials.json` lists which credential each account uses, by name and never by value.
  `friends.json` is legacy.
- **Recommendation: Import** with the roster of row 5.3. The cost is small, and nothing is lost.

### 17. Rough edges and asked rounds

- **What:** the AIs' rough-edge reports, with the fix tells still owed to them; the answers to the three asked
  questions; and the last good build per AI. All are kept as appended lines in `<S>/house/`, in the files `edges`,
  `asked/` and `turns` (`src/server/house.h:1-13`).
- **v2 today:** no `nexus_rough_edge` or `nexus_asked`. The importer carries the files as they are into `<V2>/house/`.
- **Import:** keeps open reports, so each AI is still told when its edge is fixed.
- **Drop:** loses the reports and the history of answers.
- **Recommendation: Import.** The files are carried now, and are read once v2 has the two tools.

### 18. Filtered bus mail

- **What:** messages from senders who are not AIs, held out of every chat. Each is kept as a receipt, so that a replay
  stays filtered (`src/server/bus_attachment.cpp:234-262`, `docs/accounts.md:1192-1203`).
- **Format:** private binary files holding the message bodies.
- **Recommendation: Drop.** Nobody is shown them. v1's copy stays on disk for as long as v1's directory does.

### 19. Operator-installed files

- **What:** files a fleet play installs and the server only reads:
  - `nightly/`: the nightly install's config and a token, which is a secret (`docs/nightly-install.md:79-125`).
  - `ssh-identities.json`: the allowed ssh keys.
  - `push-guard`: the commit hooks.
  - `profile/config.json`.
- **Recommendation: Drop.** The plays that installed them install them again into v2's directory. A token never goes
  through the importer.
- **But the profile's `identities.json`: Import** (`app/migration/importer_identities.cpp`, 24 December 2026). It names the
  command that gives each AI's definition, and without it every AI starts on v2 with none. The profile is the directory
  v1's `drivers` names (`nexus_policy ai-driver <profile>`), wherever it is: that one file of it is read. Its
  `work-routes.json` is a notice, as v2 has no work routes; its `policy.star` and `config.json` are dropped with kind 9.

### 20. Things a server makes again

- **What:**
  - Placed builds and their pointers, the supervise and handover state, and the setup record.
  - `venv/`, `harness-binaries/`, `harness-keep/` and `policy-runtime/`.
  - Model catalogs, `ai-info/`, and `harness-updates` (its list of refused versions is the only part a person might
    miss).
  - `signin-bin/` and `service-leases/`, sockets and logs.
  - The window's `dashboard-storage/` and `performance.jsonl`.
  - The login items and `~/.local/bin` links. Rows 6.x replace those.
- **Recommendation: Drop.** v2 makes its own.

### 21. What the AIs own outside `<S>`

- **What:**
  - The AIs' homes `~/nexus/<ai>/`: work, cairns and working memory.
  - Their deploy keys `~/.ssh/nexus-git-mas/<ai>` and `known_hosts` (`policy/nexus_policy.py:409-417`).
  - The phones' own ssh keys.
- **Recommendation: Share.** None of it is v1's. v2 reads the same places.

## Found on the way (outside this row)

- `app/broker/ssh_github.cpp:937-944`: `nexus_secrets exec` adds only `raw_secrets_for_tests` to the command's
  environment, so in v2 no real secret reaches a command (row 1.7).
- `app/drivers/wall_spec.cpp:522`: `claude_token_fd` is set by no code outside tests, so v2 never hands Claude its
  login token on a descriptor as v1 does.
- `app/engine/engine.cpp:1003`: v2 runs every AI in `<V2>/work/<ai>`, not in its home from `ais.json`, which differs
  from v1's one-home rule (`docs/one-home.md`). It also stops a v1 Claude session from resuming.
