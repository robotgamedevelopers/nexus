#!/usr/bin/env python3
"""Writes cases.json and the stub nova-config for the v1-parity registry fixture (nexus_registry, nexus_config).

Every expected text below is v1's (release v1.0.80, 6f6b54693), derived line by line from the source the README cites
(line numbers at main 01058c7a, v1.0.73; the cited code says the same at v1.0.80), and checked against v1's own code
by v1-verify/ (run there, never here). Run: python3 -I gen_cases.py (writes beside itself).
All data is synthetic: invented AI names (quill, wren), invented hosts, private 10.0.0.x addresses, a made-up password.
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS_JSON = sys.argv[1] if len(sys.argv) > 1 else None  # v1.0.80's drivers/rpc/nexus_rpc/tools.json, for tools/list

ADMIN, PLAIN = "quill", "wren"  # quill: the admin AI; wren: any other AI
PASSWORD = "pg-synthetic-7f3a"  # the registry's password as the test store holds it (never a real one)

# ---- the synthetic registry: nova-config's `inventory --list` (Ansible's dynamic inventory shape) ----
HOSTVARS = {
    "alder": {"ansible_host": "10.0.0.11", "role": "builder"},
    "birch": {"ansible_host": "10.0.0.12", "role": "builder"},
    "cedar": {"ansible_host": "10.0.0.13", "role": "mac"},
}
POOL = ["p%02d" % i for i in range(1, 43)]  # 42 hosts: past the summary's 40 shown
GROUPS = {"builders": ["alder", "birch"], "macs": ["cedar"], "spare": [], "pool": POOL}
INVENTORY = {g: {"hosts": h} for g, h in GROUPS.items()}
INVENTORY["_meta"] = {"hostvars": HOSTVARS}
INVENTORY_LINE = json.dumps(INVENTORY)  # what the stub prints for inventory --list
ALDER_LINE = json.dumps(HOSTVARS["alder"])  # what it prints for inventory --host alder


def go_indent(v):
    """json.MarshalIndent(v, "", "  ") + "\\n" for maps of strings, lists and maps: Go sorts map keys."""
    return json.dumps(v, indent=2, sort_keys=True) + "\n"


def generic(args, actor):
    """The stub's answer to any call it has no special answer for (see STUB)."""
    return "nova-config stub\nargs: %s\nactor: %s\ndsn: set\nraw: unset\n" % ("|".join(args), actor)


# ---- v1's words, verbatim ----
WAY_OUT = ("the person, or the AI marked admin in ais.json, grants it by %s; ask for it with nexus_bus_send to the admin "
           "AI, or ask the person in your tab, naming %s and what you need it for")


def refusal(ai, cap):  # capabilities.Refusal (tools/capabilities/grants.go:89-96)
    return "requires the %s capability, which %s does not hold; %s" % (
        cap, ai, WAY_OUT % ('adding the line "%s %s" to <server>/tool-grants' % (ai, cap), cap))


REFUSED = ("nova-config: without the admin mark an AI runs help, schema, inventory [--list | --host <name> | --group <name> | "
           "--hosts <a,b>], history [<kind> [<name>]] [--since <t>] [--max <n>] [--json], <kind> list [--json], <kind> show "
           "<name> [--json], and with its capability registry.<kind>.<op> <kind> add|set|remove <name> [--<field> <value>]... "
           "[--reason <line>] [--dry-run]; "
           + WAY_OUT % ('adding the line "<your AI name> registry.<kind>.<op>" to the server\'s tool-grants', "the capability"))
SERVER_FLAG = "nova-config: --pg, --actor and --output are set by nexus, never by an AI"
WATCH = ('nova-config: friend watch streams until it is stopped, and a tool call answers once, so nexus_registry refuses '
         'it. Read the AIs now with nexus_registry ["friend", "list"] (or ["friend", "show", <name>]), again when you need '
         'to see a change')
CONFIG_ACTIONS = ("invalid config arguments: action is <kind> list|show|add|set|remove (kind machine, service, friend, "
                  "harness, model, provider or rented; name the row in name, a write's fields in fields), history (kind and "
                  "name narrow it), inventory (name: one host), friend watch, or fleet targets|rented|commit-guard|apply|"
                  "status|cancel; fields, reason and dryRun go only with add, set or remove")
NO_INVENTORY = ('nexus\'s own records hold no machines, so nexus_config has no inventory to give; the fleet\'s inventory is '
                'the registry\'s: nexus_registry ["inventory"] (a summary), ["inventory", "--host", <name>] or '
                '["inventory", "--list"]')

SUMMARY_HEAD = ('inventory (summary): %d hosts in %d groups. The full JSON is ["inventory", "--list"] (large); '
                '["inventory", "--group", <group>] or ["inventory", "--hosts", "a,b"] answers with those hosts\' variables; '
                '["inventory", "--host", <name>] is one host.\n')


def summary():  # registry_inventory.go:94-113
    names = sorted(set(HOSTVARS) | {h for hs in GROUPS.values() for h in hs})
    out = SUMMARY_HEAD % (len(names), len(GROUPS))
    for g in sorted(GROUPS):
        hs = GROUPS[g]
        shown, more = (hs[:40], " ... +%d more" % (len(hs) - 40)) if len(hs) > 40 else (hs, "")
        out += "%s (%d): %s%s\n" % (g, len(hs), ", ".join(shown), more)
    return out


def subset(groups, keep):  # registry_inventory.go:117-137
    out, hv = {}, {}
    for g in groups:
        hs = [h for h in GROUPS[g] if keep(h)]
        for h in hs:
            if h in HOSTVARS:
                hv[h] = HOSTVARS[h]
        if hs or len(groups) == 1:
            out[g] = {"hosts": hs}
    out["_meta"] = {"hostvars": hv}
    return go_indent(out)


ALL_HOSTS = ", ".join(sorted(set(HOSTVARS) | {h for hs in GROUPS.values() for h in hs}))

cases = []


def reg(name, caller, args, text, err=False, ran="same", grants=None, mode="", source="", note=""):
    c = {"name": name, "tool": "nexus_registry", "caller": caller, "arguments": {"args": args},
         "expect": {"is_error": err, "text": text},
         "ran": (args if ran == "same" else ran), "source": source}
    if grants is not None:
        c["grants"] = grants
    if mode:
        c["stub_mode"] = mode
    if note:
        c["note"] = note
    cases.append(c)


def cfg(name, caller, arguments, text, err=True, grants=None, source="", note=""):
    c = {"name": name, "tool": "nexus_config", "caller": caller, "arguments": arguments,
         "expect": {"is_error": err, "text": text}, "ran": None, "store": "empty", "source": source}
    if grants is not None:
        c["grants"] = grants
    if note:
        c["note"] = note
    cases.append(c)


G = lambda text, mode="0600": {"text": text, "mode": mode}  # a tool-grants file in the server directory

# ---- 1. reads every AI runs, as given: argv untouched (no --as), NOVA_ACTOR the caller ----
READS = [
    ["help", "machine", "set"], ["schema"], ["inventory", "--list"], ["history"],
    ["history", "machine", "alder", "--since", "24h", "--max", "20", "--json"], ["history", "--max=5"],
    ["machine", "list"], ["machine", "list", "--json"], ["service", "show", "bus"], ["rented", "show", "box", "--json"],
    ["model", "show", "acme/small"], ["friend", "list"], ["friend", "show", "wren"],
]
for a in READS:
    text = INVENTORY_LINE + "\n" if a == ["inventory", "--list"] else generic(a, PLAIN)
    reg("read without admin or grant: " + " ".join(a), PLAIN, a, text,
        source="tools/secrets/registry.go:85-155 (registryGrant read branches), 31-66 (registry), mcp.go:220-240")
reg("inventory --host passes through", PLAIN, ["inventory", "--host", "alder"], ALDER_LINE + "\n",
    source="registry.go:111-116; registry_inventory.go:24-37 (no shape for --host)")

# ---- 2. inventory, shaped from one `inventory --list` ----
INV = ["inventory", "--list"]
reg("inventory alone: the summary", PLAIN, ["inventory"], summary(), ran=INV,
    source="registry_inventory.go:24-37, 94-113; registry.go:38-41, 58-64")
reg("inventory --group builders", PLAIN, ["inventory", "--group", "builders"], subset(["builders"], lambda h: True), ran=INV,
    source="registry_inventory.go:117-148")
reg("inventory --group of no hosts keeps the group", PLAIN, ["inventory", "--group", "spare"],
    subset(["spare"], lambda h: True), ran=INV, source="registry_inventory.go:130 (len(groups) == 1)")
reg("inventory --hosts across groups", PLAIN, ["inventory", "--hosts", "alder,cedar"],
    subset(sorted(GROUPS), lambda h: h in ("alder", "cedar")), ran=INV, source="registry_inventory.go:150-162")
reg("inventory --hosts with no variables", PLAIN, ["inventory", "--hosts", "p07"],
    subset(sorted(GROUPS), lambda h: h == "p07"), ran=INV, source="registry_inventory.go:117-137")
reg("inventory --group unknown", PLAIN, ["inventory", "--group", "nosuch"],
    'nexus_registry: inventory has no group "nosuch"; its groups are builders, macs, pool, spare', err=True, ran=INV,
    source="registry_inventory.go:144-146; registry.go:58-62 (status 1); mcp.go:236-238")
reg("inventory --hosts unknown", PLAIN, ["inventory", "--hosts", "alder,zed"],
    'nexus_registry: inventory has no host "zed"; its hosts are ' + ALL_HOSTS, err=True, ran=INV,
    source="registry_inventory.go:155-160")
reg("inventory summary of an answer that is not JSON", PLAIN, ["inventory"],
    "nexus_registry: nova-config's inventory is not the JSON nexus expects (invalid character 'g' looking for beginning "
    'of value); ask for the whole of it with args ["inventory", "--list"]', err=True, ran=INV, mode="garbage",
    source="registry_inventory.go:49-56")
reg("inventory --list of an answer that is not JSON passes through", PLAIN, ["inventory", "--list"], "garbage\n",
    mode="garbage", source="registry_inventory.go:24-37 (no shape for --list)")

# ---- 3. nova-config's own words: hints rewritten, errors as errors, the password redacted ----
reg("hints name the nexus_registry call", PLAIN, ["help"],
    "nova-config: the fleet registry (stub)\n"
    'next: nexus_registry {"args":["machine","show","alder"]}\n'
    'run: nexus_registry {"args":["friend","list"]}\n'
    "see: nova-config machine list\n",
    source="registry.go:56-57; tools/capabilities/hints.go:16-84 (--actor and its value dropped; see: is no hint)")
reg("a failing call is an error with nova-config's words", PLAIN, ["machine", "show", "nosuch"],
    'nova-config: machine "nosuch" not found', err=True,
    source="registry.go:42-55; mcp.go:236-238 (status != 0: error, trailing newlines trimmed)")
reg("the registry password reaches nova-config as NOVA_PG_PASSWORD and never the AI", PLAIN, ["machine", "show", "leaky"],
    "password: <NOVA_PG_CONFIG_PASSWORD>\nraw: unset\n",
    source="registry.go:36-43; tools/capabilities/registry.go:22, 45-47 (PasswordScript); store_exec.go:96-108 (redact)")

# ---- 4. refused before anything runs: no admin mark, no capability ----
for a in [["machine", "show", "alder", "--extra"], ["inventory", "--host", "-x"], ["history", "a", "b", "c"],
          ["history", "--weird"], ["history", "--since"], ["schema", "x"], ["nonesuch", "list"], ["machine"],
          ["machine", "set"], ["help", "a", "b", "c"], ["machine", "list", "--yaml"], ["machine", "list", "--pgx"]]:
    reg("refused shape: " + " ".join(a), PLAIN, a, REFUSED, err=True, ran=None,
        source="registry.go:85-155 (refused)")
for a in [["machine", "list", "--pg", "postgres://elsewhere/nova"], ["--pg=postgres://elsewhere/nova", "machine", "list"],
          ["machine", "list", "-pg", "postgres://elsewhere/nova"], ["machine", "list", "-output=x"],
          ["history", "--actor", "quill"]]:
    reg("server flag refused: " + " ".join(a), PLAIN, a, SERVER_FLAG, err=True, ran=None,
        source="registry.go:77-79, 91-95")
for op, a in [("set", ["machine", "set", "studio", "--address", "10.0.0.9"]), ("add", ["machine", "add", "box", "--user", "ops"]),
              ("remove", ["service", "remove", "bus", "--dry-run"]), ("set", ["friend", "set", "wren", "--note", "x"]),
              ("set", ["rented", "set", "box", "--return_by", "2026-12-01T00:00:00Z"])]:
    reg("write without its capability: " + " ".join(a[:3]), PLAIN, a,
        "nova-config: %s %s %s" % (a[0], a[1], refusal(PLAIN, "registry.%s.%s" % (a[0], op))), err=True, ran=None,
        source="registry.go:149-151, 162-177; tools/capabilities/grants.go:89-105; tests/policy/refusal_cases.json")

# ---- 5. friend watch: refused for every AI, the admin too ----
for who in (PLAIN, ADMIN):
    for a in [["friend", "watch"], ["friend", "watch", "--output", "/tmp/x"], ["friend", "watch", "--output=/tmp/x"]]:
        reg("friend watch refused for %s: %s" % ("the admin" if who == ADMIN else "any AI", " ".join(a)), who, a, WATCH,
            err=True, ran=None, source="registry.go:162-165, 179-183")

# ---- 6. capabilities from the server's tool-grants ----
W = ["rented", "set", "box", "--return_by", "2026-12-01T00:00:00Z", "--reason", "done"]
reg("a granted write runs as given, recorded under the caller", PLAIN, W, generic(W, PLAIN),
    grants=G("# synthetic\nwren registry.rented.set\n"), source="registry.go:149-151, 169-176; grants.go:19-55")
reg("a granted write may not name its actor", PLAIN, ["rented", "set", "box", "--actor", "quill"], SERVER_FLAG, err=True,
    ran=None, grants=G("wren registry.rented.set\n"), source="registry.go:91-95")
reg("another op's capability is not this one", PLAIN, ["rented", "remove", "box"],
    "nova-config: rented remove " + refusal(PLAIN, "registry.rented.remove"), err=True, ran=None,
    grants=G("wren registry.rented.set\n"), source="registry.go:173-175")
reg("another AI's grant is not this one", PLAIN, ["rented", "set", "box"],
    "nova-config: rented set " + refusal(PLAIN, "registry.rented.set"), err=True, ran=None,
    grants=G("quill registry.rented.set\nwren2 registry.rented.set\n"), source="grants.go:50-52")
reg("a tool-grants others can read grants nothing", PLAIN, ["rented", "set", "box"],
    "nova-config: rented set " + refusal(PLAIN, "registry.rented.set"), err=True, ran=None,
    grants=G("wren registry.rented.set\n", "0644"), source="grants.go:28-31")
reg("one malformed line voids every grant", PLAIN, ["rented", "set", "box"],
    "nova-config: rented set " + refusal(PLAIN, "registry.rented.set"), err=True, ran=None,
    grants=G("wren registry.rented.set\nwren registry.machine.set extra\n"), source="grants.go:46-49")

# ---- 7. the admin runs every call as given (v1: even the server flags), recorded under itself ----
for a in [["machine", "set", "studio", "--address", "10.0.0.9"], ["service", "remove", "bus", "--dry-run"],
          ["machine", "show", "alder", "--extra"], ["nonesuch", "list"],
          ["machine", "list", "--pg", "postgres://elsewhere/nova"]]:
    reg("admin runs as given: " + " ".join(a), ADMIN, a, generic(a, ADMIN),
        source="registry.go:166-168; registry_permit_test.go:105-115",
        note="v1 passes the admin's --pg/--actor/--output through (allows returns before registryGrant); a port that "
             "tightens this must change this case and say so" if "--pg" in a else "")

# ---- 8. nexus_config: nexus's own records (tools/config/call.go); refusals and checks before any record is read ----
cfg("unknown action", PLAIN, {"action": "machine frob"}, CONFIG_ACTIONS, source="tools/config/call.go:36-39, 67-71, 259-263")
cfg("history of an unknown kind", PLAIN, {"action": "history", "kind": "spaceship"}, CONFIG_ACTIONS,
    source="call.go:47-52")
cfg("history name without kind", PLAIN, {"action": "history", "name": "alder"}, CONFIG_ACTIONS, source="call.go:54-57")
cfg("a name that is a flag", PLAIN, {"action": "machine show", "name": "-x"}, CONFIG_ACTIONS, source="call.go:73-76")
cfg("reason on a read", PLAIN, {"action": "machine list", "reason": "x"}, CONFIG_ACTIONS, source="call.go:103-105")
cfg("dryRun on a read", PLAIN, {"action": "machine show", "name": "alder", "dryRun": True}, CONFIG_ACTIONS,
    source="call.go:103-105")
cfg("fields on a remove", PLAIN, {"action": "machine remove", "name": "alder", "fields": {"address": "10.0.0.9"}},
    CONFIG_ACTIONS, source="call.go:88-94 (op == remove)")
cfg("a field the kind has not", PLAIN, {"action": "machine set", "name": "alder", "fields": {"colour": "red"}},
    CONFIG_ACTIONS, source="call.go:88-94; rows.go:71-83")
cfg("waitSeconds off friend watch", PLAIN, {"action": "machine list", "waitSeconds": 2}, "invalid watch cursor",
    source="call.go:124-126")
cfg("a write without its capability", PLAIN, {"action": "machine remove", "name": "alder"},
    refusal(PLAIN, "config.machine.remove"), source="call.go:79-80, 131-135; grants.go:89-96")
cfg("the admin mark is no capability here", ADMIN, {"action": "machine set", "name": "alder", "fields": {"address": "10.0.0.9"}},
    refusal(ADMIN, "config.machine.set"), source="call.go:131-135 (no admin branch)",
    note="v1's nexus_config has no admin bypass: every write needs config.<kind>.<op>, admin or not")
cfg("registry.* is not config.*", PLAIN, {"action": "machine remove", "name": "alder"},
    refusal(PLAIN, "config.machine.remove"), grants=G("wren registry.machine.remove\n"), source="call.go:80")
cfg("runId off fleet jobs", PLAIN, {"action": "machine list", "runId": "r1"}, "runId only applies to fleet jobs",
    source="call.go:155-157")
cfg("inventory of records with no machine", PLAIN, {"action": "inventory"}, NO_INVENTORY, source="call.go:219-221, 265-269")

doc = {
    "about": "v1 (release v1.0.80, 6f6b54693) behaviour of nexus_registry and nexus_config; see README.md. Generated by gen_cases.py. Deliberate v2 differences are in overrides.json.",
    "callers": {ADMIN: {"admin": True}, PLAIN: {"admin": False}},
    "registry_password": {"secret": "NOVA_PG_CONFIG_PASSWORD", "value": PASSWORD},
    "server_placeholder": "<server>",
    "cases": cases,
}
if TOOLS_JSON:
    tools = json.load(open(TOOLS_JSON))
    doc["tools_list"] = {t: {"description": tools[t]["description"], "inputSchema": tools[t]["inputSchema"]}
                         for t in ("nexus_registry", "nexus_config")}
else:
    doc["tools_list"] = json.load(open(os.path.join(HERE, "cases.json")))["tools_list"]

with open(os.path.join(HERE, "cases.json"), "w") as f:
    json.dump(doc, f, indent=1, sort_keys=False)
    f.write("\n")

# ---- the stub: POSIX sh builtins only (the bridge may give it no PATH); logs each call beside itself ----
STUB = r'''#!/bin/sh
# Stub nova-config for the v1-parity registry fixture (generated by gen_cases.py; do not edit). Synthetic data only: no
# store, no network. Each call appends its arguments, joined by |, to nova-config.calls beside this file; a file
# nova-config.mode beside it holding "garbage" makes inventory --list answer something that is not JSON.
here=${0%/*}
mode=
[ -f "$here/nova-config.mode" ] && read -r mode < "$here/nova-config.mode"
old=$IFS; IFS='|'; joined="$*"; IFS=$old
printf '%s\n' "$joined" >> "$here/nova-config.calls"
dsn=${NOVA_PG_DSN:+set}; dsn=${dsn:-unset}
raw=${NOVA_PG_CONFIG_PASSWORD:+set}; raw=${raw:-unset}
case "$joined" in
help)
    printf '%s\n' 'nova-config: the fleet registry (stub)' 'next: nova-config machine show alder' \
        'run: nova-config friend list --actor someone' 'see: nova-config machine list'
    ;;
'inventory|--list')
    if [ "$mode" = garbage ]; then printf 'garbage\n'; else printf '%s\n' '@INVENTORY@'; fi
    ;;
'inventory|--host|alder')
    printf '%s\n' '@ALDER@'
    ;;
'machine|show|nosuch')
    printf 'nova-config: machine "nosuch" not found\n' >&2
    exit 1
    ;;
'machine|show|leaky')
    printf 'password: %s\nraw: %s\n' "${NOVA_PG_PASSWORD-}" "$raw"
    ;;
*)
    printf 'nova-config stub\nargs: %s\nactor: %s\ndsn: %s\nraw: %s\n' "$joined" "${NOVA_ACTOR-}" "$dsn" "$raw"
    ;;
esac
'''
assert "'" not in INVENTORY_LINE + ALDER_LINE
path = os.path.join(HERE, "nova-config")
with open(path, "w") as f:
    f.write(STUB.replace("@INVENTORY@", INVENTORY_LINE).replace("@ALDER@", ALDER_LINE))
os.chmod(path, 0o755)
print("%d cases" % len(cases))
