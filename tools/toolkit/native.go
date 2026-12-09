package main

// nexus's own families: tools with no nova-* command behind them, whose manual is written here, so that nexus_tools
// help finds them as it finds every nova-* family. agent: nexus_agent (drivers/rpc/nexus_rpc/agent_tool.py), the fleet
// walk and child agents with an explicit harness, model and effort anywhere on the fleet (Glenn, 2026-12-09).

var native = map[string]string{
	"agent": agentManual,
}

// nativeLine is each native family's one line in the whole catalog.
var nativeLine = map[string]string{
	"agent": `agent (nexus's own): nexus_agent hosts (walk the fleet), host (one machine), spawn, status, result, cancel, list (child agents); manual: nexus_tools {"action":"help","tool":"agent"}`,
}

const agentManual = `nexus_agent: walk the fleet, and run child agents with an explicit harness, model and effort on the
nexus server or any fleet machine. Every AI has it, on every harness; your harness's own sub-agents keep working as
they do. Use it when you must know, and be able to prove, which model and effort your child runs.

WALK THE FLEET
  nexus_agent {"action":"hosts"}
      Every machine of the fleet's registry: its name (the name to use as host, in nexus_agent and nexus_ssh), its
      tailnet address, online or OFFLINE now (the server's tailscale, cached 30 s), os, arch, cores and memory, roles,
      whether you may run work there through nexus_ssh and through nexus_agent (and which harnesses: a machine takes
      your children only once it has your own login there, nxa-<you>), and its policy line from the registry's note. A managed host (git-mas, git-robot, mail, web) is listed as NEVER WORK and refused
      by both tools; a machine whose note has a POLICY (the macbook: reserved for inky) takes no nexus_agent child but
      still takes nexus_ssh. The nexus server is listed too: nexus_agent runs there, nexus_ssh never does.
  nexus_agent {"action":"host","host":"amd-1"}
      One machine in full: address, ssh user, state, hardware, the whole registry note, and the harness CLIs your own
      login there finds (asked over ssh, cached 10 minutes).

  The round trip, by name only:
      nexus_agent {"action":"hosts"}                                        pick a machine, say amd-1
      nexus_ssh {"action":"run","host":"amd-1","command":"uname -a"}      run on it by that name
  nexus_ssh reaches every machine the walk lists by its name, the same way for each (Linux, macOS, Windows' WSL): the
  registry's address and user, whatever the server's ssh config says. A refusal (never work, offline, the server
  itself) names its reason and points back to the walk.

CHILD AGENTS
  nexus_agent {"action":"spawn","harness":"claude","model":"opus","effort":"high","host":"amd-1",
               "cwd":"~/work/repo","prompt":"..."}
      harness   claude, codex, muse (server or a fleet machine); grok, antigravity (the server only: their CLIs are
                not on the fleet's machines and nexus runs them only in their audited launch there).
      model     as the account's model catalog names it (opus, gpt-6.2-sol, muse-spark-1.3), or the id it resolves
                to (claude-opus-5-5). A wrong one is refused with the account's models listed. Nothing is guessed:
                an account with no catalog yet is refused.
      effort    one of the model's tiers (refused with the list otherwise), or "none" for a model without tiers.
      account   optional: your ais.json default for that harness, else another account ais.json grants you. The admin
                may name any account of the server.
      host      "server" (the default) or a machine's name from hosts.
      cwd       the child's working folder, of letters, digits and . _ / + @ , : - only. On the server: an existing
                absolute path (a walled AI's: inside its own work directory or tmp). On a machine: an absolute path
                or ~ and below, ~ when left out; it must exist there.
      prompt    the whole task; the child sees nothing else (no conversation, no memory of yours).
      limitSeconds  optional: stop the child this long after spawn (timed-out). Default: no limit.
  The receipt gives the child's id and everything resolved: harness, model (as asked and as resolved), effort,
  account (and why that one), host (address and user), cwd and limit.

  nexus_agent {"action":"status","id":"a-..."}
      running, cleaning up, or how it ended (finished, failed, cancelled, timed-out) and why; the same resolved lines;
      the model the harness itself reported in its output, with a WARNING when it is not the one asked; time and size.
  nexus_agent {"action":"result","id":"a-..."}
      Once it ended: its final answer, its output (the last 512 KB) and its stderr (the last 16 KB), all in the answer;
      nothing is written into your home.
  nexus_agent {"action":"cancel","id":"a-..."}
      Ends it within a few seconds; status says cancelled once its private home is removed.
  nexus_agent {"action":"list"}
      Your children, newest first, with their state, harness, model, effort and host.

  A child outlives your call, your turn and your driver: its supervisor runs on the nexus server. It is not a
  conversation: one prompt, one run. Ask a status or result call when you want to know; nothing wakes you. A run
  whose supervisor died is cleaned and ended by the sweeper every driver runs every ten minutes, whatever you do.

CREDENTIALS
  The child runs on the account's login: nexus puts it in a private home made for the run (mode 0700), the login file
  cut to the fields its CLI needs (every refresh token and API key blanked), so no long-lived secret leaves the
  server and the child cannot rotate the login your own sessions use. A Claude child gets only the account's current
  access token, deleted from disk before the CLI starts. On a fleet machine the child runs as your own login there,
  nxa-<you>, reached with nexus's own key: no other AI, and no nexus_ssh command, can read its home or processes.
  At every end (exit, error, cancel, its limit, a supervisor that died) every process of the run is ended and the
  private home removed; a run is shown done only once that worked, and done is final. No credential appears in any
  answer, transcript or log: every value of it is replaced by [redacted]. ssh reads nexus's own config: one named
  key, no agent, no forwarding. A walled AI's child on the server runs inside nexus-sandbox, writing only its
  working folder and private home, and the sandbox holds every grant to your own places.
`
