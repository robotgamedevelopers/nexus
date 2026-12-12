# Shipped command steering. Keep the row order stable for the session prefix and
# for the launcher's directory cache. A row is added only when its tool ships.
# (nova-* command, verb or "" for every verb, nexus MCP tool)
STEER = (
    ("nova-bus", "send", "nexus_bus_send"),
    ("nova-bus", "who", "nexus_bus_status"),
    ("nova-bus", "pending", "nexus_bus_status"),
    ("nova-bus", "show", "nexus_bus_status"),
    ("nova-cairn", "", "nexus_cairn"),
    ("nova-roadmap", "", "nexus_roadmap"),
    # nova-reserve run and status reach the real command: a test or a Makefile takes a slot on the host, counted with
    # every other build there and walled as the shell is (the wall writes the ledger, /var/tmp/nova-reserve, alone).
    # Setting the capacity stays the tool's, under its explicit reserve.set grant.
    ("nova-reserve", "set", "nexus_reserve"),
    ("nova-secrets", "exec", "nexus_secrets"),
    ("nova-config", "", "nexus_registry"),
    ("nova-sprint", "", "nexus_sprint"),
    ("nova-fleet", "", "nexus_fleet"),
    ("nova-sandbox", "", "nexus_sandbox"),
    ("nova-go-cache-clean", "", "nexus_go_cache_clean"),
)

def rows():
    return STEER

def instructions():
    lines = ["Inside nexus, use the nexus MCP tools, not the nova-* commands. Each command below has a nexus tool that does its work; run as a shell command inside nexus it only names that tool:"]
    for command, verb, tool in STEER:
        label = command + (" " + verb if verb else "")
        lines.append("- `%s` -> %s" % (label, tool))
    return "\n".join(lines)

def script(command, here):
    verbs = {}
    all_verbs = False
    for name, verb, tool in STEER:
        if name == command:
            verbs.setdefault(tool, []).append(verb or "*")
            if not verb:
                all_verbs = True
    cases = ["  %s) tool=%s ;;" % ("|".join(v), t) for t, v in verbs.items()]
    if not all_verbs:
        cases.append("  *) tool= ;;")
    return """#!/bin/sh
# Written by the nexus launcher from policy/nova_steer.py.
case "${1-}" in
%s
esac
if [ -n "$tool" ]; then
  echo "%s: inside nexus use the $tool MCP tool instead of this command" >&2
  exit 2
fi
# Not a steered verb: the real %s, further on the PATH (never this stand-in again).
if [ -n "${NEXUS_NOVA_STAND_IN-}" ]; then echo "%s: no %s beyond the nexus stand-in" >&2; exit 127; fi
NEXUS_NOVA_STAND_IN=1
export NEXUS_NOVA_STAND_IN
set -f
kept=
IFS=:
for d in $PATH; do [ "$d" = '%s' ] || kept="${kept:+$kept:}$d"; done
unset IFS
PATH=$kept
export PATH
exec %s "$@"
""" % ("\n".join(cases), command, command, command, command, here, command)
