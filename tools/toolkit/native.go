package main

// nexus's own families: tools with no nova-* command behind them, whose manual is written here, so that nexus_tools
// help finds them as it finds every nova-* family. ssh: nexus_ssh's fleet walk and its runs and copies by a machine's
// registry name (Glenn, 2026-12-09: "Make sure that all AIs can easily walk the fleet, get the name of each machine
// etc." and "And then ssh to that machine by name").

var native = map[string]string{
	"ssh": sshManual,
}

// nativeLine is each native family's one line in the whole catalog.
var nativeLine = map[string]string{
	"ssh": `ssh (nexus's own): nexus_ssh hosts (walk the fleet), host (one machine), run, wait, copy_to, copy_from by a machine's name; manual: nexus_tools {"action":"help","tool":"ssh"}`,
}

const sshManual = `nexus_ssh: walk the fleet, then run commands and copy files on its machines by name.

WALK THE FLEET
  nexus_ssh {"action":"hosts"}
      Every machine of the fleet's registry: its name (the name to give as host), its tailnet address, online or
      OFFLINE now (the server's tailscale, cached 30 s), os, arch, cores and memory, roles, whether nexus_ssh may run
      there, and its policy line from the registry's note. A managed host (git-mas, git-robot, mail, web) is listed as
      NEVER WORK and refused; a machine whose note has a policy (the macbook: reserved for inky) shows it. The nexus
      server is listed too: nexus_ssh never reaches it.
  nexus_ssh {"action":"host","host":"amd-1"}
      One machine in full: address, ssh user, state, hardware, roles and the whole registry note.

THE ROUND TRIP, BY NAME ONLY
      nexus_ssh {"action":"hosts"}                                          pick a machine, say amd-1
      nexus_ssh {"action":"run","host":"amd-1","command":"uname -a"}       run on it by that name
  Every machine the walk lists is reached by its name the same way (Linux, macOS, Windows' WSL): the registry's
  address and user. A refusal (never work, offline, the server itself, not in the registry) names its reason and
  points back to the walk.

RUN AND COPY
  run (command; a job that outlives the call: timeoutSeconds is how long the call waits, any length), wait (job),
  copy_to and copy_from (path in your work directory or tmp, remote on the machine): the tool's own description says
  each in full.

HOW IT CONNECTS
  Fail-closed: ssh reads no config at all (-F /dev/null), offers nexus's own fleet key alone
  (~/.nexus/server/fleet-ssh/key, IdentitiesOnly, no agent: SSH_AUTH_SOCK is never in its environment), forwards
  nothing, and checks the machine's host key strictly. With no fleet key on the server nexus_ssh refuses, saying so.
`
