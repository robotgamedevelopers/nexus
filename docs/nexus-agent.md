# nexus_agent: child agents anywhere on the fleet, and the fleet walk

Glenn, 2026-12-09: "Make sure that all AIs on all harnesses are able to launch child agent models via nexus, anywhere
on our fleet (via ssh), in addition to their own ways to launch child agents provided by their harnesses. Make it
consistent, an option if AIs choose to use it." And: "Make sure that all AIs can easily walk the fleet, get the name of
each machine etc." And: "And then ssh to that machine by name."

`nexus_agent` is one tool for every AI on every harness (Claude, Codex, Muse, Antigravity, Grok), from one
implementation: `drivers/rpc/nexus_rpc/agent_tool.py` (the tool), `agent_run.py` (the run's supervisor),
`fleet_walk.py` (the walk). The RPC drivers serve it in process beside `nexus_ssh`; the Claude driver runs
`agent_tool.py mcp-call` once per call (`drivers/claude/src/broker.ts` `agentTool`), for the admin too. Its manual, for
an AI: `nexus_tools {"action":"help","tool":"agent"}` (`tools/toolkit/native.go`).

## Why

A harness's own sub-agents resolve their model and effort by the harness's rules, and an AI cannot always see the
result (Aurora's Muse children ran another model than she asked, 2026-12-09). `nexus_agent spawn` takes the harness,
model and effort explicitly, resolves each against what nexus knows (ais.json's grants, accounts.json, the account's
model catalog its own sessions keep in `~/.nexus/server/catalogs/accounts/<account>/`), refuses what it cannot resolve
exactly, and says what it resolved in the receipt and in every `status`, with the model the harness itself reported
in its output and a warning when that is not the one asked.

## Actions

| action | what |
| --- | --- |
| `hosts` | every registry machine: name, address, online now (tailscale, 30 s cache), os, arch, cores, memory, roles, whether this AI may run work there by `nexus_ssh` and by `nexus_agent`, and a policy line from the note |
| `host` | one machine in full, with the harness CLIs installed there (asked over ssh, cached 10 minutes) |
| `spawn` | a child: `harness`, `model`, `effort`, `prompt`, `host` (`server` or a machine's name), `cwd`, optional `account` and `limitSeconds` |
| `status` | its state and the resolved lines |
| `result` | its final answer, and its output copied into the AI's home (`.nexus-agents/<id>/`) |
| `cancel` | ends it; status says cancelled once its private home is removed |
| `list` | this AI's children |

## Where each harness runs

| harness | server | fleet machine | why |
| --- | --- | --- | --- |
| claude | yes | yes | `claude -p --model --effort`; the child needs one access token |
| codex | yes | yes | `codex exec -m -c model_reasoning_effort`; one login file |
| muse | yes | yes | `muse exec --model --reasoning-effort`; one login file |
| grok | yes | refused | its CLI is not on the fleet's machines, and nexus runs it only in its audited, walled launch on the server |
| antigravity | yes | refused | the same |

A machine whose registry note says "managed host only" or "never work" takes no child; nor does one with a POLICY in its
note (the macbook: reserved for inky), which still takes `nexus_ssh`. The policy is the registry's, read from the note,
never a list of names in the code.

## Credentials

- The supervisor reads the credential; the tool call never does, and it is never an argument, a log line, the run's
  record or state, or anything the AI reads.
- Claude: the account's current access token (the credential broker's `access`, asked again while a renewal is due, as
  the Claude driver asks; or a legacy account's `oauth-token`), written into the private home and deleted by the run
  script before the CLI starts, which gets it as `CLAUDE_CODE_OAUTH_TOKEN`. No refresh token leaves the server.
- Codex, Muse, Grok, Antigravity: the account's login file, copied with every refresh token blanked. No long-lived secret
  leaves the account's home, and the child can never rotate, and so invalidate, the login the AI's own sessions use. A
  run that outlives its access token ends failed, in its own words.
- The private home: a fresh directory, mode 0700 under a 0700 base, written with umask 077 (on the server under
  `~/.nexus/server/agents/<ai>/homes/`, on a machine `~/.nexus-agents/<id>`). It is removed at every end: exit, error,
  cancel and the run's limit by the supervisor's `finally`, and, for a supervisor that died or a machine that was out
  of reach, by the next `status`. A run is shown done only once the removal worked (`models/AgentRun.tla`,
  `DoneMeansClean`).
- Redaction: every value of the credential (the whole, and each string of 16 or more characters in it) is replaced by
  `[redacted]` in everything the run writes.
- ssh: as `nexus_ssh` (BatchMode, `ForwardAgent=no`, `ClearAllForwardings=yes`), with the registry's address and user,
  and no `SSH_AUTH_SOCK` in its environment: the server login's own fleet key, never an agent.
- A non-admin AI uses only the accounts ais.json grants it; the admin may name any account of the server. A non-admin
  AI's child on the server works inside the AI's own home or tmp and runs inside `nexus-sandbox`, writing only its
  folder and its private home; with no `nexus-sandbox` in the build, it is refused.

What remains: on a fleet machine the child runs as that machine's login, as a `nexus_ssh` command does, so another
process of the same login could read its private home while it runs; the access token it would find is short-lived
and carries no refresh token.

## The lifecycle

`models/AgentRun.tla`: starting, running, cleaning, done, with an outcome of finished, failed, cancelled or timed-out;
the supervisor can die and the machine can be out of reach at any step. `DoneMeansClean`, `CredMeansPlaced` and
`DoneHasOutcome` hold, and every started run ends done (`EveryRunEnds`). The reversed witness
`WAgentRunCancelSkipsClean`, a cancel that ends the run without its cleanup, is rejected (`tests/driver/CMakeLists.txt`
`tlc_agent_run_`, shard `agent-run`).
