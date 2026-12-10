"""The fleet walk: every machine of the fleet's registry by the name an AI then gives nexus_ssh as `host` (nexus_ssh
hosts and host; Glenn, 2026-12-09: "Make sure that all AIs can easily walk the fleet, get the name of each machine
etc." and "And then ssh to that machine by name").

One row per registry machine (nova-config machine list): its name and tailnet address, whether it is online now (the
server's `tailscale status --json`, cached a short while), os, arch, cores and memory where the registry has them, its
roles, whether this AI may run work there through nexus_ssh, and a policy line in plain words from the registry's note.
The policy is the registry's, read from its note, never a list of names in this code: a note that says "managed host
only" or "never work" (any case, hyphens or spaces) makes the machine never-work, listed and refused by nexus_ssh
(git-mas, git-robot, mail and web); a note with a policy paragraph is quoted (the macbook: reserved for inky); any other
note gives its first sentence. The registry has no structured field for this yet: nova-config's schema is the pinned
nova-tools one (tools/toolkit/assets/schema.sql).

ssh here is fail-closed (ssh_options): no ssh config at all (-F /dev/null), the registry's address and user, nexus's own
fleet key alone (~/.nexus/server/fleet-ssh/key, IdentitiesOnly, no agent), no forwarding of any kind; broker_tools
starts it with no SSH_AUTH_SOCK in its environment.

Nothing here opens a socket: the registry is read through `read_rows`, tailscale through an injected runner, and time
is an argument (the unit tests give their own)."""
import json
import os
import re
import shutil
import subprocess
import time
from dataclasses import dataclass
from pathlib import Path

# The registry has no structured field for a machine's work policy (nova-config's schema is the pinned nova-tools
# one, tools/toolkit/assets/schema.sql), so it is read from the note: case aside, hyphens or spaces between words.
MANAGED = re.compile(r"managed[\s-]+host[\s-]+only|never[\s-]+work", re.I)
POLICY = re.compile(r"\bpolicy\b[^:\n]{0,80}:\s*(.+)", re.S | re.I)
# Memory as the note gives it ("30 GB", "128 GB", "(54 GB to WSL)"), not a disk or a volume's size ("(100 GB)").
MEMORY = re.compile(r"(?<!\d)\b(\d{1,4}) ?GB\b(?!\))(?! (?:volume|NVMe|disk|SSD))")
TAILSCALE_TTL = 30
TAILSCALE_PATHS = ("/opt/homebrew/bin/tailscale", "/usr/local/bin/tailscale", "/usr/bin/tailscale",
                   "/Applications/Tailscale.app/Contents/MacOS/Tailscale")
WALK_HINT = 'nexus_ssh {"action":"hosts"} lists every machine with what you may run there'


@dataclass(frozen=True)
class Machine:
    name: str
    address: str
    user: str
    os: str
    arch: str
    cores: int | None
    roles: str
    note: str
    public: str = ""

    @property
    def never_work(self):
        return bool(MANAGED.search(self.note))

    @property
    def policy(self):
        """The note's POLICY paragraph, quoted, or None."""
        found = POLICY.search(self.note)
        return _sentence(found.group(1), 220) if found else None

    @property
    def policy_line(self):
        if self.never_work:
            return "never work: " + _sentence(self.note, 160)
        if self.policy:
            return "POLICY: " + self.policy
        return _sentence(self.note, 120) or "-"

    @property
    def memory(self):
        found = MEMORY.search(self.note)
        return f"{found.group(1)} GB" if found else None

    def ssh_refusal(self):
        """Why nexus_ssh may not run on this machine, or None (a POLICY note leaves nexus_ssh open)."""
        if self.never_work:
            return f"{self.name} is a managed host that never takes work (registry note: {_sentence(self.note, 160)})"
        return None


def _sentence(text, limit):
    """The first sentence of `text`, one line, at most `limit` characters."""
    line = " ".join(str(text or "").split())
    cut = re.search(r"(?<=[.!?])\s", line)
    if cut and cut.start() <= limit:
        line = line[:cut.start()]
    return line if len(line) <= limit else line[:limit - 3].rstrip() + "..."


def machines_of(items):
    """Machines from nova-config's `machine list --json` items, sorted by name; a row without a name is left out."""
    out = []
    for item in items:
        fields = item.get("fields", {}) if isinstance(item, dict) else {}
        name = str(fields.get("name") or "")
        if not name:
            continue
        cores = fields.get("cores")
        out.append(Machine(name=name, address=str(fields.get("address") or ""), user=str(fields.get("user") or ""),
                           os=str(fields.get("os") or ""), arch=str(fields.get("arch") or ""),
                           cores=cores if isinstance(cores, int) and not isinstance(cores, bool) else None,
                           roles=str(fields.get("roles") or ""), note=str(fields.get("note") or ""),
                           public=str(fields.get("public") or "")))
    return sorted(out, key=lambda m: m.name)


def read_rows(registry):
    """The registry's machine items (nova-config machine list --json), or ValueError with words an AI can act on."""
    from . import registry_tool
    if not registry:
        raise ValueError("No fleet registry is bound to this conversation, so the fleet cannot be listed.")
    try:
        result = registry_tool.call(registry, {"args": ["machine", "list", "--json"]})
    except (OSError, subprocess.TimeoutExpired):
        raise ValueError("The fleet's registry could not be read.") from None
    try:
        if result.get("isError"):
            raise ValueError
        return json.loads(result["content"][0]["text"])["items"]
    except (ValueError, KeyError, IndexError, TypeError):
        raise ValueError("The fleet's registry could not be read: "
                         f"{result.get('content', [{}])[0].get('text', '')[:200]}") from None


def find(machines, host):
    """The machine `host` names: its name, `<name>.<tailnet>.ts.net`, or its address, case and a trailing dot aside;
    None when no machine has that name."""
    if not isinstance(host, str):
        return None
    wanted = host.lower().rstrip(".")
    for machine in machines:
        name = machine.name.lower().rstrip(".")
        if (wanted in (name, machine.address.lower().rstrip("."))
                or re.fullmatch(re.escape(name) + r"\.[^.]+\.ts\.net", wanted)):
            return machine
    return None


def known_hosts(home):
    """The host key files ssh checks a machine against (never a key to log in with): nexus's own, then the fleet's
    generated file and the login's, which hold the machines' keys the fleet plays recorded."""
    return [str(Path(home) / ".nexus" / "server" / "fleet-ssh" / "known_hosts"),
            str(Path(home) / ".ssh" / "nova-fleet.known_hosts"), str(Path(home) / ".ssh" / "known_hosts")]


def ssh_options(machine, key, home):
    """ssh's options that reach `machine`, the same way for every one and fail-closed: no ssh config read at all
    (-F /dev/null: neither the login's ~/.ssh/config nor the system's), the registry's address as HostName and its
    user, nexus's fleet key `key` alone (IdentitiesOnly, IdentityAgent none: no default key, no agent), no forwarding
    of any kind, batch mode, and the host's key checked strictly. The name stays ssh's destination. The registry has
    no port field: ssh's own default, 22."""
    if not key:
        raise ValueError("nexus_ssh has no fleet key.")
    options = ["-F", "/dev/null", "-i", key, "-oIdentitiesOnly=yes", "-oIdentityAgent=none", "-oForwardAgent=no",
               "-oForwardX11=no", "-oClearAllForwardings=yes", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes",
               "-oUserKnownHostsFile=" + " ".join(known_hosts(home))]
    if machine.address:
        options.append(f"-oHostName={machine.address}")
    if machine.user:
        options.append(f"-oUser={machine.user}")
    return options


# --- online state: the server's tailscale, cached --------------------------------------------------------------------

def tailscale_program(which=shutil.which):
    found = which("tailscale")
    if found:
        return found
    return next((p for p in TAILSCALE_PATHS if os.access(p, os.X_OK)), None)


def run_tailscale(program, timeout=8):
    """`tailscale status --json`'s output (bytes), or None when it does not answer."""
    try:
        done = subprocess.run([program, "status", "--json"], capture_output=True, timeout=timeout,
                              stdin=subprocess.DEVNULL, check=False)
    except (OSError, subprocess.TimeoutExpired):
        return None
    return done.stdout if done.returncode == 0 else None


def parse_tailscale(raw):
    """{address or host name (lower case): (online, last seen, is the server itself)} from tailscale's status JSON."""
    try:
        status = json.loads(raw)
    except (TypeError, ValueError):
        return None
    if not isinstance(status, dict):
        return None
    out = {}

    def add(peer, own):
        if not isinstance(peer, dict):
            return
        online = bool(peer.get("Online")) or own
        seen = peer.get("LastSeen") if isinstance(peer.get("LastSeen"), str) else ""
        seen = "" if seen.startswith("0001-") else seen
        for key in (str(peer.get("DNSName") or "").rstrip("."), str(peer.get("HostName") or "")):
            if key:
                out[key.lower()] = (online, seen, own)

    peers = status.get("Peer")
    for peer in (peers.values() if isinstance(peers, dict) else ()):
        add(peer, False)
    add(status.get("Self"), True)
    return out


def online_table(now, cache_dir, run=None, which=shutil.which):
    """tailscale's view, from the cache when it is under TAILSCALE_TTL seconds old (`now`, seconds since the epoch),
    else read again and cached; None when tailscale is not there or does not answer (the walk then says unknown)."""
    cache = Path(cache_dir) / "tailscale.json" if cache_dir else None
    if cache is not None:
        try:
            held = json.loads(cache.read_text())
            if 0 <= now - held["at"] < TAILSCALE_TTL:
                return {k: tuple(v) for k, v in held["table"].items()}
        except (OSError, ValueError, KeyError, TypeError):
            pass
    if run is None:
        program = tailscale_program(which)
        if program is None:
            return None
        run = lambda: run_tailscale(program)  # noqa: E731
    table = parse_tailscale(run())
    if table is not None and cache is not None:
        _write_private(cache, json.dumps({"at": now, "table": table}))
    return table


def _write_private(path, text):
    try:
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        temp = path.with_name(path.name + f".{os.getpid()}.tmp")
        try:
            os.unlink(temp)
        except FileNotFoundError:
            pass
        fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
        with os.fdopen(fd, "w") as stream:
            stream.write(text)
        os.replace(temp, path)
    except OSError:
        pass


def online_of(machine, table):
    """(state word, last seen) of `machine` in tailscale's table: online, offline, server (this machine) or unknown."""
    if table is None:
        return "unknown", ""
    found = table.get(machine.address.lower().rstrip(".")) or table.get(machine.name.lower())
    if found is None:
        return "unknown", ""
    online, seen, own = found
    if own:
        return "server", ""
    return ("online" if online else "offline"), seen


def offline_refusal(machine, table, tool):
    """Why `tool` should not try `machine` now, when tailscale says it is offline; None otherwise (unknown is tried)."""
    state, seen = online_of(machine, table)
    if state != "offline":
        return None
    return (f"{machine.name} is offline (tailscale{', last seen ' + seen if seen else ''}), so {tool} cannot reach it "
            f"now. {WALK_HINT}.")


# --- the words -------------------------------------------------------------------------------------------------------

def render_hosts(machines, table, *, server_name=None):
    """The walk: one block per machine, and the round trip to a command on one by its name."""
    lines = [f"The fleet: {len(machines)} machines (registry). Use the name as host in nexus_ssh. Detail and the full "
             "note: nexus_ssh {\"action\":\"host\",\"host\":\"<name>\"}."]
    for machine in machines:
        state, seen = online_of(machine, table)
        is_server = state == "server" or (server_name is not None and machine.name == server_name)
        if is_server:
            state = "server"
        hardware = ", ".join(x for x in (
            "/".join(x for x in (machine.os, machine.arch) if x),
            f"{machine.cores} cores" if machine.cores else "",
            machine.memory or "") if x)
        if is_server:
            ssh = "no (this is the nexus server; nexus_ssh reaches the other machines)"
        elif machine.ssh_refusal():
            ssh = "no (never work)"
        else:
            ssh = "offline" if state == "offline" else "yes"
        status = {"server": "this nexus server", "online": "online",
                  "offline": "OFFLINE" + (f" (last seen {seen})" if seen else ""),
                  "unknown": "online state unknown (no tailscale answer)"}[state]
        lines += ["", f"{machine.name}  {machine.address or '-'}  {status}" + ("  NEVER WORK" if machine.never_work else ""),
                  f"  {hardware or 'hardware not in the registry'}; roles: {machine.roles or '-'}",
                  f"  nexus_ssh: {ssh}",
                  f"  policy: {machine.policy_line}"]
    lines += ["", "Round trip: pick a name above, then nexus_ssh {\"action\":\"run\",\"host\":\"<name>\",\"command\":\"uname -a\"}."]
    return "\n".join(lines)


def render_host(machine, table, *, server_name=None):
    state, seen = online_of(machine, table)
    is_server = state == "server" or (server_name is not None and machine.name == server_name)
    lines = [machine.name,
             f"  address: {machine.address or '-'}" + (f"; public {machine.public}" if machine.public else ""),
             f"  ssh: user {machine.user or '-'} at the address, port 22, nexus's fleet key",
             f"  state: {'this nexus server' if is_server else state}" + (f" (last seen {seen})" if seen else ""),
             f"  os {machine.os or '-'}, arch {machine.arch or '-'}, cores {machine.cores or '-'}, memory "
             f"{machine.memory or '- (not in the registry)'}",
             f"  roles: {machine.roles or '-'}"]
    if is_server:
        lines.append("  nexus_ssh: no (this is the nexus server)")
    else:
        refusal = machine.ssh_refusal()
        lines.append(f"  nexus_ssh: {'no: ' + refusal if refusal else 'yes'}")
    lines += [f"  policy: {machine.policy_line}", f"  note: {' '.join(machine.note.split()) or '-'}"]
    return "\n".join(lines)


def now_seconds():
    return time.time()
