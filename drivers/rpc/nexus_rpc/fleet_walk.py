"""The fleet walk: every machine of the fleet's registry by the name an AI then uses as `host`, in nexus_agent (hosts,
host, spawn) and nexus_ssh (run, copy_to, copy_from). Glenn, 2026-12-09: "Make sure that all AIs can easily walk the
fleet, get the name of each machine etc." and "And then ssh to that machine by name".

One row per registry machine (nova-config machine list): its name and tailnet address, whether it is online now (the
server's `tailscale status --json`, cached a short while), os, arch, cores and memory where the registry has them, its
roles, whether this AI may run work there through nexus_ssh and through nexus_agent, and a policy line in plain words
from the registry's note. The policy is the registry's, read from its note, never a list of names in this code:

- a note that says "managed host only" or "never work" makes the machine never-work: listed, and refused by nexus_ssh
  and nexus_agent with that reason (git-mas, git-robot, mail and web);
- a note with a POLICY paragraph keeps nexus_agent off the machine and quotes the policy (the macbook's: reserved for
  inky); nexus_ssh still reaches it, for the work the policy names;
- any other note gives its first sentence as the policy line (mini-m5: a Mac bench).

The server itself is listed and marked: nexus_ssh never reaches it (broker_tools.ssh_argv), nexus_agent runs there.

Nothing here opens a socket: the registry is read through `read_rows`, tailscale and ssh through injected runners, and
time is an argument (the unit tests give their own)."""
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
CLI_TTL = 600
TAILSCALE_PATHS = ("/opt/homebrew/bin/tailscale", "/usr/local/bin/tailscale", "/usr/bin/tailscale",
                   "/Applications/Tailscale.app/Contents/MacOS/Tailscale")
SERVER_WORDS = ("server", "local")
WALK_HINT = 'nexus_agent {"action":"hosts"} lists every machine with what you may run there'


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

    def agent_refusal(self):
        """Why nexus_agent may not run on this machine, or None."""
        if self.never_work:
            return f"{self.name} is a managed host that never takes work (registry note: {_sentence(self.note, 160)})"
        if self.policy:
            return f"{self.name} is held by its registry POLICY: {self.policy}"
        return None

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


def ssh_options(machine):
    """ssh's options that reach `machine` the same way for every one: the registry's address as HostName and its user,
    given on the command line so they win over any ssh config (ssh takes the first value it is given). The name stays
    ssh's destination, so a config's Host block for it (its known-hosts file, its key algorithms) still applies. The
    registry has no port field: ssh's own (22, or the config's) is used."""
    options = []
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


# --- harness CLIs on a machine: asked over ssh, cached ----------------------------------------------------------------

CLI_PROGRAMS = ("claude", "codex", "grok", "muse", "agy")
CLI_PROBE = ("for p in " + " ".join(CLI_PROGRAMS) + "; do c=$(command -v \"$p\" 2>/dev/null); "
             "for d in \"$HOME/.local/bin\" /opt/homebrew/bin /usr/local/bin \"$HOME/sdk/bin\"; do "
             "[ -n \"$c\" ] || { [ -x \"$d/$p\" ] && c=\"$d/$p\"; }; done; "
             "echo \"nexus-cli $p ${c:-none}\"; done")


def parse_clis(output):
    """{program: path or None} from CLI_PROBE's lines."""
    out = {}
    for line in output.splitlines():
        words = line.split(" ", 2)
        if len(words) == 3 and words[0] == "nexus-cli" and words[1] in CLI_PROGRAMS:
            out[words[1]] = None if words[2] == "none" else words[2]
    return out


def clis_cached(name, now, cache_dir):
    try:
        held = json.loads((Path(cache_dir) / f"clis-{name}.json").read_text())
        if 0 <= now - held["at"] < CLI_TTL:
            return held["clis"]
    except (OSError, ValueError, KeyError, TypeError):
        pass
    return None


def remember_clis(name, now, cache_dir, clis):
    if cache_dir:
        _write_private(Path(cache_dir) / f"clis-{name}.json", json.dumps({"at": now, "clis": clis}))


# --- the words -------------------------------------------------------------------------------------------------------

def may_word(refusal, state):
    if refusal:
        return "no"
    return "yes" if state in ("online", "unknown") else ("offline" if state == "offline" else "yes")


def render_hosts(machines, table, *, agent_harnesses, server_name=None):
    """The walk: one block per machine. `agent_harnesses(machine, is_server)` is the harnesses nexus_agent runs there
    for this AI (agent_tool), or a refusal string."""
    lines = [f"The fleet: {len(machines)} machines (registry). Use the name as host in nexus_ssh and nexus_agent. "
             "Detail and the full note: nexus_agent {\"action\":\"host\",\"host\":\"<name>\"}."]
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
        else:
            refusal = machine.ssh_refusal()
            ssh = "no (never work)" if refusal else may_word(None, state)
        harnesses = agent_harnesses(machine, is_server)
        if machine.never_work:
            agent = "no (never work)"
        elif isinstance(harnesses, str):
            agent = f"no ({harnesses})"
        elif state == "offline":
            agent = "offline"
        else:
            agent = ("yes: " + ", ".join(harnesses)) if harnesses else "no harness"
        status = {"server": "this nexus server", "online": "online", "offline": "OFFLINE" + (f" (last seen {seen})" if seen else ""),
                  "unknown": "online state unknown (no tailscale answer)"}[state]
        lines.append("")
        lines.append(f"{machine.name}  {machine.address or '-'}  {status}"
                     + ("  NEVER WORK" if machine.never_work else ""))
        lines.append(f"  {hardware or 'hardware not in the registry'}; roles: {machine.roles or '-'}")
        lines.append(f"  nexus_ssh: {ssh}; nexus_agent: {agent}")
        lines.append(f"  policy: {machine.policy_line}")
    lines += ["", "Round trip: pick a name above, then nexus_ssh {\"action\":\"run\",\"host\":\"<name>\",\"command\":\"uname -a\"}; "
              "a child agent there: nexus_agent {\"action\":\"spawn\",\"host\":\"<name>\",...}."]
    return "\n".join(lines)


def render_host(machine, table, *, agent_harnesses, clis=None, clis_note="", server_name=None):
    state, seen = online_of(machine, table)
    is_server = state == "server" or (server_name is not None and machine.name == server_name)
    harnesses = agent_harnesses(machine, is_server)
    lines = [f"{machine.name}",
             f"  address: {machine.address or '-'}" + (f"; public {machine.public}" if machine.public else ""),
             f"  ssh: user {machine.user or '(ssh config)'} at the address, port from ssh (the registry names none)",
             f"  state: {'this nexus server' if is_server else state}" + (f" (last seen {seen})" if seen else ""),
             f"  os {machine.os or '-'}, arch {machine.arch or '-'}, cores {machine.cores or '-'}, memory "
             f"{machine.memory or '- (not in the registry)'}",
             f"  roles: {machine.roles or '-'}"]
    if is_server:
        lines.append("  nexus_ssh: no (this is the nexus server)")
    else:
        lines.append(f"  nexus_ssh: {'no: ' + machine.ssh_refusal() if machine.ssh_refusal() else 'yes'}")
    refusal = machine.agent_refusal()
    if refusal:
        lines.append(f"  nexus_agent: no: {refusal}")
    elif isinstance(harnesses, str):
        lines.append(f"  nexus_agent: no: {harnesses}")
    else:
        lines.append(f"  nexus_agent: {', '.join(harnesses) if harnesses else 'no harness'}")
    if clis is not None:
        lines.append("  harness CLIs installed: " + (", ".join(f"{p} ({c})" for p, c in clis.items() if c) or "none")
                     + clis_note)
    elif clis_note:
        lines.append("  harness CLIs installed:" + clis_note)
    lines.append(f"  policy: {machine.policy_line}")
    lines.append(f"  note: {' '.join(machine.note.split()) or '-'}")
    return "\n".join(lines)


def now_seconds():
    return time.time()


# --- ssh: a config of nexus's own (-F) ---------------------------------------------------------------------------------

def fleet_key(root, name, show=None):
    """The fleet key nexus_ssh uses, named: the path in <root>/fleet-ssh/key when the operator wrote one, else the
    first existing IdentityFile the login's ssh resolves for `name` (ssh -G), so the key is named explicitly in
    nexus's own config and no other key, default or agent, is ever offered. None when there is none."""
    chosen = Path(root) / "fleet-ssh" / "key"
    try:
        named = chosen.read_text().strip()
        if os.path.isabs(named) and os.path.isfile(named):
            return named
    except OSError:
        pass
    if show is None:
        def show(host):
            try:
                return subprocess.run(["/usr/bin/ssh", "-G", "--", host], capture_output=True, text=True, timeout=15,
                                      stdin=subprocess.DEVNULL, check=False).stdout
            except (OSError, subprocess.TimeoutExpired):
                return ""
    for line in show(name).splitlines():
        if line.startswith("identityfile "):
            path = os.path.expanduser(line.split(None, 1)[1].strip())
            if os.path.isfile(path):
                return path
    return None


def ssh_config_text(home, key):
    """nexus's ssh config: the fleet's generated host file (known hosts, key algorithms) when the login has one, then
    every host with only `key`, no agent, no forwarding of any kind, batch mode."""
    lines = []
    fleet = Path(home) / ".ssh" / "config.d" / "nova-fleet"
    if fleet.is_file():
        lines.append(f"Include {fleet}")
    lines += ["Host *", f"  IdentityFile {key}", "  IdentitiesOnly yes", "  IdentityAgent none", "  ForwardAgent no",
              "  ForwardX11 no", "  ClearAllForwardings yes", "  BatchMode yes",
              f"  UserKnownHostsFile {Path(home) / '.ssh' / 'known_hosts'} "
              f"{Path(home) / '.ssh' / 'nova-fleet.known_hosts'}", ""]
    return "\n".join(lines)


def write_ssh_config(directory, name, home, key):
    """<directory>/<name>, nexus's ssh config for `key` (0600), written again when it differs; its path."""
    path = Path(directory) / name
    text = ssh_config_text(home, key)
    try:
        if path.read_text() == text:
            return str(path)
    except OSError:
        pass
    _write_private(path, text)
    return str(path)
