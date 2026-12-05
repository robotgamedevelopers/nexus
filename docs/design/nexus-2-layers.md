# nexus 2: the application and scripting layers, bottom up

Status: **proposed, to be settled with Glenn.** Drafted 2026-12-04 on `v2`, beside the settled core list in
[nexus-2.md](nexus-2.md). Each layer stands only on the layers below it (and on core's layer 6, the interface); each
is secured before the next starts, by the same bar as core: a TLA+ model bound to the code by trace checks in CI,
reversed witnesses, a layout model where it does index arithmetic, tests on a real store including every refusal, a
second reader's probes, then locked with Glenn. Line estimates are non-blank lines of the layer's own code at 2.0.

Scope (Glenn, 2026-12-04): "We do our whole security roadmap, in v2." / "nexus becomes secure. v2." / "plus the whole
integration of nova-tools/nova-sprint, reimplemented from scratch inside application layer and scripting layer (with
as much in scripting layer as we can get away with)". Also in 2.0: per-AI Unix users, each AI launched as its user,
the wall blocking an AI's own ssh and shell, and an MCP ssh tool that logs in as the calling AI with its own key.

## Application layer (C++ on Prax)

| # | layer | owns | lines |
|---|---|---|---|
| A1 | Application runtime | `application.dylib` for both sides (`app server`, `app window`); core interface client (hello, ready, heartbeat, handover, channels, process requests); the manifest (interface major.minor, record versions read); `build_unit_app_inputs` | 1,500 |
| A2 | Store | journal, snapshot, versioned records with history, additive-only record changes, **transactions over several records**, watches; replaces PostgreSQL and Redis | 4,500 |
| A3 | Vault | the C++ vault reading today's vaults, post-quantum recipients only, one seat per AI, per-AI ssh and signing keys minted into it, a seat mismatch fails loudly with the fix, secrets handed over by name only, key shapes redacted from tool results | 3,000 |
| A4 | AI users | a Unix user per AI: the first AI is the admin seat, nexus creates every other AI's user; one privileged verb adds a user and runs a program as it; the server launches each AI as its user | 1,500 |
| A5 | Wall | per-AI and per-child sandbox (Seatbelt, Landlock): own home and tmp only, no ssh program, keys, agent socket or credential helpers, no shell outside the wall; egress allow-list; push guard; no secret in env or argv | 3,000 |
| A6 | Jobs and timers | programs run in a wall as held processes (core layer 5), exit status, logs, cancel; timers and ticks; the ledger of owned work; reserve slots (nova-reserve); one audit log | 2,000 |
| A7 | Broker and MCP host | the MCP server and tool registry; **`nexus_ssh` as the calling AI with its own key** (exec, put, get, long jobs), onward hops as itself; GitHub through one central login config; policy per AI and per child; every call audited | 3,500 |
| A8 | Drivers and sessions | the Claude driver and the Codex, Antigravity, Grok and Muse drivers in C++, sessions, wake, AI memory, vendor CLIs kept up to date | 7,000 |
| A9 | Bus | named inboxes, durable delivery with receipts and send times, wake through A8, a secret scan on every message; replaces nova-bus and hooks | 2,500 |
| A10 | Sync | records to the window over core's channels, handover state, the window's copy of the store | 12,000 |
| A11 | Window application | the Prax shell, tab strip and groups, AI and terminal tabs, the view kit dashboards and new apps are drawn with, client lock | 30,000 |
| A12 | Work edges | git (clone, branch, push), the forge (PR, CI status, merge), a headless application server on each bench running dealt work, the plays runner | 3,000 |
| A13 | Starlark host | starlark-rust in both hosts; the capability API below; bounded steps and time; trace events for TLC; live reload, last good, under 100 ms save to screen | 3,000 |

## Scripting layer (Starlark)

| # | layer | owns | lines |
|---|---|---|---|
| S1 | Prelude | the standard library, record schemas, each file's own tests run before it goes live, trace helpers, `nexus-config` values and pins | 800 |
| S2 | Policy | credentials, the wall per AI and per child, which hosts and logins each AI's `nexus_ssh` and GitHub calls may use, fleet hooks (today's `src/policy`) | 1,200 |
| S3 | Views | tabs, groups, views, keys and dashboard widgets as descriptions A11 draws | 1,500 |
| S4 | Small tools | nova-cairn, nova-roadmap (render, check), reserve policy, bus roles and routing, quiet peer turns | 2,000 |
| S5 | Fleet records | nova-config: machines, services, AI friends, models as records with history; the inventory the plays read; rented machines with their return date | 1,500 |
| S6 | Fleet orchestration | nova-fleet's verbs: checks, plays through A12's runner or `nexus_ssh` exec, teardown, spend report | 2,500 |
| S7 | Card machine | nova-sprint's cards: needs, deal, take, finish, read, judge, hold, drop, replace, rows and widths, epochs; each transition one store transaction | 4,000 |
| S8 | Sprint run | the run tick (deal, read, land), streams, gates, the merge queue and promotion, the sprint policy (today `default.star`), the worker playbook | 3,500 |
| S9 | Sprint surface | the verbs as MCP tools, `next` and `check`, the dashboard tab | 2,000 |

## What the scripting layer needs from the application layer

| capability | from | for |
|---|---|---|
| records with schemas, transactions over several records with retry on conflict, watches | A2 | the card machine, fleet records, cairn, every live edit |
| secrets by name, handed into a job or broker call, never as bytes | A3 | plays, forge calls, workers |
| the caller's identity (which AI, which child) | A4 | policy, audit, sprint rows |
| jobs (a program in a wall, its exit and logs, cancel), timers and ticks | A5, A6 | the run tick, checks, reserve, plays |
| `nexus_ssh` exec, put, get and jobs as an AI; GitHub calls | A7 | fleet orchestration, workers |
| send, subscribe, receipts | A9 | deals, nudges, bus routing |
| view descriptions and dashboard widgets | A11 | views, the dashboard |
| git, forge, bench workers, the plays runner | A12 | landing, workers, fleet |
| trace events, step and time bounds; a long operation is a job, never a blocking call | A13 | TLC trace checks, safety |

## Where nova-tools and nova-sprint land

Biased to Starlark: C++ only where a capability runs programs, holds secrets, or must be fast and walled.

| today | Starlark | C++ underneath |
|---|---|---|
| nova-cairn, nova-roadmap | S4, all of it | A2 records, A12 reads files from a work tree |
| nova-reserve | S4 policy | A6 slots |
| nova-bus | S4 roles and routing | A9 delivery; hooks dropped (A8 wakes) |
| nova-config | S5, all of it | A2 records with history |
| nova-fleet | S6 verbs and checks | A7 exec, A12 plays runner |
| nova-sandbox, nova-secrets | S2 policy only | A5 wall, A3 vault |
| nova-worker | S8 playbook | A12 headless bench server |
| nova-sprint | S7 to S9: cards, run, landing, policy, verbs, dashboard | A2 transactions, A6 ticks, A12 git and forge |
| services (run, dashboard, workers) | | A6 jobs and timers; PostgreSQL and Redis gone |

## Layer by layer

**A1 Runtime.** What core supervises: one library, two processes, speaking core's interface and nothing else.

**A2 Store.** The sprint lives on PostgreSQL transactions today, so transactions over several records come here,
before anything that needs them; with them PostgreSQL and Redis leave the fleet's critical path. Modelled as
`Store.tla` and `CardMachine.tla` are in nova-sprint today.

**A3 Vault.** Security rows `secrets/pq-rekey`, `secrets/no-env-print` (redaction), `identity/id-keys`,
`identity/id-studio-seat` land here. Per-AI keys are minted into the AI's seat and never leave A3 and A7.

**A4 AI users.** The first AI added is the admin seat (`identity2/id-main-seat`: the main session is not walled); every
other AI gets a non-admin user that nexus creates. Creating a user and running as one needs privilege: one verb of the
one program, allowed by a sudoers (Linux) or authorization (macOS) rule naming only that verb. Core holds the process
the verb becomes, so core needs no change. Windows is later.

**A5 Wall.** `fleet-workers/fw-wall`, `fw-env`, `fw-egress`, `identity/id-children`, `practice/push-guard`. The AI's
shell has no `ssh` and nothing to authenticate with: ssh is A7's.

**A6 Jobs.** Today's services become jobs and timers of the application server (the sprint's run, dashboard and
workers). `fleet-workers/fw-audit` starts here: one audit log every layer above writes.

**A7 Broker.** The MCP ssh tool: the broker logs in to the AI's own login on a fleet host with that AI's key from A3,
holding it in the broker only; onward hops go as the same AI (the fleet's sshd allows forwarding only for AI logins,
`identity2/id-no-forwarding`, a fleet item). Keys load by access domain, taken from the calling session's workspace org and never from an argument: a robotgamedevelopers workspace loads only the AI's robot key, a mas-bandwidth one its robot and mas keys (mas may read robot, never the reverse), anything unknown or mixed is robot; each call logs its domain and the key names. Also `identity2/id-remote-exec`, `github/nexus-own-login`,
`fleet-workers/fw-no-keys`.

**A8 Drivers.** The Node and Python drivers rewritten in C++ (already in nexus 2). An AI is woken by its driver, so
nova-bus hooks are dropped.

**A9 Bus.** nova-bus in C++ over A2, with A8 for wake; `secrets/scanner` runs on every message.

**A10 Sync, A11 Window application.** Today's sync and window code behind the interface; the client lock stays
(`practice/nexus-lock`). A11 gives the view kit that S3 and the dashboard describe into, so a new app or dashboard is
mostly Starlark.

**A12 Work edges.** What must be C++ because it runs programs and holds credentials: git, the forge, the bench's
headless server running a dealt card in a wall (`fleet-workers/fw-user`, `fw-isolation`), and the plays runner
(Ansible as an external program, if Glenn keeps it; nexus-2.md open question 9). Our own pinned tools by exact path
(`fleet-workers/fw-tools-pinned`). On machines serving both orgs, jobs run as per-domain CI, cache and worker users, and clones go through the domain's git cache (home lab, per fleet machine, S3 bundles on AWS spot); the servers, users and caches are fleet work, owned elsewhere.

**A13 Starlark host.** Everything above is reached through this one API; the `What Starlark can reach` limit in
nexus-2.md holds: no file system, network, processes or secret bytes directly, only these named, walled, audited calls.

**S1 to S4.** The small, pure parts first: config, policy, views, then tools that are only data (cairn notes become
records; roadmap is a data transform over files A12 reads from a work tree).

**S5, S6 Fleet.** nova-config and nova-fleet from scratch: records here, programs run through A12 and A7.

**S7 to S9 Sprint.** nova-sprint from scratch, keeping what v1 taught, not ported line by line. Every state machine
(card states, judgements, hooks and rows, the run, landing and the merge queue, setup) gets its TLA+ module first,
and the Starlark emits trace events through A13 that TLC checks per PR, as `CardMachineTrace.tla` does today.

## One thing, not repeated (audit, 2026-12-04)

Glenn, 2026-12-04: "What else should be one thing, and not repeated?" and "I have no problem if we defer the cleanup of
UI repeats to v2, as long as we capture them now and put in roadmap." Each repeat found in 1.x is a roadmap row
`v2-one-*` (task `t-v2-one-*`, its sites and config shape in the note), owned by the layer that makes it one thing:

- **Core layer 1 (platform):** one Apple notification centre and one click queue (`apple-notify`); beside it, CMake
  configure presets for CI (`presets`).
- **A8:** the driver twins end with the drivers in C++: result cap, house, memory, account, nova, tool check (`driver-twins`).
- **A11:** one anchored list menu with one gesture in two modes (`list-menu`); named surface styles in the view kit
  (`surfaces`); one client home load for every platform (`client-home`); one offscreen window test rig (`window-rig`).
- **A13:** one walk harness and trace writer, the shape Starlark trace events take (`walk-harness`).
- **S3:** one slash-command table read by both policies and switched on by op in C++ (`commands`); every person-facing
  sentence in `ui_text` (`ui-text`); every key through the bindings table (`bindings`); the menus' rows and the surface
  names are declared here.

The modals become one modal function with each modal a Starlark declaration (in progress on 1.x, 2026-12-04).

## For Glenn

1. **The two lists**, to settle as core's was.
2. **Core layer 4 and `pqc/pq-mosh`.** The security roadmap asks the link to move to AES-256 and a hybrid ML-KEM key
   exchange; the settled core list has AES-128-OCB. Recommendation: AES-256 under the same vendored OCB (BearSSL's
   `aes_ct64` takes 256-bit keys), the key carried by the ssh bootstrap, which runs `mlkem768x25519` once the fleet's
   ssh is post-quantum. It changes a settled core layer, so it is yours.
