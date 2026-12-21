# Fleet child placement (v2)

Rowan, 2026-12-20. Design, read against nexus 1.0.76 (d4e62d67). Roadmap: [ROADMAP.md, Fleet child placement](../ROADMAP.md#fleet-child-placement-v2)
(data: the `fleet-placement` area of [roadmap.sexp](../roadmap.sexp)).

**Status: v2 work, deliberately not v1.** Glenn, 2026-12-20: "Let's add this to the v2 roadmap but not doing it now.
I'd rather do the whole work as part of v2." The whole design is built together in v2, layers 1 to 8. There is no
partial v1 step: the "first step" at the end of this page was proposed and is not taken. v1 keeps taking only real bug
fixes.

## Implementation on December 21

The [capacity rules](../../scripts/fleet/hands_capacity.star) and [placement planner](../../scripts/fleet/hands_placement.star) evaluate a supplied snapshot and propose one task and host. [Tests](../../scripts/fleet/hands_placement_test.star) cover capacity, leases, host health, affinity and queue ordering. The server still needs to collect live measurements, reserve slots atomically, dispatch work and recover after a lost host. Running builds over SSH does not exercise those steps.

## The finding that shapes everything: move the hands, keep the minds

A child has two parts. Its **mind** is the harness loop that talks to the model. It is network-bound, and it is the
part that needs the login. Its **hands** are what it runs: shell, builds, tests, file edits. They are the heavy part,
the part that hitches Glenn's window, and they need no login. So nexus places hands on fleet hosts and keeps minds on
the Studio. Remote minds are a late, optional layer, for Claude only.

| Harness | What a child is today | Can its mind move? | Can its hands move? |
|---|---|---|---|
| Claude | in-process sub-agent of the Claude Code process (SDK `query`) | no: it shares the process and the token on fd 3 | yes: a `fleet-worker` agent type with Bash/Read/Edit/Write denied, given placed served tools instead |
| Codex | agent inside the one `codex app-server` (multi_agent) | no: same process, vendor-held login | not as-is: built-in `exec_command` and `apply_patch` act locally. Yes as a **driver-owned batch child**: a separate app-server with built-ins off and placed served tools |
| Grok | `nexus-worker` sub-agent, or a `nexus_child_batch` worker (a separate walled ACP process the driver starts) | no (login, below) | yes: workers have only served tools. `nexus_child_batch` already takes `host` but only shows it as a label, which is a latent false promise |
| Antigravity | `nexus-worker` via `invoke_subagent`, in-process in agy | no | yes: served tools only |
| Muse | `subagent_spawn`, in Muse's process | no | yes: served tools only |

So the mechanism is **placed served tools**: `project_shell`, plus one new `project_file` (read, write, replace) with
one schema in tools.json for every driver, bound per child to a (host, workspace). Every other served tool (bus,
sprint, secrets, github) keeps running on the Studio as now.

## Credentials: none leave the Studio

- Claude: the server holds the grant and renews it (verified-claude.json). The driver hands the access token on fd 3.
- Codex, Grok, Antigravity, Muse: the vendor CLI keeps a rotating refresh token in the AI's private harness home and
  refreshes it itself. A copy on another host is a second refresher. Two refreshers spend one token twice and break
  the login (the 11-30 rule). **So these minds can never run remotely on a copied home.** That holds unless a CLI is
  shown to run access-token-only from a read-only home, which is a per-CLI experiment.
- Hands need no harness credential. The server dials **out** over ssh as the AI's own login on the host, with the AI's
  PQ key, which stays on the Studio (as `nexus_ssh` does today: `pq_ssh_options`, `-F /dev/null`, no agent
  forwarding). Hosts never dial in, so the Studio gains no listening surface. Identity is bound at the transport (the
  ssh key picks the unix user) and never comes from a payload.
- Git: the host holds no git credential (below). `nexus_secrets exec` stays Studio-only.

## Workspace and permissions

- On each eligible host, each AI has its non-sudo unix user (ai-logins, already on amd-1/2/3, hetzner-1/2/3, vision,
  intel, hulk). Under it: `~/nexus-hands/mirrors/<repo>.git` (warm, per AI) and `~/nexus-hands/<task>/` (one worktree
  per task, never shared).
- In: the server pushes the base commit from the Studio into the host mirror over the AI's ssh login.
  Back: the server fetches the task branch `child/<ai>/<task>` at every child commit (checkpoints) and at the end, then
  pushes from the Studio through the existing git broker under the AI's identity. No key or token sits on the host.
- The wall on the host: every hands command runs under `nexus-sandbox` (Landlock + seccomp; the same tools/sandbox
  code). It can write only its worktree, its own tmp and that AI's own ccache. `no_new_privs` means even the admin's
  children cannot sudo (the friend-code-runs-walled rule, as a guard). Network stays open, as the wall does today.
- Never placed on: crash, web, git-*, mail, uptime, models (service-only), the MacBook (Glenn's), or mini-m5 while it
  is reserved.

## Scheduler

- **Capacity.** Slots per host = min(cores / 2, RAM_GB / 4), minus what live load uses: CI runners share these
  hosts, so the scheduler subtracts measured load and never assumes they are idle. A task declares a weight: `light`
  (1 slot) or `heavy` (build or test, 4 slots by default). Policy is Starlark; the C++ keeps only the counting.
- **Health.** Each hands channel sends a heartbeat every 10 s: load, free memory, free disk, runner busy. Three missed
  heartbeats make a host `suspect` (no new placements). Six make it `down`. `draining` is set by hand.
- **Placement policy.** Heavy work goes remote. The Studio is included but light: at most 4 hands slots there, light
  work only, the 64 GB cap and `nice` as now. Affinity: same repo goes to the same host, for a warm mirror and ccache.
  Fair share across AIs, FIFO within an AI. A task with an explicit `host` is honoured or refused with the reason.
  Nothing is ever placed on a full host. `nexus_reserve`'s pool becomes the Studio's view of the same ledger.
- **Visibility.** `who`: each child line gets `@host`. A new `nexus_bus_status hosts` shows, per host: state, slots
  used/total, load, and children by AI. The strip's pip label carries the host. `nexus_health` names lost and stalled
  children.
- **Cancellation.** `/stop` keeps its existing path: the driver ends the child, and the server then kills the remote
  process group by job id. A **lease** is the backstop: hands whose channel has not renewed in 60 s kill themselves
  (Studio crash, partition). The cause is named "parent lost". It is never called a timeout or a failure.
- **Recovery.** Host down mid-task: the task becomes `lost: <host> stopped answering at T`. Its partial work is the last
  fetched checkpoint, on `child/<ai>/<task>`. The AI is woken with both. A task is **never re-run silently** (no double
  side effects): the AI resubmits from the branch, as the Grok ledger's `LOST_NEXT` does now. When a host comes back,
  the server fetches any unfetched worktree and offers it as recovered work. A Studio or server restart ends hands
  through the lease, which matches today's rule that children end with their driver.

## Layer list (bottom-up, each secured before the next)

"Secured" means: a TLA+ model with reversed witnesses, a trace check binding the code, tests, and docs.

1. **Host records and hands logins** (S). Registry fields `ram_gb`, `hands_slots`, `hands: eligible|never`. Each AI's
   non-sudo user on every eligible host. A fleet check that no credential file sits in a hands home. Secured: a
   security-check rule plus a test that a non-admin key reaches no root.
2. **Hands channel** (M-L). A `nexus hands` verb (same single executable, built on the host): one multiplexed ssh
   connection per (AI, host), with run, kill, file ops, heartbeat and lease. The server only dials out. Model
   `HandsChannel.tla`: each call runs at most once, a kill always arrives, an expired lease kills, a call's identity
   is the transport's. Witnesses: double run, orphan after lease, payload identity.
3. **Placed workspaces** (M). Mirror, worktree per task, push in, checkpoint fetch, final push via the broker,
   cleanup only after the final fetch. Model `PlacedWorkspace.tla`: fetched work is never lost, no two tasks share a
   worktree, no cleanup before fetch.
4. **Capacity and health** (M). Heartbeat ingest, slot arithmetic, the host states, Starlark policy. Model
   `HostHealth.tla`: no placement on suspect or down hosts, states follow heartbeats.
5. **Scheduler** (M). Queue, fair share, Studio cap, affinity, exclusions, leases; `nexus_reserve` unified. Model
   `Placement.tla`: never over capacity, the Studio cap holds, excluded hosts are never chosen, no starvation within a
   share.
6. **Child bindings per harness** (L). `nexus_child_batch` for every driver (it generalises Grok's; the Codex batch
   child has built-ins off). Placed tools for Grok, Antigravity and Muse workers. Claude's `fleet-worker` agent type.
   Model `ChildBatch.tla`, which extends GrokChildBatch.
7. **Visibility, cancellation, recovery end to end** (M). `who`, `hosts`, the strip, /stop reaching remote, the
   lost/recovered wake, and a chaos test that kills a host mid-task. Model `ChildRecovery.tla`. Witnesses: silent
   loss, phantom child, a false "failed".
8. *(Deferred)* **Remote Claude minds** (L). The access token goes over the channel on a descriptor; the refresh
   token stays on the Studio; a Linux token wall. Only if hands placement proves not enough.

## Considered and not taken: a partial first step

Not taken (Glenn, 2026-12-20): the whole work is done in v2, so nothing below ships alone. Kept as a record of what
was proposed.

**Make `nexus_child_batch`'s `host` real, for children whose only shell is `project_shell` (Grok batch workers, then
Antigravity and Muse workers).** A placed task's `project_shell` runs through the existing `nexus_ssh` job script as
the AI's own login on vision, intel, hetzner-1/2/3 or amd-1/2/3, under `nexus-sandbox` there. It works in a per-task
worktree that is pushed in from the Studio and fetched back. Slots are a fixed table in Starlark (Studio 4). The `who`
label gets `@host`. A host that dies makes its tasks `lost`, with the last fetched branch.

It does not cover:
- Claude and Codex children, which keep local built-in shells until layer 6.
- Live capacity and health: the caps are static.
- The persistent channel: each call opens ssh, so calls are slower.
- Fair share across AIs.
- The strip and `hosts` views.
- Lease-based cleanup after a Studio crash: an orphaned remote job is swept by the job script's own record instead.
