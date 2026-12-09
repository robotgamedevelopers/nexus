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
| `hosts` | every registry machine: name, address, online now (tailscale, 30 s cache), os, arch, cores, memory, roles, whether this AI may run work there by `nexus_ssh` and by `nexus_agent` (and whether its own login is provisioned there), and a policy line from the note |
| `host` | one machine in full, with the harness CLIs the AI's own login there finds (asked over ssh, cached 10 minutes) |
| `spawn` | a child: `harness`, `model`, `effort`, `prompt`, `host` (`server` or a machine's name), `cwd`, optional `account` and `limitSeconds` (counted from spawn) |
| `status` | its state and the resolved lines |
| `result` | its final answer, its output (last 512 KB) and stderr (last 16 KB), in the answer; nothing is written into the AI's home |
| `cancel` | ends it; status says cancelled once its processes are ended and its private home removed |
| `list` | this AI's children |

## Where each harness runs

| harness | server | fleet machine | why |
| --- | --- | --- | --- |
| claude | yes | yes, as `nxa-<ai>` | `claude -p --model --effort`; the child needs one access token |
| codex | yes | yes, as `nxa-<ai>` | `codex exec -m -c model_reasoning_effort`; one login file |
| muse | yes | yes, as `nxa-<ai>` | `muse exec --model --reasoning-effort`; one login file |
| grok | yes | refused | its CLI is not on the fleet's machines, and nexus runs it only in its audited, walled launch on the server |
| antigravity | yes | refused | the same |

A machine whose registry note says "managed host only" or "never work" (any case, hyphens or spaces) takes no child;
nor does one with a policy paragraph in its note (the macbook: reserved for inky), which still takes `nexus_ssh`. The
registry has no structured field for this: nova-config's schema is the pinned nova-tools one
(`tools/toolkit/assets/schema.sql`), so a `work: never|ssh-only|any` field waits on nova-tools.

## The AI's own login on a fleet machine

A child on a fleet machine runs as `nxa-<ai>`, an unprivileged login of the AI's own there with a 0700 home, reached
with nexus's own key (`~/.nexus/server/fleet-agent/id_ed25519`, authorized with `restrict`). `nexus_ssh` lands as
another login (`nova`), which every AI's commands share and which can read neither these homes nor these processes.
There is no sudo rule: one that let `nova` become `nxa-<ai>` would let every `nexus_ssh` command do the same. A machine
without the AI's login is refused, saying so, and `hosts` shows it. `tools/fleet/nexus-agent-users.yml` makes the key
and the logins (and, when asked, installs the Claude CLI for each), run with Glenn's yes on the machines `hosts` lists
as taking children.

## Credentials

- The supervisor reads the credential; the tool call never does, and it is never an argument, a log line, the run's
  record or state, or anything the AI reads.
- Claude: the account's current access token (the credential broker's `access`, asked again while a renewal is due, as
  the Claude driver asks; or a legacy account's `oauth-token`), written into the private home and deleted by the run
  script before the CLI starts, which gets it as `CLAUDE_CODE_OAUTH_TOKEN`. No refresh token leaves the server.
- Codex, Muse, Grok, Antigravity: the account's login file cut to an allowlist of the fields its CLI needs
  (`agent_run.ALLOWED`); every other string, every refresh-like field and every API key among them, is blanked. No
  long-lived secret leaves the account's home, and the child can never rotate, and so invalidate, the login the AI's
  own sessions use. A run that outlives its access token ends failed, in its own words.
- The private home: a fresh directory, mode 0700 under a 0700 base, written with umask 077 (on the server under
  `~/.nexus/server/agents/<ai>/homes/`, on a machine `~nxa-<ai>/.nexus-agents/<id>`).
- Every process of the run is ended at every end, and never by a pid the child could choose: the run script keeps
  the child's pid and start time in a control directory (on the server the run's own directory, outside the child's
  wall; on a machine beside the home, where any kill runs as the AI's own login and reaches only its processes); a pid
  not above 1, or now another process, is not used. From it the cleanup ends the child's session (Linux) or process
  group (macOS) and all its descendants; on Linux also every process carrying the run's marker `NEXUS_AGENT_RUN=<id>`
  wherever it went; on a machine the AI's last run there ends every process left under its login.
- Removed at every end: exit, error, cancel and the run's limit by the supervisor's `finally`. The supervisor holds the
  run's lock (flock) for its whole life; a run whose lock is free has none, and the sweeper every driver runs at its
  start and every ten minutes (and a status call, in the background) cleans it. A run is shown done only once the
  cleanup worked, and done is final: no later write changes it.
- Redaction: every value of the credential (the whole, and each string of 16 or more characters in it) is replaced by
  `[redacted]` in everything the run writes.
- ssh: nexus's own config (`ssh -F`): the fleet's generated host file for known hosts, then one named key,
  `IdentitiesOnly yes`, `IdentityAgent none`, no forwarding of any kind, batch mode; no `SSH_AUTH_SOCK` in its
  environment. `nexus_ssh` uses the same with the fleet key (`~/.nexus/server/fleet-ssh/key` names it, else the one the
  login's ssh resolves for the machine); `nexus_agent` with its own key.
- A non-admin AI uses only the accounts ais.json grants it; the admin may name any account of the server. A non-admin
  AI's child on the server works in a folder of plain characters inside the AI's own home or tmp, runs inside
  `nexus-sandbox` with the outer wall set (`NEXUS_WALL_WRITE` and `NEXUS_WALL_READ`: the AI's places, the private home,
  the CLI's folder), so a link swapped in for its folder after spawn is refused by the wall, and the supervisor checks
  the folder's real path again right before the start; with no `nexus-sandbox` in the build, it is refused.
- Every file of a run on the server is opened component by component with `O_NOFOLLOW` (`openat`), new ones with
  `O_EXCL`; nothing is written into the AI's home.

What remains: on a macOS server, a walled child's process that leaves both its process group and its parent's tree
(setsid, then a double fork) is not found by the cleanup, since macOS shows no other process's environment; it stays
inside its wall, its private home is gone, and its environment holds a short-lived access token with no refresh
token. On a macOS fleet machine the AI's last run there ends it.

## The lifecycle

`models/AgentRun.tla`: starting, running, cleaning, done, with an outcome of finished, failed, cancelled or timed-out;
the supervisor can die, the launch can fail, the child can forge a pid in its home and leave descendants, and the
machine can be out of reach at any step. TLC, two runs: `TypeOK`, `DoneMeansClean` (no credential in a file or a
process of a done run), `CredMeansPlaced`, `DoneHasOutcome`, `NoForeignKill` hold, and `DoneIsFinal` and every started
run ending done (`EveryRunEnds`). Reversed witnesses, each rejected: `WAgentRunCancelSkipsClean` (a cancel without its
cleanup), `WAgentRunForgedPid` (a cleanup that read the child's own pid file), `WAgentRunLateSave` (a late save that
moved a run out of done). `tests/driver/CMakeLists.txt` `tlc_agent_run_`, shard `agent-run`.
