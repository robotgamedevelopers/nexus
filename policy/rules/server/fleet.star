"""The fleet for the AIs: where nexus_ssh reaches, and nexus_fleet's read verbs (docs/policy.md).

Glenn, 2026-11-30: "Can we make it so that the fleet stuff is easily readable via mcp, and we have tight integration
eg. ssh to fleet (tailscale name)", and "and Ais can walk the tailscale fleet details via mcp etc.". The server reads
the inventory (nova-config machine list and rented list) and the tailnet (tailscale status) and hands them here
(src/server/fleet_read.h); everything about what they mean is decided here. Nothing here writes: a fleet change is a
nova-fleet play.

context, both events:
  machines  [{name, address, user, os, arch, cores, roles, runners, note}]
  tailnet   [{name, host_name, dns_name, addresses, os, last_seen, tags, online, self}]
  rented    [{name, provider, address, user, price, purpose, rented_by, rented_at, return_by}]

ssh_target (context.host): {address, user, host_key_alias} or {refused}. The server checks the answer again
(src/server/ssh_call.h checkSshTarget): no answer here can pass an address or user ssh would read as an option.

fleet (context.verb, context.name): {text} or {refused}. Verbs: machines, host <name>, tailnet, rented.
"""

VERBS = ["machines", "host", "tailnet", "rented"]

def _plain(name):
    """A name as the AI may spell it: any case, a trailing dot, or the full MagicDNS name <name>.<tailnet>.ts.net."""
    name = name.lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    return name

def _known(machines):
    return ", ".join(sorted([m["name"] for m in machines]))

def _node(tailnet, name):
    target = name.lower()
    for n in tailnet:
        if n["name"].lower() == target:
            return n
    return None

def _machine(machines, name):
    for m in machines:
        if m["name"].lower() == name or (m["address"] and m["address"].lower().rstrip(".") == name):
            return m
    return None

def _ipv4(node):
    for a in node["addresses"]:
        if ":" not in a:
            return a
    return ""

def _self(tailnet):
    for n in tailnet:
        if n["self"]:
            return n
    return None

def _is_loopback(addr):
    a = addr.strip().lower().rstrip(".")
    if a.startswith("[") and a.endswith("]"):
        a = a[1:-1]
    if a in ("localhost", "localhost.localdomain", "::1", "::", "0.0.0.0", "0:0:0:0:0:0:0:1", "::ffff:127.0.0.1"):
        return True
    parts = a.split(".")
    if len(parts) == 4 and parts[0] == "127" and all([p.isdigit() for p in parts]):
        return True
    return False


def ssh_target(context, config):
    machines = context["machines"]
    tailnet = context["tailnet"]
    asked = context["host"]
    name = _plain(asked)
    machine = _machine(machines, name) if name else None
    if machine == None:
        return {"refused": asked + " is not a fleet machine. Known machines: " + _known(machines) + "."}
    node = _node(tailnet, machine["name"].lower())
    address = machine["address"]
    if not address and node != None:
        address = _ipv4(node)
    if not address:
        address = machine["name"]
    if _is_loopback(address):
        return {"refused": asked + " is this machine: nexus_ssh reaches only the fleet's other machines."}
    me = _self(tailnet)
    if me != None:
        mine = [x.lower().rstrip(".") for x in [me["name"], me["host_name"], me["dns_name"]] + me["addresses"] if x]
        if me["dns_name"]:
            dns_plain = _plain(me["dns_name"])
            if dns_plain:
                mine.append(dns_plain)
        addr_plain = address.strip().lower().rstrip(".")
        if addr_plain.startswith("[") and addr_plain.endswith("]"):
            addr_plain = addr_plain[1:-1]
        if (machine["name"].lower() in mine or name in mine or
            (addr_plain and (addr_plain in mine or _plain(addr_plain) in mine))):
            return {"refused": asked + " is this machine: nexus_ssh reaches only the fleet's other machines."}
    if not machine["user"]:
        return {"refused": machine["name"] + " has no user in the fleet's inventory (nova-config machine show " +
                           machine["name"] + ")."}
    return {"address": address, "user": machine["user"], "host_key_alias": machine["name"]}

def _yes(flag):
    return "yes" if flag else "no"

def _machine_line(m, node):
    online = "not on the tailnet" if node == None else ("online" if node["online"] else "offline")
    roles = ",".join(m["roles"]) if m["roles"] else "-"
    return (m["name"] + "  os=" + (m["os"] or "-") + " cores=" + str(m["cores"]) + " roles=" + roles +
            " runners=" + str(m["runners"]) + " " + online)

def _machines(context):
    lines = []
    for m in sorted(context["machines"], key = lambda m: m["name"]):
        lines.append(_machine_line(m, _node(context["tailnet"], m["name"].lower())))
    if not lines:
        return "The inventory lists no machines."
    return "\n".join(lines)

def _host(context, asked):
    name = _plain(asked)
    m = _machine(context["machines"], name)
    node = _node(context["tailnet"], m["name"].lower() if m != None else name)
    if m == None and node == None:
        return None
    lines = []
    if m != None:
        lines.append("name: " + m["name"])
        lines.append("address: " + (m["address"] or "-"))
        lines.append("user: " + (m["user"] or "-"))
        lines.append("os: " + (m["os"] or "-") + "  arch: " + (m["arch"] or "-") + "  cores: " + str(m["cores"]))
        lines.append("roles: " + (",".join(m["roles"]) if m["roles"] else "-") + "  runners: " + str(m["runners"]))
        if m["note"]:
            lines.append("note: " + m["note"])
    else:
        lines.append("name: " + node["name"] + "  (on the tailnet, not in the inventory)")
    if node != None:
        lines.append("tailnet: " + node["dns_name"] + "  " + " ".join(node["addresses"]))
        lines.append("online: " + _yes(node["online"]) + "  last seen: " + (node["last_seen"] or "-") +
                     "  os: " + (node["os"] or "-") + "  tags: " + (",".join(node["tags"]) or "-"))
    else:
        lines.append("tailnet: not on the tailnet")
    return "\n".join(lines)

def _tailnet(context):
    machines = context["machines"]
    tailnet = context["tailnet"]
    names = [m["name"].lower() for m in machines]
    lines = []
    for n in sorted(tailnet, key = lambda n: n["name"]):
        mark = "" if n["name"].lower() in names else "  NOT IN THE INVENTORY"
        me = "  (this machine)" if n["self"] else ""
        lines.append(n["name"] + "  " + " ".join(n["addresses"]) + "  " + ("online" if n["online"] else "offline") +
                     "  last seen " + (n["last_seen"] or "-") + "  os=" + (n["os"] or "-") +
                     " tags=" + (",".join(n["tags"]) or "-") + me + mark)
    on = [n["name"].lower() for n in tailnet]
    for m in sorted(machines, key = lambda m: m["name"]):
        if m["name"].lower() not in on:
            lines.append(m["name"] + "  IN THE INVENTORY, NOT ON THE TAILNET")
    if not lines:
        return "The tailnet lists no nodes and the inventory no machines."
    return "\n".join(lines)

def _rented(context):
    lines = []
    for r in sorted(context["rented"], key = lambda r: r["name"]):
        lines.append(r["name"] + "  " + (r["provider"] or "-") + " " + (r["address"] or "-") + "  price=" +
                     (r["price"] or "-") + "  by " + (r["rented_by"] or "-") + " at " + (r["rented_at"] or "-") +
                     "  return by " + (r["return_by"] or "-") + "  " + (r["purpose"] or ""))
    if not lines:
        return "No machines are rented."
    return "\n".join(lines)

def fleet(context, config):
    verb = context["verb"]
    if verb not in VERBS:
        return {"refused": "nexus_fleet reads: " + ", ".join(VERBS) + " (host takes a name). A fleet change is a " +
                           "nova-fleet play."}
    if verb == "machines":
        return {"text": _machines(context)}
    if verb == "tailnet":
        return {"text": _tailnet(context)}
    if verb == "rented":
        return {"text": _rented(context)}
    if not context["name"]:
        return {"refused": "host takes a machine's name. Known machines: " + _known(context["machines"]) + "."}
    text = _host(context, context["name"])
    if text == None:
        return {"refused": context["name"] + " is neither in the inventory nor on the tailnet. Known machines: " +
                           _known(context["machines"]) + "."}
    return {"text": text}
