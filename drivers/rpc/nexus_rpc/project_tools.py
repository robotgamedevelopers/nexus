"""Per-turn MCP connection to commands run inside the configured project wall."""
import asyncio
from contextlib import asynccontextmanager
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import signal
import subprocess
import sys
import tempfile

from . import broker_tools, bus_tool, config_tool, vault_tool, registry_tool, cairn_tool, nova_tool, reserve_tool, roadmap_tool, sprint_tool, toolkit
from .account_runtime import nova_reserve_dir, nova_stand_ins
from .antigravity_account import write_project_agents
from .git_grant import SOCKET_ROOT
from .grok_account import WORKER as GROK_WORKER

COMMAND = "project_shell"
TOOL = {"name": COMMAND, "description": "Run a shell command in your home, the assigned project, with write access: read and edit files, git commit, pull and push, build and test here. Your harness's own shell and file tools may be off in Nexus; this one is not.",
        "inputSchema": {"type": "object", "properties": {"command": {"type": "string"}},
                        "required": ["command"], "additionalProperties": False}}


def permission(params, session, tools):
    call = params.get("toolCall", {})
    args = call.get("args", {})
    name = call.get("name")
    # ACP uses a dispatcher for a fresh session and can name the tool directly on resume.
    registered = name in {f"mcp_nexus_project_{tool}" for tool in tools}
    if name == "call_mcp_tool":
        registered = (args.get("ServerName") == "nexus_project" and args.get("ToolName") in tools
                      and call.get("rawInput") == args)
    # Grok reaches MCP tools only through its use_tool meta-tool, and names the catalog key server__tool.
    raw = call.get("rawInput")
    meta = call.get("_meta")
    if name is None and isinstance(raw, dict) and raw.get("variant") == "UseTool" and isinstance(meta, dict):
        registered = (isinstance(meta.get("x.ai/tool"), dict) and meta["x.ai/tool"].get("name") == "use_tool"
                      and raw.get("tool_name") in {f"nexus_project__{tool}" for tool in tools})
    # Grok asks before its task tool starts a sub-agent, on the parent's session; the sub-agent's own calls come on
    # the parent's session too (the child named in _meta x.ai/requestingSessionId), so they pass the check below.
    # Only the worker type has the parent's tools and no others (grok_account.WORKER); Grok's general-purpose type,
    # the one an omitted subagent_type starts, has every built-in tool, so it is refused.
    if (name is None and tools and isinstance(raw, dict) and raw.get("variant") == "Task" and isinstance(meta, dict)
            and isinstance(meta.get("x.ai/tool"), dict) and meta["x.ai/tool"].get("name") == "task"):
        registered = raw.get("subagent_type") == GROK_WORKER
    allowed = bool(session and params.get("sessionId") == session and registered)
    # Anything else is rejected, and only that call: "cancelled" cancels the prompt, and Grok then ends the whole
    # turn ("The ACP harness ended the turn before completion") over one call to a tool it was not served.
    for kind in ("allow_once",) if allowed else ("reject_once",):
        for option in params.get("options", []):
            if option.get("kind") == kind and isinstance(option.get("optionId"), str):
                return {"outcome": "selected", "optionId": option["optionId"]}
    return {"outcome": "cancelled"}


def muse_choice(params, session, tools):
    """The choiceId a Muse `approval/request` gets: allow once for a tool this driver serves to this session (the
    session MCP server is named "nexus", so Muse names its tools mcp__nexus__<tool>), else the choice that rejects."""
    choices = [c for c in params.get("availableChoices") or [] if isinstance(c, dict) and isinstance(c.get("choiceId"), str)]
    subject = params.get("subject")
    if (session and params.get("sessionId") == session and isinstance(subject, dict) and subject.get("kind") == "tool"
            and subject.get("toolName") == params.get("toolName")
            and params.get("toolName") in {f"mcp__nexus__{tool}" for tool in tools}):
        for choice in choices:
            if choice.get("decision") == "approved" and choice.get("scope") == "once":
                return choice["choiceId"]
    rejects = [c for c in choices if c.get("decision") in ("abort", "denied")]
    for choice in sorted(rejects, key=lambda c: c.get("scope") != "once"):
        return choice["choiceId"]
    return None


# The login's private state: never the workspace, and never opened to the shell as a toolchain.
PROTECTED = (".nexus", ".ssh", ".config", ".codex", ".claude", ".gemini", ".grok", ".local/share", "Library")
# The PATH a shell gets when the person's own shell startup gives none.
SYSTEM_PATH = "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
# Directories the wall reads without a grant, so a PATH folder in one needs none.
_SYSTEM = tuple(map(Path, ("/usr", "/bin", "/sbin", "/System", "/Library", "/Applications", "/opt/homebrew")))
# An install prefix the wall reads while refusing its parent's own metadata: a tool that resolves its links (Go
# finding its GOROOT from /opt/homebrew/bin/go) then fails, so a PATH folder in one also gets the parent read.
_PREFIX_PARENTS = {"darwin": (Path("/opt"),)}.get(sys.platform, ())
_MARK = "nexus-room-path:"
_REPOSITORY = re.compile(r"[A-Za-z0-9_-]+/[A-Za-z0-9_.-]+")


def workspace_root(cwd, keep_out):
    root = Path(cwd).resolve(strict=True)
    home = Path.home()
    protected = [home / p for p in PROTECTED]
    if not Path(cwd).is_absolute() or not root.is_dir() or home.is_relative_to(root):
        raise ValueError("Choose a dedicated project directory")
    for path in [*protected, *map(Path, keep_out)]:
        path = path.resolve()
        if root.is_relative_to(path) or path.is_relative_to(root):
            raise ValueError("Workspace overlaps a protected directory")
    return root


def login_path(shell=None, home=None, timeout=10):
    """The PATH the person's own shell startup gives a command: what a Claude or Codex room's shell finds on it."""
    entry = pwd.getpwuid(os.getuid())
    shell = shell or entry.pw_shell
    home = str(home or Path.home())
    if not shell or not os.path.isabs(shell) or not os.access(shell, os.X_OK):
        return SYSTEM_PATH
    env = {"HOME": home, "PATH": SYSTEM_PATH, "LANG": "en_US.UTF-8", "USER": entry.pw_name,
           "LOGNAME": entry.pw_name, "SHELL": shell}
    try:
        # Started in /, never in the home directory: nothing nexus starts works in it (docs/policy.md, "The process
        # wall"); the shell still reads its own start-up files by HOME.
        out = subprocess.run([shell, "-c", f'printf "\\n%s%s" {_MARK} "$PATH"'], env=env, cwd="/",
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                             timeout=timeout, start_new_session=True, check=False).stdout
    except (OSError, subprocess.SubprocessError):
        return SYSTEM_PATH
    text = out.decode(errors="replace")
    found = text.rsplit("\n" + _MARK, 1)[1] if "\n" + _MARK in text else ""
    # Only absolute folders: a relative entry (".") would follow the shell's working directory.
    folders = []
    for folder in [*found.split(":"), *SYSTEM_PATH.split(":")]:
        if os.path.isabs(folder) and "\n" not in folder and folder not in folders:
            folders.append(folder)
    return ":".join(folders)


def _under(path, other):
    return path == other or path.is_relative_to(other)


def toolchain_reads(path, protected, home=None):
    """What the shell must read to run what is on its PATH: each PATH folder, the toolchain root each link in it
    leads to (sdk/bin/go -> sdk/go1.26.10), and an install prefix's parent the wall needs (_PREFIX_PARENTS); never a
    protected directory, the home itself, a volume or a user's home whole."""
    home = Path(home or Path.home()).resolve()
    guarded = [Path(p).resolve() for p in protected]

    def allowed(c):
        if c == Path("/") or c.parent in (Path("/"), Path("/Users"), Path("/Volumes")) or _under(home, c):
            return False
        return c.is_dir() and not any(_under(c, g) or _under(g, c) for g in guarded)

    reads = []

    def add(c):
        if c not in reads and not any(_under(c, s) for s in _SYSTEM) and allowed(c):
            reads.append(c)

    for folder in path.split(":"):
        d = Path(folder)
        if not d.is_absolute() or not d.is_dir():
            continue
        d = d.resolve()
        for parent in _PREFIX_PARENTS:
            if d.is_relative_to(parent) and parent not in reads:
                reads.append(parent)
        add(d)
        if any(_under(d, s) for s in _SYSTEM):
            continue
        try:
            links = sorted(e for e in d.iterdir() if e.is_symlink())
        except OSError:
            continue
        for link in links:
            try:
                target = link.resolve(strict=True)
            except (OSError, RuntimeError):
                continue
            # A link into a folder beside the PATH folder (sdk/bin/dotnet -> sdk/dotnet-10/dotnet) is that
            # toolchain; elsewhere only a program in a toolchain's own bin, the toolchain the folder above it.
            if target.is_relative_to(d.parent) and not target.is_relative_to(d):
                add(d.parent / target.relative_to(d.parent).parts[0])
            elif target.parent.name == "bin":
                add(target.parent.parent)
    # A grant inside another adds nothing.
    return [r for r in reads if not any(o != r and _under(r, o) for o in reads)]


# A conversation id the spill grant names a directory by: letters, digits, '-' and '_' only, so no id reaches another
# directory ('/', '..') or matches more than itself in a glob ('*', '?', '[').
_CONVERSATION = re.compile(r"[0-9A-Za-z][0-9A-Za-z_-]{0,127}")


def spill_reads(home, layout, conversation):
    """The directories where the harness keeps the tool outputs of the one conversation `conversation` that were too
    large for the turn (its provider module's SPILL: a folder under the account home `home`, and a glob under it with
    {id}), for the project shell to read: none for a harness that keeps none, an id that is not one, or a conversation
    that has spilled nothing yet. Never another conversation's, never anything a link leads to: each directory, and
    every folder from the account home down to it, is its own real path, owned by this login."""
    if not layout or not isinstance(conversation, str) or not _CONVERSATION.fullmatch(conversation):
        return []
    folder, pattern = layout
    try:
        account = Path(home).resolve(strict=True)
        base = account / folder
        if base.resolve(strict=True) != base:
            return []
    except (OSError, RuntimeError):
        return []
    reads = []
    for found in sorted(base.glob(pattern.format(id=conversation))):
        try:
            info = found.lstat()
            if found.resolve(strict=True) != found or not found.is_dir() or info.st_uid != os.getuid():
                continue
        except (OSError, RuntimeError):
            continue
        reads.append(found)
    return reads


def with_spill(setup, spill, wall):
    """The shell's setup for one project_shell call: its reads and this conversation's spilled tool output, read only,
    looked up at the call (`spill`, a spill_reads for the conversation the harness reports now; its folder appears
    with the first output too large for the turn). An admin's shell (no wall) reads it already."""
    found = spill() if spill and wall is not None else []
    return {**setup, "reads": [*setup["reads"], *(f for f in found if f not in setup["reads"])]} if found else setup


def github_route(routes):
    """The server profile's GitHub route for this AI (work-routes.json), as the shell's GitHub CLI and Git use it:
    the AI's own gh login directory, and its repository's GitHub SSH origin taken over HTTPS through that login."""
    if not routes:
        return None
    route = json.loads(routes)
    repository, config = route.get("repository"), route.get("ghConfig")
    if (not isinstance(repository, str) or not _REPOSITORY.fullmatch(repository) or ".." in repository
            or not isinstance(config, str) or not os.path.isabs(config)):
        raise ValueError("Invalid work routes in the server profile.")
    directory = Path(config).resolve(strict=True)
    home = Path.home().resolve()
    if not directory.is_dir() or _under(home, directory) or any(
            _under(directory, (home / p).resolve()) or _under((home / p).resolve(), directory)
            for p in (".nexus", ".ssh")):
        raise ValueError("The work route's ghConfig must be the AI's own GitHub CLI directory.")
    env = {"GH_CONFIG_DIR": str(directory), "GH_PROMPT_DISABLED": "1", "GIT_TERMINAL_PROMPT": "0",
           "GIT_CONFIG_COUNT": "2",
           "GIT_CONFIG_KEY_0": "credential.https://github.com.helper", "GIT_CONFIG_VALUE_0": "!gh auth git-credential",
           "GIT_CONFIG_KEY_1": f"url.https://github.com/{repository}.git.insteadOf",
           "GIT_CONFIG_VALUE_1": f"git@github.com:{repository}.git"}
    return {"reads": [directory], "env": env}


def room_setup(keep_out=(), account=None, routes=None, path=None, reserve=nova_reserve_dir):
    """The shell's PATH, its read grants and its extra environment, worked out once per driver."""
    path = path or login_path()
    # Inside Nexus the nova-* commands that have a nexus tool answer with its name (policy/nova_steer.py).
    stand_ins = nova_stand_ins()
    if stand_ins:
        path = stand_ins + ":" + path
    # Each folder by its real path: the wall grants real paths, and cannot follow a link in a folder it does not grant.
    path = ":".join(dict.fromkeys(str(Path(f).resolve()) if Path(f).is_dir() else f for f in path.split(":")))
    protected = [Path.home() / p for p in PROTECTED] + [Path(p) for p in keep_out]
    if account:
        protected.append(Path(account))
    reads = toolchain_reads(path, protected)
    env = {}
    github = github_route(routes)
    if github:
        reads += [r for r in github["reads"] if r not in reads]
        env.update(github["env"])
    # nova-reserve's machine directory, written by the shell (shell_command); None when this machine has none.
    return {"path": path, "reads": reads, "env": env, "reserve": reserve()}


# ssh -G options a host's block keeps as they are; the file options are linked into the view, and the rest of
# what ssh -G prints is ssh's defaults.
_SSH_KEEP = ("hostname", "user", "port", "identitiesonly", "hostkeyalias", "proxyjump", "stricthostkeychecking",
             "connecttimeout", "serveraliveinterval", "serveralivecountmax")
_SSH_FILES = ("identityfile", "certificatefile", "userknownhostsfile")


def ssh_hosts(ssh_dir):
    """The concrete host aliases of the login's ssh config and the files it includes: no pattern or negation."""
    hosts, seen = [], set()

    def read(path, depth):
        if depth > 8 or path in seen:
            return
        seen.add(path)
        try:
            lines = path.read_text(errors="replace").splitlines()
        except OSError:
            return
        for line in lines:
            words = line.replace("=", " ", 1).split()
            if len(words) < 2:
                continue
            key = words[0].lower()
            if key == "host":
                hosts.extend(w for w in words[1:] if not any(c in w for c in "*?!%\"") and w not in hosts)
            elif key == "include":
                for pattern in words[1:]:
                    pattern = os.path.expanduser(pattern)
                    pattern = pattern if os.path.isabs(pattern) else str(ssh_dir / pattern)
                    for match in sorted(Path("/").glob(pattern.lstrip("/"))):
                        read(match, depth + 1)

    read(ssh_dir / "config", 0)
    return hosts


def ssh_settings(host, ssh="/usr/bin/ssh", timeout=10):
    """What the login's ssh resolves for one host (ssh -G connects nowhere), as option -> values."""
    try:
        out = subprocess.run([ssh, "-G", "--", host], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL, timeout=timeout, check=True, start_new_session=True).stdout
    except (OSError, subprocess.SubprocessError):
        return {}
    settings = {}
    for line in out.decode(errors="replace").splitlines():
        key, _, value = line.partition(" ")
        if key in _SSH_KEEP or key in _SSH_FILES:
            settings.setdefault(key, []).extend(value.split(" ") if key == "userknownhostsfile" else [value])
    return settings


def ssh_view(view, ssh_dir=None, resolve=ssh_settings):
    """A private copy of the login's ssh setup, as a Claude room's shell uses it, in `view`: a flattened config for
    every host alias, and a hard link to each certificate and known-hosts file it names that exists and to each
    identity's public key (never the private one). ssh
    scp and sftp on the shell's PATH (view/bin) use that config. The wall grants `view` read-only, never ~/.ssh: the
    wall grants only directories, and a hard link to a file is that file. Returns the files linked (their real paths), or None with no ssh config."""
    ssh_dir = Path(ssh_dir or Path(pwd.getpwuid(os.getuid()).pw_dir) / ".ssh")
    hosts = ssh_hosts(ssh_dir)
    if not hosts:
        return None
    names, linked = {}, []

    def link(value):
        source = Path(os.path.expanduser(value))
        if not source.is_absolute() or "%" in value:
            return None
        try:
            source = source.resolve(strict=True)
            if not source.is_file():
                return None
            if source not in names:
                name = source.name
                while name in names.values() or name in ("config", "bin"):
                    name = "_" + name
                os.link(source, view / name)
                names[source] = name
                linked.append(source)
        except OSError:
            return None
        return str(view / names[source])

    blocks = []
    for host in hosts:
        settings = resolve(host)
        if not settings:
            continue
        lines = [f"Host {host}"]
        for key in _SSH_KEEP:
            for value in settings.get(key, []):
                if value and value != "none" and "\n" not in value:
                    lines.append(f'  {key} "{value}"')
        for key in _SSH_FILES:
            values = settings.get(key, [])
            if key == "identityfile":
                # Never a private key in the wall (Glenn, 2026-11-29: keys stay unreadable): its public half only,
                # and ssh to the fleet goes through the nexus_ssh tool (broker_tools.py).
                values = [v + ".pub" for v in values]
            files = [f for f in map(link, values) if f]
            if key == "userknownhostsfile":
                files = files or ["/dev/null"]
                lines.append(f"  {key} " + " ".join(f'"{f}"' for f in files))
            else:
                lines += [f'  {key} "{f}"' for f in files]
        # The wall refuses to bind a unix socket, so the room has no master of its own, and the login's are in ~/.ssh.
        lines += ["  controlmaster no", "  controlpath none", "  updatehostkeys no"]
        blocks.append("\n".join(lines))
    (view / "config").write_text("\n\n".join(blocks) + "\n")
    (view / "config").chmod(0o600)
    (view / "bin").mkdir(mode=0o700)
    for program in ("ssh", "scp", "sftp"):
        wrapper = view / "bin" / program
        wrapper.write_text(f"#!/bin/sh\nexec /usr/bin/{program} -F '{view}/config' \"$@\"\n")
        wrapper.chmod(0o700)
    return linked


def shell_command(wall, root, scratch, command, setup=None):
    setup = setup or {"path": SYSTEM_PATH, "reads": [], "env": {}}
    if wall is None:
        # ais.json's admin (--no-sandbox): no wall, the login's own HOME and environment.
        env = {**os.environ, "PATH": setup["path"], "TMPDIR": str(scratch), "TMPPREFIX": str(scratch) + "/zsh"}
        return ["/bin/sh", "-c", command], env
    # zsh writes a here-document under TMPPREFIX, /tmp/zsh unless set: the scratch directory, which the wall writes.
    env = {"PATH": setup["path"], "HOME": str(scratch), "TMPDIR": str(scratch), "TMPPREFIX": str(Path(scratch) / "zsh"),
           "LANG": "en_US.UTF-8", **setup["env"]}
    argv = [str(wall)]
    for read in setup["reads"]:
        argv += ["--read", str(read)]
    argv += ["--write", str(root), "--write", str(scratch)]
    # nova-reserve's machine directory, and nothing else of /var/tmp: a reservation a command takes there opens its
    # gate and slot locks to write (account_runtime.nova_reserve_dir).
    if setup.get("reserve"):
        argv += ["--write", str(setup["reserve"])]
    # The GitHub grant's sockets (git_grant): the wall reaches a unix socket only inside a --write.
    for write in setup.get("writes", []):
        argv += ["--write", str(write)]
    for name in ["TMPDIR", "TMPPREFIX", *setup["env"]]:
        argv += ["--env", name]
    return [*argv, "--", "/bin/sh", "-c", command], env


async def shell(wall, root, scratch, command, setup=None):
    if not isinstance(command, str) or not command.strip() or len(command.encode()) > 131072:
        raise ValueError("Supply a nonempty project command")
    argv, env = shell_command(wall, root, scratch, command, setup)
    proc = await asyncio.create_subprocess_exec(
        *argv, cwd=root, env=env, start_new_session=True,
        stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
    output = bytearray()
    truncated = False
    try:
        async with asyncio.timeout(600):
            while chunk := await proc.stdout.read(32768):
                available = 131072 - len(output)
                output.extend(chunk[:available])
                truncated |= len(chunk) > available
            await proc.wait()
    finally:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        await proc.wait()
    text = bytes(output).decode(errors="replace")
    if truncated:
        text += "\n[output truncated]"
    return {"content": [{"type": "text", "text": f"Exit {proc.returncode}\n{text}"}], "isError": proc.returncode != 0}


def listed_tools(*, shell=False, broker=None, toolkit_path=None, reserve=None, fleet_config=None, sprint=None,
                 vault=None, cairn=None, roadmap=None, nova=None, sandbox=None, query_bus=None, native_send=None,
                 sender=None):
    """The tools this server lists for a session with these bindings. Codex runs with approval_policy never, so every
    one but project_shell must be in codex_account.APPROVED_TOOLS, or Codex refuses its call."""
    tools = [TOOL] if shell else []
    if broker:
        tools += broker_tools.TOOLS
    if toolkit_path:
        tools.append(toolkit.TOOL)
    if reserve:
        tools.append(reserve_tool.TOOL)
    if fleet_config:
        tools.append(config_tool.TOOL)
    if sprint:
        tools.append(sprint_tool.TOOL)
    if vault:
        tools += [vault_tool.TOOL, registry_tool.TOOL]
    if cairn:
        tools.append(cairn_tool.TOOL)
    if roadmap:
        tools.append(roadmap_tool.TOOL)
    if nova:
        tools += nova_tool.listed(sandbox)
    if query_bus:
        tools.append(bus_tool.STATUS_TOOL)
    if native_send:
        tools.append(bus_tool.NATIVE_TOOL)
    elif sender:
        tools += bus_tool.respond(sender, {"method": "tools/list"})["tools"]
    return tools


def progress_to(writer, params):
    """A tool's output streamed to the harness as it comes: an MCP progress notification per line, when the call
    carried a progressToken, else nothing (the result still carries the output)."""
    meta = params.get("_meta")
    token = meta.get("progressToken") if isinstance(meta, dict) else None
    if not isinstance(token, (str, int)) or isinstance(token, bool):
        return None
    count = 0

    async def progress(line):
        nonlocal count
        count += 1
        note = {"jsonrpc": "2.0", "method": "notifications/progress",
                "params": {"progressToken": token, "progress": count, "message": line}}
        writer.write(json.dumps(note).encode() + b"\n")
        await writer.drain()
    return progress


def _room_link(base, sid):
    return base / ("session-" + hashlib.sha256(sid.encode()).hexdigest()[:32])


def resumed_room(base, resume):
    """The room the conversation `resume` began in (keep_room), when it is still there."""
    if not resume:
        return None
    try:
        room = _room_link(base, resume).resolve(strict=True)
    except OSError:
        return None
    return room if room.parent == base.resolve() and room.is_dir() else None


def keep_room(room, sid):
    """Names `room` for its conversation `sid`, so that every later turn of it, in this driver or a later one, runs in
    the same room: Antigravity resumes a conversation in the room it began in, and finds its agents (the sub-agent
    type among them) only there."""
    link = _room_link(room.parent, sid)
    try:
        if os.readlink(link) == room.name:
            return
        os.unlink(link)
    except FileNotFoundError:
        pass
    os.symlink(room.name, link)


@asynccontextmanager
async def project_tools(home, cwd, keep_out, sender=None, *, native_send=None, query_bus=None, roadmap=None, fleet_config=None, vault=None, cairn=None, reserve=None, toolkit_path=None, wall=None, routes=None, admin=False, git_grant=None, broker=None, sprint=None, nova=None, resume=None, spill=None):
    # spill: the directories of this conversation's spilled tool output, asked at each project_shell call (spill_reads).
    # nexus_sandbox runs the packaged sandbox, an admin's session included (whose shell has no wall).
    sandbox = wall
    # nexus_fleet's context: the admin mark, and the server's fleet-config directory and the AI's name.
    nova_fleet = nova_tool.fleet_context(admin, fleet_config)
    root = (Path(cwd).resolve(strict=True) if admin else workspace_root(cwd, keep_out)) if cwd else None
    if admin:
        wall = None
    elif root and (not wall or not os.path.isabs(wall) or not os.access(wall, os.X_OK)):
        raise ValueError("Project work requires the sandbox packaged with this Nexus server")
    setup = (({"path": await asyncio.to_thread(login_path), "reads": [], "env": {}} if admin else
              await asyncio.to_thread(room_setup, keep_out, home, routes)) if root else None)
    if setup and git_grant and not admin:
        # The AI's own GitHub repository through the driver (git_grant.py): its git pushes and fetches there with no
        # key in the wall. A work route's own GitHub settings, when there are any, come after and win.
        setup = {**setup, "writes": [git_grant.directory], "env": {**git_grant.env, **setup["env"]}}
    # The account room is read-only to the vendor. Only its trusted driver writes the MCP configuration.
    room_base = home / "room"
    room_base.mkdir(mode=0o700, exist_ok=True)
    # A conversation's room is kept for its life, and its configuration written again at each turn's start.
    room = resumed_room(room_base, resume) or Path(tempfile.mkdtemp(dir=room_base, prefix="project-"))
    with tempfile.TemporaryDirectory(dir=SOCKET_ROOT, prefix="nxm-") as ipc, \
            tempfile.TemporaryDirectory(prefix="nx-work-") as scratch, \
            tempfile.TemporaryDirectory(dir=home, prefix="ssh-") as view:
        # The ssh view is beside the account's room, never in it: the vendor's own sandbox does not read it.
        if setup and not admin:
            view = Path(view).resolve()
            if await asyncio.to_thread(ssh_view, view) is not None:
                setup = {**setup, "path": f"{view}/bin:{setup['path']}", "reads": [*setup["reads"], view]}
        socket =Path(ipc).resolve() / "mcp"
        clients = set()

        async def serve(reader, writer):
            task = asyncio.current_task()
            clients.add(task)
            try:
                while line := await reader.readline():
                    msg = json.loads(line)
                    if "id" not in msg:
                        continue
                    reply = {"jsonrpc": "2.0", "id": msg["id"]}
                    try:
                        method, params = msg.get("method"), msg.get("params", {})
                        if method == "initialize":
                            result = {"protocolVersion": params["protocolVersion"], "capabilities": {"tools": {}},
                                      "serverInfo": {"name": "nexus_project", "version": "1"}}
                        elif method == "ping":
                            result = {}
                        elif method == "tools/list":
                            result = {"tools": listed_tools(
                                shell=bool(root), broker=broker, toolkit_path=toolkit_path, reserve=reserve,
                                fleet_config=fleet_config, sprint=sprint, vault=vault, cairn=cairn, roadmap=roadmap,
                                nova=nova, sandbox=sandbox, query_bus=query_bus, native_send=native_send,
                                sender=sender)}
                        elif method == "tools/call" and broker and params.get("name") in broker_tools.NAMES:
                            # GitHub and ssh on the person's logins, run here outside the AI's sandbox (broker_tools).
                            # A copy reads from or lands in the AI's work directory or its tmp (its TMPDIR and /tmp).
                            result = await broker_tools.call(params["name"], params.get("arguments"), **broker,
                                                             tmp=(scratch, "/tmp"))
                        elif method == "tools/call" and toolkit_path and params.get("name") == toolkit.NAME:
                            result = await asyncio.to_thread(toolkit.call, toolkit_path, params.get("arguments", {}))
                        elif method == "tools/call" and reserve and params.get("name") == reserve_tool.NAME:
                            result = await asyncio.to_thread(reserve_tool.call, reserve, params.get("arguments", {}))
                        elif method == "tools/call" and sprint and params.get("name") == sprint_tool.NAME:
                            result = await asyncio.to_thread(sprint_tool.call, sprint, params.get("arguments", {}))
                        elif method == "tools/call" and fleet_config and params.get("name") == config_tool.NAME:
                            result = await asyncio.to_thread(config_tool.call, fleet_config, params.get("arguments", {}))
                        elif method == "tools/call" and vault and params.get("name") == vault_tool.NAME:
                            result = await asyncio.to_thread(vault_tool.call, vault, params.get("arguments", {}))
                        elif method == "tools/call" and vault and params.get("name") == registry_tool.NAME:
                            result = await asyncio.to_thread(registry_tool.call, vault, params.get("arguments", {}))
                        elif method == "tools/call" and cairn and params.get("name") == cairn_tool.NAME:
                            result = await asyncio.to_thread(cairn_tool.call, cairn, params.get("arguments", {}))
                        elif method == "tools/call" and roadmap and params.get("name") == roadmap_tool.NAME:
                            result = await asyncio.to_thread(roadmap_tool.call, roadmap, params.get("arguments", {}))
                        elif (method == "tools/call" and nova and params.get("name") in nova_tool.TOOLS
                              and (params["name"] != "nexus_sandbox" or sandbox)):
                            result = await nova_tool.call(nova, sandbox, params["name"], params.get("arguments", {}),
                                                          progress_to(writer, params), fleet=nova_fleet)
                        elif method == "tools/call" and root and params.get("name") == COMMAND:
                            run = await asyncio.to_thread(with_spill, setup, spill, wall)
                            result = await shell(wall, root, scratch, params["arguments"]["command"], run)
                        elif method == "tools/call" and query_bus and params.get("name") == bus_tool.STATUS:
                            result = await query_bus(params.get("arguments"))
                        elif method == "tools/call" and native_send and params.get("name") == bus_tool.TOOL:
                            # A reply to a nova-bus message goes back over the nova-bus, threaded with --re,
                            # when this AI holds a sender grant; Nexus-native ids stay native.
                            if sender and bus_tool.bus_reply(params.get("arguments")):
                                result = await asyncio.to_thread(bus_tool.respond, sender, msg)
                            else:
                                result = await native_send(bus_tool.native_args(params.get("arguments")))
                        elif method == "tools/call" and sender and params.get("name") == bus_tool.TOOL:
                            result = await asyncio.to_thread(bus_tool.respond, sender, msg)
                        else:
                            reply["error"] = {"code": -32601, "message": "Unknown project tool or method"}
                        if "error" not in reply:
                            reply["result"] = result
                    except (KeyError, TypeError, OSError, ValueError, TimeoutError):
                        reply["error"] = {"code": -32603, "message": "Project tool failed or timed out"}
                    writer.write(json.dumps(reply).encode() + b"\n")
                    await writer.drain()
            except (ConnectionError, ValueError):
                pass
            finally:
                clients.discard(task)
                writer.close()

        server = await asyncio.start_unix_server(serve, str(socket), limit=2**20)
        async with server:
            spec = {"command": "/usr/bin/nc", "args": ["-U", str(socket)]}
            write_project_agents(room / ".agents", json.dumps({"mcpServers": {"nexus_project": spec}}))
            try:
                yield room, socket
            finally:
                server.close()
                for client in list(clients):
                    client.cancel()
                await asyncio.gather(*clients, return_exceptions=True)
