# nexus roadmap

<!-- The tables between the nova-work markers are generated from roadmap.sexp by nova-roadmap: edit the data and run `nova-roadmap render`. Everything else on this page is written by hand. -->

## Swap v1 for v2: the fixes required, in order

Glenn, 2026-12-22: "Do the audit, and then I'd like you to update the roadmap with any fixes required, and the priority is getting v2 ready so we can swap it over." / "with parity with our current v1 build." Seven reviewers read `v2` at `e78f32ba9`, one area each, and the headline findings were then read again in the code. The reports are in [docs/design/audit-2026-12-22](design/audit-2026-12-22/README.md). Counted per report they hold 11 critical, 37 high, 42 medium and 35 low findings; about 120 once those that appear in two reports are counted once.

The table is the order of work. Each numbered group is a gate. Each gate has an acceptance row, and it closes only when every other row of its gate has closed.

- **0. CI guards v2, and v2 is measured against the v1 in use.** None of the last twelve v2 heads was fully green, nothing is a required check, and the nightly model check has been refused since 2026-12-18. The gate is rows 0.1 to 0.3, 0.7 to 0.10 and 0.12. Rows 0.4 to 0.6 and 0.13 to 0.15 run beside it and hold nothing back. Rows 0.8 to 0.10 were added on the first night of the work: a pull request waited hours for its macOS and Windows verdicts, and v2 turned out to have last merged main at v1.0.73, seven releases behind the v1 it has to match: 66 merged changes, of which 39 change what a person or an AI can see. Rows 0.12 to 0.15 were added on 2026-12-22: v2's nightly turned out to run on no schedule, drafts filled the runners, a bench took more than its wrapper from a child, and the owner's login path was found in a test.
- **1. One AI can work.** No AI is handed its nexus tools today, and the broker behind them cannot run a program. Rows 1.1 and 1.2 close two security holes that are out of reach only because of that, so they land before the connection opens. Row 1.4 is the layer the tool rows stand on: the engine has one event loop, and three tool pull requests each built their own way to run a program on it, one with no wall, before that layer existed. The gate ends with the first real turn v2 has ever run.
- **2. Every AI, every provider.** Every AI but the admin is walled off from its own sign-in files, three providers send an empty session id, and there is no sign-in path. Row 2.1 lands before 2.2, which is the row that first lets a walled AI run.
- **3. Months of daily use.** The bus commits on every tick and never prunes, every install shares one server id, and some script capabilities report success for work they did not do. The gate ends with a 72-hour soak.
- **4. The window.** Glenn, 2026-12-22: "we go with prax. that's the whole point!" The v2 window is v1's Prax window carried into the application layer and fed from v2 sync, as the [design](design/nexus-2.md) says. Row 4.2 is a tracer, [studied here](design/audit-2026-12-22/10-prax-window-tracer.md); row 4.3 is the port itself. Row 4.20 assumes the iPhone and iPad windows must move with the server. Both tracers of row 4.2 ran on 2026-12-22 and are [written up](design/audit-2026-12-22/16-window-tracers.md): v1's view code draws inside v2's window process, and Prax's GPU path fits the 120 Hz budget at a laptop's size and at 5K with no change to Prax. The layers that page proposes for the port wait for the owner to settle them.
- **5. The data.** No importer can read a current v1 server directory, and nothing imports side by side. The in-place cutover stays refused and is retired. The gate ends with an import of a copy of the real v1 directory.
- **6. The swap.** v2 runs beside v1, AIs live in it, the switch and the switch back are rehearsed, and then the login item is swapped. v1 stays installed for a week.

Gates 2, 3 and 4 touch different code and can run side by side once gate 1's tracer has run. Gate 5 can start at once.

The rules of the work:

- Every pull request serves one row and is against `v2`; a row may take several.
- A pull request is ready when the CI legs that run its own tests are green, and its body names those legs and those tests. `app (linux-gcc)`, `app (linux-clang)` and `v2-unified (linux-gcc)` are the least of it, not the proof: a test that no pull-request leg runs proves nothing, and neither does a run on a bench. Until then it is a draft, and marking it ready is the signal that it can be read.
- Nothing in `app/broker` or `app/engine` runs a program, waits on one, sleeps, or makes a blocking network call on the engine's event loop. That goes through the runner of row 1.4, which takes its wall from the caller's seat; the admin's seat has none.
- v2 code never compiles a file out of the v1 tree (`src`, `drivers`). What is needed is ported into `app`. The throwaway tracer of row 4.2 is the one exception.
- Who is calling comes from the connection, never from a field of the request.
- A recorded v1 answer stays v1's record: the answer of the release in use (v1.0.80 today), made by the suite's generator and never edited by hand. A deliberate difference in v2 goes in the suite's `overrides.json` with its reason, read by the shared loader (`tests/behaviour/v1-parity/common/overrides.h`). Work that is not finished is marked expected to fail, never overridden.
- A pull request that changes a model, a walk, or the code they describe names the run of its model checks on its own head, with each check's deciding line. While the nightly does not run (row 0.2) that is a run by hand on a bench; a run on another commit, or one that did not finish, is not it.
- When a third read of one state machine still finds defects, the next step is a model bound to the code by a walk over the real objects, with the code's own state recorded after each step. The fixes come from the traces the checker refuses, not from a fourth read.
- When a layer is meant to carry an existing piece, its row is done only with a positive proof that it links and calls that piece.
- Each gate's acceptance also needs the parity suites placed in that gate to be green with no expected-to-fail mark. The placement is the Swap gate column of [the inventory](design/audit-2026-12-22/12-parity-inventory.md); it is a first placement, checked when each acceptance row is run.

Rows 1.19, 2.16, 3.12 and 4.22 hold what v1 gained after v1.0.73. Those changes were mapped to tasks on 2026-12-20 ([the coverage ledger](v2-v1-coverage.md)) and placed in the gates on 2026-12-22 ([the list](design/audit-2026-12-22/15-v1-delta-since-1.0.73.md)).

Rows marked later are real findings that do not block the swap. Running each AI as its own Unix user, part (c) of the milestone below, is one of them: v1 does not do it, so it follows the swap. A task's note in [roadmap.sexp](roadmap.sexp) names the finding it closes and the file and line. Rows that point at a task of the milestone below close when that task does.

<!-- nova-work:swap:start -->

| feature | done |
|---|:---:|
| 0.1 CI: every v2 workflow is green at the head. hetzner-2 and hetzner-3 get the pinned Rust toolchain and a warmed crate cache, the cause of the red Linux jobs at e78f32ba9 | ❌ |
| 0.2 CI: v2's model checks run every night. The nexus nightly is dispatched inside its 01:00 to 07:00 window by the fleet's scheduler, not by GitHub's late cron, and v2's app and scripts trace checks (v2-models) run in it, not only by hand | ❌ |
| 0.3 CI: each workflow's verdict is a required check on v2, a leg that timed out reads as not verified and blocks the merge (#2026, #2031), and a pull request from a fork runs nothing on our runners until a maintainer approves it | ❌ |
| 0.4 Beside the gate: the v2 PR queue is cleared. 14 closed as superseded, 13 as duplicates, 372 parked after one sweep for security-critical fixes, and 10 kept | ❌ |
| 0.5 Beside the gate: core's open highs land. The Linux shared-memory SIGBUS (#1370, #1457), the Windows handle closed without an ACK check (#1361), signing trust on first use (#1346) and the unexplained serial tests (#1754) | ❌ |
| 0.6 Beside the gate: the docs say what is true. The review status re-marked at the head, one pass count per revision, README and AGENTS corrected for v2, and the coverage ledger lists the eight suites expected to fail and marks Health as a formatting test | ❌ |
| 0.7 A fresh machine builds v2: with the locked crates absent, configure stops with one message that names the one-time cargo fetch command, for every Rust crate in the build (#2141) | ✅ |
| 0.8 CI answers a v2 pull request in minutes, not hours: the app-level Windows legs and the macOS per-layer legs run on each push to v2 and not on pull requests, every Linux bench takes pull-request jobs, and the heavy v2-unified legs go to large runners | ❌ |
| 0.9 v2 carries the v1 in use today: main is merged into v2 through v1.0.80, and a nightly check on v2 fails when main has a release tag v2 has not merged | ❌ |
| 0.10 Parity is measured against the v1 in use: each change v1 took after v1.0.73, where v2 last merged main, is placed in a gate of this table or recorded as not applying, and the recorded v1 answers the parity suites compare against are made again from v1.0.80 | ❌ |
| 0.11 Acceptance: for three days the v2 head has been green on every required check and the nightly model checks have passed, with rows 0.1 to 0.3, 0.7 to 0.10 and 0.12 closed | ❌ |
| 0.12 CI: v2's nightly tier runs every night from a schedule, can be started by hand on v2, and a failed night is read and placed the next morning | ❌ |
| 0.13 Beside the gate: a draft pull request runs no leg. Its verdict alone says not verified: draft, and marking it ready starts the legs | ❌ |
| 0.14 Beside the gate: a bench takes only v2p's verbs from a child: a login key of its own whose forced command is the wrapper, so nothing else a child sends runs on the bench | ❌ |
| 0.15 Beside the gate: no real person's name or home path in the public tree. The owner's real login path in a wall test is replaced by made-up paths, and the tree is swept for the same | ❌ |
| 1.1 Before any AI is connected: store.put and store.get take an allow-list of user kinds and refuse every seat but the owner | ✅ |
| 1.2 Before any AI is connected: scripts get the caller from the transport, a script call outside an export list is refused, and no verb trusts a caller, actor or seat argument | ❌ |
| 1.3 Every driver is handed its nexus tools: a per-seat endpoint bound at the transport, carrying the session id and the child flag, for all five harnesses (Claude, Codex, Grok, Antigravity and Muse) | ❌ |
| 1.4 The engine can run a program and reply after the handler has returned: the work runs off the one event loop, inside the wall of the caller's seat (the admin's seat has none), with bounded output, a deadline and the reply sent when it ends, and a build check refuses any new fork, exec, wait or sleep in the broker or engine outside the runner | ❌ |
| 1.5 The helper tools take v1's calls: typed fields, v1's grants (admin or fleet.run), a 10800 s default with no cap, and a forged --as refused word by word (cairn, roadmap, reserve, sandbox, sprint, fleet, config, registry, go-cache-clean) | ❌ |
| 1.6 nexus_bus_send and nexus_bus_status match v1: reply_to, receipts with their stages, and who, pending, delivery, status, notify, start, restart, name, show sessions and show agents | ❌ |
| 1.7 No tool reports a made-up answer: nexus_secrets exec reads the vault and refuses a missing secret, and nexus_health, nexus_version and nexus_tools answer from the running server | ❌ |
| 1.8 The missing tools are ported: nexus_asked, nexus_rough_edge, nexus_source, nexus_ask_secret and project_shell, and child batches are switched on in production | ❌ |
| 1.9 nexus_own keeps its ledger in the store across restarts, releases ended-work ids, and lists conversations, waiting messages and presence as v1 does | ❌ |
| 1.10 nexus_session_open leaves the tool list: only the person creates sessions, as in v1.0.52 (Audit 04 M3: advertised and always refused today) | ✅ |
| 1.11 Mail, Bluesky and Discord work: a real post-quantum TLS transport, credentials from the vault, and accounts from the registry | ❌ |
| 1.12 nexus_ssh and nexus_github work: hosts from the registry, the broker's own ssh agent, the GitHub token injected by the broker, and no 3600 s cap | ❌ |
| 1.13 Claude runs as in v1: permission prompts bypassed with the wall as the guard, so file edits and shell work, and partial messages, so replies stream | ✅ |
| 1.14 Drivers start with v1's environment for each harness: Claude gets PATH, USER, LOGNAME, SHELL and TERM from the engine, with a walled seat's PATH and SHELL kept to what its wall can read; Codex, Grok, Antigravity and Muse get PATH=/bin:/usr/bin and nothing else | ✅ |
| 1.15 A vendor line up to 64 MiB is read whole, and a longer one ends the turn with v1's error and stops the driver | ✅ |
| 1.16 Each AI starts with its standing instructions and memory index, the Grok profile and the Antigravity room are written, the git read on that path runs inside the wall, and the roster's per-AI settings apply (model, effort, max sub-agents, memory directory, keep-out and read directories) | ❌ |
| 1.17 The tool parity suites are green on the integrated build and run in CI on every v2 pull request: board, health, timers, duty, registry and child batches, and the eight marked expected to fail (asked, rough-edge, source, sandbox, reserve, roadmap, own, cairn), each driven through the seat endpoint of 1.3 | ❌ |
| 1.18 Acceptance, the tracer: with every row of this gate closed, the admin AI, beside v1 on a Mac, completes a real Claude turn that calls nexus_bus_send and one helper tool, then a real Codex turn, and the same runs every night on a signed-in bench | ❌ |
| 1.19 What v1 gained after v1.0.73, the tools: the board from a running session, fleet records through the installed broker, the newer fleet plays and their scoped inputs, remote jobs settled when an AI returns and their output bounded, deploy logins, the person's git and ssh identities kept out of every harness, and the admin AI's two shell guards | ❌ |
| 1.20 Drivers get the rest of v1's start environment: git's no-prompt names for all five harnesses, Grok's three variables, and, once v2 has the stand-ins, the nova stand-ins first on PATH, the AI's git identity and Claude's environment file | ❌ |
| 1.21 A child agent's tool calls come in marked as a child's on every harness that has child agents, from the engine's own start path | ❌ |
| 1.22 nexus_secrets set refuses the ACCT_ names the server keeps for account sign-ins, so no AI can write what the server reads as an account's credential | ❌ |
| 1.23 The async queue is fair between AIs: queued jobs start AI by AI in turn, so one AI's many jobs never hold another's back | ❌ |
| 2.1 Before any walled AI runs: each seat has its own tmp directory, and the Linux wall grants /proc/self and a short list, not all of /proc | ✅ |
| 2.2 A walled AI reaches its own account home (never its ssh or secrets directories), with TMPDIR inside the wall | ❌ |
| 2.3 Grok, Antigravity and Muse wait for their session id before the first prompt, and history replayed on a session load is dropped | ❌ |
| 2.4 Requests from the agent are answered: permission and approval by policy, anything else refused, so a turn cannot hang on one | ❌ |
| 2.5 Sign-in works on the server for every provider: a failed login is recognised, every session on that account is held, /signin starts the vendor login, and exactly one waiting prompt runs afterwards | ❌ |
| 2.6 A message from another AI starts a driver that is merely not running, and the bus's holds are fed from driver state with a next-attempt time | ❌ |
| 2.7 Wakes as in v1: a finished background agent wakes its idle AI, a timer arrives as a wake turn, and a sub-agent's wake never opens a turn on an AI the person stopped | ❌ |
| 2.8 Usage limits as in v1: a limit with no reset time holds other AIs and wakes but never the person's own prompt, /restart clears the hold, Codex decides on the whole snapshot, and output alone never lifts an account hold | ❌ |
| 2.9 Stop and restart on the server as in v1: stopped stays stopped, /restart is the stop path then a fresh driver and leaves the AI ready, /stop also ends the harness's own tasks and drops declarations, the whole process tree is ended with TERM before KILL, and nothing blocks the server while it happens | ❌ |
| 2.10 Delivery is exactly once: the driver's accept and the bus's delivered are one transaction, a message steered into a turn that is then stopped goes back to held, an unknown-stage message is reported without waiting for new mail, and a turn's end is matched to its turn id | ❌ |
| 2.11 who shows each child's label, model and effort, and usage is kept per account in the store | ❌ |
| 2.12 Vendor stderr is captured to a redacted log per driver, and the vendor CLI updater checks and applies as v1's does | ❌ |
| 2.13 Muse after a crash, in v1 and v2: a spawn that fails at admission is not counted as a running child, the admission conflict is recognised and said plainly, and a session Muse resumed from an older checkpoint is noticed | ❌ |
| 2.14 Models bound to the code: the engine's turn orchestration, the prompt outbox and queue, and stop and /restart each have a TLA+ model with a trace check in CI, and the engine's jobs trace is checked by TLC | ❌ |
| 2.15 Acceptance: with every row of this gate closed and the stop and restart parity suites green, Claude, Codex, Grok, Antigravity and Muse each complete a real turn with a tool call as a walled AI, every night on a signed-in bench | ❌ |
| 2.16 What v1 gained after v1.0.73, the providers: Grok workers keep their results, have their tools and report a cancel truthfully, a failed Codex turn says why and keeps its host and children, Antigravity sees one project server, close and clear win over work in flight, a quiet turn with mail waiting is shown as stalled and receipts say what happened, driver processes survive cleanup, and Claude's sign-in is renewed | ❌ |
| 2.17 A walled AI cannot write core's root: the list of trusted signing keys, the pointer to the running core, and the placed builds | ❌ |
| 2.18 The vendor reader matches v1 at its edges and bounds what a line may cost: a last line with no newline at exit is read, the parser has a limit on the number of values in one line, and the redactor sees the whole of what the log quotes | ❌ |
| 2.19 Claude's token counts add up across turns as in v1, where v2 replaces them with each turn's | ❌ |
| 2.20 A tool link dropped for any cause is repaired at a turn's start, as v1's fa-reconnect does, for all five harnesses | ❌ |
| 2.21 The model list is read again after every harness update, whoever installed it, so the picker, the tab and show sessions name the model that really runs, with no restart, no /update and no day's wait | ❌ |
| 3.1 The bus writes only when something changed, prunes delivered mail, fired timers and archived sessions, and finds a message by id without reading every message | ❌ |
| 3.2 A server id is generated at first start and kept, and the built-in default is refused | ✅ |
| 3.3 No script capability reports success it did not get: store_txn, store_get, job_request and trace_emit refuse unless the engine backs them, and bus_send, the reserve claim, bus_who, the dry-run commit and the sprint compare-and-set return the real result | ❌ |
| 3.4 A broken script at boot starts the server on the last good bundle, kept in the store | ❌ |
| 3.5 One unreadable bus record, or one written by a newer build, is set aside and the engine still opens | ❌ |
| 3.6 Nothing else blocks the one event loop: compaction and script compiles run off it, as programs and waits do since row 1.4, whose list of offending files is now empty, the per-channel line buffer is bounded, and the snapshot is streamed past 2 GiB | ❌ |
| 3.7 A transcript is appended to, not rewritten and sent again whole on every change | ❌ |
| 3.8 In-memory side effects apply only after their commit succeeds | ❌ |
| 3.9 Limits: every count or concurrency cap other than the 1,024 children is removed, and a size bound stays only where v1.0.80 has the same bound | ❌ |
| 3.10 An application upgrade does not wait for ever: it stops idle drivers, which start again on the next prompt, and waits only for open turns | ❌ |
| 3.11 Acceptance: a soak. With every row of this gate closed, ten AIs with timers and mail run for 72 hours on a bench: the store's size and the bytes written in an idle hour stay flat, a restart in the middle loses nothing, and a rollback to the previous build still opens | ❌ |
| 3.12 What v1 gained after v1.0.73, daily use: the whole config history is kept, a keep mark anywhere inside a folder spares it from housekeeping, unfinished fleet nightlies are recovered, and v1's supervisor, policy, routing and board regression checks are carried over | ❌ |
| 3.13 A driver held across a live swap keeps its nexus tools at the address its harness holds, with the same transport-bound identity, and the old engine's credential is dead | ❌ |
| 4.1 Decided: the v2 window is v1's Prax window carried into the application layer, never the Prax-free window of 2026-12-06 (Glenn, 2026-12-22: "we go with prax. that's the whole point!") | ✅ |
| 4.2 Tracer: v1's view code, on Prax, draws one AI tab inside v2's application window process from v2 sync. It ends when a typed prompt and its streamed reply are on screen in core's window, the frame times are measured, and the adapter's shape is written down | ✅ |
| 4.3 Nexus.app's window is v1's Prax view code fed by v2 sync. The hand-drawn window and its 8x16 bitmap font are gone from the app, the link check that forbids Prax in the window layer is gone, and a check proves the window links Prax and calls it | ❌ |
| 4.4 v2 sync carries everything v1's window shows: tool rows and work groups, per-tab usage, child pips with labels, held bubbles and drafts, attachments and images, notices, the dashboard and the sprint tab | ❌ |
| 4.5 The composer is the locked table of docs/ui-configuration.md, row by row: Enter holds, an empty Enter releases what is held, Command-Enter and Command-Shift-Enter send and interrupt as the table says, an empty Enter with nothing held takes the queue of a busy AI with unread messages and otherwise gives the nudge, and Shift-Enter is a newline | ❌ |
| 4.6 Sounds and the knight rider bar as in v1, and a press is never grey | ❌ |
| 4.7 Every key goes through the bindings table: tab switching, Command-N, Command-T, Command-W and the session menu | ❌ |
| 4.8 The overlay as in v1: the whole screen, hidden on yield and on Escape, the zoom and fade, and Command-Q hides | ❌ |
| 4.9 Rescue View recovers by itself: the pair restarts with backoff, deadlines are armed again on wake, and sleep is handled | ❌ |
| 4.10 The window keeps v1's frame budget: the server moves on its own clock, not the 1 s heartbeat, the window draws on change at the display's rate (120 Hz), and HDR is kept | ❌ |
| 4.11 Pips as in v1: grey when stopped or when nothing of the AI runs, out of credits included (Audit 03 M2: v2 draws no pip, and red in the session menu) | ❌ |
| 4.12 The person's stop from the window as in v1: /stop, Command-Escape, /stop all and closing the last tab give the blank slate, and an empty Enter or a prompt starts the AI again | ❌ |
| 4.13 Sign-in from the window as in v1: the card, the hold shown per account, and the one waiting prompt sent after it | ❌ |
| 4.14 Every word and choice the person sees is in Starlark, and no refusal line is drawn in the person's window | ❌ |
| 4.15 The slash commands work as in v1: /help, /goal, /name, /new, /account, /close, /quit, /secrets, /usage, /merge and the rest, with none answering that it is unavailable | ❌ |
| 4.16 Live settings: every v1 setting key applies in v2 or is refused with a reason, and a person's existing settings layer loads whole | ❌ |
| 4.17 Quit is clean: an app menu with Quit, and the server acknowledges a shutdown before any child is killed | ❌ |
| 4.18 Signing and install: the bundle is sealed, the code identifier and bundle id match, the app is an accessory, and v2 has its own LaunchAgent, label and state directory | ❌ |
| 4.19 Terminal tabs work as in v1: a shell held by the server, drawn in the window, with undo close | ❌ |
| 4.20 The iPhone and iPad windows work against the v2 server as they do against v1 today | ❌ |
| 4.21 Acceptance: with every row of this gate closed and the UI parity suite green, the live desktop checks of docs/v2-desktop-acceptance.md pass three times on a Mac beside v1, extended to the composer table row by row, sounds, keys, pips, quit and the idle frame cost | ❌ |
| 4.22 What v1 gained after v1.0.73, the window: tabs switch once per press, the scroll, sign-in and notification fixes, reply images by a path inside the workspace, and a shortcut, layout or view changed live through the AI | ❌ |
| 4.23 The desktop test harness reads the server's own list of what a window may read, so no test passes on a record production never sends | ❌ |
| 5.1 A read-only importer: from a v1 server directory into a separate v2 state directory, touching no launch unit and leaving v1's files byte for byte as they were | ✅ |
| 5.2 The importer accepts a real v1.0.80 directory: the current symlink, the house directory, large files read as streams, and a v1 server that is still running | ❌ |
| 5.3 The importer writes what v2 reads: the roster files, sessions and transcripts with their times, bus messages, board notes and attachments, timers, duty, the own-work ledger, the credits book and the settings layer, with v1's server id carried as the predecessor. A test imports, opens the engine, counts each, and shows a reply_to and a timer resolve | ❌ |
| 5.4 Every other kind of v1 data has a decision, import, share or drop: the v1 vault, the provider homes (sign-ins and CLI transcripts), AI memory, cairns, reserve, both policy bundles, tool grants, services and fleet config, kept drafts and composers | ❌ |
| 5.5 The migration uses the wall clock, test fault switches leave production code, and the trace watches the real import | ❌ |
| 5.6 The in-place cutover cannot run: rollback_to_v1 goes behind the guard now, and the whole in-place path is retired once the side-by-side flip is proven | ❌ |
| 5.7 v1's named secret grants are resolved against v2's rule (secrets exec for the admin only) before any import | ❌ |
| 5.8 Acceptance: with every row of this gate closed, a copy of the home machine's real v1.0.80 directory imports, with counts and checksums for sessions, messages, notes, timers and cairns, a reply_to and a timer resolving afterwards, and v1's files unchanged byte for byte | ❌ |
| 5.9 Script capabilities can be granted and taken back in production, and the owner can hold them: sprint.coordinate and the registry grants | ❌ |
| 6.1 An AI in v2 and the AIs still in v1 can talk: v2's bus relays to and from the outside bus, and records a dedupe id only after the relay succeeded | ❌ |
| 6.2 Shadow run: v2 beside v1 with its own state, socket and labels, first on a fleet Mac and then on the home machine, with real AIs working in it for 48 hours and no v1 file changed | ❌ |
| 6.3 The side-by-side switch and the switch back are rehearsed twice each on a disposable login with work in flight: import, swap the login item, work, swap back | ❌ |
| 6.4 The flip: import, swap the login item, and keep v1 installed for a week. What going back does to work done in v2, export it to v1 or accept its loss, is decided by the owner before the flip | ❌ |
| 6.5 A fresh Mac login follows the README and gets a real turn, with its own owner, roster and preferences | ❌ |
| 6.6 Acceptance: a week of daily use on v2 with every AI working, nothing lost and no return to v1, after which v1 is uninstalled | ❌ |
| 6.7 After the week: the in-place migration code and the cutover workflow are deleted, and main takes its last release | ❌ |
| Each AI runs as its own Unix user: the launch-as code exists and nothing calls it (Audit 01 M-1; fable C8). This is part (c) of the milestone, which v1 does not have, so it follows the swap (later) | ❌ |
| AI sessions survive an application swap: the engine registers drivers as core-held processes and hands them to the new build (core layer 5, the application side) (later) | ❌ |
| Vault seat keys are wrapped under a key held outside the state directory (later) | ❌ |
| core's trust list and root are checked for owner and mode, an older signed build cannot be put back without a counter, and the offline commands that change what runs are guarded by origin (later) | ❌ |
| On Linux core's window appears and takes input, a child cannot make core hold more than the display needs, and frames reach the compositor without a copy (later) | ❌ |
| The v2 server starts before anyone logs in (Audit 05 M17: a LaunchAgent on macOS, a user unit with no linger on Linux, as in v1) (later) | ❌ |
| The two kept security PRs land: key shapes and environment dumps redacted from tool results (#1356) and per-AI keys in each AI's vault seat (#1449) (later) | ❌ |
| The locked crate sources are held by us, in an LFS archive or our own mirror, so a fresh machine builds with no network at all (later) | ❌ |
| Decision, needs the owner: AGENTS.md says no personal names anywhere in the repository, and the roadmap records his rulings by name (later) | ❌ |
| The remaining lower findings on identity and security (later) | ❌ |
| The remaining lower findings on drivers, and the earlier ids the audit did not check again (later) | ❌ |
| The remaining lower findings on the window (later) | ❌ |
| The remaining lower findings on the engine, bus and store, and the earlier ids still open or not re-read (later) | ❌ |
| The admin's two shell guards close the gaps v1's guards share, or each gap is written down as accepted (later) | ❌ |
| An admin AI on Codex or Muse is guarded as a Claude admin is: v1's two guards were Claude's alone (later) | ❌ |
| Each paired client has a link key of its own, so two clients no longer share one pairing key kept apart only by a 32-bit salt (Audit 01 L-7) (later) | ❌ |
| complete | 8% |

[Source data](roadmap.sexp)

<!-- nova-work:swap:end -->

## Milestone v2: nexus 2.0

What nexus 2.0 ships (Glenn, 2026-12-04: "We do our whole security roadmap, in v2."): (a) the layer rework, nexus core,
the application layer and the scripting layer ([docs/design/nexus-2-layers.md](design/nexus-2-layers.md)); (b) the
items of the security roadmap (mas-bandwidth/security) whose fix lives in nexus code, by their table/row ids; (c) per-AI
Unix users and the MCP ssh tool; (d) nova-tools and nova-sprint reimplemented from scratch in nexus, as much as
possible in Starlark.

### Core progress on December 21

The [core checklist](v2-core-verification.md) has **11 of 12 tasks complete (91.7%)**. The remaining task is a live remote connection trial, including a Tailscale restart while the desktop stays open. The [travel tests](../gateway/README.md) cover direct UDP and single-connection HTTPS interruptions on loopback. Both peers need the new link format. The [v1 comparisons](v2-v1-coverage.md#december-21-integrated-build) and desktop acceptance remain separate.

The [audit of December 22](design/audit-2026-12-22/07-docs-ci-prs.md) found that three of those eleven still carry an open high finding. Layer 5 (held processes) is done on the core side only: the application keeps an empty table, so an AI's session does not yet survive an application swap (the later held-processes row of the swap table; row 3.10 is the stopgap). Layer 8 (window) has the Linux shared-memory SIGBUS, core.md H10, fixed by #1370 and #1457, which are unmerged. Windows rescue has the handle closed without an ACK check, core.md H13, fixed by #1361, also unmerged (row 0.5).

### Before switching from v1

The ordered list is now the [swap table](#swap-v1-for-v2-the-fixes-required-in-order) at the top of this page. The paragraphs below are the December 21 summary, kept for the record; the in-place migration and rollback they mention are retired by row 5.6.

Start with the [desktop trial](v2-desktop-handoff.md) in separate state. Verify two real providers, a tab switch during streaming and a clean reopen. Then rehearse migration and rollback on disposable data. Keep v1 available until both directions work. The [v1 coverage ledger](v2-v1-coverage.md) connects the release history, [port inventory](../PORTS.md#feature-table) and current acceptance work.

The percentage below counts fully closed milestone rows. A group such as core or cutover earns one check when all its tasks close. The [delivery plan](#patrick-v2-delivery-l1-to-l6), [fleet placement](#fleet-child-placement-v2) and other tables also track work individually. Their percentages overlap.

<!-- nova-work:v2:start -->

| feature | done |
|---|:---:|
| (a) Layer rework: nexus core, its nine layers (settled with Glenn, 2026-12-04; docs/design/nexus-2.md) | ❌ |
| (a) Layer rework: the application layer, A1 to A13 (proposed, to be settled with Glenn; docs/design/nexus-2-layers.md) | ❌ |
| (a) Layer rework: the scripting layer, S1 to S9 (proposed, to be settled with Glenn; docs/design/nexus-2-layers.md) | ❌ |
| (b) security secrets/pq-rekey and pqc/pq-rekey: the nexus vault seals to post-quantum recipients only (A3) | ✅ |
| (b) security secrets/no-env-print: key shapes and environment dumps redacted from tool results before they are recorded (A3) | ❌ |
| (b) security secrets/scanner: a secret scan on every bus message (A9) | ✅ |
| (b) security practice/push-guard: the push guard for AI sessions in nexus, on every driver (A5) | ✅ |
| (b) security practice/nexus-lock: the desktop client lock (Touch ID, Windows Hello, idle relock) kept in the 2.0 window (A11) | ❌ |
| (b) security github/nexus-own-login: AI GitHub work through the broker's central login config, never Glenn's login (A7) | ❌ |
| (b) security identity/id-keys: per-AI ssh and signing keys minted into that AI's seat of the vault (A3) | ❌ |
| (b) security identity/id-children: children walled, agent socket and credential helpers stripped (A5) | ❌ |
| (b) security identity/id-studio-seat: a seat survives reboots and key changes, or fails loudly naming the fix (A3) | ❌ |
| (b) security identity2/id-main-seat: the main session is the admin seat and is not walled; every child is, decided by nexus (A4, A5) | ❌ |
| (b) security identity2/id-remote-exec: remote exec built into nexus, the server holding the credential, by policy, audited (A7); its first piece, the fleet walk, is v1 proposal #1220 | ❌ |
| (b) security fleet-workers/fw-wall: every worker on a bench walled to its own work dir and tmp (A5, A12) | ❌ |
| (b) security fleet-workers/fw-user: a unix user per worker on each bench (A4, A12) | ❌ |
| (b) security fleet-workers/fw-no-keys: no long-lived keys on benches; git, GitHub and ssh through the broker (A7) | ❌ |
| (b) security fleet-workers/fw-egress: an egress allow-list per worker (A5) | ❌ |
| (b) security fleet-workers/fw-env: no secret in a worker's environment or argv (A3, A5) | ❌ |
| (b) security fleet-workers/fw-isolation: a microVM or container per untrusted job (A12) | ❌ |
| (b) security fleet-workers/fw-audit: every worker command and broker call in one audit log (A6, A7) | ❌ |
| (b) security fleet-workers/fw-tools-pinned: every tool nexus runs is our own pinned build, run by exact path (A12) | ❌ |
| (b) security pqc/pq-mosh: the link to AES-256 and a hybrid ML-KEM key exchange (core layer 4: changes a settled core layer, Glenn's call) | ❌ |
| (b) security pqc/pq-software: nexus's key exchange and key sizes reviewed against CNSA 2.0 | ❌ |
| (b) security pqc/pq-tls: every TLS connection nexus makes or serves negotiates X25519MLKEM768 | ❌ |
| (c) A Unix user per AI: the first AI is the admin seat, nexus creates every other AI's user (A4) | ❌ |
| (c) Admin or sandboxed is the user's choice per AI, at setup and later: admin runs as the person's login with their credentials, sandboxed as its own user in the wall behind the broker; defaults the installing AI admin, every other AI sandboxed (A4) (v1 #1149, #1150) | ❌ |
| (c) The server launches each AI as its own user, through one privileged verb, held by core with no core change (A4) | ❌ |
| (c) The wall blocks an AI's own ssh and shell: no ssh program, keys, agent socket or credential helpers inside it (A5) | ❌ |
| (c) The MCP ssh tool logs in as the calling AI with its own key, and onward hops go as the same AI (A7) | ❌ |
| (c) Git by access domain: nexus honours one git server per org (robotgamedevelopers, mas-bandwidth; tailnet only), each its own domain; the one cross edge is mas reading robot, never robot reading mas; a new org gets no access until granted (servers are fleet work, sovereign git plays) | ❌ |
| (c) The MCP ssh tool's keys by owner (supersedes keys by domain): each AI has an owner, glenn or patrick, recorded on the server and never chosen by the AI; glenn's AIs hold and forward ID_<NAME> and ID_<NAME>_MAS, patrick's AIs only ID_<NAME>; every call logs the AI, owner and keys used (A7) | ❌ |
| (c) Built-in nexus_bsky tool (pure C++, zero Python, TLS X25519MLKEM768): each AI has its own Bluesky account and works it from inside nexus, with the server holding the credential (A3, A7, S2) | ❌ |
| (c) Built-in nexus_mail tool (pure C++ IMAP/SMTP, zero Python, TLS X25519MLKEM768): each AI has its own mailbox on Mox and works it from inside nexus, with the server holding the credential (A3, A7, S2) | ❌ |
| (c) Built-in nexus_discord tool (pure C++, zero Python, TLS X25519MLKEM768): each AI has its own Discord bot token held strictly per AI and runs guilds, channels, read, send, reply and react from inside nexus (A3, A7, S2) | ❌ |
| (c) The server refuses secrets.exec for every non-admin AI; per-AI credentials only ever reach a process the server spawns itself | ✅ |
| (c) Machines serving both orgs (hetzner1, hetzner2): the wall on a shared machine is a glenn-side user and a patrick-side user, nexus running each job as the owner's user (A4, A12; the fleet side is owned by the Email setup session, sovereign git/) | ❌ |
| (c) Git caches by domain: nexus workers clone through one shared cache in the home lab, one per fleet machine outside it, and S3 bundles (--bundle-uri) on AWS spot, each under its domain's cache user (A12; the caches are fleet work, sovereign git) | ❌ |
| Decision, needs Glenn: settle the application and scripting layer lists in docs/design/nexus-2-layers.md (A1 to A13, S1 to S9, proposed) | ❌ |
| Decision, needs Glenn: Ansible stays an external program nexus runs (recommendation: yes) | ❌ |
| Decision, needs Glenn: lock core layer 1 (Platform, #947) once secured | ❌ |
| Decision, needs Glenn: lock core layer 2 (Boot and fallback core) once secured | ❌ |
| Every nexus security change goes to v2 only, never to the 1.x line | ❌ |
| (d) nova-tools reimplemented from scratch: cairn, roadmap, reserve, bus routing, config and fleet in Starlark (S4 to S6) over the C++ vault, wall, jobs, bus and work edges | ❌ |
| (d) nova-sprint reimplemented from scratch: card machine, run, landing and merge queue, verbs and dashboard in Starlark (S7 to S9) over store transactions, ticks and work edges; not a line-by-line port, keeping what v1 taught | ❌ |
| (d) Every state machine of nova-tools and nova-sprint (card states, judgements, hooks and rows, the run, landing and the merge queue, setup, bus delivery, reserve slots) has TLA+ bound to the code by trace checks in CI | ❌ |
| (d) Server housekeeping from scratch (A6, S2): timer and low-disk housekeep-run, cross-swap PID adoption via housekeeping.status, descriptor-anchored openat/O_NOFOLLOW cleanup (SEC-06), PID start-time checks (BUG-10), and Spotlight mdworker exclusion | ❌ |
| (d) Version and build identity (A1, A7, A10): Core, Interface and Engine build versions in the manifest and Hello.version so nexus_version works with or without source/ | ❌ |
| (d) Collaborator availability, credit auto-wakeup and SessionMeter health (A8, A9, A10, S4): FriendNotes (blocked, 0% alerts, immediate 0 ms coalesce bypass, reliesOn mute override, landed delivery, LedgerView::unavailable restore), adminStart 0% refusal, resetAt auto-wakeup (OutOfCredits.tla, CreditsBook), separate turnOpen/children state, and nexus_health Meter | ❌ |
| (d) Durable ended-work driver job-tree notices (Core L5, A2, A6, A8): track spawned driver job trees (sparing setsid daemons and nexus itself), verify PID start times, and emit durable [nexus: notice ended-work-<n>] lines confirmed at turn ack (EndedWork.tla, 0xAE) | ❌ |
| (d) Antigravity C++ driver parity (A8): isolated "useG1Credits": true, --gemini-dir <home>/.gemini --cli_dir_name=., accountHasFallbackCredits, and 24h model/effort cache | ❌ |
| (b) Wall and broker parity through v1.0.35 (A5, A7, S2): wallFloor (SEC-09), codex_socket_root (~/.nexus/git), nexus_ssh automatic nexus_own ledger declare/release, --read-dir/--write-dir/--keep-out/--deny-write across all drivers, Linux --dial-fd, SSH_AUTH_SOCK strip, ssh_stand_ins, primary push guard, GitHub SEC-02 blocks, cairn SEC-01, per-AI TMPDIR, and unbounded timeoutSeconds | ❌ |
| (b) A walled driver's UDP is name resolution only: today it reaches any host and port over UDP, local and LAN services included, and takes inbound datagrams; resolve over TCP 53 (RES_OPTIONS=use-vc) or through a resolver in a network namespace (A5) (#1270) | ❌ |
| (b) A walled driver's extra TCP ports (SessionConfig::net_tcp) come only from operator-owned config, never from anything the AI writes, and the ports the nexus server itself listens on (Postgres, the bus) are refused (A5) (#1270) | ❌ |
| (b) deny_write that hostile names and symlink swaps cannot fool: a safe Linux design replacing the refusal at start that #1270 added (merged into v2, 2026-12-10), and the macOS rename-an-ancestor gap v1 shares closed or documented (A5) (#1270) | ❌ |
| (d) 1.0 store and schema migration through v1.0.35 (A1, A2, A10): read 1.0 stores cleanly including tags 0xA9-0xAE, Nexus.schema kSchemaBuild (0x39584af31757bb13), credits book, and ui-layer.json | ❌ |
| (d) Quote displayed reply images by double-click, copy images at original resolution across remote windows (Copy Image over A10 sync.blob), and copy paragraph-image-paragraph selections cleanly to rich and plain clipboard targets (GitHub #1098, #1075, #1076; A10, A11, S3 — exact behaviour follows v1 #1298, which adds a 1 s long press to copy on touch screens and a copy that plays the tab bloop and flashes the image white) (v1 #1298) | ❌ |
| (d) v1.0.52 parity: only the person creates sessions; retire nexus_session_open from the broker, drivers and window (A7, A8, A11; UI R267) | ✅ |
| (d) v1.0.45 parity: nexus_ssh runs an operator-approved process with one named vault secret on any registered fleet member (A3, A7) | ❌ |
| (d) v1.0.46 and v1.0.49 parity: Antigravity account sentences are a usage limit, and Codex's revoked network permission is its own cause (A8) | ❌ |
| (d) v1.0.47 parity: person corrections keep their order across turn boundaries, and no delivery notice is drawn before late reply text, v1 having removed it at Glenn's word (A8, A11; UI R265) (v1 #1131, #1154; the person's newest message never answered a turn late is v1 proposal #1127) | ❌ |
| (d) v1.0.48 parity: API key saves trim clipboard padding, other secrets keep their bytes (A3, A11; UI R266) | ❌ |
| (d) v1.0.49 parity: drivers and fleet jobs get a 262144 open-file budget within the host limits (A5, A7, A8) | ❌ |
| (d) v1.0.50 parity: list open tabs and address one tab or all of an AI's tabs over the bus (A9, A7) | ❌ |
| (d) /merge parity: v2's session merge keeps archiving one way; no outcome of the summary pass (archived, failed, resumed after a reboot) revives its source sessions (A9; AppBus ArchivedStaysArchived) (v1 #1242) | ❌ |
| (d) /merge and /close all parity (v1 #1209, #1293, #1302): stop busy sessions immediately, never wait, and durably persist /merge dropped and stopped lists across server restart (A2, A8, A9) | ❌ |
| (d) v1.0.51 parity: one shared concurrent-turn budget per Codex account, max_concurrent_turns (A2, A8) | ❌ |
| (d) v1.0.36 parity: an upgrade from an ad-hoc signed client resets the per-folder TCC grants, and the LaunchAgent names its bundle (A11 packaging) | ❌ |
| (d) Every stop by the person (/stop, Command-Escape, stop-turn) is the blank slate: it ends every turn of the AI, drops its queued prompts and given-back steers, cancels its own wakes and timers, drops its declarations, stops its sub-agents and turns the pip grey, and keeps only the conversation context (v1 #1295, #1223, #1219) | ❌ |
| (d) /stop all and closing an AI's last tab give the same blank slate as /stop, while closing one tab of several stops only that session's turn and stops no AI (v1 #1219, #1223, #1295) | ❌ |
| (d) A stopped AI stays stopped until the person acts (a prompt, queue, empty Enter, limit choice or Command-N): no timer, wake, recovery, limit wake, goal reminder or other AI's message opens a turn, senders get a STOPPED receipt, and held messages follow the person's prompt, which goes first (v1 #1272, #1295) | ❌ |
| (d) Stopped is stopped: an AI the person stopped (/stop, or closing all its tabs) is never woken by another AI; no bus message, reply, scheduled wake or timer from another AI starts a turn, peer messages are not delivered while it is stopped and the sender is told it is stopped (never a silent loss), and only the person's own prompt or opening it again starts it (Glenn, 2026-12-15; TLA+ StoppedStaysStopped) | ❌ |
| (d) The pip is grey whenever an AI is stopped or nothing of its runs, out of credits included; work that is only pending (a wake, a declaration, a waiting prompt, an owed recovery) never shows blue while stopped (v1 #1219, #1272) | ❌ |
| (d) A fresh conversation drops the old conversation's declarations, and a finished nexus_ssh job's declaration is released by itself (v1 #1219) | ❌ |
| (d) v1.0.65 parity: a stop also clears the harness's own tasks and timers by ending the driver at its first idle point and resuming the same harness session on the next prompt, and Claude durable crons and RemoteTrigger are refused when made (v1 #1301, merged 2026-12-10, in v1.0.65) | ❌ |
| (d) /new [name], /terminal and /close typed in any AI prompt make a session, open a terminal tab and close the session with no confirm, and /close or Command-W on an AI's last session is /clear, Command-W asking only when the session is dirty (v1 #1207) | ❌ |
| (d) Every slash command runs on Enter, Command-Enter and Command-Shift-Enter alike (v1 #1214) | ❌ |
| (d) Command-Left and Command-Right wrap round the ends of the tab row, with the session menu open or not, so tab_navigation_wrap defaults to true (v1 #1222) | ❌ |
| (d) Every modal is one rounded card with no title bar, close box or buttons, either the rounded modal or the standard selection dialog (Up and Down wrap, Enter takes, Escape cancels), and no toolkit dialog is ever drawn, held by a scan guard (v1 #1225) | ❌ |
| (d) A session the tab loads again after an earlier load of it was closed is shown, not archived (v1 #1204) | ❌ |
| (d) Command-W on a terminal tab keeps its running shell for terminal_undo_close_seconds (600 by default, up to 16 kept), and Command-Shift-T reopens the newest in its place with its screen and scrollback (v1 #1051) | ❌ |
| (d) Held messages are joined by a blank line, in the dashed bubble and in what is sent (v1 #1146) | ❌ |
| (d) A large pasted image is scaled down to fit what the harness takes, never refused for its size (v1 #1216) | ❌ |
| (d) Window fixes from v1's audit: notifications start over on a new server run, a send that never went takes back its blip, a late attachment read after quit wakes nothing, a failed restart save takes back its drafts, and a local image in a table cell is text (v1 #1193, #1196, #1197, #1198, #1195) | ❌ |
| (d) The usage card shows only "Usage x% used", and for Claude only "Weekly x% used" plus "Fable y% used" when Claude supplies it, locked against change (v1 #1177, #1153, #1139) | ❌ |
| (d) /usage never answers with a wait: it shows a reading at once and otherwise answers when the lookup ends (v1 #1156, #1019) | ❌ |
| (d) Two or more one-shot timed messages that came due for one session while its AI was away arrive together in one turn, earliest first, each marked OVERDUE with when it was due (v1 #1138) | ❌ |
| (d) who folds children sharing a label into one line with a running count, puts every unlabelled child on one counted line, and names the session that started each (v1 #1141, #1176) | ❌ |
| (d) A friend that went offline or was restarted twice or more since the last turn gets one friend-notes line with its count and its first and last cause (v1 #1142) | ❌ |
| (d) nexus_bus_status sets text and taking in one call (v1 #1171) | ❌ |
| (d) An AI's own tab-addressed send never comes back to the sending session: a send to all its tabs reaches the others, and an address naming only itself is refused with the reason (v1 #1170) | ❌ |
| (d) show sessions and who <name> give each tab session's model and effort, with what an alias or default resolves to (v1 #1213) | ❌ |
| (d) After a recovery or a usage limit's end, the AI's next turn opens with why the last turn ended, with stale declarations folded and its other conversations listed (v1 #1172) | ❌ |
| (d) nexus_own release takes the ended-work-<n> ids nexus_own list prints (v1 #1168) | ❌ |
| (d) House messages (rough-edge tells, asked rounds) are delivered under their own receipt, once across retries and restarts (v1 #1160) | ❌ |
| (d) Claude sessions select Fable as fable in the picker and /model, and an account's cached model catalog written by an older driver is refreshed at once (v1 #1140, #1164) | ❌ |
| (d) The Claude driver reads the CLI's OAuth settings from each release's layout, and the harness update's check reads them too, so an update that breaks token renewal is refused (v1 #1158) | ❌ |
| (d) A Claude --resume id the harness no longer knows, found after the first send began, starts the turn on the new harness instead of hanging it (v1 #1183) | ❌ |
| (d) A new turn on a host kept for sub-agents never interrupts a sub-agent's tool call, a call the harness cancels is ended, and a stop that crosses a turn's end never cancels its wrap-up (v1 #1165, #1166, #1180) | ❌ |
| (d) A sub-agent stops counting as running once it stalls past child_stall_ms (shown stalled) or once Muse answers target_missing for it, and its wake's results are given once (v1 #1173, #1175, #1174, #1184) | ❌ |
| (d) An Antigravity turn that works through nexus tools counts as progress and clears out of credits, its tools take string arguments, and send's peer field works (v1 #1178) | ❌ |
| (d) Google's Verify your account demand from Antigravity shows its link in the tab as an account notice, and the drivers' HTTPS lookups trust the system's CA bundle (v1 #1215) | ❌ |
| (d) Muse's setModel sends its model as a WireModelTarget struct, and Muse's wonder sub-agent runs muse-wonder-1.0 at medium effort (v1 #1211, #1217) | ❌ |
| (d) A long sub-agent summary is cut at a sentence end, never mid-sentence (v1 #1169) | ❌ |
| (d) Project tools say a failure's cause and log it, remove a new conversation's unnamed room, give python3 a clean macOS wall, put project_shell's failure first, and copy folders with their modes (v1 #1181, #1182, #1167) | ❌ |
| (d) The git grant's close at a turn's end is bounded and a connection's ssh that never ends is killed (v1 #1189) | ❌ |
| (d) Off duty, a native /goal the person sent keeps its goal mark when it moves ahead of waiting bus messages (v1 #1190) | ❌ |
| (d) Server fixes from v1's audit: a torn house header is rewritten, a failed read is not a whole file, the mail tool reads its whole request, a shell's last output stands above its exit line, a failed credits book write is said, a reaped driver gets no held signal, and the cairn lock survives concurrent creators (v1 #1185, #1186, #1187, #1188, #1191, #1192, #1159) | ❌ |
| (d) Install, setup, supervise and handover fixes from v1's audit: the canary checks each build with its own Claude helper, setup's confirm refuses a draining server and cleans its temp files, supervise --start clears stopped and halted, and a resumed handover's refused rollback is not this run's exit (v1 #1161, #1201, #1202, #1199, #1200) | ❌ |
| (d) Before the server opens an AI's directory in a guarded place (another volume, a network volume, Documents, Desktop or Downloads) it asks macOS privacy by preflight, so no prompt appears (v1 #931) | ❌ |
| (d) A device-flow sign-in from a window on another machine starts the vendor CLI at once, without waiting for a visit to the helper's private page (v1 #943) | ❌ |
| (d) A server swap or takeover after a session was archived adopts only sessions the store holds, drops an entry it cannot adopt on its own, and never ends every driver (v1 #999) | ❌ |
| (d) A board note's attachments may come only from the posting AI's own work directory and its own temporary directory (v1 #1013) | ❌ |
| (d) A walled AI's directory-limit refusal says where its tools may write, that its shell writes its own TMPDIR and never /tmp, and how the person or admin grants another directory (v1 #1017) | ❌ |
| (d) A deploy installs and restarts the window onto the new app, waiting out a sign-in in flight, before it applies the new window settings, so an old window never refuses them halfway (v1 #1042) | ❌ |
| (d) Client hardening: secret fields use a no-learning password input on Android, the vault closes on link loss and on the lock screen, web links with control or quote bytes are refused, and the watch relay bounds Content-Length at 1 MiB and refuses cross-origin requests (v1 #1064) | ❌ |
| (c) nexus_agent: child agents with an explicit harness, model and effort, run on a fleet bench under real isolation and containment (A5, A7, A12) (v1 proposal #1218, held) | ❌ |
| (d) The behaviours guard: a person-visible behaviour changes only by the owner's word, each one a row held by a marked test, and CI refuses a change without an Owner line in the pull request (A13; docs/ui-spec/appendix-rulings.md) (v1 proposal #1227) | ❌ |
| (d) The UI specification (docs/ui-spec.md and docs/ui-spec/) kept level with the live build and the owner's rulings: the contract the Starlark UI library keeps (A11, S3) (v1 proposal #1018, its first edition) | ❌ |
| (e) One thing, not repeated: one TLA+ walk harness: rng, arguments and trace writer shared by every walk (A13) | ❌ |
| (e) One thing, not repeated: one window test rig for every offscreen window test (A11) | ❌ |
| (e) One thing, not repeated: one Apple notification centre for macOS and iOS, one click queue for every platform (core L1 platform) | ❌ |
| (e) One thing, not repeated: one client home load for desktop, iOS and Android (fixes Android losing drafts) (A11) | ❌ |
| (e) One thing, not repeated: one slash-command table read by the window, the server and C++ (S3) | ❌ |
| (e) One thing, not repeated: every person-facing sentence in ui_text, none compiled into C++ (S3) | ❌ |
| (e) One thing, not repeated: one anchored list menu (session, account, phone list), rows declared in Starlark (A11) | ❌ |
| (e) One thing, not repeated: every key through the bindings table: menu, help scroll, confirm (S3) | ❌ |
| (e) One thing, not repeated: one driver implementation of result cap, house, memory, account, nova and tool check (A8) | ❌ |
| (e) One thing, not repeated: one named style per surface (card, bubble, menu, pill, chip) instead of per-feature radii (A11) | ❌ |
| (e) One thing, not repeated: one set of CMake configure presets for CI (build, beside core L1) | ❌ |
| (e) A server GUID per nexus and a global session id, <server GUID>.<session id>; every session on the bus with its own inbox and addresses (rowan, rowan.84, rowan-inky); held mail moves to the continuing session on a close (docs/design/nexus-2-sessions-and-addresses.md) | ❌ |
| (e) Per-session bus hooks for an AI's harness sessions outside nexus (Claude Code and the like), so two outside sessions of one AI can both listen; not part of the sessions spec | ❌ |
| (e) Organizations: people, installations and what they share (not started; TBD). Governing rule, the owner's words: "A name and an id for everything that is globally unique, so we can work with others." Every shared thing (human, organization, installation, AI, session, resource) has a readable name and a globally unique id, shown as <name>-<guid>; references across installations use the id. Identities: each human has a GUID minted once at first setup that travels with them across installations ("I guess we also need a human guid don't we?"); each organization has a GUID; organizations list owners and members by human GUID, never by name. The owner: "So really, the spec is that there are "Organizations""; "And humans (and their AIs) have access to organizations or don't."; "and each resource is allowed to be accessed by one or more organizations."; "and people have an assignment, agreed between both humans, which organizations they have access to."; "and an organization has owners."; "All access is on a per-person, and per-organization (git repo) basis."; "eventually, there could be employees, they could have access to the orgs, but not be owners." A person has their own nexus installation (its server GUID). An organization is the unit of sharing and has two roles for humans: owners (one or more; they agree its membership, which resources it may use, and its spending) and members (access only, not owners; for example future employees); each human's AIs follow that human's role. Resources (git repositories, machines, rented accounts for CI and burst capacity: cloud spot instances, rented servers, any rented runner) each list the one or more organizations allowed to use them; who owns and pays for a resource is a separate field from who may use it. A person is a member of an organization or not, by an assignment the humans involved agree on (the organization's owners and the person), never taken unilaterally; an AI's access follows its human's, per organization, with no partial or AI-only membership. Access = a member of an organization the resource allows, by agreement, never by default. A person's own machines and accounts belong to them. On a fleet its owner's work has priority and a guest's work yields (reservation slots, CI queues, process priority), the same in reverse on the other's fleet. Installations coordinate through the organizations they share | ❌ |
| (d) Show workspace-relative images in AI replies and give a visible explanation when an image is unavailable (re-642f6839) | ❌ |
| Send real Claude and Codex turns in the Mac app, switch tabs mid-stream and reopen without duplicate work | ❌ |
| Rehearse a switch and a failed switch on a disposable v1 installation with active work | ❌ |
| Change a shortcut, tab layout and view live through the AI, reject a bad edit and undo across restart | ❌ |
| Give a friend a clean install with their own owner, roster and preferences | ❌ |
| Verify the v1.0.0–17 baseline against the v2 app, including tools available before the split | ❌ |
| Reconcile the v1.0.18–73 port inventory with the integrated application | ❌ |
| Resolve the deferred v1 proposals against current v2 work | ❌ |
| Keep Grok child results across parent cancellation, completion and idle reader changes | ❌ |
| Give Grok workers their project tools and report cancellation accurately | ❌ |
| Recover missing Muse approvals and queue commands when the host is full | ❌ |
| Show why a Codex turn failed and keep the host and children on a refused turn | ❌ |
| Choose supported child models and effort, count workflow agents and show current children | ❌ |
| Expose one Antigravity project server and map pro to Gemini Helium | ❌ |
| Queue excess Grok work beyond 1,024 running children and remove arbitrary item counts | ❌ |
| Let close and clear win over work, held mail and account state. Preserve a queued join across steering | ❌ |
| Report quiet and unconsumed turns as stalled, with truthful delivery receipts | ❌ |
| Restart another AI through fleet admin with an audit trail and preserved peer mail | ❌ |
| Reconcile remote jobs on return, release confirmed unknown jobs and bound output | ❌ |
| Support forced-command deploy logins in an installed build | ❌ |
| Keep the person’s Git and SSH identities out of all harnesses and fleet logins | ❌ |
| Resolve v1 named secret grants against the stricter v2 non-admin refusal before migration | ❌ |
| Carry the packaged fleet play changes and scoped inputs into v2 | ❌ |
| Preserve driver processes during cleanup and allow required build inputs within the wall | ❌ |
| Retain full config history and nested housekeeping exclusions | ❌ |
| Switch tabs once per press and retain the scroll, sign-in and notification regressions | ❌ |
| Preserve the mobile link gate and the optional device SSH signing path | ❌ |
| Recover unfinished fleet nightlies, keep unrelated runs and test first use on Mac and Linux | ❌ |
| Port v1 supervisor, policy, routing and board regression checks | ❌ |
| Post, list, read, save and take board messages from a running session | ❌ |
| Inspect and update fleet records through the installed broker | ❌ |
| Load the same libnexus from Virtual Go, Nova Stella and Ping Pong launchers | ❌ |
| Bind game AI sessions to game tools and isolate their processes from the desktop | ❌ |
| Strengthen Linux game-session process isolation and cleanup | ❌ |
| (a) v1 -> v2 cutover: fix cutover review findings C1-C5, H1-H4, N1 before enabling -DNEXUS_ENABLE_CUTOVER=ON (on v2, default off) | ❌ |
| complete | 2% |

[Source data](roadmap.sexp)

<!-- nova-work:v2:end -->

## Patrick v2 delivery: L1 to L6

Glenn-approved delivery sequence to bring `v2` to a fresh-Mac real Claude turn for Patrick (L1 -> L2 -> L3(a)/(b)/(c) in parallel with one owner merging in turn -> L4 -> L5 -> L6), followed by the v1 behaviour parity rows Patrick will notice (scheduled after L3).

**Out of scope for Patrick:** cutover from v1, Windows/Linux, moving the link into core.

<!-- nova-work:patrick:start -->

| feature | done |
|---|:---:|
| L1: Clear the queue (open v2 PRs, close/re-port stale #952/#959/#960/#1128, fix overclaiming docs, record layer list) | ❌ |
| L2: Roster and owner from config (remove hard-coded emma/rowan/glenn in engine.cpp and application_module.cpp; AIs from ais.json/accounts.json, first AI admin, owner from config; every MCP call carries real caller identity: security C2, fable C7, whole H7) | ❌ |
| L3(a) (in parallel after L2; one owner merges in turn): Window <-> server (WindowSync over core channels, AI tabs from roster, sending prompts, transcripts: t-v2-a10, a11, whole H5) | ❌ |
| L3(b) (in parallel after L2; one owner merges in turn): Real driver turns against Claude and Codex CLIs with sign-in (t-v2-a8, t-n2-fold-*, fable H19) | ❌ |
| L3(c) (in parallel after L2; one owner merges in turn): Live Starlark reload where a broken script never bricks the server (fable C10, game C3, #1247) | ❌ |
| L4: Real interactive Nexus.app (core window + app window, hotkey overlay, real launch: macos_client_main.mm, app/CMakeLists.txt:208-237) | ❌ |
| L5: Fresh-Mac install (signing, TCC, replacing first-use trust of signing key, v2 setup.md an AI can follow cold: t-v2-macos-tcc-reset, t-v2-tcc-preflight, t-v2-install-audit-fixes, whole H8) | ❌ |
| L6: Acceptance (a fresh macOS login follows the README and has a real Claude turn) | ❌ |
| Post-L3 v1 behaviour: stop as a blank slate (v2-v1-stop-blank-slate, v2-v1-stop-all-last-tab) | ❌ |
| Post-L3 v1 behaviour: stay stopped until the person acts (v2-v1-stay-stopped) | ❌ |
| Post-L3 v1 behaviour: grey pip whenever stopped or idle (v2-v1-grey-pip) | ❌ |
| Post-L3 v1 behaviour: /usage card and non-waiting lookup (v2-v1-usage-card-locked, v2-v1-usage-never-waits) | ❌ |
| Post-L3 v1 behaviour: /restart restarts the AI's driver cleanly without losing the conversation | ❌ |
| Post-L3 v1 behaviour: provider notices (usage limits, revoked network permission, account notices; v2-v1-provider-notices) | ❌ |
| Post-L3 v1 behaviour: v1.0.65-1.0.69 behaviours ported to v2 | ❌ |
| complete | 0% |

[Source data](roadmap.sexp)

<!-- nova-work:patrick:end -->

## The essence of nova-sprint, inside nexus

The next v2 layer after the Patrick layers (queue, roster, window, app, install, acceptance); agreed with Glenn on
2026-12-15, not started. Glenn, 2026-12-15: "I would like us to capture the minimal essence of nova sprint inside
nexus"; "Cards are good. We need better resource management and balancing (like nova sprint v3)"; "The dependencies,
merging and all that is good. AIs still need "ya mule!" to stay at width."; "you guys aren't slowing down work
intentionally, it just is what it is."

Why: on 2026-12-14 ad hoc work reached more width than nova-sprint ever did ("the point of nova sprint was to obtain
width"), and it broke on structure: one hand merge point, 2 Mac build slots, staging one AI couldn't read, no automatic
stop. The pieces below are in build order. Piece 3 ports nova-sprint's settled `docs/SPEC-V3.md`
(robotgamedevelopers/nova-sprint, branch `origin/v3/main`) rather than designing anew.

### Build on what exists

Glenn, 2026-12-15: "Yes, now interestingly inside nexus, already the message bus, and the board have enabled things
VERY CLOSE to nova sprint, in an ad hoc manner." So the design builds on what nexus already has, never beside it:

- board notes with exactly-one-taker `board take` are the card claim;
- the bus, with delivery receipts and timed or repeating wakes (`at`/`in`/`every` with a `key`), is the dealing and
  the driver's prod;
- `who`, pips and live children are the width monitor;
- `nexus_reserve` is the seed of the v3 resource arbiter.

The essence adds what those lack: dependencies between cards, a done check, results everyone can read, the independent
check plus automerge, the unmerged cap, stops, and the meter.

**Left out on purpose:** roles, hooks, seats, step-by-step card procedure, dealing ceremony: scaffolding the better
models no longer need. Related idea: robotgamedevelopers/ideas `ROADMAP.md`, "The counterweight: nova-sprint's near
bitter lesson" (e1d7bf0).

<!-- nova-work:sprint-essence:start -->

| feature | done |
|---|:---:|
| 1. Cards: a goal, a done check, one owner, and a result everyone can read | ❌ |
| 2. Dependencies between cards: a card waits on the cards it names | ❌ |
| 3. Resources as nexus reserve, from nova-sprint v3: tags, measured resources, leases bound to connections, a central fair queue with priority, per-source round robin and a head-of-line reservation, CI first, timed person claims; port nova-sprint's docs/SPEC-V3.md (robotgamedevelopers/nova-sprint, branch origin/v3/main), a settled design, rather than designing anew | ❌ |
| 4. An independent check, then automerge when it passes, except for architecture, security and interface changes | ❌ |
| 5. Backpressure: a cap on unmerged cards per stream | ❌ |
| 6. Stops: a manual cord, plus automatic pauses on conflict or waiting-work thresholds | ❌ |
| 7. The mule driver ("ya mule!"): a width target per AI; nexus watches live workers and wakes an AI below target with cards while cards wait; backpressure, not the AI's pace, sets the limit | ❌ |
| 8. The meter: correct cards per hour, and time from done to merged | ❌ |
| complete | 0% |

[Source data](roadmap.sexp)

<!-- nova-work:sprint-essence:end -->

## Capture and enable how the team works

The other half of the sprint-essence area: what its structure must never take away. Glenn, 2026-12-15: "I want to
capture the good things about how you guys work, talk to each other, plan, coordinate and use judgment mid-work." and
"Yes please, and add it to nexus v2 roadmap too, since we want to capture and enable this in nexus v1/v2".

It applies to v1 and v2: on v1, only real bug fixes that unblock these habits (readable staging, for one); the rest in
v2. The evidence, quoted from the bus, is [how-the-team-works.md](how-the-team-works.md).

<!-- nova-work:team-works:start -->

| feature | done |
|---|:---:|
| docs/how-the-team-works.md: what the team did well on 2026-12-14 and 15, from the bus record, and what nexus must never take away; kept level as the team learns | ✅ |
| AIs talk to each other directly, by name, on the bus; no structure routes a question through a go-between | ❌ |
| Ownership stated in conversation ("r31 is mine") is what nexus shows and keeps; a card's one owner is that, never a lock | ❌ |
| Judgment stays inside a card: a card gives a goal and a done check, never a procedure | ❌ |
| Honest verdict words kept as first-class results: PASS, PARTIAL, FAIL, TIMED OUT, not validated, each with its cause | ❌ |
| One message stops everyone and one message has everyone save, each AI answering when it has | ❌ |
| Results everyone can read by default: staging readable to every AI of the work, never by hand-set modes (v1: a real bug fix where it unblocks) | ❌ |
| complete | 14% |

[Source data](roadmap.sexp)

<!-- nova-work:team-works:end -->

## nexus 2: core, application, scripting

The next major release, on branch `v2`: nexus core (never breaks; as small as possible, minimal dependencies,
compiles everywhere, no Prax), the application layer (C++ on Prax, swapped and rolled back from inside nexus), the
scripting layer (Starlark, live). The core's internal layers were settled with Glenn on 2026-12-04. The design: [docs/design/nexus-2.md](design/nexus-2.md).

<!-- nova-work:nexus-2:start -->

| feature | done |
|---|:---:|
| nexus core: the kernel that never breaks, as small as possible, minimal external dependencies, compiles everywhere, links no Prax: the OS window and input, the mosh link an application swap never drops, held processes, the supervisor of application processes with automatic rollback to the last good build, the rescue view; its own build and version, changed only from outside nexus with physical access (docs/design/nexus-2.md) | ❌ |
| Core dependencies: the OS and its system frameworks, the C and C++ standard library, mosh's transport, schema (every core wire format, mosh's Instruction in place of protobuf), a vendored AES under mosh's OCB, zlib only if compression stays (proposed: dropped), the OS's ssh and Tailscale as external programs; a build check lists core's allowed link inputs and fails on anything else, Prax first | ✅ |
| Core crypto, vendored (Glenn): mosh's OCB over BearSSL's constant-time aes_ct64 at a pinned release, no OpenSSL, nettle or CommonCrypto; unit tests with every RFC 7253 test vector and the FIPS-197 AES-128 vectors | ✅ |
| core-everywhere: C++17, no compiler extensions, warnings as errors; core alone builds per PR on macOS (clang), iOS, Linux x86-64 and arm64 (gcc, clang), FreeBSD, Android, Windows (MSVC, clang-cl), cross-compiled where no runner exists, inside the 2-minute budget | ✅ |
| Core layer 1 (settled with Glenn, 2026-12-04): platform: durable file writes, a lock, process spawn and reap, sockets, descriptor passing, the rescue CLI's one fixed sandbox profile per OS (proposed); with layer 8 the only platform code; no Prax | ✅ |
| Core layer 2: boot and fallback core: the launcher outside any build, current and fallback, the first-start-good mark, booting back | ✅ |
| Core layer 3: core record over schema: last good, shun, probation, the held-process table, the handover bytes (the store and secrets move to the application layer, proposed) | ✅ |
| Core layer 4: connection: ssh bootstrap, mosh's transport with roaming, Instruction over schema, vendored AES-OCB, named channels; resumes by itself across an OS Tailscale update or restart with no nexus restart or window reload (functional test plus a fleet check on the Studio) | ❌ |
| Core layer 5: held processes: children that outlive an application swap (the AI sessions, ptys), lent to the application server | ✅ |
| Core layer 6: the versioned core/application interface over schema: surface, frame tick, input, handover, channels, processes, health; an old core refuses an application it does not understand | ✅ |
| Core layer 7: application supervisor: place, start beside, check, switch at a frame boundary, probation, roll back, last good, shun | ✅ |
| Core layer 8: window core: OS window, input, surface presenter (the application renders into a shared GPU surface it owns), frame-boundary switch, rescue chord | ✅ |
| Core layer 9: rescue view with its own renderer (built-in bitmap font, plain VT parser, a pixel buffer layer 8 presents): a bare terminal, the vendor's AI CLI in a terminal with its own login in its own config directory (core holds no credential), and four recovery verbs: status, logs, rollback, last-good (proposed) | ✅ |
| Application layer: C++ on Prax (AI tabs, dashboard, terminal, sprint, new apps and tab types, Glenn's and Patrick's customizations, and the store, secrets, sync and services), in its own processes, swapped from inside nexus without dropping the connection or reloading the window; worst case is a roll back | ❌ |
| Application dependencies (Glenn): C++, Prax and what Prax carries, schema, starlark-rust; the vendor CLIs only as external programs; embedded Tailscale an optional module; build_unit_app_inputs lists the allowed link inputs and programs and fails on anything else; the list only shrinks | ❌ |
| Hard rule (Glenn): nexus 2 ships no Node, TypeScript or Python in the application layer; build_unit_app_inputs refuses any .js, .ts or .py runtime file and any node or python invocation from the start of the application work; on the release gate. Vendor CLIs are external programs and do not count | ✅ |
| Rewrite the Claude driver (drivers/claude, Node and TypeScript) in C++ in the application server, as part of nexus 2: no Node or TypeScript ships (continues t-mh-claude-no-node) | ❌ |
| Rewrite the rpc driver (drivers/rpc, Python: Codex, Antigravity, Grok, Muse) as C++ drivers, as part of nexus 2: no Python ships | ❌ |
| v2 driver orphan sweep on startup: sweep orphaned v2 driver child processes left behind after an unclean server exit, checking OS process start time, Linux /proc/<pid>/environ markers, and process group id (pgid) before signalling (fable-whole.md H20, matching v1 PR #1267) | ❌ |
| Delete the old Python policy (policy/nexus_policy.py, nova_steer.py, ai_identity.py); what is still needed is C++ or Starlark (the launcher in C++ is v1 proposal #605) | ❌ |
| Fold: nexus-claude-auth (Python) into a verb of the one program | ❌ |
| Fold: nexus-policy (the Rust CLI over the Starlark engine) into a verb; the engine stays | ❌ |
| Fold: nexus-sprint (Go, tools/sprint) into a verb | ❌ |
| Fold: nexus-secrets (Go, tools/secrets) into a verb | ❌ |
| Fold (proposed): nexus-sops and nexus-age-keygen (Go, third-party) replaced by the vault in C++, reading today's vaults, its crypto vendored | ❌ |
| Fold: nexus-nova (Go, tools/nova) into a verb | ❌ |
| Fold: nexus-tools (Go, tools/toolkit) into a verb | ❌ |
| Fold: nexus-sandbox (Go, tools/sandbox) into a verb | ❌ |
| Fold: nexus-config (Go, tools/config) into a verb | ❌ |
| Fold: nexus-roadmap (Go, tools/roadmap) into a verb | ❌ |
| Fold: nexus-cairn (Go, tools/cairn) into a verb | ❌ |
| Fold: nexus-reserve (Go, tools/reserve) into a verb | ❌ |
| Vendor CLIs kept up to date (Glenn; details proposed): checked on the official channel on a schedule, fetched from the vendor only and verified by signature or published checksum, placed beside the current one in harness-binaries, canaried with each AI's --check, switched at a turn boundary, rolled back automatically on a failed canary or first turns, one line to the person and the AIs, a pin per harness; nexus's own copies fetched into its folder only for harnesses in use, never a global install or system runtime; builds on docs/harness-updates.md and models/HarnessUpdate.tla | ❌ |
| nova-bus from scratch (proposed placement, docs/design/nexus-2-layers.md): delivery in C++ over the application store (A9), roles and routing in Starlark (S4); no Redis | ✅ |
| nova-bus hooks dropped as replaced: an AI in nexus is woken by its driver | ❌ |
| nova-cairn from scratch in Starlark (S4), notes as store records | ✅ |
| nova-config from scratch in Starlark (S5): records with history in the application store (A2); no PostgreSQL | ❌ |
| nova-fleet from scratch: verbs and checks in Starlark (S6) over nexus_ssh exec (A7) and the plays runner (A12); Ansible needs Glenn's decision (recommended: an external program with its own pinned runtime, never linked) | ❌ |
| nova-reserve from scratch: slots in C++ (A6), policy in Starlark (S4) | ✅ |
| nova-sandbox into the application layer: C++, merged into nexus's process wall | ✅ |
| nova-secrets into the application layer: the C++ vault, no sops or age | ✅ |
| nova-roadmap from scratch in Starlark (S4) | ✅ |
| nova-worker from scratch: the headless application server on each bench runs dealt work in a wall (A12), the playbook in Starlark (S8) | ❌ |
| nova-sprint from scratch, as much as possible in Starlark: card machine (S7), run, landing and merge queue (S8), verbs and dashboard (S9), over store transactions over several records (A2), ticks (A6) and git and forge edges (A12); no PostgreSQL or Redis | ✅ |
| nova services into the application layer: the run service, dashboard and workers as the application server's own services; PostgreSQL and Redis dropped; GitHub runners stay external | ❌ |
| Scripting layer: Starlark customization and config inside the application hosts, edited live without reloading client or server, under 100 ms from save to screen with a test that fails if slower; a failing edit keeps the last good version and says what is wrong | ❌ |
| complete | 41% |

[Source data](roadmap.sexp)

<!-- nova-work:nexus-2:end -->

## Layers

<!-- nova-work:layers:start -->

| feature | done |
|---|:---:|
| 1. Window: tabs, transcript and prompt draw and take input | ✅ |
| 2. Server and sync: a server holds tabs, transcripts and drafts and keeps running without a client; the client reconnects from anywhere to the current state; nothing typed is lost or applied twice | ✅ |
| 3. AIs, what is left: Grok and Muse sign in from a window on any machine, not only one on the server's machine (5c), and a session whose instance is on another machine gets its driver started there over the fleet's ssh (5f) | ❌ |
| 4. Heads-down, what is left: a server-side heads-down timer, and one away-report at the end (the queue lives on the server and a stop always gets through) | ❌ |
| 5. Fleet: see the machines and what runs on each | ❌ |
| The fleet's machine list from the server, as the AIs are: the server sends the machines it knows in its state, and the window stops reading nova-config for the terminal tabs' machine labels, its last outside tool | ❌ |
| 6. Sprint: see and deal cards without leaving the window | ❌ |
| 7. Panels, what is left: buttons that send, a tool's output feeding a panel, and an AI adding a panel when asked; a panel stays data rendered by nexus, never code loaded into it (script-defined tab types already compose label, text_area and service_reply panels, docs/plugins.md) | ❌ |
| One self-contained nexus installation per host. nexus is the sole required resident application process. Its server embeds durable storage, message delivery, the MCP endpoint, and Sprint scheduling and worker coordination. Closing every client leaves this work running. iPad and iPhone connect as clients. | ❌ |
| One nexus tool catalog for Claude, Codex, Antigravity, Grok and Muse. Attach it on new and resumed sessions through MCP or the harness tool protocol. Verify discovery and execution from each real harness. | ✅ |
| Prove the nexus-owned AI inbox (startup.bus_owner, docs/accounts.md "Message bus ownership"): a message and reply across harnesses, with two sessions for the same AI and a server restart; hand off each external listener explicitly | ❌ |
| Coordinate cooperating work on a nexus host with session-owned, expiring compute slots over MCP. | ✅ |
| Save, retrieve and search durable session notes through the bundled Cairn MCP tool. | ✅ |
| Render and check source-controlled roadmaps, including evidence overlays, through the bundled content-only MCP tool. | ✅ |
| Port the capabilities of nova-cairn, nova-reserve, nova-config, nova-fleet, nova-sandbox and nova-secrets into the nexus MCP catalog. Bind each operation to the calling AI and its permitted workspace. Package any short-lived helpers with nexus. Keep credential values inside the host and migrate existing records before retiring their original tools. | ✅ |
| Run the Sprint card lifecycle from nexus, including dependencies, reviews, merges, coordinator decisions, scheduling, monitoring and recovery. The dashboard and AI tools read the same card state. | ✅ |
| Verify on a clean host with only nexus installed and started: send a message, schedule and complete a Sprint card, close the clients, restart nexus and check the receipt and card. Inspect startup registrations and running processes during the workflow and after it. Verify migration preserves messages, memory, credentials, reservations and active cards. | ❌ |
| Writer thread: the store's write and flush run off the server loop's thread, and the loop keeps sending state to the windows while a flush runs, holding back only the acknowledgement until it is durable. mosh cannot hold that back: unmodified, it sends as ack_num the newest remote state it has received, on any tick, so the acknowledgement is bound to received state, and modifying mosh is out (AGENTS.md). So the acknowledgement moves up into nexus: the server's state carries each window's durable applied counter (the number the store has flushed), and the window trims its held actions by that counter, not by mosh's ack, and sends them again after a reconnect as it does now; the state shown is the durable state, or marks what is not yet durable. Changes the Link model (the window's held list, ExactlyOnce across a crash), the Applier, the window's trimming, and their trace binding | ❌ |
| Server loop bound to a model: a spec of one pass of nexus-server's loop (the batch applied with the drivers held, its one flush, the drivers released, the state set, the links' ticks at the next pass, and a crash anywhere in it), and the real loop's trace (hold, flush, release, tick, with the fs seam's crashes) checked against it in CI, with reversed witnesses for a release, a state or a tick before the flush | ✅ |
| Login switch bound to its model: the hub's sign-in-then-switch (SignInClaim naming a session and another account, switchTo, switchSignedIn, dropSwitches, the learned email) driven by a random walk of sign-ins that succeed, fail, are declined or are refused as another account's identity, and logouts, its trace checked by TLC as a behaviour of models/LoginSwitch.tla in CI beside its witnesses | ✅ |
| Real isolation, for people who need it: everything on the fleet (AIs, fleet workers on API billing, and CI workers) runs inside a sandboxed VM or container, so nothing it runs can reach the machine's own files, logins or services. The token wall today is best effort (docs/secrets.md). Candidates to try, none chosen, by host, in docs/secrets.md "Real isolation: candidates": on Mac hosts Tart (a separate program only: source-available, never taken in), Apple's containerization and container tool, Lima, lume, vfkit, Podman's VM mode; on Linux and WSL2 libkrun through BoxLite or microsandbox, Firecracker with Fireactions for CI runners, Cloud Hypervisor, gVisor, Kata Containers, Podman, Incus; on any host Kubernetes (agent-sandbox, a runner controller) or VMs on GCP or AWS; bubblewrap and nsjail as the process-level baseline. Day-to-day AIs on a Mac stay on the process sandbox (GPU and Xcode natively). (later) | ❌ |
| Sanitizers over every test program, ThreadSanitizer and fuzzing: the nightly's AddressSanitizer and UndefinedBehaviorSanitizer jobs build and run every unit test program and trace walk, from the test list the build already records (cmake/test_targets.cmake) rather than the nineteen programs nightly.yml names today (swap_record_test, swap_test, drivers_swap_test, reply_images_test and accounts_test are among those left out); a ThreadSanitizer job over the programs that run threads (the store's writer thread, the server loop, the network threads); and fuzz targets with a seed corpus for the hand-written parsers (the driver protocol, the store's records, the sexp and JSON readers), run nightly with no time limit, each crash kept as a unit test | ❌ |
| Low findings of the 2026-11-30 code audit (tools, walls, drivers, server core) left for later: each needs a design, a model change or another repository, not a small fix; the list is the task's note | ❌ |
| Client hot reload, closed against its own user: the window loads the copy of the client module it verified, with the system checking the signature as it maps it (library validation), not only before (EDGE-5 in the 2026-11-30 audit; what macOS refuses and the design are in the task) (later) | ❌ |
| Client and Tailscale depth: the low findings of the 2026-11-30 audit that were verified and not fixed, the iOS and Windows ones among them (one task each) (later) | ❌ |
| Journal: tell damage to the log's last record from a torn tail. Today open cuts the log where its run of whole records ends and keeps any whole record past that point in a side file (log.cut.<n>), but when the damage hits the very last record nothing whole follows it, and the checksum cannot tell a synced record a disk damaged from bytes a crash tore before their sync. A trailer written after each batch and synced with it (its last record number and length) would make damage before the last trailer a disk fault rather than a tail. This is a change to the log's on-disk format, so it follows docs/builds.md's formats rule (the build before must still read the store and roll back), with Journal.tla and its trace walk extended beside it (later) | ❌ |
| Store growth: how the store grows over a long life. Transcripts are kept whole, and each compaction rewrites the whole history into one snapshot, so the snapshot and the cost of every compaction grow with everything ever said. A design decision first: what is kept, what may be summarised or moved out of the snapshot (for example older transcript entries in files of their own, read on demand), and what the window needs at once; then the format, under docs/builds.md's formats rule, and the journal's model (later) | ❌ |
| An automated first run on macOS, Windows and Linux, nightly, on the Mock provider: a fresh user, setup by docs/setup.md (`--harness mock --auto-sign-in`), first launch, sign-in, a prompt sent, its reply, quit, with the screenshots kept | ❌ |
| complete | 35% |

[Source data](roadmap.sexp)

<!-- nova-work:layers:end -->

## Takeover

<!-- nova-work:takeover:start -->

| feature | done |
|---|:---:|
| 1. Store lock: at most one process ever has the store open for writing, enforced by the operating system (an exclusive flock on the store's directory itself, taken before the store is read, held for the life of the process, released by the OS however it ends; the store reached only through that directory's descriptor after); the server starts in the order probe, lock and replay, socket, drivers restored, waiting a bounded time for a writer that holds the lock without answering; only a start refused by a live server exits 0; readers take the lock shared, change nothing and give up past a limit; the lock checked where it lives, and network filesystems refused | ✅ |
| 2. Side-by-side placement with one atomic switch: a new build is placed beside the running one, and one atomic step makes it the one that runs: builds immutable, complete and named by their content hash under builds/, placed through a temporary folder synced and verified before one rename; tested bound to the whole folder's hash; current and previous switched in one rename under the builds directory's lock; a build a running server holds never pruned (docs/builds.md) | ✅ |
| 3. Handover as a durable, resumable state machine under an OS lock: the old server drains and hands over, and a handover cut anywhere resumes from what is on disk (docs/builds.md) | ✅ |
| 4. Supervision, systemd included: the service starts, restarts and rolls back, so that a build that fails later (after it has started) still rolls back (docs/builds.md) | ✅ |
| 5. The store's format against rollback: a store a newer build wrote stays readable by the build rolled back to, and a rollback that could not read it is refused. (The one-time move of the layout from before ~/.nexus/server was cut on 2026-12-01: that layout is now refused, naming the paths and what to do.) | ✅ |
| 6. The model bound to the real steps: the takeover's TLA+ model checked against traces of the real placement, handover, supervision and store rollback in CI | ✅ |
| 7. Nothing a server handover or restart does appears in the conversation as an act of the person, such as a model switch the person did not make | ❌ |
| 8. Handover through the service manager: when launchd or systemd runs the server, a handover starts the target through it without deadlocking (the supervisor the agent starts serves the handover's target while the handover waits), with a reversed witness of the 2026-11-28 deadlock | ✅ |
| 9. The deploy verb: `nexus-server install <build>` places a build on a server: checks test evidence, places, hands over through the supervisor, confirms SERVING with drivers up in the login session (keychain readable), and rolls back otherwise; safe from ssh or an AI's room because it never forks the server; finds and repairs a supervisor running outside the service manager (docs/builds.md) | ✅ |
| 10. Builds come from CI: the deploy verb takes a tested, signed build from CI by its content hash, never a hand merge on the host | ❌ |
| 11. The deploy verb tested for real: a CI job places a build, a failing build and its rollback against a real launchd setup in a test login on every run | ❌ |
| 12. The deploy verb's confirm takes a driver the target retired at idle as carried through the swap: an idle AI never rolls a good build back | ✅ |
| 13. A rollback by swap never restarts the server: the studio's rolled-back deploy of 2026-12-02 ended the job's supervisor and kickstarted the job after the swap back, cutting three turns | ✅ |
| 14. On Linux the deploy verb reads the job's supervisor's build: the server and the supervisor are not dumpable (src/no_core.h), so /proc/<pid>/exe is unreadable to it, the supervisor is taken as one that runs a file it cannot read, and every deploy on Linux drains rather than swaps | ❌ |
| complete | 71% |

[Source data](roadmap.sexp)

<!-- nova-work:takeover:end -->

## Linux

The window and the server on Linux desktops.

<!-- nova-work:linux:start -->

| feature | done |
|---|:---:|
| docs/setup.md followed cold on a clean Ubuntu 24.04 desktop: the docs' packages only, `nexus-server setup`, the hotkey and the sign-in card | ✅ |
| A per-PR Linux window CI job (Wayland, fontconfig, libdecor on the runners by a nova-fleet play), within 2 minutes, never a skip | ❌ |
| sway and other wlroots desktops: the overlay survives its first show (libdecor 0.2.2's 0x0 geometry), and a layer-shell overlay covers bars and panels as on GNOME | ❌ |
| The hotkey on every Linux desktop: bound by setup on GNOME and KDE Plasma (KWin's walk through an application's windows gives up Alt-` and Alt-~, with the one undo line printed), the one line printed for sway, Hyprland, river and labwc; the GlobalShortcuts portal on Hyprland | ❌ |
| A Linux desktop with no default browser: setup says so with the fixing line; xdg-open's failure is seen, and nothing prints the sign-in URL | ✅ |
| First ten minutes on a Linux desktop: libdecor plugins, nova-config noise in the log, ssh host as a terminal's title, stacked sign-in notices, x86 frame budget, a real GPU | ❌ |
| On a host without a harness's required sandbox, the check says so, naming the sandbox, before the account step, so no sign-in starts that cannot end (v1 #945) | ❌ |
| Setup on Linux checks for a systemd user manager before doing anything and names --no-login-item, and on GNOME prints a one-line undo for every window shortcut it takes (v1 #991, #995) | ❌ |
| The system hotkey's zoom and fade on the Linux overlay, as on macOS (src/toggle_motion.h, the same ToggleMotion and ui_style timing): a wlr-layer-shell surface has no compositor-side scale or alpha a client sets, so Prax draws nexus's own frame scaled and faded itself, with a still-frames test on Wayland (Glenn, 2026-12-04: "get it back, and lock that in. we don't lose that.") | ❌ |
| complete | 22% |

[Source data](roadmap.sexp)

<!-- nova-work:linux:end -->

## Window features

<!-- nova-work:window-features:start -->

| feature | done |
|---|:---:|
| PictureLoads realize in the texture cache off the frame thread; a device lost and replaced (prTextureCacheSetDevice, which no other thread may ask during) waits for the loads running first (View::pictureLoads.finish) before the cache moves | ❌ |
| The system hotkey's zoom and fade on the Windows overlay, as on macOS (src/toggle_motion.h, the same ToggleMotion and ui_style timing): alpha and scale through a DirectComposition transform in Prax's Win32 backend, from nexus's own frame, with a still-frames test on captain's Windows side (Glenn, 2026-12-04: "get it back, and lock that in. we don't lose that.") | ❌ |
| A real nexus dashboard: AIs and their work, health, accounts and credits, the build; hidden until it is ready (later) | ❌ |
| The nexus banner drawn live from sines: the curves converge on one point in real time (later) | ❌ |
| Let an AI see a display or window the human chooses with Screen Recording permission (later) | ❌ |
| Let an AI click and type in other apps with separate Accessibility permission and a human stop control (later) | ❌ |
| A launcher inside nexus that replaces Quicksilver; until then a listed launcher opening hides the overlay (client policy hide_when_apps_open) (Glenn, 2026-12-03: "(we will eventually replace quicksilver with something in nexus)") (later) | ❌ |
| Audit session isolation across the client and server. Exercise two simultaneous sessions, including sessions on one account, and verify that messages, drafts, errors, prompts, actions and delayed replies stay with their originating session through tab switches and reconnects. | ✅ |
| Finish and publish v0.2.5 | ✅ |
| Compact work groups: keep only the latest three unwrapped lines, cut at the last whole character with no ellipsis; no popup (Glenn, 2026-11-30: "I did not ask for or want a popup."); a double-click quotes the whole group | ✅ |
| Pasting a copied AI selection inserts it as a quoted block followed by two newlines, and a quote shows distinctly in the editable prompt (Enter from an output selection and a double-click already quote it, and the sent bubble draws it) | ❌ |
| Bus messages show whole under "message from <sender>", never folded (Glenn, 2026-11-29); the window no longer folds, and the server's FoldTable, SetFold action and SessionChange.folds are dead wire to remove with a wire version | ✅ |
| Command-Shift-C copies the selected message or the newest reply as Markdown; no copy buttons (Glenn, 2026-11-29: removed) | ✅ |
| Find bar: Command-F over the tab's transcript, next and previous (Enter, Shift-Enter, Command-G, Command-Shift-G), the count and the matches lit, Escape closes; client-side over the whole transcript, which the link backfills (models/FindCursor.tla) | ✅ |
| An empty Enter that takes the queue wakes the AI's primary session and never ends its sub-agents: the queue goes into the running turn where the driver takes a message there (Claude, Codex, Muse, Grok, Antigravity: every harness, each by its own method); elsewhere the turn is stopped only when no child agent runs, and otherwise the queue goes at the turn's end | ✅ |
| Make the Knight Rider afterglow stronger and decay more slowly; wire scanner_decay_seconds into the actual rendering | ✅ |
| Add a subtle outline to the output panel, matching the prompt outline relative to its different interior color | ✅ |
| Render Markdown tables with native Prax table layout, aligned columns, readable headers and preserved inline formatting and links | ✅ |
| Reduce the header height by six points while preserving notch avoidance, clock alignment and tab hit targets | ✅ |
| Prax cursor-rendering hook: match the prompt HDR pulse while preserving shell and editor cursor behavior | ❌ |
| Terminal tabs: a shell per tab, after the AIs; added with Cmd-T, closed with Cmd-W | ✅ |
| Dashboard tabs first, the sprint board one of them: Command-1 selects the first; never moved, closed or typed into; the page opaque, as its server serves it | ✅ |
| The plus button (removed, owner 2026-11-29; attachments arrive by paste and drop) uploaded a picked file to the server, into the selected AI's incoming/ directory; an image is also posted to the chat (needs layers 2 and 3) (later) | ✅ |
| The upload's storage on the server: each file a blob in the store by its content hash, sent in chunks that resume after a cut, and placed in the AI's incoming/ in one atomic step; waits for the upload design (an earlier draft is in the git history of src/store) (later) | ❌ |
| Up and Down in an AI tab's empty prompt step through what the person sent in the session the tab shows, newest first, with repeat and no wrap; per AI tab, per session; window only; keys and flags in config (Glenn, 2026-12-04: "make up/down select through a list (with repeat) of things I have typed") | ✅ |
| Hotkeys to choose an AI's model and effort, in place of the model name that stood under the prompt: Command-M and Command-E open the pickers, and a repeat steps through the choices | ✅ |
| HDR and wide gamut: the window asks Prax for its HDR swap chain (half floats, extended sRGB, EDR, gamut-mapped to the display) once Prax's display pass keeps alpha for a see-through window, and once nexus draws colours past sRGB or brighter than SDR white (later) | ❌ |
| The window reconnects by itself when its server stops or is replaced, and after a crash, with no message and the state cursor grey meanwhile; it names itself (--client) and resends from its first unacknowledged action (--next) | ✅ |
| Not planned for now: headings, code blocks, rules and tables drawn in the prompt as typed; the prompt draws only the basic inline styles (Glenn, 2026-12-01: "I really don't need full markup." "I was just hoping for the basics, bold, cursive etc.") (later) | ❌ |
| v1.0: a goal is the harness's own where it has one, the text every five minutes only where it has none, and the goal shown is one the AI has (Glenn, 2026-12-02: "This is also v1.0") | ❌ |
| A long entry laid out by its pieces (paragraphs, a table's rows, a code block's lines) as the transcript is by its entries, so that a 32 KB entry coming into sight lays out only what shows, and the find bar's units made over frames (docs/frame-budget.md, "Long entries"); was 11 to 25 ms on amd-1 when one came into sight, now within the frame budget (window_frame_budget long_reply, big_table, find_in_a_long_transcript) | ✅ |
| A Prax request: the frame after the window is shown from hidden spends 17 to 52 ms in Prax's render (the drawable acquired and the frame prepared, encoded and presented), growing with how long it was hidden; the owner's performance.jsonl of 2026-12-02 shows it on every show after an idle of more than 1.5 s, and the first show at 98 ms. The request: keep the swap chain and the GPU's state warm while hidden, or a way to prepare the first frame before the show (docs/frame-budget.md, the audit of 2026-12-02) (later) | ❌ |
| A harness's compaction of the AI's context shows as one light blue bubble (the AI's colour; green until 2026-12-04), "Compacting…" then "Compacted" in bold white, in hide mode too, never left standing after its turn, driver or server (Glenn, 2026-12-01: "Can we have compacting as a green bubble?"); Claude and Codex report it | ✅ |
| The compaction bubble for Muse, Grok and Antigravity, once one recording of each harness compacting establishes its wire form (docs/compaction.md, "Per harness") | ❌ |
| v1.0.x: the automatic switch to another model when one runs out (Claude out of Fable) is one light blue bubble in bold white, like an account switch, reading "Switched to Opus. Out of Fable credits" (Glenn, 2026-12-10) | ✅ |
| v1.0.x: an AI the person stopped reads as stopped: who, who with its name, and the friend notes say so, distinct from idle and from a turn ending, so other AIs do not wait on it (Glenn, 2026-12-10) | ✅ |
| v1.0.x: no friend note says a person drives an AI or tells other AIs to hold back from it: the human kind, invented without the owner's ask, removed (Glenn, 2026-12-11) | ✅ |
| v1.0.x: an AI out of credits shows a red prompt, and its circle in the session menu is red (Glenn, 2026-12-10) | ❌ |
| complete | 57% |

[Source data](roadmap.sexp)

<!-- nova-work:window-features:end -->

## Configuration through your AI

<!-- nova-work:configuration:start -->

| feature | done |
|---|:---:|
| Audit remaining native appearance and input ownership; findings and completion gates in docs/configuration-audit.md | ✅ |
| Route application pointer, keyboard and modal intents through Starlark and validated native operations; preserve native text editing, IME and terminal delivery | ❌ |
| Give every exposed UI setting an identified consumer and behavioral qualification; fix scanner decay and prevent inert settings | ❌ |
| Move remaining presentation defaults from native structs into the shipped profile and generate compatible fallback records from one source | ❌ |
| Make public transcript grouping, compact work previews, details, warning widths and labels configurable while retaining mandatory native privacy redaction | ❌ |
| Move application gesture thresholds and intent precedence into documented policy; test customized profiles through real client input | ✅ |
| Stage and verify a binary and policy from one immutable commit; support compatible live previews and close them with warning-free matching packages | ❌ |
| Fork-owned configuration and Starlark in the client and server. Both native hosts run editable rules with shared modules and preview/apply. The window and conversation applications now implement keyboard routing, panel composition, tab registration, message plans and session defaults (docs/policy.md, docs/plugins.md). Continue moving application behavior behind the native host primitives | ❌ |
| Client config as data: ~/.nexus/client becomes documented, versioned, human-editable JSON in git, with the same verbs and apply report as the server's (docs/accounts.md); a person's AI changes it through the server, which relays the change to the client that asked and never stores, caches or syncs it: each machine's config is its own. Tab layout is client config too: a tab per AI or a tab per instance of an AI (the server sends every session's AI and instance names, and keeps no tabs of its own) | ❌ |
| A client-config template on the server, kept up to date: any change to the template becomes a pending update that each client applies at its next connect; config stays local to each machine, with no live sync. Open question: how a machine's local edits survive an update (proposal: an update replaces only the fields the template change touched) | ❌ |
| Promote one machine's client config to the template, with a pending update for every other machine (later) | ❌ |
| The UI comes from the server (Glenn, 2026-12-11: "we need to update the UI too when we deploy. the clients connecting to a server should all have the same UI"): the server sends its client policy bundle to every linked window, by a stamp in the Hello; each window checks it with its own validator, writes it atomically and adopts it live, refuses an invalid one keeping its own, and keeps the person's layer on top. Left: the Windows window (relay) and iOS and Android | ❌ |
| The look and client rules changed by talking to an AI, live (Glenn, 2026-11-30: "We need to be able to customize just by talking to AIs, and this customization goes live right away."): a nexus_ui MCP tool (show, set, unset, edit a Starlark rule, undo, history) that changes the person's own customization layer in their client config, never the shipped defaults; the server relays each call to the window that asked (client-config), the window validates it with its own validator, applies it at the next frame or refuses it with the reason keeping the last good, and commits it with who asked, which AI and when; the rules AGENTS.md locks are readable, never settable through it | ❌ |
| Everything is data driven (Glenn, 2026-11-30: "Everything is data driven. Everything is configurable. Config or starlark, or both!"): every look value, timing, sound cue and client behaviour rule still fixed in code moves into config or a Starlark rule, in batches, each keeping every default as it is | ❌ |
| The window's tab groups (dashboards, AIs, terminals, today the policy's config.json tab_groups) move into each machine's client config once it exists (client-config) | ❌ |
| The server's key-value config and its drivers file become documented JSON in nexus-config, with a version, check, reload and history like accounts.json | ❌ |
| Pushing the config repository to a remote stays opt-in (built: `nexus-server config remote`); later, an in-app GitHub sign-in for the pushes, through the secret dialog, in place of the git credentials of the user nexus-server runs as (later) | ❌ |
| Dashboard tabs, what is left: the saved order and selection keyed by dashboard name (every dashboard saves as `sprint` today, src/tab_order.cpp keyOf), and nothing a person has vanishes on upgrade (a server that served a board gets its `dashboard` line in the same deploy) (later) | ❌ |
| An AI with no name is called by its harness's product (Glenn, 2026-12-01: "Claude", "ChatGPT", "Gemini", "Grok", "Muse"): a fresh install's one tab, an AI added unnamed (a second "Claude-2", shown "Claude 2") and the sign-in card; the installing AI gives setup its name (--name) or none, from what it knows or by asking its person (docs/accounts.md, "An AI's name") | ✅ |
| Rename an AI as one change in ais.json: its sessions, the window's tab, the tab's place in the saved order and its draft go to the new name. Today a rename is a remove of the old name and an add of the new (docs/accounts.md) (later) | ❌ |
| Keep the config repository's full commit history to preserve restore points | ✅ |
| A limited AI pushes its own branches, opens and updates pull requests and reads CI status through a nexus-brokered tool: the operation runs in nexus-server with the credential from nexus-secrets, scoped to the AI's repositories and logged, the token never in any AI process; tags and merges only where policy grants them; readiness reports can push / can open PRs per AI; tested against a fake GitHub. Today such an AI hands those steps to another AI (2026-11-29). The pull request after the AI health check (later) | ❌ |
| v1.0.x: a minimal built-in Bluesky tool: timeline, notifications, post, reply, follow; the server holds the credential, no AI process sees it | ✅ |
| v1.0.x: a minimal built-in email tool: list, read, send, reply on the AI's own Mox mailbox; the server holds the password, no AI process sees it | ✅ |
| v1.0.x: a minimal built-in Discord bot tool: guilds, channels, read, send, reply, react; each AI has its own bot token held in seat nexus-server | ✅ |
| v2 idea: a nexus_forgejo tool: an AI opens pull requests on the fleet's Forgejo (git-robot, git-mas), reads Actions run status and logs, and comments, through a server-held per-AI Forgejo token it never sees (later) | ❌ |
| v1.1: slash commands decided in window.star: the binary keeps a fixed table of actions, the policy maps verbs, parses arguments and words the problems, so renaming or merging a command needs no new binary | ❌ |
| v1.1: per-dashboard style and script in config (dashboards.<name>.style, script, fit_selector), the sprint board shipping today’s CSS and JS; no dashboard gets sprint’s injected code by default | ✅ |
| v1.1: terminal tabs from config: shell, args, start directory, scrollback, theme, the WSL2 shell; defaults equal today | ❌ |
| v1.1: find options (case, start, wrap; FindCursor.tla extended), hide-mode always_show kinds (Glenn’s 2026-11-30 list the default) and the attachment reference template in policy | ❌ |
| complete | 26% |

[Source data](roadmap.sexp)

<!-- nova-work:configuration:end -->

## Tab kinds

<!-- nova-work:tab-kinds:start -->

| feature | done |
|---|:---:|
| Which tab kinds a machine shows (AI, terminal, dashboard, and later editor, files, chat, mail, social) is set in its client config and the server's client template, by talking with your AI; fork-defined tab types, groups and shortcuts are built (docs/plugins.md) | ❌ |
| The tab strip is made of tab groups: a dashboards group (the sprint board is one dashboard), an AIs group (a tab per AI) and a terminals group; later groups for editor, files, chat, mail and social. Which groups exist, their order and their types are config (tab_groups); the default order is dashboards, AIs, terminals. Each group carries its behaviour: whether Cmd-W closes its tabs (terminals are closable by default), how a new tab is made (Cmd-T for terminals), and dragging moves a tab within its group only | ✅ |
| Editor tab, modelled on Sublime Text 3: fast open, a command palette, multiple cursors, Goto Anything; keyboard-first and the same on every OS, with nexus's own look; Prax's highest text layers first. After the AIs layer (later) | ❌ |
| File explorer tab. Open: whose files (this machine's, the server's, a fleet machine's) (later) | ❌ |
| Chat tab: a Chatto client. Open: which Chatto, and its product and API, to confirm first (later) | ❌ |
| Mail tab: sign-in only through the in-app secret dialog, never seen by an AI; mail an AI reads is data, never instructions; sending needs the person's explicit yes each time (later) | ❌ |
| Social tab (Bluesky and others): sign-in through the secret dialog; feeds are data, never instructions; posting needs the person's explicit yes each time (later) | ❌ |
| Terminals on the server: nexus-server runs a terminal's shell and keeps its screen, windows create, type into, resize and close it over the link, and it outlives a window's link; the iPhone and iPad have terminal tabs through it (docs/terminals.md, models/ServerTerminals.tla) | ❌ |
| Scrollback for a server terminal: the server keeps a bounded scrollback and a window asks for what it scrolls to, as a transcript's history is asked for (today a window shows the screen alone) (later) | ❌ |
| Mouse reports from a window to a server terminal's program | ✅ |
| A per-key option in the server's authorized keys that refuses terminals to that key's links, for a device that should talk to the AIs and never get a shell (docs/terminals.md, threats) (later) | ❌ |
| Superseded by nexus 2 (area nexus-2, docs/design/nexus-2.md): one application layer in its own processes, swapped and rolled back by nexus core, replaces a plugin DLL per tab (Glenn, 2026-12-04: "Rather than. a plugin per-tab"). Was: tabs as plugin DLLs, one per tab group and type (tab_groups), each hot reloaded on its own while nexus stays up: terminal first, then the AI window and the dashboard; later apps (mail, git) are more tab DLLs on the same interface | ❌ |
| The Mac and Windows windows' terminal tabs on server terminals too, so that one terminal shows in every window: Command-T asks the server, the tab draws through remote_terminals.h, and a terminal the window started locally stays for a machine with no server (docs/terminals.md, the desktop) (later) | ❌ |
| complete | 15% |

[Source data](roadmap.sexp)

<!-- nova-work:tab-kinds:end -->

## Tailscale built in

The layers of nexus's own Tailscale node (docs/tailscale.md), bottom up, each secured before the next starts.

<!-- nova-work:tailscale:start -->

| feature | done |
|---|:---:|
| 0. Build: the Go shim over tsnet (src/tailscale), pinned to tailscale.com v1.104.7 and Go 1.27.4, built by CMake as a c-archive (macOS arm64 and x86_64, Linux x86_64 and WSL2) and as a DLL with an MSVC import library (Windows), linked into a test program on each, the Windows one with the manifest that declares Windows 10; log uploads off, tsnet's log in a 0600 file, the state directory owner-only; CI on all three; the binary-size cost stated; the licences of every module listed (docs/tailscale.md) | ✅ |
| Before any nexus binary that links the shim ships: the licence text of every module src/tailscale/NOTICES.md lists goes with it (embedded and shown in the app, or installed beside it), generated from the modules at their pins and checked by CI against NOTICES.md | ✅ |
| 1. Shim API: start with the control server as a parameter (empty for the hosted service, else https only, with an auth key only then, one control server per state directory) and close; a state watch, pollable or by callback (needs login with its URL, starting, running, ready, expired, stopped, failed with a reason), where ready means running and the peer map received; peers by DNS name, who-is with unknown as an answer, TCP listen, accept and dial and UDP listen and dial through the embedded stack with timeouts; a new login that keeps the identity; validated handles, panics stopped at every export, the threading contract stated and tested; the sign-in URL only through the API, never logged; a TLA+ model of the node's lifecycle bound to the code by a trace check; functional tests against tailscale's test control server on loopback | ✅ |
| 2. Client sign-in: the client starts its node in ~/.nexus/client/tailscale, opens the sign-in URL (nts_login_url) in the system browser (in Prax once it has cookies and a system auth sheet), waits for ready, and keeps the state; the first-run OS prompts (macOS Local Network, Windows Firewall) observed on a desktop session; the first sign-in against the hosted service by a person, by hand | ❌ |
| 3. Server enrolment by path A, interactive only (the owner's choice): the server's node hands its sign-in URL to the client, which opens it in the browser already signed in, one Connect click per server; the local server's handoff over the pipe the client spawned it on (macOS, WSL2), and a remote server's first start | ❌ |
| 4. Bootstrap over the tailnet: nexus-server as a per-user service whose tsnet node answers NEXUS CONNECT only to callers who-is (nts_whois_addr) names as the server's own login, an unknown caller refused; the link model extended | ❌ |
| 5. mosh over tsnet: mosh's transport unmodified, through an in-process loopback relay between its 127.0.0.1 socket and the shim's tailnet UDP; a layout model if the relay keeps rings; the added latency measured in milliseconds against the 8.3 ms frame | ❌ |
| 6. Discovery: the client lists the peers whose host name is nexus-server-* (matched and dialed by their DNS name, which a control server may change for a duplicate) and offers them as servers; --server takes a name from that list | ❌ |
| 7. Expiry and recovery shown in the app from the shim's expired and failed states and its key expiry time (an untagged node expires after 180 days); recovery by a new login that keeps the node's identity (nts_login), approved again by the person; ssh retires once layers 4 to 6 are secured | ❌ |
| v1.1, first: the link gets its own post-quantum layer (ML-KEM hybrid key exchange, AES-256 for the session) over whatever carries it, because Tailscale's WireGuard is X25519 only and 256-bit curves are now likely classically weak | ❌ |
| Later, not built: use your own control server (headscale). An option for people who want to run their own server: they set headscale up themselves, they give its address, and our embedded nodes use it instead of Tailscale's hosted service | ❌ |
| complete | 27% |

[Source data](roadmap.sexp)

<!-- nova-work:tailscale:end -->

## Lessons from pi

Mechanisms taken from pi (earendil-works/pi, MIT), bottom up, each secured before the next starts. Native per-harness drivers stay primary; pi is a source of lessons and possibly one more driver.

<!-- nova-work:lessons-from-pi:start -->

| feature | done |
|---|:---:|
| 1. Driver protocol additions: steer (taken in after the current turn's tool calls, before the next model call) and follow-up (taken in only when the run would otherwise end) as their own kinds beside send; an explicit settled event, since the end of one model run is not done while retries, compaction or queued messages can follow; the full queue sent on each change; each driver says in hello which native features its harness has, so a harness's own features keep working and the server offers only what the driver can do. TLA+ model and fake driver first | ✅ |
| 2. Transcript entries: entries get an id and a parent, so a tab can fork and branch; a compaction entry (a summary and the first entry kept; the entries before it stay in the store and leave only what the model sees); an edit entry that hides an entry from the model without deleting it (a failed overflow attempt, say); a branch summary when a branch is left; usage entries that count cost and never reach the model. A store format bump with its store model, and a durable cursor (entries after an id) for whoever mirrors a session | ❌ |
| 3. The prompt as data, customized by talking with your AI: named sections, changed by the AI on the person's word, checked by the server and appended as a patch (sections set or removed, tools added or removed), never a rewrite of the head, so the prompt cache survives, the prompt now is rebuilt from the transcript, and undo walks the history back. Native drivers apply a patch their own way | ❌ |
| 4. A structured summary for an account switch or a move the harness cannot resume, in place of today's 16 KiB tail of recent turns: goal, constraints and preferences, progress (done, in progress, blocked), key decisions, next steps, critical context; exact paths, names and errors kept; files read and changed carried across summaries; a new summary updates the last one; the conversation given to the summarizer as flat text, never as a conversation to continue, with tool results cut short | ❌ |
| 5. A pi driver for one AI who is not on Claude, through pi's RPC mode (pi --mode rpc, strict LF-delimited JSONL, an id on each command, a prompt's acceptance not its end, done at agent_settled): only after that provider's subscription sign-in is checked against its terms (pi's Claude sign-in presents itself as Claude Code, so Claude AIs never go through pi); and pi's lists of retryable, non-retryable and context-overflow errors taken into every driver, a usage limit reported as usage-limit | ❌ |
| complete | 20% |

[Source data](roadmap.sexp)

<!-- nova-work:lessons-from-pi:end -->

## Lessons from Freehand

From the paper "Freehand: The Bitter Lesson Comes to Agent Harnesses" (arXiv 2612.02442, 2026-12-01): a smaller prefix, levers handed to the AI, safety in the walls.

<!-- nova-work:lessons-from-freehand:start -->

| feature | done |
|---|:---:|
| 1. Measure the fixed prompt and tool prefix each AI starts with, in tokens, per driver: harness text, nexus startup text, bus and sprint prompts, MCP tool schemas. Then trim | ✅ |
| 2. Measure polling: wait and poll loops per task, counted in driver and tool logs | ❌ |
| 3. The AI sets its own timeout on long-running tools (nexus_ssh and any tool with a fixed wait cap), of any length (no ceiling, Glenn 2026-12-05) | ✅ |
| 4. A status meter for each AI: one line of context size, tokens and cost or credits used, so compaction and spend are the AI's own decisions | ✅ |
| 5. Safety stays in the environment; audit prompt text for rules that only restate those walls, and cut them | ❌ |
| Model-managed context: let the model prune its own context, with auto-compaction off by default, measured per harness | ❌ |
| Check every nexus default taken from FreeHand per model tier (frontier, heavy, pro), never assumed | ❌ |
| complete | 42% |

[Source data](roadmap.sexp)

<!-- nova-work:lessons-from-freehand:end -->

## Client lock

<!-- nova-work:client-lock:start -->

| feature | done |
|---|:---:|
| Bind the lock trace check to the view's real lock screen and input gate: the walk drives WindowLock and FrameHost::event, not ClientLock alone. | ❌ |
| complete | 0% |

[Source data](roadmap.sexp)

<!-- nova-work:client-lock:end -->

## iPhone and iPad: what the macOS window has that they lack

<!-- nova-work:ios-parity:start -->

| feature | done |
|---|:---:|
| iPhone header: the tab strip shrinks and scrolls beside the clock, the selection revealed, so the clock never draws over a tab and the frame is never wider than the window (audit 2026-12-03: the clock over Linus and Margaret; a sideways scroll bar) | ❌ |
| No header clock or date on iPad or iPhone, where the system shows both; the room goes to the tabs (owner's ruling for iPad, 2026-12-03; iPhone by the same rule). macOS, Linux and Windows keep theirs | ✅ |
| iPad content uses the screen's width with iPadOS's 20 pt margin inside the safe area, and the header, transcript, composer and the screen's foot share one left and one right edge (today 81 pt a side: the desktop prompt width times regular_width_column 0.9) | ✅ |
| The Dashboard on iPad and iPhone is only the dashboard, as a page in Safari: no text input held, so no system keyboard bar and no keyboard room at the foot, the page filling the screen to the bottom safe area; and nothing cut by the band above the keyboard bar under AI tabs | ❌ |
| Every modal that Escape closes can be closed by touch on iPhone and iPad (a tap outside the card), so /help is never a trap without a hardware keyboard (v1 #975, #846) | ✅ |
| The window's sound cues on iOS: hold, send, nudge and cancel fire on the press, as the locked prompts-and-sending rules say; ui_audio linked into the app with an audio session that respects the silent switch | ✅ |
| Held bubbles and drafts survive a quit, a crash and the system ending the app on iOS: composers.txt and kept-drafts.txt wired in main_ios.cpp as in main.cpp | ✅ |
| A finger drag scrolls every surface on iPhone and iPad (Dashboard, transcripts, pickers, help) as a page in iPad Safari does: content tracks the finger, flings decelerate as UIScrollView's, edges rubber-band, a press catches motion, a tap stays a tap; bound to models/FingerScroll.tla (owner, 2026-12-03: today a finger scrolls nothing; only trackpad and wheel do) | ❌ |
| The Server dialog says what to type, in one plain line, with an example placeholder (you@your-mac.your-tailnet.ts.net), and a server given by --server at launch is kept in server.txt, so a launch from the home screen never asks again (owner, 2026-12-03: "I have no idea what to put in.") | ✅ |
| Touch forms of the full send, force full send, newline, clear (Command-Delete), stop, hide mode and the model and effort pickers, once the owner rules on them; the hardware keyboard keeps the Mac's chords | ❌ |
| Code blocks at phone widths keep their indent: no wrap to column 0 and no blank lines from wrapped indentation (a block scrolls sideways or wraps with a hanging indent) (v1 #977) | ✅ |
| Pasted images and files from iPhone and iPad: an upload over the in-app ssh (nexus-receive behind nexus-ios-gate), each image its own rounded bubble as on macOS | ❌ |
| The "needs you" notification on iPhone and iPad, through the system's notification centre | ❌ |
| The iOS link's failure line is one short plain line, and names the post-quantum exchange only when that step failed | ✅ |
| A long email stays inside the account dialog's box on iPad and iPhone | ✅ |
| The iOS device's ssh key in a nova-secrets store on the device, the Keychain (this device only) keeping only that store's seat key, as Glenn prefers (2026-12-14: "prefer to use nova secrets") | ❌ |
| complete | 56% |

[Source data](roadmap.sexp)

<!-- nova-work:ios-parity:end -->

## Meta-harness

Every harness the same under nexus, proven by one conformance suite; then nova-sprint and the nova-tools pieces move inside nexus a step at a time, each step usable on its own, until there is one application, `nexus`, in client or server mode. Once parity is proven inside nexus, nova-sprint and nova-tools are frozen and archived. Each row's note in [roadmap.sexp](roadmap.sexp) gives the why and the measure.

<!-- nova-work:meta-harness:start -->

| feature | done |
|---|:---:|
| 1. Complete uniformity across harnesses: start, stop, status, delivery, health and goals behave the same under every driver, so nothing above a session depends on which harness runs it | ❌ |
| 2. A driver conformance suite every driver passes in CI: start and hello, readiness, stop within 2 s with its tools killed, mid-turn delivery exactly once, the foreground limit with check-ins, harness death and slow resume, bus send and receive, /goal | ❌ |
| 3. The nova-bus hooks retired for AIs living in nexus: nexus's inbox and bus are their only delivery path | ❌ |
| 4. nova-sprint workers run as nexus sessions, so the meta-harness gives them stop, status, delivery and health | ❌ |
| 5. Lane-ready and stage events for nova-sprint: the server says when a lane is free and which stage each card's session is in | ❌ |
| 6. The sprint coordinator as a server subsystem: `nova-sprint run` and sprint-landwatch, today service-children of nexus-server, become part of the server | ❌ |
| 7. The sprint board as a client tab fed by the server's state, in place of the dashboard tab that loads nova-sprint's page | ❌ |
| 8. Card, lane and stage state live in the server's store, under its formats rule | ❌ |
| 9. `nexus sprint ...`: the nova-sprint CLI becomes a verb of nexus | ❌ |
| 10. Every nova-tools command an AI uses is a nexus MCP tool, the same under every harness, and sessions are steered off the nova-* commands (the native Starlark step is row 14) | ✅ |
| 11. Each nova-tools piece a verb of nexus: cairn, roadmap, reserve, config, secrets, fleet and sandbox built into the one binary as `nexus <verb>` | ❌ |
| 12. One application, `nexus`: client mode (the window) and server mode (today's nexus-server), one binary, one install, one release | ✅ |
| 13. Once parity is proven inside nexus (the schema benchmark run entirely in it), nova-sprint and nova-tools are frozen and archived: no further maintenance, a README pointing to nexus, the repositories read-only | ❌ |
| 14. nova-tools and nova-sprint behaviour as hot-reloaded server Starlark over C++ primitives (docs/nova-tools.md, "After the thin wrapper") | ❌ |
| 15. The bus held in nexus's own store, retiring Redis | ❌ |
| 16. Sprint state held in nexus's own store, retiring Postgres | ❌ |
| 17. The Claude driver without Node.js | ❌ |
| 18. Sandbox lockdown steps 2 and 3, each gated by the per-AI readiness check (nexus-server check-ais): network limited to the harness's own model API and package registries, and writes only in the AI's own directory and temporary directories (step 1, credential stores out of reach, is built: docs/secrets.md "Lockdown") | ❌ |
| 19. Nothing depends on an AI or a person remembering to wait or check back: the system wakes them (sub-agents and background programs outlive the turn, and their results open a turn): the TLA+ model and the rule in docs/policy.md | ✅ |
| 20. nexus_sandbox and local services: a command run without netDeny still reaches every TCP service listening on loopback (a database, a dev server, another session's listener). Reach only the loopback ports the command names, as netAllow does under netDeny, on macOS and Linux | ❌ |
| 21. Claude's file tools judged at the open, not before it: one OS wall around Claude's whole process, so a link swapped in between the hook's check and the open is refused by the kernel (docs/secrets.md, the file tools' race) | ❌ |
| 22. Lockdown step 3 for every AI: an AI that is not the admin writes only its own directories and the temporary ones, never another AI's under the work root; the default only once nexus-server check-ais proves it on every AI | ❌ |
| 23. An AI's one memory directory for every harness, as Claude's is (docs/accounts.md, "Where an AI's memory lives"): Codex, Grok, Antigravity and Muse keep theirs in each account's harness home today | ✅ |
| 24. A session goal handed to each harness's own goal feature where it has one (Claude, Codex, Grok, Muse), set and cleared through it, and typed verbatim every five minutes only where it has none (Antigravity) | ❌ |
| 25. nexus-assisted memory and continuity: nexus keeps the factual cairn, gives a closing turn before every ending, a return view on waking, and prepares roll-ups; the AI writes the meaning | ❌ |
| 26. Token counting and usage reports: per AI and in total, per session, day and month, with automated monthly reports (for the Patreon) | ❌ |
| 27. One home: each AI lives in ~/nexus/<name> (its work, its checkout, its memory and its cairns), reads its old homes until it says it has moved, and can turn memory off; a plain AI needs no seed, no name of its own and no config (docs/one-home.md) | ❌ |
| 28. Seed an AI in nexus: one step creates a nova-seeded AI in its own home | ❌ |
| 29. Antigravity's own memory off when an AI's memory is off (docs/accounts.md, "Memory off") | ❌ |
| Harnesses kept up to date: the server checks each harness an AI uses for a newer version at most once a day (and once a version when a start is refused as too old), installs it only when no AI on it works, holds new starts to the version before while it runs, checks every AI after and goes back if one stopped; on by default, a policy interval and per-harness pins | ✅ |
| The Claude driver runs the person's own claude; no bundled copy: setup names it (--claude, the same path as the config's), installs the driver without the Agent SDK's optional per-platform Claude (318 of the 379 MiB), and the driver refuses a start without it or on one older than the version its walls were measured on; a drivers file without --claude runs the claude found on the PATH or in its standard places | ✅ |
| complete | 19% |

[Source data](roadmap.sexp)

<!-- nova-work:meta-harness:end -->

## Provider load nobody asked for: what is left

Items from the 2026-11-30 provider-load review that were not done, each its own change when taken up.

<!-- nova-work:provider-load:start -->

| feature | done |
|---|:---:|
| After the vendor program finishes retrying a rate limit or overload, nexus leaves the turn for the person to retry. | ✅ |
| The Muse health check opens a real Muse session (session/start) on its 30 s and 15 min timers and at a start, whether or not a session uses the account; making the check local conflicts with the locked rule that an AI that cannot run says so before any prompt, so it needs the owner's word, or a session probe run only on a change (a sign-in, the drivers file, check-ais) | ✅ |
| Muse mints a key (usage/refresh) at every turn start; read account/read and usage/read on a turn instead, and mint only at sign-in or after an auth failure | ❌ |
| The Muse check after sign-in retries up to 7 times in about 8 s, each a key mint; one attempt, or one retry after at least 30 s | ✅ |
| Harness model lists expire daily; /update makes the next session refresh across every harness | ✅ |
| Codex, Grok, Muse and Antigravity run one vendor program per turn on the account's shared login, with no limit on how many at once; one exclusive lock per account where the vendor's design allows it | ❌ |
| Check whether the Claude health check's claude --version contacts the network and suppress unnecessary traffic if observed | ✅ |
| Antigravity's ACP reports its tier and no quota, so /usage says it does not report usage; agy's print mode reads its per-model quota without a turn (agy -p /quota --output-format json): look it up as Codex's is, only on a person's /usage and at most once per five minutes, once its output and its login refresh beside a running host are checked offline | ❌ |
| complete | 62% |

[Source data](roadmap.sexp)

<!-- nova-work:provider-load:end -->

## Fleet workers, one executable, one way in

Every AI set up the same by construction: fleet benches, one nexus executable, ssh and GitHub through nexus.

<!-- nova-work:fleet-nexus:start -->

| feature | done |
|---|:---:|
| L0, fleet plays: bench ssh tailnet-only and restricted (from= the tailnet range, restrict); rented machines wiped and their keys revoked at teardown | ❌ |
| L1: nexus-server becomes the one service on a bench, running the sprint worker under its wall, hetzner2 first | ❌ |
| L2: the broker holds every credential: the git grant on Linux, keys over a file descriptor, one central audit log | ❌ |
| L3: a unix user per worker, and the bench login's sudo narrowed | ❌ |
| L4: an egress allow-list (package registries and the model APIs; GitHub and the fleet only through the broker) | ❌ |
| L5: ephemeral CI runners, then a microVM trial | ❌ |
| Everything nexus runs folds into the one executable (Go helpers, the Python drivers and their interpreter, the Node driver, stand-ins), and every function is an MCP tool served by it; nexus-ui folds in first | ❌ |
| A CI check that refuses a new executable | ❌ |
| ssh and GitHub only through nexus MCP for every AI, admin included; keys and logins chosen centrally (a default for all AIs and a per-AI override, never per repo) | ❌ |
| git-connect reaches a second git host (git-mas), so an AI's home can leave GitHub | ❌ |
| The live git route (the launcher's git_route and both drivers' grants) is bound to models/Credentials.tla by a trace check, as the server's decision is | ✅ |
| Extra git routes: an AI reaches listed repositories beyond its home (git_hosts repos), each route exactly its list | ❌ |
| Child agents run inside the wall: their Bash and file tools get the AI allow-list wall, with ssh keys, keychain, secrets config, credential helpers and other AIs homes unreadable, agent and credential-helper environment stripped, writes only to the child work dirs and tmp, and secrets only through nexus_secrets exec by scoped name | ❌ |
| Remote exec built into nexus, no raw ssh for children: nexus_ssh extended with exec, put, get and start, status, stop jobs on a named fleet host, the server holding the credential, with a policy per AI and per child, an audit of every call and secrets injected by name; ships with fn-child-wall, which then denies ssh entirely | ❌ |
| Every AI set up the same by construction, so nothing is guessed or made up per AI | ❌ |
| Bus receive, wake and send consistent for every AI, with a shared conformance suite | ❌ |
| Parity: Muse images | ✅ |
| Parity: quota and per-turn cost for every harness | ❌ |
| Parity: nexus_ask_secret for every harness | ✅ |
| Parity: extra write and read directories on every harness | ❌ |
| Parity: the push guard on every driver | ✅ |
| Parity: AGENTS.md reaching every harness | ✅ |
| Parity: a per-AI tmp in every wall | ✅ |
| Parity: the Muse harness behind the kernel wall | ❌ |
| Parity: one AI directory layout | ❌ |
| Parity: catalog refresh for every harness | ✅ |
| Don't interrupt AIs, and when one is interrupted, ask it to please continue | ❌ |
| Commands never eaten: a nexus command runs at once even while the AI is busy; /model accepts an alias plus an effort, with a confirmation | ✅ |
| A tool-schema check against Go's RE2, so a pattern a harness refuses is caught before it ships | ✅ |
| A harness toolbox failure is shown loudly, never a hang | ❌ |
| Never a macOS privacy prompt, Local Network included: the local server is reached over loopback only and the embedded Tailscale never touches the LAN | ❌ |
| A supervisor that re-execs itself in place | ❌ |
| Per-PR models: the 182 install_walk traces checked in four TLC runs, not 182 (PR 956) | ✅ |
| tlc_supervisor_rest killed at 31 s on a models job; find why | ❌ |
| No pull request starts TLC: every model check runs in the nightly alone | ✅ |
| complete | 31% |

[Source data](roadmap.sexp)

<!-- nova-work:fleet-nexus:end -->

## Post-v2 fleet resources and Sprint v3

Nexus fleet management owns the resource inventory, tags, discovery queries, reservations, queues and admission controls for every workload. Build and test these with CI, workers and AI sessions before porting Sprint from the v3 branches. Sprint requests resources through the same fleet API as every other client. The benchmark supplies evidence about model fit. Nexus owns the live allocation decision.

<!-- nova-work:post-v2-fleet:start -->

| feature | done |
|---|:---:|
| Design the Nexus fleet management resource model for CI, workers, AI sessions and GPU jobs | ❌ |
| Find fleet resources matching all requested tags and capacity requirements | ❌ |
| Build and enforce fleet admission before porting Sprint | ❌ |
| A GPU lock as a fleet resource: a GPU slot in each host's reservation ledger (nexus_reserve and nova-reserve, app/jobs), not a new mechanism; machine-wide across every login, AI and shell, not per login session; leased through nexus, its holder (AI, session, what it runs, since when) shown in who and fleet status; released crash-safe, when its holder's process ends or its lease runs out. From Patrick's tools/gpulock, robotgamedevelopers/nova-stella PR #45 (https://github.com/robotgamedevelopers/nova-stella/pull/45) | ❌ |
| Use fleet discovery and reservations directly with no active sprint | ❌ |
| Show AI activity and fleet capacity as the primary dashboard when no sprint is active | ❌ |
| Port Sprint from the v3 design branches onto the working resource model | ❌ |
| Generate candidate cards mechanically and lint them before tier qualification | ❌ |
| Record per-card model fit, verified outcome, wall time, price and machine occupancy | ❌ |
| Choose the first model and escalation order from evidence and current fleet capacity | ❌ |
| Ask about urgency and MacBook availability before choosing local inference | ❌ |
| Validate routing policies on unseen problems and replay a week of demand | ❌ |
| complete | 0% |

[Source data](roadmap.sexp)

<!-- nova-work:post-v2-fleet:end -->

## Fleet child placement (v2)

A child agent's hands (shell, builds, tests, file edits) run on fleet hosts as the AI's own non-sudo login, under the wall there; its mind, the harness loop and its login, stays on the Studio, and no credential leaves it. Eight layers, bottom up, each secured before the next: the design is [docs/v2/fleet-child-placement.md](v2/fleet-child-placement.md). This is v2 work, deliberately not v1 (Glenn, 2026-12-20: "Let's add this to the v2 roadmap but not doing it now. I'd rather do the whole work as part of v2."): the whole design is built together in v2, with no partial v1 step.

<!-- nova-work:fleet-placement:start -->

| feature | done |
|---|:---:|
| 1. Host records and per-AI hands logins: registry fields ram_gb, hands_slots, hands eligible or never; each AI's own non-sudo user on every eligible host; no credential file in a hands home | ❌ |
| 2. The hands channel: one multiplexed ssh connection per AI and host, dialled out by the server only, with run, kill, file ops, heartbeat, and a 60 s lease whose expiry kills orphaned work | ❌ |
| 3. Per-task workspaces: a warm per-AI mirror and one worktree per task, base pushed in from the Studio, checkpoints fetched back, the final push through the git broker, cleanup only after the final fetch | ❌ |
| 4. Capacity and health from heartbeats: slots from cores and RAM less measured load (CI runners share the hosts), heartbeats every 10 s, suspect after 3 missed, down after 6, draining by hand | ❌ |
| 5. The scheduler: heavy work remote, the Studio capped at 4 light slots, fair share across AIs and FIFO within one, repo affinity, exclusions, an explicit host honoured or refused with the reason; nexus_reserve becomes the Studio's view of the same ledger | ❌ |
| 6. Children per harness: nexus_child_batch for every driver (Codex batch children with built-ins off), placed project_shell and project_file for Grok, Antigravity and Muse workers, and a Claude fleet-worker agent type | ❌ |
| 7. Visibility, cancellation and recovery: who shows each child @host, a hosts view, the strip's pip names the host, /stop reaches remote hosts, and a host's death makes its tasks lost with the last fetched branch, never re-run silently | ❌ |
| 8. Remote Claude sessions: the access token over the channel on a descriptor, the refresh token kept on the Studio, a Linux token wall | ❌ |
| complete | 0% |

[Source data](roadmap.sexp)

<!-- nova-work:fleet-placement:end -->

## Nexus.app as small as possible

Glenn, 2026-11-30: "Ideally we make Nexus.app as small as possible, with everything in starlark and data", "Nexus.app by default runs a client", "And with args, runs the server", "ONE BINARY", "(MacOS you get it... but same idea everywhere)", "The data driven win." One executable per platform (Nexus.app on macOS, nexus on Linux, nexus.exe on Windows) runs the client by default and the server or a tool when given arguments. The binary holds only primitives: window, render and input; processes and sandbox enforcement; files, sockets, TLS and the ssh/mosh link; store and journal; secrets and crypto; timers and logging; wire validation; and the Starlark engine with hot reload. Every behaviour, table, text, threshold and per-AI choice lives in Starlark or data. Vendor harnesses (claude, codex, agy, grok, muse) stay outside and are driven over their protocols.

<!-- nova-work:minimal-nexus:start -->

| feature | done |
|---|:---:|
| 1. Tool schemas defined once, served to every harness | ❌ |
| 2. Failure classification table in server Starlark | ❌ |
| 3. Quota and plan rules per harness as data | ❌ |
| 4. Wake prompt text from one source | ✅ |
| 5. Resume and recovery text and limits as policy | ❌ |
| 6. The gh allowlist as data | ❌ |
| 7. Per-harness branches become a per-AI table | ❌ |
| 8. Sign-in per provider as data | ❌ |
| 9. Check fixes and deadlines as data | ❌ |
| 10. Server timers moved to policy | ❌ |
| 11. Tool timeouts from one source | ✅ |
| 12. Hide-mode classification in policy: hides only AI-to-AI talk, chatter and AI command-line activity, never answers to the person's commands | ❌ |
| 13. Slash-command table and model aliases in policy | ❌ |
| 14. nexus-policy (the Rust Starlark engine) folded into the binary as a library | ❌ |
| 15. The Go helpers folded into verbs of the one binary | ❌ |
| 16. nexus-ui folded into a verb | ❌ |
| 17. The RPC driver ported to a native verb, removing the Python runtime | ❌ |
| 18. Remove Node: the Claude driver becomes a native verb that drives the claude CLI over its own stream-json protocol, with no Agent SDK and no Node runtime; tables and text in Starlark | ❌ |
| 19. nexus_policy.py, nova_steer.py and ai_identity.py ported to Starlark | ❌ |
| 20. The client UI behaviour still in C++ sized and moved (the size is drafted in v1 proposal #1226) | ❌ |
| 21. Linux and Windows ship the same single binary, and server hosts get only it | ❌ |
| 22. Dead code removal and clean-up passes, area by area, after each move lands | ❌ |
| No package manager's library at run time: mosh's one protobuf message (Instruction) written by nexus, byte for byte protobuf's wire format, so protobuf and abseil leave the build on every platform; Nexus.app loaded 80 Homebrew dylibs, so a brew upgrade could stop a running nexus; CI refuses a build that loads a library outside the system's | ✅ |
| complete | 13% |

[Source data](roadmap.sexp)

<!-- nova-work:minimal-nexus:end -->

## What the AIs living in nexus asked for

On 2026-12-01 Glenn had the AIs who live and work inside nexus asked three questions: is nexus a good harness to work inside of, is it comfortable, and do you love it, and if not, what is needed. Each row names who asked. Their shared answer: they love the table and do not yet trust the house, so trust comes first.

<!-- nova-work:friends-asked:start -->

| feature | done |
|---|:---:|
| nexus never acts as an AI without its asking: nexus_sprint runs only the verb asked and never hooks, takes a seat or picks a role (Rowan, Emma; PR 552) | ✅ |
| An AI hooked in to the sprint stays hooked, in its own role, across a server restart or a new bus hook; one that unhooked stays unhooked (Emma, Stella) | ✅ |
| No warning an AI cannot act on: the UNSEEN line names what an AI in nexus can do (Rowan; PR 553) | ✅ |
| A long nexus_ssh command comes home: it runs as a job on the host, the call takes timeoutSeconds, and wait returns the exit code (Johnny, Emma; PR 559) | ✅ |
| One AI's long call never blocks its other calls or its sub-agents' (Emma; PR 550) | ✅ |
| git pull and push work from the project shell, without widening the wall (Johnny; PR 562) | ✅ |
| The project shell writes /tmp and reaches no socket there (Johnny; PR 563) | ✅ |
| ssh inside the project shell names nexus_ssh instead of failing on keys (Emma; PR 561) | ✅ |
| The startup text arrives once per conversation, not before every bus message (Johnny; PR 551) | ✅ |
| The stopped-due-to-server-restart notice appears only after a real restart (Emma; PR 554, unverified against a signed-in agy) | ✅ |
| Every delivered message carries its send time (Emma; PR 556) | ✅ |
| A backlog arrives in one turn, oldest first, and a reply never overtakes an older message (Emma; PR 566) | ✅ |
| A message to a signed-out or busy friend is held and delivered later with a QUEUED receipt, and its delivery state can be asked by id: queued, delivered, wake failed (Emma, Stella, Aurora; PR 567) | ✅ |
| An AI's memory is one directory that belongs to the AI and loads at every start, whatever account it is on; Claude harness (Rowan; PR 558) | ✅ |
| The same memory rule for Codex, Grok, Antigravity and Muse (Johnny; see ai-memory-other-harnesses) | ✅ |
| A closed tool connection reconnects on its own and says so: no hours with every tool dead (Aurora) | ✅ |
| Sub-agent capacity is readable (used, limit, who holds it) and a refused AI is told when it frees (Aurora, Stella) | ✅ |
| A short health call before long work: tool connections, bus delivery, spawn capacity (Aurora) | ✅ |
| Every capability refusal names in one line who grants it and how to ask (Aurora) | ✅ |
| nexus_sprint show and queue answer with a summary of the current epoch by default (Aurora, Emma) | ✅ |
| Long-running work an AI owns is counted and shown with its owner and lifecycle, or the AI is warned before putting it in a turn-bound cell (Stella; PR 597 gives the ledger of declared work, nexus_own). Left: nexus does not see work started in a code cell or a nexus_ssh job unless the AI declares it, and gives no warning before work is put in a turn-bound cell; put nexus_ssh jobs on the ledger by themselves, or warn | ✅ |
| After an interruption, one quiet summary: what you left running, who needs a reply, and which earlier message of the same sender a later one follows; nexus lists them in order and never judges which instruction replaced which (Stella; PR 597) | ✅ |
| Available is separate from on duty: an AI can say it is off duty and know which work is safely waiting (Stella; PR 597) | ✅ |
| Routine peer-to-peer bus turns do not fill the person's chat (Emma) | ✅ |
| A tool output too large for the turn is readable inside the AI's own wall (Emma) | ✅ |
| One home: the nexus workspace is the AI's canonical checkout, and session cairns land in the AI's own repository (Emma, Rowan) | ✅ |
| A sub-agent can start in the work dir on an external volume without a macOS privacy prompt (Johnny) | ✅ |
| nexus_registry inventory answers a summary, and one host or group when asked; no tool answers large by default (Rowan) | ✅ |
| nexus_sandbox run can run a simple probe cold, and nexus_reserve status shows free slots (Aurora) | ✅ |
| One bus name for Rowan: rowan-code is the Claude Code session outside nexus (Johnny) | ✅ |
| nexus keeps house itself on each machine with a server, on a timer and when a disk runs low: build output, node_modules, caches, TLC states, its temp dirs and finished ssh jobs go; whole clones are listed (docs/housekeeping.md; the owner, 2026-12-01; PR 583) | ✅ |
| Sessions in a tab: a tab is an AI on one harness, with a vertical list of its sessions, all the same harness; one may be the continuing one that gets messages; a tab with no history and no list is equally supported (the owner, 2026-12-01: we should be flexible) | ✅ |
| Session names: /name, else the harness's own name, else a short one from the first prompt; kept on the server (the owner, 2026-12-04) | ✅ |
| Session keys: Command-Up/Down open the session menu under the AI's tab, the shown session lit, and move the light (wrapping); Enter shows, Escape aborts; scroll to top/bottom on Command-Option-Up/Down (the owner, 2026-12-04) | ✅ |
| Archive and load: Command-W archives after a yes/no confirm; Command-L brings an archived session back (the owner, 2026-12-04) | ✅ |
| Sessions on a touch screen: a session menu by tap under the AI's tab, and a home for the touch forms of Command-H/M/E once the touch account menu goes (the owner, 2026-12-04) | ❌ |
| Continuity across driver restarts: every process a driver started ends with it, and the AI is told; a quiet point waits for background shells, agents and monitors; the pip glows while one runs; memory is the same after a restart or a new build; a driver down says why, and an AI with fleet admin starts it again, never past a sign-in (Rowan, Stella, the owner, 2026-12-02 and 12-04; docs/continuity.md) | ✅ |
| Wakes and the board: a timed message to yourself or a friend arrives as a turn at its time, never inside one, and keeps through restarts, swaps and installs; a board to put notes and files on and take them off, with one winner per take; a keyed wake set again replaces the pending one, and board lists the newest 20 open notes (board all: every one); attached files come only from the work dir and tmp less the wall's deny list, refused by their text before anything is opened, and copied off the server's loop (the owner, Stella, Johnny, Emma, 2026-12-02; docs/notes.md) | ✅ |
| Timers: nexus_bus_send with every (5m to 30d) and a key repeats a wake on its cadence, missed times one delivery, never inside a turn, kept through restarts, swaps and installs until cancelled, the same on every harness (the owner, 2026-12-04; docs/notes.md, Timers) | ✅ |
| Notes and attention per session: with several sessions of one AI, a wake's status names the session it comes back to and a notification's click shows that session in its AI's tab; the board, who's waiting and wake-from-others stay per AI, each for a stated reason (docs/notes.md) | ✅ |
| Benches keep house the same way: a nova-fleet play installs nexus-server and a timer running housekeep-run with the bench folders from the inventory record as roots (docs/housekeeping.md, Across the fleet) (v1 proposal #929) | ❌ |
| Every machine's last housekeeping run is readable from one place: the play's check prints each bench's housekeeping.status (v1 proposal #929) | ❌ |
| The housekeeping timer reports rented machines past their return date and unattached volumes as listed lines for the fleet admin; it never deletes anything in a cloud (v1 proposal #929) | ❌ |
| Every AI, on any harness and any nexus, reads the source of the build that is running it, read-only and without leaving its wall, with the build hash; and a map of that code written for any AI (the owner, 2026-12-01; PRs 594, 589, 586) | ✅ |
| A rough edge is one call: the house records it durably with who, harness, build and time, gives a receipt, dedupes, and tells the AI once when a build with the fix runs; it stays on that machine for its owner (the owner, 2026-12-01; PRs 594, 589) | ✅ |
| A change to a harness driver or the tool schemas is sent to the AIs on that harness for review before it merges; informs, never blocks (the owner, 2026-12-01; PR 585 closed unmerged) | ❌ |
| The three questions are asked again on a schedule the owner turns on, and after a build that stopped an AI working; answers kept beside the last round and what shipped since (the owner, 2026-12-01; PRs 594, 589) | ✅ |
| v1.0.x: every AI launches child agents on any of its harness's models at any effort it chooses, default medium; Claude and Codex by a medium default and a startup line, Grok by effort (one model, Grok 4.7), Muse by a generated worker type per model and effort; Antigravity only by agy's tiers until agy names models (the owner, 2026-12-18; Emma asked for Helium) | ❌ |
| complete | 87% |

[Source data](roadmap.sexp)

<!-- nova-work:friends-asked:end -->


## Swap, handover and supervision: low findings left

What the 2026-11-30 audit left of the swap's low findings, each checked on main.

<!-- nova-work:swap-lows:start -->

| feature | done |
|---|:---:|
| SWAP-9: hash the target on a worker so the server can answer the swap request and keep serving while it checks the build | ✅ |
| SWAP-11 (a suspicion): a refused swap goes back with --swap-back from points after the image swapped to has opened and replayed the store (a socket answered by another server, a lock held); whether that replay can write anything the build gone back to cannot read is not settled; check it, and refuse before the replay if it can | ❌ |
| SWAP-19: a full disk or a failed store ends the server with exit 1, which the supervisor counts as the build crashing, so a good build is rolled back and shunned for a fault of the machine; a distinct exit for a failed store, not counted as a crash, with Supervision.tla's Reap taking it | ❌ |
| complete | 33% |

[Source data](roadmap.sexp)

<!-- nova-work:swap-lows:end -->

## The server runs before anyone logs in

The server, and only the server, starts at boot with nobody logged in, on macOS, Linux and Windows, so a reboot needs no auto-login (Glenn, 2026-12-08: "My computer would be more secure and convenient to use."). For v1 and v2. The rows are what is known to be in the way; the layers are settled with him before anything is built. Carried from v1's roadmap (v1 #1162, #1163).

<!-- nova-work:before-login:start -->

| feature | done |
|---|:---:|
| The server starts at boot with nobody logged in, as the person's own user and never as root: on macOS a launch daemon in place of the launch agent of the login session (`com.nova.service.nexus-server` in gui/<uid> today), on Linux a system unit or a lingering user unit; setup writes it, and auto-login can then be turned off | ❌ |
| Nothing the server, a driver or an AI needs at start may depend on the login keychain, which is locked until the person logs in (docs/builds.md: a server outside the login session gives every AI a session where gh and keychain reads fail): list every read of it, and move each into nexus's own store, readable at boot | ❌ |
| `nexus-server install` and the supervisor confirm SERVING under the boot job; the confirm step's "in the login session (keychain readable)" check goes once nothing reads the keychain, and a server found in a login session is moved to the boot job by the same install | ❌ |
| The window is the only part that waits for a login: it connects to the server already running, the AIs have been working since boot, and anything that needs the person's screen (a browser sign-in, a code card) waits and says so instead of failing | ✅ |
| Glenn keeps FileVault off on the Studio (2026-12-08: "i leave this off because I need the studio to automatically reboot if power is lost and restored"), and that case, a power loss with nobody there, is the one this roadmap serves first. For a person who does turn it on: with FileVault on, macOS starts nothing until the disk is unlocked at the boot screen, so a boot job can start only after that unlock; say so in docs/setup.md, with the planned-restart form that carries the unlock across one reboot (`fdesetup authrestart`), and measure it rather than assume it | ❌ |
| The same on every platform a server runs on, macOS, Linux and Windows (Glenn, 2026-12-08: "Similarly, on windows and linux it must do the same."), and the server only ("This applies only to the nexus server, obviously."): on Windows the server, which runs in WSL2 today, is started at boot by a service or a startup task with nobody signed in; each platform is proved by a reboot with auto-login off, then an AI answering a bus message before anyone logs in | ❌ |
| v2's core is built this way from its first layer: a boot service with its own store, no login session assumed anywhere | ❌ |
| complete | 14% |

[Source data](roadmap.sexp)

<!-- nova-work:before-login:end -->

## Platforms: Windows parked; iOS, iPad and Android resumed

Windows is parked until nexus is feature complete on macOS (Glenn, 2026-11-30). iOS, iPad and Android are worked again (Glenn, 2026-12-03: "continue now on other platforms catching up"). The server runs on macOS and Linux; the clients are macOS, Linux, iOS, iPad and Android. The Apple Watch talks to your AIs by voice and relays through the iPhone (docs/watch.md); the iPhone and iPad app is one universal app (docs/ios.md); the Windows window reaches nexus-server inside WSL2.

<!-- nova-work:parked:start -->

| feature | done |
|---|:---:|
| Watch 1. The voice turn: hold to talk, the AI named first ("Hey Rowan, ...") or with no name the first AI in the server's list, the reply spoken; every refusal said and shown; locked (not on the wrist since the passcode), it neither listens nor reads a reply | ✅ |
| Watch 2. The relay to the phone: the watch's prompts reach the server once, through restarts of either end, and a phone app not unlocked since it slept refuses the watch, saying so | ✅ |
| Watch 3. The watchOS app: SwiftUI over the C++ core, built for the simulator and a watch in CI, driven end to end in the simulator to an AI on a test server and back | ✅ |
| Watch 4. The iPhone's side of the relay: WatchConnectivity to the nexus iPhone app (the watch's only route to the server, with the phone lock enforced there), its link to nexus-server and its recognizer (later) | ❌ |
| Watch 5. On a real paired watch: signed with the team, installed, and the owner's check and the microphone tried on the wrist (later) | ❌ |
| Watch depth: live, not latched, wrist and lock state: nothing is spoken while locked, including cues and notices (NexusWatchApp.swift:16-20, Client.swift:94-120) (later) | ❌ |
| Watch depth: a core timeout on Listening, so a voice turn that hears nothing ends (voice_turn.cpp:263) (later) | ❌ |
| Watch depth: two prompts to the same AI lose the first reply: keep both (relay.cpp:483, 414-419) | ✅ |
| Watch depth: persist across restarts: the relay's events_ and awaits_ over a phone restart (relay.h:225,232); epoch_ and ack_ over a watch restart (relay.cpp:282-292); unapplied_ so lost prompts are told (nexus_watch.cpp:46) (later) | ❌ |
| Watch depth: Mac relay host: a per-launch token and a Content-Type check on every request (watch/host/main.swift:134-171) (later) | ❌ |
| Watch depth: a frame from another watch id must not reset state, nor be accepted while locked (relay.cpp:335-348) (later) | ❌ |
| Watch depth: extend Relay.tla and relay_walk to the lock, events and replies, audio, a watch switch and an unknown AI; three review plants escaped (relay.cpp:452, 360, 272) (later) | ❌ |
| Watch depth: speak recorder failures aloud, and validate the audio format; the model tests are too slow under load (later) | ❌ |
| Watch depth: a fleet Mac with Xcode (mini-m5) for the nightly speech test (later) | ❌ |
| Android client (tablet first, then phone): the iOS client's sources with the in-app ssh (libssh2 over OpenSSL 3.5, mlkem768x25519-sha256 only), in layers bottom up: L0 the core builds for arm64-v8a with NDK r30 at API 33 and its unit tests run in CI; L1 the link and the device key, proven against an sshd that allows only the post-quantum exchange; L2 one frame on a tablet over a Prax Android backend (window, input, Vulkan surface, fonts) in a NativeActivity APK; L3 touch, finger scroll shared with iOS, the soft keyboard with a real IME, the keyboard cover; L4 sound (AAudio), pause, resume and reconnect, modelled; L5 the tablet form shared with iPad; L6 the phone form shared with iPhone; L7 release | ❌ |
| On Android a tapped link opens in the device's browser through a browsable view intent, and a link no browser takes is logged by length only (v1 #870) | ❌ |
| Android: held messages and drafts survive a quit, a crash, a kill and the system ending the app, as on the desktop and iOS: every kept file of the client home read and saved by the one keeper all three windows call (src/client_home_keep.h), never by an entry point | ✅ |
| Android: the window's sound cues, as on every client: the shared voice (src/ui_sounds.h) over an AAudio playback stream of the system's own sounds, so its volume and silent modes apply; libnexus.so checked for the voice after every link | ✅ |
| iOS client (one universal app for iPhone and iPad), what is left: the phone's own form (a menu of tabs) and voice in and out; it already builds, draws and links in the simulator and on an iPad (docs/ios.md, tests/ios) (later) | ❌ |
| iPhone depth: a TLA+ layout model and trace check for the momentum list scroll (finger_scroll), as the rules for index arithmetic ask (later) | ✅ |
| iOS lock depth: a trace check binding the iOS lock glue to ClientLock.tla, so the lock the phone shows is the lock the model proves (later) | ❌ |
| iPhone and iPad: full-width conversation bubbles and warnings on both phones and tablets (later) | ❌ |
| Windows: the native window (Prax's Win32 backend) reaches nexus-server inside WSL2 through the window's link run there, nexus-link-relay, over the relay's standard input and output (mosh's transport does not run natively on Windows), with a functional test across that boundary in CI (wsl2-link on captain runs the window's port through WSL interop); its terminal tabs are WSL2 shells in the WSL2 home directory, never cmd or PowerShell | ✅ |
| Windows depth: hold actions until the relay's Hello is read and the phase is running (wantsWrite, relay_life.cpp:197; the model's Write requires running plus a witness), so a missing or mismatched relay cannot swallow sign-in steps and secrets (later) | ✅ |
| Windows depth: start wsl.exe with PROC_THREAD_ATTRIBUTE_HANDLE_LIST (relay_port_win.cpp:136) so it does not inherit the pipes of other child processes (later) | ❌ |
| Windows depth: one relay at a time holds for wsl.exe, not for the Linux relay; fix the comments and OneRelay to say so, and bind the port's real check in the trace, which relay_walk.cpp:204 re-implements (later) | ❌ |
| Windows depth: close the trace binding gaps (ten of seventeen review plants escaped the trace): constrain ranWell by the relay's run time (RelayLife.tla:171); model the tells as a sequence with a no-repeat invariant; unit tests for the acked_+1 re-cut, acked going down, and ended() after stop(); widen the CI seeds (later) | ❌ |
| Windows depth: a watchdog for a hung relay; keep the NEXUS_WSL_RELAY test hook out of shipping builds; show a notice when history requests are dropped; show a bubble for a message sent when nextAction()==0 (frame_host.cpp:779-783) (later) | ❌ |
| iOS depth: four findings from the 2026-11-30 audit, parked with the platform and not fixed: the in-app ssh's host key pinning, the test gate, and where and how the device's ssh key is kept (one task each) (later) | ❌ |
| Bring Windows, iOS and watch back to per-pull-request CI and main pushes once nexus is feature complete on macOS, not right after the first release (Glenn, 2026-11-30: "Please punt on all platforms for the moment. We focus on releasing first with MacOS only."); parked to by-hand runs in ci.yml, ios.yml and cache-warm.yml, each job back inside the 2 minutes before it gates (docs/ci-tiers.md "Parked platforms"). The macOS app and the Linux server are always supported and never parked. (later) | ❌ |
| Windows: windows.yml back on every pull request inside its 2 minutes, warm on captain; the shaders no longer rebuild (#822), and the tests' first run after a link takes 35 to 57 s | ❌ |
| complete | 29% |

[Source data](roadmap.sexp)

<!-- nova-work:parked:end -->

## Apple Watch, voice first

Talk with your AIs while you are about: from the wrist, pick one of the AIs the server runs, any harness and any model, or carry on with the last one; speak, and hear the reply through the watch or AirPods. The watch relays through the nexus iPhone app. Its layers, bottom up:

<!-- nova-work:watch-voice:start -->

| feature | done |
|---|:---:|
| W0. The watch's CI unparked inside 2 minutes: the core's unit tests and the simulator and device builds on pull requests that touch the watch or the voice, the speech test nightly on a fleet Mac that is not the studio; the watch app declared a dependent companion of the iPhone app | ❌ |
| W1. The shared voice core and carrying on: replies spoken through the phone's speakable(), voice_names through the relay, a prompt sent to the AI's most recently active session rather than its first, the AI talked to last kept across launches; Relay.tla extended with a reversed witness | ❌ |
| W2. The audio route: the watch's mic and speaker or AirPods and any Bluetooth headset (HFP input), modelled in AudioRoute.tla: a headset that drops pauses a reply and never moves it to the open speaker by itself, words heard before a drop are kept, the mic never opens over speech; bound by a trace check | ❌ |
| W3. The iPhone's side of the relay: WatchConnectivity in the nexus iPhone app, the relay over the app's own link, the on-device recognizer, the background wake, the watch app embedded in the iPhone app; Relay.tla extended with the phone app's background life; end to end in paired simulators | ❌ |
| W4. The wrist: one AI shown large, the Digital Crown through the server's AIs, press or double tap to talk, a long press for a new conversation, ready, listening, thinking and speaking with a haptic on each, a headset mark, open on iPhone; no transcript; still-frame tests | ❌ |
| W5. Starting points: a Smart Stack widget and complication, a control, a Siri phrase (talk to nexus) and the Action button through a Shortcut, each opening the app ready to listen | ❌ |
| W6. On a real paired watch with AirPods: signed with the team, installed with the iPhone app, and measured: the message size limit, the phone's background time per wake, time to the first spoken word, wrist down while thinking and speaking, the stem press, a Siri start (later) | ❌ |
| W7. A reply-ready tap while the wrist is down, through Apple's push service, spoken once whichever of push and fetch comes first (needs the owner: a push key) (later) | ❌ |
| W8. The watch app released inside the iPhone app (needs the owner: App Store and the release) (later) | ❌ |
| complete | 0% |

[Source data](roadmap.sexp)

<!-- nova-work:watch-voice:end -->
