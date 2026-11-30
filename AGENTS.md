# AGENTS.md

When the human asks you to install or set up nexus, follow [the AI setup instructions](docs/setup.md) in this checkout.

The rules for an AI working in this repository. Each one holds on every change.

## The design principle (check every change against it)

1. **Everything is data.** How a person works (accounts, AIs, which tabs show, keys, boards) is documented JSON in
   git, never compiled in. nexus fixes only what it must: the server, the rendering, and safety.
2. **The person's AI is the configurator.** There are no settings screens: a person changes nexus by talking with their
   AI. The documented schema (`docs/accounts.md`, and each file's page after it) and the server's error text are the
   AI's whole interface, so each says enough to act on without reading code.
3. **The server is the authority.** It validates, applies or refuses with the reason, and keeps the history. Nothing
   breaks and everything can be undone.
4. **Extension is data too.** New tab kinds and panels are described as data that nexus renders (`docs/roadmap.sexp`,
   the tab-kinds rows).
5. **Secrets are the one exception.** A credential enters only through the in-app secret dialog or sign-in, never
   through the AI, and is never shown, logged or put in a file the AI reads.
6. **One chance.** A person pastes a key or signs in once, ever. nexus never loses what was pasted and never asks for
   it again: asking again is a bug. A value whose file cannot be written yet is held and written again until it is
   durable (`ReceivedNeverDropped` in `models/Secrets.tla`); the only window is a server that ends while a value is
   held, and `docs/secrets.md` says so. A login that can be renewed is renewed by nexus before it ends; one that
   cannot is noticed well ahead. The one second paste is for a login the provider revoked, or one that ended with no
   way to renew it, and the dialog says which (`docs/accounts.md`, "How long a login lasts"). A person may also
   explicitly sign out. A legacy Claude token needs a verified browser enrollment when the slot requires an email.

The product target is one self-contained Nexus installation per host. Nexus is the sole required background executable. Build durable messaging, storage, scheduling and MCP service into its process. Scope provider and job subprocesses to active sessions and work. Track migration of the current external services in the roadmap.

Implement the Nexus application in fork-owned Starlark and JSON. Keep the client and server processes, connection,
mosh, durable operations, credential handling, driver I/O, rendering and validated host primitives native. A plugin
may implement its Prax UI or server capability in native code, or compose available primitives entirely in Starlark.
Expose installed capabilities by name. Choose tab types, groups, shortcuts and handlers in the fork. Exercise the
same application modules through the real client and server entry points and document their contracts in
`docs/policy.md` and `docs/plugins.md`.

The sprint tab, the AIs and the terminals are one person's configuration, not hardwired; the locked rules below
that fix them (such as the sprint tab pinned at Command-1) move into configuration with the client-config work.
All rendering is Prax, at its highest layer that does the job: nexus never hand-rolls UI that Prax has, and a gap in
Prax goes to Prax's author as a request, never a fork.

## Changing how nexus looks and behaves

Glenn's requests to change nexus, while it is being built, are changes to what every person gets when they start
nexus: edit the defaults in this repository (`policy/rules/*.star`, `policy/rules/config.json`, the code) and land them
through a pull request the same day. Never apply them only to the machine you are on (`nexus-policy apply` to
`~/.nexus/client` or `~/.nexus/server`, or a profile directory outside this repository): a change kept there never
reaches a release or another device. `nexus-policy apply` is for previewing a change you are also committing here.
Glenn, 2026-11-25: "I am changing the settings for users to have when they start with nexus".

## Code

- nexus is C++ built with CMake. Build with `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release` and `cmake --build build -j "$(sysctl -n hw.ncpu)"`.
- Zero warnings. Warnings are errors on every compiler; a change that adds a warning does not land.
- Prax is pinned and never forked or patched. When nexus needs something Prax lacks, work around it in nexus and record the gap as feedback for Prax's author.
- Errors never fail silently. Each error carries its cause and how to fix it.
- Make decisions on the server. `nexus-server` is where the real work runs: anything that affects the state of the AI models (sessions, accounts, models, effort, transcripts, queues, session logs) lives and is decided there, against the server's state when it processes each message. The client is a thin client, a portal: it sends inputs and events and displays what comes back. Its only state is what is being prepared to send (text typed with no latency) and its own visual-only preferences (tab order, the selected tab, scroll position, text scale). So behaviour never depends on latency, and nothing here is a distributed-programming problem.
- The server and the wire know sessions and accounts, never tabs or any other part of the UI. How sessions are shown (tabs, subtabs, several per tab, one in two windows) is the client's business alone.

- Everything nexus keeps lives under ~/.nexus: ~/.nexus/server and ~/.nexus/client, each with its own config. Every token and key is a 0600 file there; none in the Keychain, the environment or another tool's directory. No exceptions.
  - `~/.nexus/server/` (`src/server/home.h`): `builds/` (the installed server builds, each immutable and named by its content hash) and `current` (the stable path to the current build, `current/bin/nexus-server`: `docs/builds.md`), `config`, `drivers`, `store/`, `server.sock`, `server.log`, `nexus-config/` (the accounts and AIs, `accounts.json` and `ais.json`, in a git repository of their own: `docs/accounts.md`), and `accounts/<name>/`, one harness login each (the Claude driver's `--account`; its verified grant is `verified-claude.json`, or `oauth-token` for a legacy slot without a configured email), outside `nexus-config/` so that no credential is ever in its history. `accounts/` holds secrets only, and no AI's tool reaches it (`docs/secrets.md`, "The token wall"); the Claude driver keeps Claude's own state apart, in `harness/claude/<name>/`.
  - `~/.nexus/client/` (`src/client_home.h`): `config` (`nova-config <path>`, `server <host>`), the window's saved preferences, and on Windows `nexus.log`.
  - Each side resolves its home in one function (`serverHome`, `clientHome`: HOME, or USERPROFILE for the native Windows window) and reads nothing nexus-specific from the environment. On Windows the native window's `%USERPROFILE%\.nexus\client` and the WSL2 server's `$HOME/.nexus/server` are different directories on purpose.

- Use Prax fully: take the highest Prax layer that does the job, and never rewrite what Prax already has.
- mosh's transport is used unmodified (fetched at mosh-1.4.0) for the link between the window and `nexus-server`.
- nexus's built-in Tailscale is a Go shim over tsnet (`src/tailscale`, `docs/tailscale.md`), pinned to tailscale.com v1.104.7 and Go 1.27.4 with `go.sum` committed, built in layers like the rest. Log uploads stay off, its logs go only to files in its owner-only state directory (never stdout or stderr), with every URL and key withheld from the shim's own log and from every status text. On Tailscale's hosted service sign-in is interactive only; an auth key is taken only with the person's own control server (https only, one per state directory, compared and recorded in canonical form). No environment variable steers a node: `src/tailscale/environment.txt` lists every read of the linked code, checked in CI, and a new read fails the build until it is decided. A node dials and sends only to its tailnet's peers, decided before tsnet is called. Every file in the state directory is secret, the sign-in URL and any auth key among them: never printed, logged, shared, attached to a bug report, committed, or shown to an AI; the URL reaches the host only through `nts_login_url`. "Ready" means running and a network map received and applied since the start (tsnet's signal, never a time), never tsnet's "Running" alone. No unit test or CI job starts a node that reaches Tailscale's hosted service or any outside machine, and none signs in to a real tailnet: functional tests start offline nodes (`nts_test_start_offline`) or sign in to tailscale's test control server run in the test process on 127.0.0.1 with its own DERP relay and STUN (`nts_test_control_*`, test-hooks build only). The node's lifecycle is `src/tailscale/lifecycle`, bound to `models/Tailscale.tla` by a trace check; a change to its states changes the model in the same pull request. Each OS's CI verdict is the commit status `tailscale-<os>` on the exact head, which a lander waits for. `src/tailscale/NOTICES.md` changes in the same pull request as `go.mod`.
- `nexus-server` reaches each AI through a driver, a child process per session, over the driver protocol: versioned and documented in `docs/driver-protocol.md`, which changes in the same pull request as `src/driver/protocol.h`. A change an older reader cannot skip raises `kProtocolVersion`.
- A window and `nexus-server` never have to be the same version, and a server reads every store an older one left (`docs/formats.md`, which changes in the same pull request as `src/sync/formats.h` or a codec). The state and the store frame each record that can grow by its length; a later version only appends fields; a field an older writer lacks reads the default that claims least; an unknown entry kind shows as a notice, an unknown activity as busy. From state format 4 the state and the actions are schema's tables (`schema/Nexus.schema`), and what a reader does not know is skipped, counted and logged, never a failed read. A window and a server exchange a Hello (`proto`, `min_peer`) when the window connects, speak the older of their protos, and refuse only when one's `proto` is below the other's `min_peer`, in one plain line; exact versions are never required. A store record or snapshot is refused only when it declares a reader newer than this build. The fixtures of main's formats are bytes main's code wrote, tested old to new and new to old (`sync_unit`, `store_unit_formats`, `link_e2e_older_server`).
- `nexus --screenshot --state FILE` draws from the state file alone: no home, no config, no nova-config, no saved tab order, no dashboard page (its dashboard tabs are the state's list); its AI tabs are the state's list of AIs, or, in a state from a server before that list, the AIs of its sessions (`window_state_screenshot`).
- The store has one writer, enforced by the operating system: `Store::open` takes an exclusive `flock` on the store's directory itself before anything in the store is read, held for the life of the process and released by the OS however it ends (no lock file, no pid file, nothing stale to clean up), and reaches the store only through that directory's descriptor from then on (`openat` and the rest), so a directory moved aside stays its holder's; the lock is checked where it lives (a second exclusive lock must be refused) and a network or pass-through filesystem is refused rather than run unlocked. A reader (`nexus-server store check`) takes it shared, changes and makes nothing, and gives up past 500 ms (checked between 256 KiB chunks); a waiting server holds the store's `gate` exclusive, so no new reader starts while it waits; it waits for readers at most 2 s, then exits 1 saying so. A store directory removed under its server fails the store at the next commit, and the server stops. `nexus-server serve` starts in the order of `src/server/start_order.h`, through its one dispatch `take_step`: ask the socket `status` (only `SERVING`, said from the serving loop, counts; a connection alone never does), the lock and the replay (held by a writer that does not say it serves: wait up to 10 s, saying so each second, then exit 3), bind the socket, then restore the drivers; nothing writes to the journal or starts a driver before the lock and the socket are both held. Only a start refused because a server says it serves exits 0. The server's directory is held by descriptor from the start: the store, the socket, the config repository and the drivers file are all reached through it. A stop accepts `stop` (answering nothing after), closes the socket and removes its file only if it is still its own, then ends the drivers under the lock; `nexus-server new` waits on what the start it began reports (`models/store/StoreLock.tla`, `docs/formats.md` "One writer"). Every tool that opens a store goes through `Store::open` or `Store::inspect`, never the journal directly.
- A driver holds no state the server cannot rebuild: the server keeps the turn numbers and the session id, and starts a driver again with `--resume`.
- Each numbered turn is written to a driver at most once. A turn left open when its driver exits or the server restarts is cut with a notice and never sent again (`models/Supervisor.tla`). When a provider explicitly reports a usage cap, the server may instead persist the unfinished request for a new continuation turn. It carries partial output and recent tool activity forward, serves that continuation before queued prompts, and stops after the last eligible account or on a user's stop. Which program is each AI's driver comes from the file `drivers` in the server's directory (`src/server/driver_table.h`).

## How nexus behaves (locked: the owner's decisions; every change keeps all of them)

Each rule here has a test or a model behind it. A change that breaks one is a regression, not a redesign. Only the owner changes a rule, and the change is recorded here in the same pull request.

Launch and the overlay
- nexus is an overlay: a borderless panel above other apps, on every Space and beside fullscreen apps. Its dark background defaults to 90% opacity, configurable by client policy. It covers the whole screen including the menu bar, and runs as an Accessory app with no Dock icon. `--windowed` gives an ordinary opaque window instead, in which Escape does nothing.
- One live client owns each user’s client home. Command-Q hides the macOS overlay and keeps its server connection active.
- A normal app launch reads the server host from client config, including after macOS relaunches the app for a permission change. Dashboard keeps connection and roster diagnostics out of the overlay.
- The macOS client starts at GUI login in overlay mode. Keep example plugins, their services, groups and bindings in isolated test fixtures.
- At launch and relaunch nothing shows: no window, no single frame, and no change of focus. nexus connects to `nexus-server` in the background, and only the hotkey shows it. The one exception is a hotkey that fails to register, because then nothing else could show nexus.
- The hotkey is Command-backtick, the key left of 1, chosen by key position. It hides an overlay that is visible and has the keyboard, and shows it in every other case: after Command-Tab, the next press shows it rather than merely reactivating it.
- An overlay that had the keyboard and deliberately yields it (to Command-Tab or a click on another app) hides. Unsolicited focus changes are blocked or recovered by the desktop platform before hide-on-blur, controlled by `ui_flags.protect_overlay_focus`. Hidden overlays never acquire focus; browser/sign-in handoffs and OS session changes yield. On macOS a dismiss (Escape, Command-Q, the hotkey) of the overlay that holds the keyboard gives it back to the app the person was in before the show, so it takes typing with no click (owner, 2026-11-29); a hide after a loss or a browser handoff leaves the keyboard where it went (`HideReturnsKeyboard`, `HideKeepsOthers`, `NoKeyWhileHidden` in `models/Overlay.tla`). One that never got the keyboard after a show is hidden at the key check rather than left standing over other apps.
- Escape dismisses an open account menu. With no menu or dialog open, Escape hides the overlay on the sprint tab and on an AI's tab. On a terminal tab, Escape always goes to the terminal: vim, shells and agents need it.

Access to the client (owner, 2026-11-26: the signed-in OS session is sufficient; `docs/security.md`)
- The desktop client does not ask for a separate Nexus unlock. Command-backtick reveals the overlay directly; `--windowed` opens directly. No Touch ID, password or Windows Hello check is added by Nexus at launch, after hiding, after sleep or after idle time.
- The operating system controls access to the signed-in desktop session. Nexus does not create a live client lock, authenticator, idle-lock timer or session-lock watcher.
- Provider logins and the server connection's authentication remain required. Reuse a saved provider login; ask for sign-in only when that account needs it.
- Launch still shows no overlay and takes no focus. `--screenshot` draws a state file or the demo only, never the live window; `--locked` is a retained screenshot fixture, not a live access mode.
- The lock component, its model and tests remain for the explicit fixture. The stand-in authenticator remains forbidden in Release, multi-config or signed builds (`nexus_no_test_authenticator`).

Tabs
- The fork defines tab types, groups, group order, close permissions and key bindings in client Starlark and JSON. The following bindings and groups describe the shipped profile.
- The strip holds three built-in groups, in this order: the sprint tab alone, then the AIs, then the terminals. The sprint tab is always first and never moves or closes.
- AI tabs come from the server's list of AIs and never close: the server is the authority, and the client holds only visual preferences and what is being typed (owner). An AI added on the server gets its tab live; one removed there loses its tab live (`Window.tla` `AddAI`, `RemoveAI`; `link_e2e_ais`).
- Nothing a person typed is lost silently (owner): an AI tab's draft that is not empty, when its AI is removed, is kept and given back when an AI of that name on the same server has a tab again (`AIStrip.tla` `DraftsKept`, `KeptOnlyAbsent`, bound by `strip_walk`; `window_unit` `keptDraftsAcrossARestart`; `link_e2e_ais`).
- The client saves tab group membership, order, selection and terminal directories in its local layout. Restoration respects the current fork policy (docs/plugins.md).
- Click-drag or Command-Shift-PageUp/PageDown reorders a tab within its group. A cross-group drop leaves the tab in place. Other forks can permit transfers through the destination group’s `accepts_from` policy. Selection stays with the moved tab.
- The AIs' order is saved after every drag and restored at launch. AIs the saved order doesn't name follow in list order, and names that no longer exist are dropped.
- Command-1 to Command-0 select tabs 1 to 10 in the strip's current order. Command-1 is the sprint tab, and pressing it also takes the board back home. A key with no tab does nothing.
- Command-T opens a terminal tab at the end, running the login shell in the home directory, and shows it. A terminal that cannot start leaves the previous tab showing.
- On Windows a terminal tab is a WSL2 shell, never cmd.exe or PowerShell (owner, 2026-11-14): the default WSL2 distribution's interactive login bash in the WSL2 home directory, `wsl.exe --cd ~ --exec /usr/bin/env TERM=xterm-256color /bin/bash --login -i`, whose prompt is the distribution's own `.bashrc`'s, as on the fleet's Linux machines; nexus writes no prompt (`src/terminal_launch.h`; `terminal_launch_unit`, and `wsl2_terminal` on captain). Before each shell the terminals' thread probes WSL2 through wsl.exe, never the frame thread. With no WSL2, or no distribution it can start, the tab shows one plain line saying what is missing and what to do, with no other shell in its place, and stays until Command-W (`window_input` `aTerminalWithNoShellShowsItsLine`).
- Command-W closes the tab showing if it is a terminal, and the previous tab in its group shows, then the next if at the left edge, then the previously selected open tab once the group is empty. On the sprint tab or an AI's tab, Command-W does nothing. Exiting the shell (`exit`, Control-D) closes the tab and the tab selected before it shows again.
- A terminal tab that has ssh'd into a fleet machine is labelled with that machine's name for the whole ssh session.
- Command-plus (with or without Shift) and Command-minus change the text scale for every tab at once, in steps of 0.1 from 0.5 upward. Everything scales together: text, spacing and radii.
- These persist across relaunch: the text scale, the AIs' order, the selected tab (the sprint tab if that tab is gone), and the open terminals. Terminals come back in their order, each a new login shell in the directory its shell last used (on Windows, that directory when it is a Linux path still there inside WSL2, else the WSL2 home).

AI tabs
- In the keyboard profile, Enter holds the current message in its AI tab. Enter on an empty draft releases all held messages in order. Command-Enter includes the current draft last and releases them immediately. Shift-Enter breaks the line. Slash commands run directly.
- Command-Escape stops the AI's work. Escape alone does not stop: it leaves the innermost context, and with none open hides the overlay.
- Command-M opens the selected AI's model picker and Command-E its effort picker, on its open prompt; a repeat of a picker's key steps to its next choice, wrapping, and the other key changes picker. Up/Down move, Enter picks (as `/model` or `/effort`, decided on the server), Escape closes it. A draft already typed stays and comes back after the choice. The chords are `model_effort_keys` in `policy/rules/config.json` and listed by `/help`; on macOS Command-M is the system's minimize, which nexus takes inside the overlay (`model_effort_keys_unit`).
- With `--server`, sending, queuing and stopping go through `nexus-server`, and the server's state is what the tab shows. Before the server is reached, the prompt is replaced by one plain line giving the link's state.
- Nothing stands under or around the prompt but its box: no labels, hints or placeholder text (a tool for experts). A link lost once the prompt is open shows in the state cursor, and why a prompt was not sent, or how much text was cut to fit it, shows at the end of the transcript (`window_input` `nothingAroundTheOpenPrompt`, `cutLineStaysWithItsTabAndDraft`).
- The AI's reply streams: its text shows after the transcript as it grows, and joins the transcript, closed, when its block ends (`LiveSound` and `EachClosedOnce` in `models/Link.tla`; `window_input` `growingTextShowsAfterTheTranscript`).
- Each tool call is one compact line in the transcript, the tool and a short summary of what it does, never wrapped and with nothing to expand; tool lines in a row stand close together (`window_input` `toolLinesAreOneCompactLine`).

Stopping
- Command-Escape always sends a stop to the server, whatever the window shows (no turn seen, or the link down: then it waits in order with the other actions). The client never filters a stop (`sync_unit` `stop_never_filtered_by_the_window`).
- Stops arrive in order. Each one stops the AI's work running when the server processes it, an open turn or a driver starting one, and the next queued prompt then goes. A stop that finds nothing running is dropped and never affects a later turn, so pressing it repeatedly is always safe (`StopEndsWhatRuns` and `NoLatchedStop` in `models/Supervisor.tla`).

The state cursor
- Under the last text in an AI's tab, on its own line, a cursor shows the session's state, from the server's state only: one light-blue cell per active agent, including the AI during its turn (starting and stopping included); one prompt-gray cell when it is waiting for the person; steady red when the AI is down (its driver crashed, keeps failing to start, or has no login, or the AI has no driver configured: the drivers file names none, from the session's making on, until the file gives one, which the server reads again each second while an AI has none); dim grey when the window has lost the server (never blue then). Colours are OKLCH; the pulse is a slow brightness breathe, about 1.5 s (`src/cursor.h`). Nothing shows the queue or anything else there. The server works it out (`ActivityOf`, `IdleWaitsForPerson`, `CrashShowsDown`, `DownLeavesByWork` and `NoDriverShowsDown` in `models/Supervisor.tla`, bound to the code by its trace); the window shows it (`sync_unit` `cursor_from_the_servers_state`, `window_input` `stateCursorUnderTheLastText`).
- A window that has lost its server gets it back by itself, with no message and nothing for the person to do: after a clean stop or handover (the stopping server ends each session as it exits) and after a crash or an outage (6 s without hearing it), its link runs the bootstrap again on its own thread, never the frame's, with a backoff of 250 ms doubling to 4 s, and shows the server's state again as soon as the new session is heard; the cursor is grey meanwhile. The window names itself (`--client`) and resends from its first action not yet acknowledged (`--next`), so an action is applied once. Only the launch's bootstrap starts a server; a bootstrap after that asks only a server already running, so a stopped server stays stopped until its service starts one. A session is only ever made with the server running, never again from an old `CONNECT` line (`Reconnects`, `DialsLive` and `NeverBack` in `models/Reconnect.tla`, bound to `src/sync/redial.h` by its trace; `sync_unit_redial`, `link_e2e_takeover`).

Sessions
- A session has an id, a harness (Claude for now), an account, a model and an effort, plus its transcript, its queue and its driver. `nexus-server` mints the id: from 1, durable, and never reused, across restarts (`IdsNeverReused` and `SessionsKept` in `models/Link.tla`; `store_unit_ids`). The store, the wire and the drivers are keyed by session id, never by AI name or by tab. A session is never removed; its AI is one of its attributes.
- A person closes a session with `/close` and its confirm (`/close confirm`, wording in `policy/rules`); the window sends a `Close` and an ensure of the AI, and the server decides. A closed session leaves every window's state and frees its place under the limit of 16 open sessions; the store keeps it, its transcript with a notice that it was closed, never writes it again, and never reuses its id; the close is durable before any window is told, across a crash. The server refuses to close a session the AI works in or with prompts waiting (saying why in its transcript), and the primary conversation. A tab whose session closed shows its AI's first open session, the draft and held messages kept (`IdsNeverReused`, `CountIsOpen`, `CloseDurable`, `ClosedStays` in `models/SessionLife.tla`, bound by `session_close_walk`; `durable_unit_close`, `durable_unit_close_batch`, `store_unit_closed`, `sync_unit` `hub_close_frees_the_place`, `mirror_follows_a_closed_session`, `policy_unit_close`).
- Several sessions may be with one AI, and share a harness and an account, or not. How they are used is still to be decided; the server keeps it possible.
- A window asks and the server decides. A create makes a session with an AI, copying the account, model and effort of the session it names, or taking the AI's defaults (`hub_create_copies_settings`); an ensure makes one only for an AI that has none (`EnsureMakesOne`). A create or ensure past the limit on sessions, or a send, queue or stop naming a session the server does not hold, is refused and counted, and makes nothing.
- A change of a session's model or effort applies from its next turn: a turn never changes model halfway (`WrittenWithSetting` and `SettingLeavesTurn` in `models/Supervisor.tla`). The driver is told them by a `settings` line before the send that first runs with them; a field put back to the harness's default, which that line cannot say, ends the driver once no turn is open, and the next starts on the defaults (`WSupSettingNotCleared`). A change of its account keeps its id and its transcript, and ends its driver once no turn is open, so that the next starts for the new account (`NoSendOnOldAccount`, `AccountKeepsTurn`; `ais_functional_account`). A sign-in to another of the AI's accounts from a session (the window's `SignInClaim` naming the session and that account) is a switch (owner, 2026-11-25): the session stays on its account until that sign-in succeeds, then moves; one that fails, is declined or expires changes nothing and the session is told; an account signed in already is moved to at once with no sign-in; each account's login stays its own (`models/LoginSwitch.tla` `SwitchLandsSignedIn`, `DriverOnSignedIn`; `signin_unit_hub_switch`, `link_e2e_account_switch`). Until the drivers take the account themselves (part 4 of the sign-in work, `docs/roadmap.sexp`), the server puts a session's account in place of the `--account` value of its AI's line in the `drivers` file; a line without `--account` starts as it is; a session on no account starts no driver whose line takes one, and a prompt in a session on an account whose provider has no driver yet is not sent, each with the reason and the fix. A server from before accounts takes its first accounts from those `--account` values, so that no session moves.
- A store from before sessions (keyed by AI tab) opens as one session per AI, transcripts, queues and drivers intact, and is written in the sessions format from then on (`store_unit_migrate`, `durable_unit_migrate`).
- The window asks for a session with each AI at launch, and each AI tab shows its AI's first session (`ShowsFirst`). Which session a tab shows is the window's own state, never the server's.

Accounts and AIs (`models/Accounts.tla`, `src/accounts/registry.h`, `docs/accounts.md`)
- Accounts are their own thing, set up on their own: providers have accounts, each account one provider. AIs are separate, and link to accounts: any number, of any providers, in an order, with one of them the AI's default or none. An account may serve any number of AIs; nothing restricts how a person chooses to work (`LinksSound`, `DefaultLinked`).
- An AI is an identity (its name, its linked accounts, its default account); an instance is that AI on one machine in one working directory (owner, 2026-11-14: "'studio' '/Volumes/nova/ai/rowan' is you here", "this is an instance of you"). An AI has any number of instances in ais.json (`"instances"`, each a name unique within the AI, a `machine` host name and an absolute `dir`; the first is the default), set by edits like any other field. A session belongs to one instance (`SessionInfo::instance`, in the store and on the wire, so a window may group tabs per AI or per instance as its own config says); accounts are the AI's, shared by its instances. A session made copies the instance of the session it copies when it is the same AI's, else takes the default; an edit that removes a session's instance moves it to the default, told (`InstanceHeld`, `MovedIsTold`). Its driver works in the instance's `dir`; an instance on another machine than the server's gets a "not yet" notice and no driver (running it there over the fleet's ssh is a roadmap row).
- A session runs on one of its AI's linked accounts, or on none, and runs its account's provider's harness (`SessionLinked`, `HarnessMatches`). A new session takes the account of the session it copies when that is linked to its AI, else the AI's default. The person may set a session's account to any of its AI's (`SetExact`); one not linked is refused with a notice that says how to link it.
- In Auto mode the shipped server policy rotates a session at its subscription's usage limit to the AI's next signed-in linked subscription in link order, excluding payers exhausted on the interrupted request (`RotateMoves`). Named selections pin the session to that account. A fork’s policy can choose any eligible account or keep the current one. The server validates its answer and tells the session. The person can also choose. Several of an AI's accounts may run at once, in different sessions. Sign-in is the server's own state: an account is signed in at the start when its login is there, and after that as its drivers report (a credential, no credential, a usage limit).
- No change ever leaves a session silently on an account no longer linked to its AI: an unlink, a removal or an edit moves each such session in the same step to the AI's default when signed in, else its first signed-in linked account, else none, and tells it (`MovedIsTold`). An account the server picks is always signed in (`ServerPicksSignedIn`). A refused change changes nothing (`RefusedChangesNothing`).
- A committed change of payer adds a transcript notice, “Switched to <email> (<short name>)”, with the email accented. Without an email it shows the short name. A fresh harness session gets recent transcript context and the AI’s working directory.
- A Claude Fable-only limit pauses work for a keyboard-accessible choice. The person may keep the model on a different eligible account or use the configured fallback model on the current account. Revalidate the offer on the server before resuming the interrupted request.
- An AI may be limited to its directory (owner, 2026-11-15: "There should be the option to limit them true/false so they are restricted to those dirs. For you as admin here, I don't want you limited, for everybody else yes. For fleet machines running models on API rate, definitely hard yes."). ais.json's `"limit"` is `true` for every AI added; `false` only by an explicit edit; and an AI that links an account with accounts.json's `"billing": "api"` is always limited, so `false` there is refused by check, reload and link (`LimitSound`). The server decides the limit at every driver start, from the files as they are (`accounts::limitedFor`: the AI's limit, or an API-billed account, or an AI or account not in the files; limited whenever it cannot tell), and passes `--limit cwd` only to a driver whose hello lists the `limit` feature, ending any other; tightening stops an open turn at once and the next starts limited, loosening waits for the turn's end, and an AI's sessions are told of a change of its limit (`ApiAlwaysLimited`, `NeverWeakerThanAI`, `LimitChangeIsTold`; Supervisor.tla `NeverWeaker`). A driver enforces it with what the harness and the machine already have (the Claude driver: Claude's sandbox reads and writes, Claude's own working-directory limit on its file tools, a deny rule on `~/.ssh`, and the hook; `docs/secrets.md`, "A limited AI"), never with an isolation mechanism of nexus's own; a driver that cannot enforce it refuses the start in one line and never runs the AI unlimited. A version 1 ais.json reads every AI it held when committed unlimited, as it ran (an AI added by hand since reads limited), and the upgrade writes each `"limit"` out; the AIs a fresh install makes from its drivers file are unlimited (the person setting it up), every AI after them limited. More places every limited AI is kept out of are ais.json's top-level `"limit_keeps_out"` (it only adds), passed by the server as `--keep-out <dir>`; never an environment variable.
- The accounts and AIs are two pretty-printed JSON files, `accounts.json` and `ais.json`, documented field by field in `docs/accounts.md`, each with a `"version"`. A file of an older version is upgraded in place, entries kept, and committed as an upgrade; a newer version is refused with a message and left as it is, never wiped. Credentials never enter them.
- Configuration is by talking with your AI: the AI edits the files, `nexus-server config check` (changes nothing; every error with file, line and fix) and `nexus-server config reload` (applies the edit whole or refuses it whole, and prints and logs each line applied or refused). The server decides every change when it applies it; a reload is explicit, so a half-finished edit is never applied. The commands work over ssh from another machine.
- The files live in their own git repository, `~/.nexus/server/nexus-config/`: every change applied is one commit saying what changed and who asked; `config history` lists them and `config restore <commit>` brings one back as a new commit; history is never rewritten. Only its three files are ever tracked, every commit names only the two JSON files, and nothing writes over hand edits not yet applied (a restore is refused and an upgrade waits). git runs with a clean environment: never the person's git config, never a prompt, never above its directory, a deadline on every call. With `config remote <url>` (a private repository of the person's, suggested `<owner>/nexus-config`) each commit is pushed in the background, a child the server's loop watches with a deadline, never in the loop: a push never blocks a reply or undoes a change, and a history that ever held another file is never pushed.

Sign-in (`models/SignIn.tla`, `docs/secrets.md` "Sign-in")
- Each subscription login belongs to one named account. Claude, Codex, Antigravity, Grok and Muse support browser enrollment in the window (docs/secrets.md). A claude account with no login is signed in from inside nexus with one browser sign-in: no paste, no terminal, no file to save (the owner's ruling). It is signed in once, ever: asking again is a bug, except after an explicit sign-out, a refused or expired login, or when a configured Claude email first requires proof of identity.
- For every Claude account with a configured email, enroll in an isolated CLI home. Verify the first-party identity from the completed login before storing that same grant. Require the matching verified grant before use and isolate its renewal by named account. An older setup token proves no identity. A pasted token cannot satisfy this requirement.
- Owner, 2026-11-26: choosing a different account in the sign-in card signs out of the current account in both Nexus and the browser first.
  Wait for the server's durable sign-out success before selecting the new account. A failed login leaves the new account selected,
  without restoring the previous saved login. The current Claude browser handoff opens claude.ai and waits for the person's
  confirmation that they signed out; opening a page is not proof of logout. Retrying the currently selected account preserves
  its in-progress enrollment.
- The typed `/logout` action targets the concrete account the server confirmed for the current AI and retires its idle drivers. It clears only that slot after its work and enrollment have finished. Keep the browser login and conversation history independent.
- For Claude without a configured email, the client opens the browser and the server runs the unmodified `claude setup-token` under a pty, with its own CLAUDE_CONFIG_DIR, an environment made from scratch with no API-key variable, and nexus's helper as its `open` and BROWSER, which hands the URL to the server and opens nothing. The window the person shows claims the flow and opens the URL in the system browser. Across machines the window's gate takes exactly one GET with the redirect's path and state and sends its query up; the server replays it once to Claude Code's listener. The token goes from the pty straight into the one-chance store, checked to be a subscription's login, and the account's drivers start.
- One flow per account; one process per account; exactly one callback forwarded per flow, and only with the URL's state; no second flow from a second window or a reconnect (`OneFlowPerAccount`, `OneProcessPerAccount`, `OneCallbackPerFlow`, `CallbackOnlyMatching`, `GateForwardsOnlyMatching`); a captured token is never dropped (`TokenNeverDropped`), and a token the process prints after its flow ended is stored all the same (`EveryPrintTaken`). Every end (captured, failed, cancelled, expired, dropped) is a defined state with one plain notice, and each but captured and dropped offers a fresh flow.
- A URL is opened only when it is https to a host on Claude's sign-in list (`claude.com`, `platform.claude.com`, `claude.ai`, byte for byte), checked on the server and again in the window. A remote window binds one gate at a time; a second page that needs one waits for it (`GateForEveryPage`). The gate drops a connection after 10 s, holds at most 8, fails when [::1] is taken by another program, and refuses a query with any control byte, as the server's replay does.
- With only windows from before sign-ins (state format 4 or older, read from each window's Hello and nothing else) linked, a Claude account without a configured email can be asked for its login by a paste instead, as before sign-ins (`FallBack`).
- A server that starts after a crash ends every `claude setup-token` still holding a lock its runner gave it, and removes every `.signin` left (`signin_functional_crashed`).
- No AI ever sees the URL, the code or the token: none in a transcript, a log line, a driver event, a state file or a test's output (`NoTokenToWindows`, `NoTokenInLog`; `signin_unit_leak`, `signin_functional_*`, `link_e2e_signin` with its reversed witness `link_e2e_signin_leaky`). nexus never puts the URL in an argv or an environment of its own. An AI's only surface is `nexus-server config sign-in <account>`: `signed in` or `refused: <why>`.
- Overlay dialogs stay inside the overlay’s native window, using Prax’s embedded portals. Opening a dialog must not transfer native keyboard focus and trigger hiding.
- `/login` and the account menu’s sign-in entry use the same centered account-card appearance as automatic sign-in, including the configured `message_card` typography, spacing and highlight. It lists every linked account, including saved logins. Its keys take precedence over the page underneath. Up/Down selects, Enter signs in, and Escape dismisses without hiding Nexus.
- For a MacBook connected to Studio, the Codex and Antigravity sign-in pages open in the MacBook browser. Studio stores the selected account’s login. For a private helper page the desktop forwards its validated loopback port over SSH. For Antigravity’s Google flow it opens the vendor page directly and accepts the return code in the owning tab’s masked field.
- The selected account’s sign-in action appears in a centered opaque rounded white card in the AI tab. When an email is configured, it appears in light blue between the account title and the activation hint. Enter in the prompt or clicking the card opens sign-in for that account and keeps the draft. The window opens the browser off its frame thread (`window_frame_budget`).
- The default overlay darkens the desktop at 60% opacity. The person’s messages and the AI’s replies use dark bubbles. The fork can set outgoing text color independently using `transcript_style.person_ink`. Routine authentication notices are hidden; remaining transcript notices use neutral text. Tool output and status labels use light neutral text on a dark bubble. The centered sign-in action alone uses the white card with large black text. The fork can change `transcript_style`, `overlay_opacity` and `message_card` through the client application without rebuilding either binary.

The sprint tab
- It keeps nova-sprint's original branding and logo. The app itself is called "nexus" (its bundle display name), but the board is not rebranded.
- The board's link to GitHub is hidden. Any link that leaves the board opens in the system browser; the board has no in-tab history.
- The board must show everything it shows in a browser, the cost pie chart included. (Not yet true: the pie chart is blank in nexus.)

Scrolling (like Safari on macOS)
- Up and Down scroll for as long as the key is held, driven by key-down and key-up, never by key repeat. A tap moves one line. A held key scrolls at `kHoldPixelsPerSecond` (2000 px/s) and starts after `kHoldTapSeconds` (80 ms).
- Page Up and Page Down move a page less one line and glide. A wheel notch glides one line. Command-Up/Down, Home and End glide to the ends.
- Each glide has momentum and eases to rest. A key at an end bounces past it and springs back, rubber-banded on Apple's curve.
- The OS's key repeats never reach the page. A trackpad's own pixels and momentum pass straight through.
- A click or a trackpad scroll stops a glide where the page is.
- The tuning lives in `src/scroll_glide.h`. When it changes, the owner's request is cited there.

Display
- nexus draws at the display's refresh rate (120 Hz on ProMotion).
- The client runs like a game, at 120 Hz: each frame's main-thread work fits in 8.3 ms (the display's own frame time where Prax reports its refresh rate). Anything that waits, on a disk, a socket, a process, a lock held by another thread or a slow system call, runs asynchronously off the frame thread: shells start and end on the terminals' thread, the sprint board's page runs on its own thread, the link on its own, and preference files are written by a writer thread. A hitch is a bug, fixed by moving the wait off the frame thread, never by loosening the budget (owner, 2026-11-14). The hitch detector (`src/hitch.h`, `docs/frame-budget.md`) is always on and logs every frame over budget, naming its phases; the frame-budget test (`window_frame_budget`, `tests/window/test_frames.cpp`) drives the window through stalls, long transcripts, a big paste, tabs, terminals, the sprint tab, text scale and resizing, and fails on any frame over budget in each of three runs (a real hitch recurs on the same frame; a host's scheduling does not), naming the frame, the phase, and each run's wall-clock and thread CPU time; the budget is the same in every run, a window's first frame keeps 4 ms (half the budget, for a host at half speed), and `--inject` proves a 10 ms hitch fails every time. A case may be marked known only while its fix is outside nexus (a Prax request), and then only the frames that hitch for that reason, each under a ceiling of the worst measured and about 15%; every other frame of the case keeps the budget.
- A paste never waits (owner, 2026-11-29: "it should load in background, and i should be able to type past it"; "of text, it should paste ABOVE the text, I write below"; "if it's still loading when I hit enter (or cmd-enter) it just slides into the next prompt box"). A paste of 4 KiB of text or more, a clipboard image or file, a file chosen with the prompt's plus and a file dropped on the window each become an attachment, a chip in a strip above the prompt's text, in paste order, listed at once as loading; its read, conversion and checks run off the frame thread, and its end only flips its chip to ready or failed, never touching the draft or the caret. Smaller text goes into the draft as text at once (measured: 4 KiB inline is about 1 ms of a frame). Enter and Command-Enter send the ready attachments, each a line naming its path in `incoming/` ahead of the text, with no wait and no refusal; a loading one is never sent and stays above the emptied prompt for the next message, as a failed one does, showing why, until removed (a click on its chip, or `ui_keys.remove_attachment` at the prompt's start). Nothing is staged while the window is locked: the lock cancels every load in flight. An image sent shows in the person's message from the window's own copy. (`OnlyReadySent`, `Conserved`, `InPasteOrder`, `StagesOnlyUnlocked` in `models/PromptAttachments.tla`, bound to `src/attachments.h` by its trace; `attachments_unit`; `window_input` `pasteReturnsBeforeItsLoad`, `sendCarriesTheLoadingOnesOver`, `nothingStagedOnceLocked`.)
- All nexus windows request HDR. Prax preserves overlay alpha and negotiates the range available on the current display.

## Design decisions of the AI tabs from the server (not owner rulings)

Made in building the AI tabs from the server's list, to keep the locked rules above; each holds until a later change argues otherwise, and none is the owner's.

- An AI removed from `ais.json` has its work stopped by the server through the person's stop path (stop line, done or the stop deadline, driver ended), its sessions kept exactly and told once, nothing started or sent while it is out, and its queue going on when it is back: a removed AI must not keep running (`Supervisor.tla` `RemoveAI`, `AbsentRunsNothing`; `supervisor_unit_ai_removed`).
- An AI put back takes the limit, the place and the account its entry and settled session say now, never those its supervisor held when it went out (`ais_functional_ai_back_limited`, `_moved`, `_account`).
- A server holding no AIs list (its committed config did not read at start) lists no AI: nothing is sent and no driver starts until a list is held, prompts kept; the first list applied marks every session's AI present or absent: an unknown list must not read as everyone allowed (`Supervisor.tla` `NoSendUnknown`; `ais_functional_no_registry`).
- `ais.json` holds at most 256 AIs, in every version, and the window shows at most 256 AI tabs: the most whose names fit the 4 MiB diff limit (derived, not measured; `accounts_unit_ais_cap`).
- An AI renamed is a remove of the old name and an add of the new: rename as one change is not built (`docs/roadmap.sexp` `ai-rename`).
- A kept draft is never deleted by the program, even for an AI that never returns; deleting `kept-drafts.txt` does: nothing typed is lost silently.
- Kept drafts are keyed by the server as `--server` gives it (the host, as typed: the server sends no id of its own) and the AI's name, and every write of `kept-drafts.txt` (0600) is a read, merge and write under an OS lock (`kept-drafts.lock`, 0600), so two windows never lose each other's drafts and a draft goes back only to an AI of the same name on the same server (`AIStrip.tla` `FileKeepsOthers` on `MCAIStripShared.cfg`, witness `WStripBlindRewrite`; `window_functional_kept_drafts_two_windows`, `_two_servers`, `_racing`).
- One server named two ways (`studio` and `me@studio`) is two servers to the kept drafts: a draft is never given across the two, and waits under the name it was kept by.
- An AI removed and another of the same name added on the same server is the same AI to the kept drafts: it gets the draft, since an AI is known by its name (`docs/accounts.md`).
- Two windows of one server that kept drafts for the same AI have them joined, oldest first, by a blank line; two windows open when the AI returns may both show a draft the file held, which is a copy and never a loss.
- On Windows the window has no server link, and keeps no drafts across launches.
- The window checks each AI name by the server's own rule (`accounts::isName`) before it labels a tab or writes the order: a name from the wire is untrusted input (`sync_unit` `ai_names_are_checked`).
- The server sends its AIs only when they changed, and the window takes them only then: a reply streaming costs no AI work per frame, and the server's states share one list until its AIs change (`sync_unit` `ais_sent_only_when_changed`, `hub_keeps_one_ais_list`; `window_frame_budget` `many_ais_while_streaming`).
- If the removed AI's tab was showing, the tab selected before it shows again, or the tab now at its place: the person is never left on nothing (`Window.tla` `RemoveActiveRule`).
- `nexus --server H --tab N` with N past the tabs at launch waits up to 20 s, or until the link fails, for the server's AIs: the link's bootstrap takes a few seconds (not measured; `sync_unit` `tab_given_waits_for_the_ais`).
- A saved AI tab is selected again once its AI arrives, and only a person's own change of tab is saved as the selection: the server's AIs come after launch, and a tab they select (the saved one arriving, another after the one that showed went) is no choice of the person's (`frame_host_unit`).
- A server from before the list of AIs sends none: the window then shows the AIs of the server's sessions and removes none, so an older server keeps working.

## Authentication direction (2026-11-27)

Account switching is owned by Nexus across all harnesses. Prefer isolated authentication inside Nexus; automatically
use system authentication when the provider requires it. No manual Safari logout handoff is part of the target flow.
All interactive authentication runs on the client. The server may be headless Linux: it runs the harness, verifies
and stores its credentials, and requires no browser or desktop. Client and server platforms are independent.
See `docs/authentication.md` for the target contract and the implementation gaps; this is not a claim of delivered
cross-platform support.

## Decided by the owner, not yet built (2026-11-11)

Each of these moves into the locked rules above, with its test or model, in the pull request that builds it. Until then it is the design to build, not a thing to redecide.

Installing
- There is no installer. nexus is installed through an AI: a person, in their own AI on their own subscription, points it at this repository, and the AI builds nexus from source by the README and sets it up. The README is the installer; every step says how to check it worked and what to do when it did not, and it is proven by a cold run on a clean Mac by an AI with no other context.
- A default install has one AI: the installing AI's own harness and account, so the person talks to that harness through nexus. No sprint tab and no fleet. AIs are configured in nexus itself; the fleet's AI list is an extra source, not a requirement.
- The first experience is: talk with my AI, and a quake-style terminal overlay. Nothing about sprints, fleets or boards shows until the person asks for it.
- Once the one AI works, the AI teaches the next steps, in this order and each only when the person wants it: running terminals in the overlay; adding more AIs (more subscriptions); setting up a fleet over Tailscale; and last, a sprint, for API-rate work or going really wide.
- A dashboard tab exists only for a `dashboard <url> <name>` line in nexus-server's config, and the default config has none; the dashboard tabs come first, in that order, and never move or close.

Billing
- AIs run on subscriptions, always; a driver has no way to bill an API and refuses a session that is not on a subscription. API billing is for fleet workers only, where the fleet's record allows it.

Keys and contexts
- Everything is driven by the keyboard, and fast. Every action has a key; the mouse is never required, and dragging is only ever a second way. Pop-ups open at once, a repeat of the key steps to the next item, and typing filters the list.
- Every shortcut uses Command, never Control or Option.
- nexus is opinionated and makes trade-offs. When a key nexus wants clashes with a convention elsewhere (a text-editing key, a macOS shortcut), nexus takes it, says the cost in one line, and moves on. Inside the overlay, nexus is its own OS.
- The overlay acts exactly the same on every platform: macOS, Linux, Windows, iPad. Same keys, same contexts, same behaviour; only the code underneath differs. Command is chosen by position: the key directly left of the space bar. That is Command on macOS and iPad, and Alt on Windows and Linux keyboards (never Control, which terminals need), so the hotkey there is Alt-backtick. Where the OS or an app uses one of these keys, nexus takes it inside the overlay.
- Platform targets: macOS; Windows 64-bit only (x64); Linux on Wayland only, never X11, with the overlay as a wlr-layer-shell surface (KDE Plasma, Sway, Hyprland; on GNOME, which lacks it, nexus is an ordinary window) and the hotkey through the GlobalShortcuts portal; iPad.
- Windows: the overlay stays native, everything else WSL2 (Glenn, 2026-11-14). The only native Windows code is the overlay window; nexus-server, the link, the drivers and every test of them build and run as the Linux build inside WSL2, and nexus supports no native Windows build of anything else. The native window reaches nexus-server in WSL2 over a local socket. The nightly workflow runs the full functional suite inside WSL2 (`wsl2-functional`). Pull requests exercise the native Windows build and the real WSL2 terminal.
- Escape always backs out one context: a pop-up, the session menu, a drag. The last context is the overlay itself, so only with nothing else open does Escape hide it. Terminal tabs still give Escape to the terminal.

Sessions
- An AI's tab holds that AI's sessions as subtabs, like a menu bar or a cross menu: AIs run across the strip, and the selected AI's sessions drop down in a column under its tab. The column shows only while switching, and hides once a session is chosen.
- Command-Up/Down open the account menu beneath the current AI’s tab and highlight the previous/next choice, wrapping in menu order. When the server offers automatic selection for multiple subscriptions, the first row is `auto`, followed by the linked accounts. Enter selects the highlighted mode or account. Escape cancels the selection and leaves the overlay open. Shift-Command-Up/Down are reserved for session navigation.
- Command-N makes a new session with this AI as a subtab in this tab; Command-Shift-N makes it a tab of its own (like a browser's new tab and new window). A new session starts with the current session's account, model and effort.
- A session can be dragged out of the column into the strip to become its own tab.
- Switching a session's account happens inside its tab. When the harness cannot resume across accounts, the driver starts fresh, seeded with a summary of the conversation so far (part 5 of the AIs work, `docs/roadmap.sexp`).
- Nothing shows the model or effort but their pickers (Command-M and Command-E, locked above) and `/info`.

Tabs
- Command-Left/Right select the tab to the left or right: navigation, on every tab. Command-Up/Down on an AI tab open and navigate its account menu. In the prompt, plain Up/Down move the caret by one displayed line, including soft wraps. Shift-Enter inserts a newline at the caret. Control-Up/Down jump to the top or bottom of history.

## Tests

- A unit test uses no real time, no sockets, no network and no outside services. It takes time as an argument and fakes the transport. Anything that needs the real thing is a functional test.
- `ctest -L unit` runs the unit tests; `ctest -L functional` the functional tests (the headless window, which sets text in the system's fonts, real processes, real files, and the link end to end: `nexus-server` over `ssh localhost` and mosh's transport over real UDP, never ssh to another machine); `ctest -L model` the TLA+ models and their trace checks. Pull requests run unit and functional tests. The nightly workflow runs the server lock contention test, the full WSL2 functional suite, and the model and model_nightly labels, including implementation traces, and can also be dispatched by hand.
- The Claude driver (`drivers/claude`, TypeScript) has its own: `npm run check` there (strict compile, lint with warnings as errors, unit tests over a scripted query), and `ctest -L claude_driver` the protocol's conformance cases against it (after `npm ci && npm run build`). Its turns are `models/ClaudeDriver.tla`, and `ctest -L model` checks the traces of its unit tests and of its walk (`test/walk.ts`) against it, so the model job needs Node and the driver built too. `npm run test:live` runs it on the real SDK and spends a subscription: opt-in, never in CI. Its SDK version is pinned exactly, with `package-lock.json` committed.
- On Windows the functional test `wsl2_terminal` (`tests/window/test_wsl2_terminal.cpp`) runs a terminal tab's WSL2 launch line on a real pseudoconsole, so it needs a Windows user with a WSL2 distribution: CI builds it in the `windows` job (whose runners, as NETWORK SERVICE, have none) and runs it in `wsl2-terminal`, from inside captain's WSL2 through interop.
- Build with every core and run tests one job per core: `-j "$(sysctl -n hw.ncpu)"`.

## Models

- Every state machine has a TLA+ module beside it, written before or with the code.
- Each model has reversed witnesses: broken variants that TLC must reject.
- The code is bound to its model by trace checking in CI. A model the code is not checked against does not count.
- Client and server are separate state machines, apart from the transport between them, and each has its own TLA+ model.
- Where code does index arithmetic (rings, wrapping counters, reused slots), the model carries the same arithmetic.

## Layers

- nexus is built in layers, bottom up. Each layer is secured before the next one starts.
- The layer list lives in `docs/roadmap.sexp`, rendered to `docs/ROADMAP.md` by `nova-roadmap render`; run `nova-roadmap check` after any change to either.
- A tracer bullet is declared before it starts, runs end to end once, and then stops. What it taught is kept; its code is not the product.

## The repository

- There is one branch: `main`. Every change lands through a pull request that is merged as soon as its CI is green against current `main`. Delete the branch on merge, and never let work diverge on long-lived branches.

- The repository is private until it is released. Nothing about it is posted anywhere else.
- Future work and ideas go in `docs/roadmap.sexp`, never in GitHub issues.
- Commits use the shared agent identity, whose email is `305107455+rowan-claude@users.noreply.github.com`, set with repo-local `git config` only.
- No personal names anywhere in the repository: code, comments, docs or commit messages.
- License: GNU AGPL v3, permanently.

## Session goals and help (2026-11-27)

- `/goal <text>` sends immediately and repeats every five minutes in this session, for every harness. `/goal` reports
  it; `/goal clear`, `/goal off` and Command–Delete stop future reminders. Command–Delete also clears the composer and held message.
- The server persists and schedules goals, including on headless Linux and while the client is disconnected. Missed
  intervals never cause catch-up bursts, and an identical waiting goal is not duplicated. New sessions inherit no goal.
- The active goal is pinned below the held message and above the prompt, with a thick solid orange outline using the
  cursor's pulse and HDR behavior. The server confirms removal; disconnected clients cannot claim a goal is stopped.
- All shipped commands and keyboard actions are documented in `/help`. Changes to commands or bindings update that
  reference in the same change. Contracts and qualification: `docs/goals.md`, `models/SessionGoal.tla`.
- Keep the conversation clean: hide routine sign-in and account-switch history in the shipped client profile,
  including old sign-in timeouts and harness-account reset notices. Keep the durable history, actionable failures
  and requested command responses. Visible app responses are compact left-aligned dark conversation bubbles with
  white text and Markdown formatting, including `/model`, `/info` and `/help` (owner, 2026-11-27).
- Enter or Command–Enter on a prepared message returns the transcript immediately to its newest content, including
  when Enter holds the message. Shift–Enter inserts a newline without changing the transcript position.
- Work-operation text uses the scanner's bright blue without HDR, with separate shell and per-tool color settings. Tool colors, work chevrons,
  goal presentation and idle animation behavior live in the shipped profile; pulsing continues on battery by default.

- The outer canvas is `#0c0f13` at 100% opacity; the AI output panel is opaque `#15171b`. Prompt and message fills
  remain independently configurable. The local clock sits at the top right above the strip divider, formatted
  `Fri 27 Nov 10:45 AM`. Typography, colors, strings, interaction tuning, window options and the clock are fork-owned
  in Starlark/config; see `docs/ui-configuration.md`. Native code validates and renders these values.

- New AI reply text has no HDR flash by default (`transcript_style.glyph_peak = 1`). Keep cursor/goal pulses separate.
- Capture frame performance continuously, before a person reports a stutter: numeric timings only, bounded on disk,
  written off the UI thread. `ui_flags.performance_recording` controls it. The foreground macOS UI uses the highest
  standard interactive QoS and a foreground task role; `ui_flags.foreground_priority` controls that boost. Background
  build/test work must yield to interaction (low CPU and I/O priority), including on battery.

- The header above the divider is opaque black. When the window overlaps a display notch, tabs and the clock use
  the safe areas on either side; overflowing tabs scroll and keyboard selection reveals them. A narrow view or large
  text moves the header below the notch. Detection and spacing follow the display and fork-owned UI configuration.

- Dashboard polling and local rendering continue on its worker while another tab is selected or the overlay is
  hidden. Tab selection and overlay reveal prepare the latest local frame, never reload or wait for a network
  response. `ui_flags.dashboard_background_updates` permits a fork to suspend hidden polling.
- The history viewport uses the outer canvas's full opacity without a second opaque backing; the clock matches regular-weight tab text size.

- Command–Shift–Left/Right extends the prompt selection to the start/end of the whole prompt, including multiple lines. The fork owns these bindings through `prompt_selection_shortcuts`; tab reordering uses Command–Shift–PageUp/PageDown.

- The prompt keeps `#272728`; the output panel uses the sampled `#15171b`. Retain their separate configuration fields.

- Warning and notice bubbles are left-aligned and at most two-thirds of the column on desktop/laptop, using the same reply-width setting as AI text; mobile uses full width.

- Work bubbles shorten long lines at whole UTF-8 character boundaries without an ellipsis or wrapping, at two-thirds of the column from the left on desktop/laptop. Their text is bright scanner blue `#86c5ff` with no HDR gain.

- While connecting, show one large white "Connecting to nexus" label with the prompt cursor's HDR pulse. Preserve actionable failure diagnostics. Terminal spacing is unchanged.
