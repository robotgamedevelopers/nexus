"""Per-turn MCP connection to commands run inside the configured project wall."""
from . import served, wall_dirs
import asyncio
from contextlib import asynccontextmanager, contextmanager
import contextvars
import errno
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import shutil
import signal
import stat
import subprocess
import sys
import tempfile

from . import broker_tools, bsky_tool, bus_tool, secret_tool, config_tool, house_tool, mail_tool, vault_tool, registry_tool, cairn_tool, nova_tool, reserve_tool, roadmap_tool, roots, sprint_tool, toolkit
from . import result_cap
from .account_runtime import cache_env, nova_reserve_dir, nova_stand_ins
from .tool_link import with_note
from .antigravity_account import write_project_agents
from .git_grant import SOCKET_ROOT, git_identity_env, no_keychain_env, push_guard, with_push_guard
from .grok_account import worker_effort as grok_worker_effort

COMMAND = "project_shell"
TOOL = served.tool(COMMAND)
INTERRUPTED_TEXT = broker_tools.INTERRUPTED_TEXT
# The AI's own timeoutSeconds for a command (roadmap t-fh-own-timeout): any length, no ceiling; tools.json's timeoutArg
# default when it names none.
SHELL_SECONDS = served.lever(COMMAND)[0]


# Antigravity is given nexus_project twice, the same command on the same socket: in session/new's mcpServers (the
# parent's only source at its first request: with mcpServers [] the parent had no MCP tools there, Emma 2026-12-20,
# nexus#2116) and in the room's .agents/mcp_config.json (its sub-agents' only source). agy renames the session's
# server nexus_project_<hash> (8 hex digits: _49fd85b9, _af5dc2d1) when the room's configuration is there as the
# session opens, so backends.acp writes it only after (antigravity_account.write_project_mcp). The alias is still
# answered as nexus's own server, for a conversation whose AI saw it before: refused, agy cancelled the AI's parallel
# calls with it (Emma, 2026-12-19). No other server can carry the name: nexus writes both lists, and the account's own
# configuration is isolated (antigravity_account).
SERVER_ALIAS = re.compile(r"nexus_project(?:_[0-9a-f]{8})?")


def permission(params, session, tools):
    call = params.get("toolCall", {})
    args = call.get("args", {})
    name = call.get("name")
    # ACP uses a dispatcher for a fresh session and can name the tool directly on resume.
    registered = name in {f"mcp_nexus_project_{tool}" for tool in tools}
    if name == "call_mcp_tool":
        server = args.get("ServerName")
        registered = (isinstance(server, str) and SERVER_ALIAS.fullmatch(server) is not None
                      and args.get("ToolName") in tools
                      and call.get("rawInput") == args)
    # Grok reaches MCP tools only through its use_tool meta-tool, and names the catalog key server__tool.
    raw = call.get("rawInput")
    meta = call.get("_meta")
    if name is None and isinstance(raw, dict) and raw.get("variant") == "UseTool" and isinstance(meta, dict):
        tool_name = raw.get("tool_name")
        # A served tool's bare name (use_tool "project_shell", without the nexus_project__ prefix) is let through:
        # Grok has no tool of that name and fails the call itself ("'project_shell' is not a valid MCP tool name"),
        # a result the model reads and goes on from. Refused here instead, Grok cancels the whole turn: on 2026-12-17
        # 64 of Johnny's 182 child workers were cancelled so (probe: allowed, the call fails and the turn ends
        # end_turn). Any other bare name stays refused: use_tool also reaches Grok's own tools by name (open_page,
        # 2026-12-05), and so does another server's tool.
        bare = isinstance(tool_name, str) and tool_name in tools
        registered = (isinstance(meta.get("x.ai/tool"), dict) and meta["x.ai/tool"].get("name") == "use_tool"
                      and bool(tools) and (tool_name in {f"nexus_project__{tool}" for tool in tools} or bare))
    # Grok asks before its task tool starts a sub-agent, on the parent's session; the sub-agent's own calls come on
    # the parent's session too (the child named in _meta x.ai/requestingSessionId), so they pass the check below.
    # Only the worker types have the parent's tools and no others (grok_account.WORKER, and nexus-worker-<effort>: the
    # same tools at another effort, grok_account.worker_effort); Grok's general-purpose type, the one an omitted
    # subagent_type starts, has every built-in tool, so it is refused.
    if (name is None and tools and isinstance(raw, dict) and raw.get("variant") == "Task" and isinstance(meta, dict)
            and isinstance(meta.get("x.ai/tool"), dict) and meta["x.ai/tool"].get("name") == "task"):
        registered = grok_worker_effort(raw.get("subagent_type")) is not None
    allowed = bool(session and params.get("sessionId") == session and registered)
    # Anything else is rejected, and only that call: "cancelled" cancels the prompt, and Grok then ends the whole
    # turn ("The ACP harness ended the turn before completion") over one call to a tool it was not served.
    for kind in ("allow_once",) if allowed else ("reject_once",):
        for option in params.get("options", []):
            if option.get("kind") == kind and isinstance(option.get("optionId"), str):
                return {"outcome": "selected", "optionId": option["optionId"]}
    return {"outcome": "cancelled"}


def object_arguments(msg):
    """`msg` with a tools/call's `arguments` given as a JSON string that parses to an object read as that object, and
    only that (Emma, 2026-12-08, rough edge 26: Antigravity's nexus-worker sub-agents reach the project tools through
    call_mcp_tool and often pass its Arguments as a JSON string, which every tool then refused). Any other string, and
    every other value, is left as it was, so the tool validates it as before and refuses what is no object."""
    params = msg.get("params") if isinstance(msg, dict) else None
    if not isinstance(params, dict) or msg.get("method") != "tools/call" or not isinstance(params.get("arguments"), str):
        return msg
    try:
        parsed = json.loads(params["arguments"])
    except ValueError:
        return msg
    if not isinstance(parsed, dict):
        return msg
    return {**msg, "params": {**params, "arguments": parsed}}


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
# An allow-list, the wall's own (tools/sandbox darwinRoots, models/MCProcessWall.tla): never /System, /Library or
# /Applications whole.
_SYSTEM = tuple(map(Path, ("/usr", "/bin", "/sbin", "/opt/homebrew", "/opt/local", "/System/Library", "/System/Cryptexes",
                           "/System/Volumes/Preboot/Cryptexes", "/System/iOSSupport", "/System/DriverKit",
                           "/Library/Developer", "/Library/Frameworks", "/Library/Apple", "/Library/Java",
                           "/private/var/run/com.apple.security.cryptexd/mnt")))
# An install prefix the wall reads while refusing its parent's own metadata: a tool that resolves its links (Go
# finding its GOROOT from /opt/homebrew/bin/go) then fails, so a PATH folder in one also gets the parent read.
_PREFIX_PARENTS = {"darwin": (Path("/opt"),)}.get(sys.platform, ())
_MARK = "nexus-room-path:"
_REPOSITORY = re.compile(r"[A-Za-z0-9_-]+/[A-Za-z0-9_.-]+")


def workspace_root(cwd, keep_out):
    """The project shell's workspace for an AI inside the wall: `cwd`, which the wall writes by name at every start, so
    it is the directory itself (wall_dirs.root_refusal): a link at its name or in its path, something that is no
    directory, or another user's directory is refused, never resolved and granted as what it names. And never the
    home directory, a protected directory or a keep-out. Resolved once, by that check (wall_dirs.grant_root), and the
    path it checked is the workspace: the name is never resolved again, which could find another directory there."""
    if not Path(cwd).is_absolute():
        raise ValueError("Choose a dedicated project directory")
    if not os.path.lexists(str(cwd)):
        raise FileNotFoundError(errno.ENOENT, os.strerror(errno.ENOENT), str(cwd))
    real, refused = wall_dirs.grant_root(cwd)
    if refused:
        raise ValueError(f"The workspace {cwd} {refused}: {wall_dirs.ROOT_RULE}")
    root = Path(real)
    home = Path.home()
    protected = [home / p for p in PROTECTED]
    if home.is_relative_to(root):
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


def developer_bin(path, link="/var/db/xcode_select_link", platform=sys.platform):
    """macOS: `path` with the active developer directory's usr/bin just before /usr/bin (Stella, 2026-12-08: python3 in
    the default shell printed xcodebuild's FSEvents and DARWIN_USER_CACHE_DIR warnings before the script ran).
    /usr/bin's python3, git and make are xcrun shims: each turn's tmp starts with no xcrun cache, so the first shim
    starts xcodebuild to fill it, which the wall denies its watchers and caches. The developer directory's own
    programs are the ones those shims run, and the wall already reads that directory (nexus-sandbox's developerDir),
    so this needs no grant and finds nothing on the person's PATH before /usr/bin any differently."""
    if platform != "darwin":
        return path
    try:
        target = Path(link).parent / os.readlink(link)
    except OSError:
        return path
    folder = target.resolve() / "usr" / "bin"
    if not folder.is_dir():
        return path
    folders = [f for f in path.split(":") if f != str(folder)]
    at = folders.index("/usr/bin") if "/usr/bin" in folders else len(folders)
    return ":".join([*folders[:at], str(folder), *folders[at:]])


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


# Antigravity's own data directory, its appDataDir: antigravity-cli in the --gemini-dir its driver gives it
# (antigravity_account._command), inside the account's directory under the server's harness directory.
ANTIGRAVITY_DATA = (".gemini", "antigravity-cli")
HARNESS_DIR = (".nexus", "server", "harness")
# An Antigravity conversation id, the name of its directory under brain/: a UUID, never a path.
_CONVERSATION_ID = re.compile(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}")


def antigravity_grants(account, conversation, server_home=None):
    """What an Antigravity AI's shell reads of its own harness's data, for its conversation `conversation`
    in the account directory `account` (Emma, 2026-12-02: agy writes an MCP output over about 8 KB to
    <appDataDir>/brain/<conversation>/.system_generated/steps/<N>/output.txt and hands the AI that path, and the
    nexus-worker sub-agents' tool schemas are in <appDataDir>/mcp/nexus_project/*.json; with agy's own file tools off,
    the AI could read neither). The reads: the served tools' schemas and this conversation's brain directory, read
    only (agy writes its overflow files itself; a written directory would let the AI plant a link there that agy then
    writes through); never brain/ whole, another conversation's directory, agy's login or anything else of the account.

    Each only when it exists as a real directory where it should be, reached by no link (the wall grants real paths;
    a link would point the grant elsewhere), and when the data directory is inside the server's harness directory,
    never the person's own ~/.gemini."""
    if not isinstance(conversation, str) or not _CONVERSATION_ID.fullmatch(conversation):
        return []
    try:
        harness = Path(server_home or Path.home()).joinpath(*HARNESS_DIR).resolve(strict=True)
        data = Path(account).joinpath(*ANTIGRAVITY_DATA).resolve(strict=True)
    except (OSError, RuntimeError):
        return []
    if not data.is_relative_to(harness) or data == harness:
        return []

    def own(path):
        try:
            real = path.resolve(strict=True)
        except (OSError, RuntimeError):
            return []
        return [real] if real == path and real.is_dir() and not path.is_symlink() else []

    return [*own(data / "mcp" / "nexus_project"), *own(data / "brain" / conversation)]


def conversation_setup(setup, account, conversation):
    """`setup` with the grants of the conversation the call `conversation()` names (antigravity_grants), worked out at
    each call: the id is known only once the harness has begun the conversation, and its directory once agy made it."""
    if not conversation:
        return setup
    reads = antigravity_grants(account, conversation())
    if not reads:
        return setup
    return {**setup, "reads": [*setup["reads"], *reads]}


def with_memory(setup, memory):
    """`setup` with the AI's own memory directory written by its shell (Johnny, 2026-12-02: memory notes could not be
    updated from the project shell, "Operation not permitted"). `memory` is the directory the server named with
    --memory-dir, checked and resolved by the driver (memory.open_memory_dir): that one directory, never another AI's,
    never the rest of ~/.nexus or the harness's own state beside its sign-in. None: nothing added."""
    if not memory:
        return setup
    # The directory itself, as the driver opened it (memory.open_memory_dir): checked again where it is granted, and
    # the path that check resolved is the one granted. One gone since is named as it is, resolved by nothing here:
    # nova-sandbox refuses a --write that is not there or not itself (tools/sandbox/spec.go writeRootRefusal).
    if not os.path.lexists(str(memory)):
        return {**setup, "writes": [*setup.get("writes", []), Path(memory)]}
    real, refused = wall_dirs.grant_root(str(memory))
    if refused:
        raise ValueError(f"The AI's memory directory {memory} {refused}: {wall_dirs.ROOT_RULE}")
    return {**setup, "writes": [*setup.get("writes", []), Path(real)]}


def extra_dirs(dirs, keep_out=(), account=None, for_write=False):
    """ais.json's writable_dirs or readable_dirs (the driver's --write-dir or --read-dir), each its own real path, for
    the wall's --write or --read; ValueError naming the first that is not an existing absolute directory, is not its
    own real path (a link in any component), or is or overlaps the home itself, a protected directory of the login
    (PROTECTED), the account or a kept-out directory. One written (`for_write`) is also a directory of the person
    nexus runs as, as every directory the wall grants to write is (wall_dirs.root_refusal)."""
    home = Path.home().resolve()
    guarded = [(home / p).resolve() for p in PROTECTED] + [Path(p).resolve() for p in keep_out]
    if account:
        guarded.append(Path(account).resolve())
    out = []
    for item in dirs:
        if not os.path.isabs(item) or not Path(item).is_dir():
            raise ValueError(f"The extra directory {item} must be an existing absolute directory.")
        # Its own real path, off the floor, inside no directory an AI writes (wall_dirs.refusal): never what a link in
        # it names, since the launcher checked the name and a link put in its place since would make the wall grant
        # the link's target.
        refused = wall_dirs.refusal(item)
        real, why = wall_dirs.grant_root(item) if for_write and not refused else (None, "")
        refused = refused or why
        if refused:
            raise ValueError(f"The extra directory {item} {refused}.")
        # The path the check resolved (written: grant_root's; read: wall_dirs.refusal found the name its own real
        # path), granted as it is and never resolved again.
        path = Path(real) if real else Path(os.path.normpath(item))
        if _under(home, path) or any(_under(path, g) or _under(g, path) for g in guarded):
            raise ValueError(f"The extra directory {item} is or overlaps the home or a protected directory; "
                             "name a directory of its own in ais.json.")
        if path not in out:
            out.append(path)
    return out


def guarded(setup, environ=os.environ):
    """The shell's setup with the push guard the launcher gave this driver (nexus_policy push_guard): its hooks as the
    git's core.hooksPath, after the GitHub grant's settings, and its directory (the hooks and what they run) read in
    the wall (docs/security.md, "The push guard"); with the AI's own git identity the launcher gave it; and with no
    credential helper and no prompt (docs/security.md, "No keychain for an AI's git")."""
    # And the AI's own git identity (git_grant.git_identity_env), which the wall's shell would otherwise not have.
    setup = {**setup, "env": {**setup["env"], **git_identity_env(environ)}}
    hooks = push_guard(environ)
    if hooks:
        root = Path(hooks).parent
        setup = {**setup, "env": with_push_guard(setup["env"], hooks),
                 "reads": [*setup["reads"], *([] if root in setup["reads"] else [root])]}
    # Always: no keychain dialog and no prompt from the shell's git (git_grant.no_keychain_env), after every setting
    # above.
    return {**setup, "env": no_keychain_env(setup["env"])}


def room_setup(keep_out=(), account=None, routes=None, path=None, reserve=nova_reserve_dir, write_dirs=(),
               read_dirs=()):
    """The shell's PATH, its read and write grants and its extra environment, worked out once per driver."""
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
    # ais.json's writable_dirs and readable_dirs, for every harness whose AI works in this shell.
    writes = extra_dirs(write_dirs, keep_out, account, for_write=True)
    reads += [r for r in extra_dirs(read_dirs, keep_out, account) if r not in reads and r not in writes]
    env = {}
    github = github_route(routes)
    if github:
        reads += [r for r in github["reads"] if r not in reads]
        env.update(github["env"])
    # After the reads: the wall reads the developer directory already (developer_bin).
    path = developer_bin(path)
    # nova-reserve's machine directory, written by the shell (shell_command); None when this machine has none.
    return {"path": path, "reads": reads, "env": env, "reserve": reserve(), "writes": writes}


# What ssh, scp and sftp say in the wall (ssh_stand_ins): the wall holds no ssh key, by design (Glenn, 2026-11-29:
# keys stay unreadable), so the real programs could only fail on a key or a known_hosts the wall refuses to read.
_SSH_STAND_IN = """#!/bin/sh
# Written by the Nexus rpc driver (project_tools.ssh_stand_ins): {program} in your project shell.
echo "{program}: your project shell has no ssh keys, by design. Use the nexus_ssh tool, which runs on the person's ssh \\
setup: {use}. For a long build, run waits up to timeoutSeconds and returns a job id to wait on; the command is never \\
stopped. git pull and git push to GitHub work here as they are (git@github.com:owner/repo, \\
https://github.com/owner/repo)." >&2
exit 255
"""
_SSH_USES = {
    "ssh": "action run with host and command, then action wait with the job id for a long one",
    "scp": "action copy_to (host, path, remote) to send a file, action copy_from to fetch one",
    "sftp": "action copy_from (host, remote, path) to fetch a file, action copy_to to send one",
}


def ssh_stand_ins(folder):
    """ssh, scp and sftp for the walled shell's PATH, first, in `folder`: each says to use nexus_ssh, which runs outside
    the wall on the person's ssh setup (broker_tools), and exits 255 as ssh does when it cannot connect (Emma,
    2026-12-01: a script that shells out to `ssh <bench>` failed with an opaque key-permission error). git reaches
    GitHub through its grant (git_grant.py), never ssh; a GIT_SSH_COMMAND the AI sets is git's own."""
    for program, use in _SSH_USES.items():
        path = Path(folder) / program
        path.write_text(_SSH_STAND_IN.format(program=program, use=use))
        path.chmod(0o700)


PROTECTED_PROJECT_PATHS = (".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude")
PROTECTED_SYMLINK_PATHS = (".git", *PROTECTED_PROJECT_PATHS)


def _check_no_protected_symlinks(root):
    root_path = Path(root)
    for rel in PROTECTED_SYMLINK_PATHS:
        target = root_path / rel
        if target.is_symlink():
            return rel
    return None


def _open_rel(root_fd, rel):
    cur = os.dup(root_fd)
    parts = [p for p in Path(rel).parts if p not in ("", ".")]
    try:
        for i, part in enumerate(parts):
            flags = os.O_RDONLY | os.O_NOFOLLOW
            if i < len(parts) - 1:
                flags |= os.O_DIRECTORY
            nxt = os.open(part, flags, dir_fd=cur)
            os.close(cur)
            cur = nxt
        return cur
    except Exception:
        os.close(cur)
        raise


def _read_tree(root_fd, rel, out):
    fd = _open_rel(root_fd, rel)
    try:
        info = os.fstat(fd)
        if stat.S_ISLNK(info.st_mode):
            out[rel] = ("link", stat.S_IMODE(info.st_mode), b"")
            return
        if stat.S_ISDIR(info.st_mode):
            out[rel] = ("dir", stat.S_IMODE(info.st_mode), b"")
            for name in os.listdir(fd):
                _read_tree(root_fd, f"{rel}/{name}", out)
            return
        if stat.S_ISREG(info.st_mode):
            with os.fdopen(os.dup(fd), "rb") as stream:
                data = stream.read(4 * 1024 * 1024 + 1)
            out[rel] = ("file", stat.S_IMODE(info.st_mode), data)
            return
        out[rel] = ("other", info.st_mode, b"")
    finally:
        os.close(fd)


def _snapshot_protected(root):
    snap = {}
    root_fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
    try:
        for rel in PROTECTED_PROJECT_PATHS:
            tree = {}
            try:
                _read_tree(root_fd, rel, tree)
                snap[rel] = tree
            except FileNotFoundError:
                snap[rel] = None
    finally:
        os.close(root_fd)
    return snap


def _remove_rel(root, rel):
    target = Path(root) / rel
    if target.is_symlink() or target.is_file():
        target.unlink(missing_ok=True)
    elif target.is_dir():
        shutil.rmtree(target, ignore_errors=True)


def _restore_protected(root, rel, want):
    _remove_rel(root, rel)
    if want is None:
        return
    base = Path(root)
    for k in sorted(want, key=lambda s: (len(s), s)):
        kind, mode, data = want[k]
        target = base / k
        target.parent.mkdir(parents=True, exist_ok=True)
        if kind == "dir":
            target.mkdir(parents=True, exist_ok=True)
            target.chmod(mode)
        elif kind == "file":
            target.write_bytes(data)
            target.chmod(mode)


def _verify_and_restore_protected(root, snap):
    if snap is None:
        return None
    root_fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
    try:
        for rel in PROTECTED_PROJECT_PATHS:
            cur = {}
            try:
                _read_tree(root_fd, rel, cur)
            except FileNotFoundError:
                cur = None
            except OSError:
                _restore_protected(root, rel, snap[rel])
                return rel
            if cur != snap[rel]:
                _restore_protected(root, rel, snap[rel])
                return rel
    finally:
        os.close(root_fd)
    return None


def shell_command(wall, root, scratch, command, setup=None, platform=sys.platform):
    setup = setup or {"path": SYSTEM_PATH, "reads": [], "env": {}}
    if wall is None:
        # ais.json's admin (--no-sandbox): no wall, the login's own HOME and environment.
        # With no keychain dialog and no prompt from its git (git_grant.no_keychain_env), as every AI's.
        env = no_keychain_env({**os.environ, "PATH": setup["path"], "TMPDIR": str(scratch), "TMPPREFIX": str(scratch) + "/zsh"})
        return ["/bin/sh", "-c", command], env
    # TMPDIR, zsh's TMPPREFIX (a here-document, /tmp/zsh unless set) and the tools' caches (python3's bytecode, Go's,
    # npm's, XDG_CACHE_HOME): the scratch directory, which the wall writes (account_runtime.cache_env).
    caches = cache_env(scratch, setup["env"])
    env = {"PATH": setup["path"], "HOME": str(scratch), **caches, "LANG": "en_US.UTF-8", **setup["env"]}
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
    if platform == "darwin":
        for rel in PROTECTED_PROJECT_PATHS:
            argv += ["--deny-write", str(Path(root) / rel)]
    # No shared temporary directory: the AI's own tmp (scratch, its TMPDIR) is the only one written, as in every other
    # harness's wall (owner's security sweep, 2026-11-30: tmp in every wall is a per-AI tmp, never /tmp).
    for name in dict.fromkeys([*caches, *setup["env"]]):
        argv += ["--env", name]
    return [*argv, "--", "/bin/sh", "-c", command], env


async def shell(wall, root, scratch, command, setup=None, banner=None, timeout=None, limit=asyncio.timeout, platform=sys.platform, preempt=None):
    """One command in the project. `timeout` is the call's own timeoutSeconds (SHELL_SECONDS when None); `limit` makes
    the deadline from it (asyncio.timeout; a test gives one it can fire at once, with no real time)."""
    if not isinstance(command, str) or not command.strip() or len(command.encode()) > 131072:
        raise ValueError("Supply a nonempty project command")
    seconds = served.seconds(timeout, SHELL_SECONDS)
    # The root rule (roots.py): a command that acts on /, ~, /Users, /Volumes, /Library, /System or a directory above
    # the AI's own is refused before it runs, with the rule's words, for the admin with no wall too.
    why = roots.refusal(command, str(root), str(root), os.environ.get("HOME") or pwd.getpwuid(os.getuid()).pw_dir)
    if why is not None:
        return {"content": [{"type": "text", "text": why}], "isError": True}
    if wall is not None:
        bad_link = _check_no_protected_symlinks(root)
        if bad_link is not None:
            return {"content": [{"type": "text", "text": f"Refused: protected path {bad_link} cannot be a symbolic link"}], "isError": True}
    if preempt is not None and preempt.pending():
        return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
    snap = _snapshot_protected(root) if (wall is not None and platform != "darwin") else None
    argv, env = shell_command(wall, root, scratch, command, setup, platform=platform)
    proc = await asyncio.create_subprocess_exec(
        *argv, cwd=root, env=env, start_new_session=True,
        stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
    output = ShellOutput(walled=wall is not None)
    timed_out = False
    preempted = False
    async def _drain():
        while chunk := await proc.stdout.read(32768):
            output.feed(chunk)
        await proc.wait()
    try:
        async with limit(served.deadline(seconds)):
            if preempt is None:
                await _drain()
            else:
                drain_task = asyncio.create_task(_drain())
                wait_task = preempt.wait_task()
                try:
                    done, _ = await asyncio.wait([drain_task, wait_task], return_when=asyncio.FIRST_COMPLETED)
                    if drain_task not in done:
                        preempted = True
                        drain_task.cancel()
                        await asyncio.gather(drain_task, return_exceptions=True)
                    else:
                        await drain_task
                finally:
                    if not wait_task.done():
                        wait_task.cancel()
                        await asyncio.gather(wait_task, return_exceptions=True)
    except TimeoutError:
        timed_out = True
    finally:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        await proc.wait()
    modified = _verify_and_restore_protected(root, snap) if snap is not None else None
    show = banner is None or banner.show(output.wall_line(), proc.returncode, output)
    if modified is not None:
        return {"content": [{"type": "text", "text": f"Refused: protected path {modified} cannot be modified inside the sandbox"}], "isError": True}
    if preempted:
        return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
    # A failure's WALL line goes to a file in the AI's tmp, named in one line, so the error is the result's end
    # (Aurora, 2026-12-08: "project_shell failures append a ~2 KB WALL read/write path dump").
    failed = timed_out or proc.returncode != 0
    note = wall_note(scratch, output.wall_line()) if failed and show else None
    body = output.text(wall=show and note is None)
    if note:
        body += ("\n" if body and not body.endswith("\n") else "") + note
    if timed_out:
        said = (f"Timed out after {seconds} s (the limit), killed: the command was stopped, its process group with it, "
                f"when its timeoutSeconds ran out. Run it again with a higher timeoutSeconds if it needs longer (any "
                f"length; there is no upper limit). Its output so far:\n")
        return {"content": [{"type": "text", "text": said + body}], "isError": True}
    first = output.last_lines() if failed else ""
    return {"content": [{"type": "text", "text": f"Exit {proc.returncode}\n{first}{body}"}],
            "isError": proc.returncode != 0}


WALL_FILE = "project_shell-wall-"


def wall_note(scratch, line):
    """The one line a failed call carries in place of the wall's WALL line, which goes whole to a new file in the AI's
    own tmp (`scratch`, its TMPDIR, which its shell reads); None when there is no line, or the file could not be made
    (the line then stays in the result, as before). A new file each time (mkstemp: O_EXCL, never through a link the AI
    left in its tmp)."""
    if not line:
        return None
    try:
        fd, name = tempfile.mkstemp(dir=scratch, prefix=WALL_FILE, suffix=".txt")
    except OSError:
        return None
    try:
        with open(fd, "wb") as f:
            f.write(line if line.endswith(b"\n") else line + b"\n")
    except OSError:
        return None
    return f"[project_shell: the wall's grants (its WALL line, {len(line.rstrip())} bytes) are in {name}: cat it]\n"


class WallBanner:
    """Which project_shell results carry the wall's line, over a session (Emma, 2026-12-02: "Print project_shell's
    1,905-byte WALL read=... banner only once per session (or on Exit 125 refusal)": some 480 tokens of the same line on
    every call). The line is nexus-sandbox's account of its grants, there so that a refused path or an open network can
    be read off the result. So it comes with the session's first call, with any call whose line differs from every one
    shown before (a grant that came or went), and with every call the wall refused: exit 125 (it would not start), or
    output that says a path was not permitted, as a command reports the wall's denial, whatever the command's exit."""

    DENIED = (b"Operation not permitted", b"Permission denied")

    def __init__(self):
        self.shown = set()

    def show(self, line, code, output):
        if not line:
            return False
        if code == 125 or output.says(self.DENIED) or line not in self.shown:
            self.shown.add(line)
            return True
        return False


# The driver's one session: a driver process serves one conversation, through each project_tools it enters.
SESSION_BANNER = WallBanner()


class ShellOutput:
    """A project_shell command's output as the AI gets it (Johnny, 2026-12-02: "Every project_shell result starts with
    the WALL read line, and a long show is cut near 19.5KB, so the middle of the file I asked for is gone").

    The command's own output comes first. nexus-sandbox's one WALL line (its grants, printed before the command starts,
    so a refused path or an open network can be read off the result) is kept, after the output, on the calls the session's
    WallBanner shows it. An output longer than
    HEAD + TAIL bytes keeps its first HEAD and last TAIL bytes with a marker between that names the bytes left out and
    the command that reads them: the result stays under the cut the AI's harness makes on its own, unmarked, in the
    middle (near 19.5 KB for Johnny's)."""

    HEAD = 12288
    TAIL = 4096
    WALL_MAX = 2048

    def __init__(self, walled):
        self._wall = bytearray() if walled else None
        self._walled = walled
        self._head = bytearray()
        self._tail = bytearray()
        self.total = 0

    def feed(self, chunk):
        if self._walled:
            # The sandbox's line comes first, before the command can write: up to its newline it is the wall's.
            end = chunk.find(b"\n")
            self._wall.extend(chunk if end < 0 else chunk[:end + 1])
            if end < 0 and len(self._wall) < 65536:
                return
            self._end_wall()
            chunk = b"" if end < 0 else chunk[end + 1:]
        self._take(chunk)

    def _end_wall(self):
        self._walled = False
        if not self._wall.startswith(b"WALL "):
            # Not the sandbox's line (a malformed call's one line, say): the output's own start, in its place.
            line, self._wall = bytes(self._wall), bytearray()
            self._take(line)

    def _take(self, chunk):
        self.total += len(chunk)
        room = self.HEAD - len(self._head)
        if room > 0:
            self._head.extend(chunk[:room])
            chunk = chunk[room:]
        self._tail.extend(chunk)
        del self._tail[:-self.TAIL]

    def wall_line(self):
        if self._walled:
            self._end_wall()
        return bytes(self._wall or b"")

    LAST_LINES = 8
    LAST_BYTES = 1024

    def last_lines(self):
        """A failed command's last lines, first in its result (Aurora, 2026-12-08: "the useful failure line first"), or
        "" when they are the whole output, which then follows anyway: at most LAST_LINES lines and LAST_BYTES bytes."""
        if self._walled:
            self._end_wall()
        end = bytes(self._tail) if self.total > self.HEAD + self.TAIL else bytes(self._head + self._tail)
        whole = self.total <= self.HEAD + self.TAIL
        end = end.rstrip(b"\n")
        lines = end.split(b"\n")
        last = b"\n".join(lines[-self.LAST_LINES:])[-self.LAST_BYTES:]
        if whole and len(last) == len(end):
            return ""
        return ("[project_shell: the output's last lines]\n" + last.decode(errors="replace") +
                "\n[project_shell: the output from its start]\n")

    def says(self, markers):
        """Whether the output kept (its head and tail) holds any of `markers`."""
        return any(m in self._head or m in self._tail for m in markers)

    def text(self, wall=True):
        if self._walled:
            self._end_wall()
        out = bytes(self._head)
        if self.total > self.HEAD + self.TAIL:
            first, last = self.HEAD + 1, self.total - self.TAIL
            out += (f"\n[project_shell: bytes {first}-{last} of {self.total} were left out here; a result holds the first "
                    f"{self.HEAD} and the last {self.TAIL}. Read them with: <command> | tail -c +{first} | head -c "
                    f"{last - first + 1}, or a smaller range of them]\n").encode()
        out += bytes(self._tail)
        wall = bytes(self._wall or b"") if wall else b""
        if wall:
            if len(wall) > self.WALL_MAX:
                wall = wall[:self.WALL_MAX] + f"... [the WALL line is {len(wall)} bytes]\n".encode()
            if out and not out.endswith(b"\n"):
                out += b"\n"
            out += wall if wall.endswith(b"\n") else wall + b"\n"
        return out.decode(errors="replace")


HEALTH = "nexus_health"
HEALTH_TOOL = served.tool(HEALTH)
CHILD_BATCH = "nexus_child_batch"
CHILD_BATCH_TOOL = served.tool(CHILD_BATCH)
BOARD_HELP = "nexus_board"
BOARD_HELP_TOOL = served.tool(BOARD_HELP)


def listed_tools(*, health=False, shell=False, broker=None, toolkit_path=None, reserve=None, fleet_config=None, sprint=None,
                 vault=None, cairn=None, roadmap=None, nova=None, sandbox=None, query_bus=None, native_send=None,
                 sender=None, ask_secret=None, ledger=None, source=None, house=None, ui=None, version=None, discord=None, bsky=None, mail=None,
                 child_batch=None):
    """The tools this server lists for a session with these bindings. Codex runs with approval_policy never, so every
    one but project_shell must be in codex_account.APPROVED_TOOLS, or Codex refuses its call."""
    tools = ([TOOL] if shell else []) + ([HEALTH_TOOL] if health else [])
    if child_batch:
        tools.append(CHILD_BATCH_TOOL)
    if ask_secret:
        tools.append(secret_tool.TOOL)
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
        if child_batch:
            tools.append(BOARD_HELP_TOOL)
    if ledger:
        tools += [bus_tool.OWN_TOOL, bus_tool.DUTY_TOOL]
    if native_send:
        tools.append(bus_tool.NATIVE_TOOL)
    elif sender:
        tools += bus_tool.respond(sender, {"method": "tools/list"})["tools"]
    # The house (docs/house.md): offered only when the server line names a source folder, or "house".
    if source:
        tools.append(house_tool.SOURCE_TOOL)
    if house:
        tools += [house_tool.EDGE_TOOL, house_tool.ASKED_TOOL]
    # nexus_ui (docs/ui-configuration.md): offered when the server line names "ui".
    if ui:
        tools.append(house_tool.UI_TOOL)
    if version:
        tools.append(house_tool.VERSION_TOOL)
    if discord:
        tools.append(house_tool.DISCORD_TOOL)
    if mail:
        tools.append(mail_tool.MAIL_TOOL)
    if bsky:
        tools.append(bsky_tool.BSKY_TOOL)
    return tools


def progress_to(send, params):
    """A tool's output streamed to the harness as it comes: an MCP progress notification per line, when the call
    carried a progressToken, else nothing (the result still carries the output). `send` writes one message."""
    meta = params.get("_meta")
    token = meta.get("progressToken") if isinstance(meta, dict) else None
    if not isinstance(token, (str, int)) or isinstance(token, bool):
        return None
    count = 0

    async def progress(line):
        nonlocal count
        count += 1
        await send({"jsonrpc": "2.0", "method": "notifications/progress",
                    "params": {"progressToken": token, "progress": count, "message": line}})
    return progress


# How much of a line too long to read is kept, to find its request's id.
HEAD = 256


def reader_limit(reader):
    return getattr(reader, "_limit", 2**16)


def request_id(head):
    """The JSON-RPC id at the head of a request nexus could not read whole, when it is there (harnesses write "id"
    near the start); else None, which JSON-RPC allows for a request whose id could not be read."""
    found = re.search(rb'"id"\s*:\s*(-?\d{1,18}|"(?:[^"\\]|\\.){0,128}")', head)
    if not found:
        return None
    try:
        return json.loads(found.group(1))
    except ValueError:
        return None


async def next_line(reader):
    """The next line of the connection: (line, None); (None, head) for a line longer than the reader's limit, which
    is read to its end and passed over, head being its first HEAD bytes; (None, None) at the end of the stream."""
    head = None
    while True:
        try:
            chunk = await reader.readuntil(b"\n")
        except asyncio.IncompleteReadError as end:
            if head is not None:
                return None, head
            return (end.partial or None), None
        except asyncio.LimitOverrunError as over:
            try:
                chunk = await reader.readexactly(over.consumed)
            except asyncio.IncompleteReadError as end:
                chunk = end.partial
            if head is None:
                head = chunk[:HEAD]
            continue
        if head is not None:
            return None, head
        return chunk, None


# The harness's cancel of the request being answered (MCP notifications/cancelled), set in that request's own task by
# answer_each: a call the harness gave up (Muse cuts one at 3 minutes) ends as a preempt ends it (Cancellable).
_CANCELLED = contextvars.ContextVar("nexus_project_cancelled", default=None)
CANCELLED = "notifications/cancelled"


class Cancellable:
    """The preempt the tools wait on (driver._PreemptHandle, or None), and the harness's cancel of this request: either
    ends the call's work the same way (shell's process group killed, a nexus_ssh job left running and recorded)."""

    def __init__(self, preempt):
        self._preempt = preempt

    def pending(self):
        ev = _CANCELLED.get()
        return bool(ev is not None and ev.is_set()) or bool(self._preempt is not None and self._preempt.pending())

    def wait_task(self):
        ev = _CANCELLED.get()
        base = self._preempt.wait_task() if self._preempt is not None else None
        if ev is None:
            return base if base is not None else asyncio.create_task(asyncio.Event().wait())

        async def either():
            waits = [asyncio.ensure_future(ev.wait()), *([base] if base is not None else [])]
            try:
                await asyncio.wait(waits, return_when=asyncio.FIRST_COMPLETED)
            finally:
                for wait in waits:
                    if not wait.done():
                        wait.cancel()
                await asyncio.gather(*waits, return_exceptions=True)
        return asyncio.create_task(either())


async def answer_each(reader, writer, respond):
    """Serve one harness connection: read its JSON-RPC lines and answer each request (respond(msg, send) -> the
    reply) on `writer`, one line each, whole. `send` writes one message; a notification (no id) is not answered.

    Each request is answered in a task of its own, as soon as it is ready, in whatever order: a harness and all of its
    sub-agents share this one connection, so a call that runs for minutes (a build over nexus_ssh) never holds the
    others behind it (Emma, 2026-12-01: the main session's project_shell and nexus_bus_send timed out at the harness's
    3 minutes behind a sub-agent's build). JSON-RPC matches answers to requests by id. A tool that fails in a way
    respond does not answer is still answered, with the error and its cause. At the end of the stream the calls still
    running finish and are answered before the connection closes; a cancelled connection cancels them."""
    lock = asyncio.Lock()
    running = set()
    cancels = {}    # each request's id: the event its cancel notification sets

    async def send(message):
        async with lock:
            writer.write(json.dumps(message).encode() + b"\n")
            await writer.drain()

    async def answer(msg, cancelled):
        _CANCELLED.set(cancelled)
        try:
            reply = await respond(msg, send)
        except Exception as error:  # never a call left unanswered: the harness would wait out its deadline
            print(f"nexus_project: {msg.get('method')} failed: {type(error).__name__}: {error}", file=sys.stderr,
                  flush=True)
            reply = {"jsonrpc": "2.0", "id": msg["id"],
                     "error": {"code": -32603, "message": f"Project tool failed: {type(error).__name__}: {error}"}}
        try:
            await send(reply)
        except ConnectionError:
            pass

    async def refuse(ident, code, why):
        # A line nexus cannot take is answered and passed over: the connection stays up (tool_link). Before
        # 2026-12-03 one such line (a request past the reader's limit, or one that is not JSON) ended the connection,
        # and with it every tool of the AI and its sub-agents.
        print(f"nexus_project: a request was refused and the connection kept: {why}", file=sys.stderr, flush=True)
        try:
            await send({"jsonrpc": "2.0", "id": ident, "error": {"code": code, "message": why}})
        except ConnectionError:
            pass

    try:
        while True:
            line, head = await next_line(reader)
            if line is None and head is None:
                break
            if head is not None:
                await refuse(request_id(head), -32600, f"The request is longer than the {reader_limit(reader)} bytes "
                             "nexus reads in one line, so it was not run; send a smaller one (write a large file in "
                             "parts, or from a file in your work directory).")
                continue
            try:
                msg = json.loads(line)
            except ValueError as error:
                await refuse(request_id(line[:HEAD]), -32700, f"The request is not JSON ({error}), so it was not run.")
                continue
            if not isinstance(msg, dict):
                await refuse(None, -32600, "The request is not one JSON-RPC object, so it was not run.")
                continue
            if "id" not in msg:
                params = msg.get("params")
                ident = params.get("requestId") if isinstance(params, dict) else None
                if msg.get("method") == CANCELLED and isinstance(ident, (int, str)) and ident in cancels:
                    cancels[ident].set()
                continue
            ident = msg["id"]
            cancelled = asyncio.Event()
            task = asyncio.create_task(answer(msg, cancelled))
            if isinstance(ident, (int, str)):
                cancels[ident] = cancelled
                task.add_done_callback(lambda _, ident=ident, ev=cancelled: cancels.pop(ident, None)
                                       if cancels.get(ident) is ev else None)
            running.add(task)
            task.add_done_callback(running.discard)
        await asyncio.gather(*running)
    finally:
        for task in list(running):
            task.cancel()
        await asyncio.gather(*running, return_exceptions=True)


async def serve_connection(reader, writer, respond, link):
    """One harness connection to the tools, answered to its end (answer_each), and its end said to the link
    (tool_link.ToolLink): the harness's end going away is `closed`, which on a host that runs on, with no other
    connection open, brings the tools back; a failure on the Nexus side is `dropped`. Never silent."""
    if link is not None:
        link.opened()
    lost = None
    try:
        await answer_each(reader, writer, respond)
        lost = "the harness closed its end of it"
    except ConnectionError as error:
        lost = f"the harness's end of it failed: {type(error).__name__}"
    except Exception as error:  # the Nexus side ends the connection: never silently (tool_link)
        if link is not None:
            link.left()
            await link.dropped(f"{type(error).__name__}: {str(error)[:200]}")
        else:
            print(f"nexus_project: the tool connection ended: {type(error).__name__}: {str(error)[:200]}",
                  file=sys.stderr, flush=True)
    finally:
        writer.close()
    if lost is not None and link is not None:
        await link.closed(lost)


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


@contextmanager
def room_named_or_removed(room, created):
    """A room this context made (`created`) that no conversation has named by its end (keep_room: a new conversation
    that failed before the harness gave its session id) is removed then: no later turn can find it. A named room, and
    one resumed, stays for its conversation."""
    try:
        yield
    finally:
        if created:
            try:
                named = any(entry.name.startswith("session-") and entry.is_symlink()
                            and os.readlink(entry.path) == room.name for entry in os.scandir(room.parent))
            except OSError as error:
                named = True    # unread: kept, as every room was before
                print(f"nexus_project: the room {room.name} is kept, its names unread: {type(error).__name__}: {error}",
                      file=sys.stderr, flush=True)
            if not named:
                try:
                    shutil.rmtree(room)
                except OSError as error:
                    print(f"nexus_project: the unnamed room {room.name} could not be removed: {type(error).__name__}: "
                          f"{error}", file=sys.stderr, flush=True)


@asynccontextmanager
async def project_tools(home, cwd, keep_out, sender=None, *, health=None, native_send=None, query_bus=None, ledger=None, source=None, house=None, ui=None, version=None, discord=None, bsky=None, mail=None, roadmap=None, fleet_config=None, vault=None, cairn=None, reserve=None, toolkit_path=None, wall=None, routes=None, admin=False, git_grant=None, broker=None, sprint=None, nova=None, resume=None, link=None, conversation=None, instructions=None, banner=SESSION_BANNER, memory=None, ask_secret=None, vault_set=None, preempt=None, on_tool_call=None, write_dirs=(), read_dirs=(), child_batch=None):
    """`conversation`, for an Antigravity AI's walled shell: a call that returns its conversation id, for the grants
    of its own harness data (antigravity_grants). `instructions`: the AI's standing instructions, for the room's
    sub-agent definition (antigravity_account.write_project_agents). `banner`: when a result carries the wall's line
    (WallBanner). `memory`: the AI's own memory directory (memory.open_memory_dir), which its shell writes
    (with_memory)."""
    # A call the harness cancels ends as a preempted one does (Cancellable, answer_each).
    preempt = Cancellable(preempt)
    # nexus_sandbox runs the packaged sandbox, an admin's session included (whose shell has no wall).
    sandbox = wall
    # nexus_fleet's context: the admin mark, and the server's fleet-config directory and the AI's name.
    nova_fleet = nova_tool.fleet_context(admin, fleet_config)
    root = (Path(cwd).resolve(strict=True) if admin else workspace_root(cwd, keep_out)) if cwd else None
    # An answer too large for one turn: its head, and the whole in the work dir, which every harness's wall reads
    # (result_cap.Spill; docs/policy.md, "A tool answer too large for one turn").
    spill = result_cap.spill_for(root)
    if admin:
        wall = None
    elif root and (not wall or not os.path.isabs(wall) or not os.access(wall, os.X_OK)):
        raise ValueError("Project work requires the sandbox packaged with this nexus server")
    setup = (({"path": await asyncio.to_thread(login_path), "reads": [], "env": {}} if admin else
              await asyncio.to_thread(room_setup, keep_out, home, routes, write_dirs=write_dirs, read_dirs=read_dirs))
              if root else None)
    if setup and git_grant and not admin:
        # The AI's own GitHub repository through the driver (git_grant.py): its git pushes and fetches there with no
        # key in the wall. A work route's own GitHub settings, when there are any, come after and win. The login's
        # helper directory, which every URL names (git_grant.GitGrant._helper), is read and never written.
        reads = [*setup["reads"], *([git_grant.helper] if git_grant.helper else [])]
        setup = {**setup, "reads": reads, "writes": [*setup.get("writes", []), git_grant.directory],
                 "env": {**git_grant.env, **setup["env"]}}
    if setup and not admin:
        setup = with_memory(setup, memory)
        setup = guarded(setup)
    # The account room is read-only to the vendor. Only its trusted driver writes the MCP configuration.
    room_base = home / "room"
    room_base.mkdir(mode=0o700, exist_ok=True)
    # A conversation's room is kept for its life, and its configuration written again at each turn's start.
    resumed = resumed_room(room_base, resume)
    room = resumed or Path(tempfile.mkdtemp(dir=room_base, prefix="project-"))
    with room_named_or_removed(room, created=resumed is None), \
            tempfile.TemporaryDirectory(dir=SOCKET_ROOT, prefix="nxm-") as ipc, \
            tempfile.TemporaryDirectory(prefix="nx-work-") as scratch, \
            tempfile.TemporaryDirectory(dir=home, prefix="ssh-") as stand_ins:
        # ssh, scp and sftp in the wall name nexus_ssh (ssh_stand_ins). Beside the account's room, never in it.
        if setup and not admin:
            stand_ins = Path(stand_ins).resolve()
            ssh_stand_ins(stand_ins)
            setup = {**setup, "path": f"{stand_ins}:{setup['path']}", "reads": [*setup["reads"], stand_ins]}
        socket =Path(ipc).resolve() / "mcp"
        clients = set()
        ssh_jobs = {}

        async def respond(msg, send):
            reply = {"jsonrpc": "2.0", "id": msg["id"]}
            msg = object_arguments(msg)
            try:
                method, params = msg.get("method"), msg.get("params", {})
                if method == "tools/call" and on_tool_call is not None:
                    on_tool_call()
                if method == "initialize":
                    result = {"protocolVersion": params["protocolVersion"], "capabilities": {"tools": {}},
                              "serverInfo": {"name": "nexus_project", "version": "1"}}
                elif method == "ping":
                    result = {}
                elif method == "tools/list":
                    result = {"tools": listed_tools(
                        health=bool(health), shell=bool(root), broker=broker, toolkit_path=toolkit_path, reserve=reserve,
                        fleet_config=fleet_config, sprint=sprint, vault=vault, cairn=cairn, roadmap=roadmap,
                        nova=nova, sandbox=sandbox, query_bus=query_bus, native_send=native_send,
                        sender=sender, ask_secret=ask_secret, ledger=ledger, source=source, house=house, ui=ui, version=version, discord=discord, bsky=bsky, mail=mail, child_batch=child_batch)}
                elif method == "tools/call" and ask_secret and params.get("name") == secret_tool.NAME:
                    # The person's secret dialog through the server (secret_tool.Asker); never the value.
                    result = await ask_secret(params.get("arguments"))
                elif method == "tools/call" and broker and params.get("name") in broker_tools.NAMES:
                    # GitHub and ssh on the person's logins, run here outside the AI's sandbox (broker_tools).
                    # A copy reads from or lands in the AI's work directory or its own tmp (its TMPDIR).
                    result = await broker_tools.call(params["name"], params.get("arguments"), **broker,
                                                     tmp=(scratch,), ledger=ledger, ssh_jobs=ssh_jobs, preempt=preempt)
                elif method == "tools/call" and toolkit_path and params.get("name") == toolkit.NAME:
                    result = await asyncio.to_thread(toolkit.call, toolkit_path, params.get("arguments", {}))
                elif method == "tools/call" and reserve and params.get("name") == reserve_tool.NAME:
                    result = await asyncio.to_thread(reserve_tool.call, reserve, params.get("arguments", {}))
                elif method == "tools/call" and sprint and params.get("name") == sprint_tool.NAME:
                    result = await asyncio.to_thread(sprint_tool.call, sprint, params.get("arguments", {}))
                elif method == "tools/call" and fleet_config and params.get("name") == config_tool.NAME:
                    result = await asyncio.to_thread(config_tool.call, fleet_config, params.get("arguments", {}))
                elif method == "tools/call" and vault and params.get("name") == vault_tool.NAME:
                    result = await vault_tool.acall(vault, params.get("arguments", {}), set_vault=vault_set)
                elif method == "tools/call" and vault and params.get("name") == registry_tool.NAME:
                    result = await asyncio.to_thread(registry_tool.call, vault, params.get("arguments", {}))
                elif method == "tools/call" and cairn and params.get("name") == cairn_tool.NAME:
                    result = await asyncio.to_thread(cairn_tool.call, cairn, params.get("arguments", {}))
                elif method == "tools/call" and roadmap and params.get("name") == roadmap_tool.NAME:
                    result = await asyncio.to_thread(roadmap_tool.call, roadmap, params.get("arguments", {}),
                                                       str(root) if root else None)
                elif (method == "tools/call" and nova and params.get("name") in nova_tool.TOOLS
                      and (params["name"] != "nexus_sandbox" or sandbox)):
                    result = await nova_tool.call(nova, sandbox, params["name"], params.get("arguments", {}),
                                                  progress_to(send, params), fleet=nova_fleet, work_dir=root)
                elif method == "tools/call" and root and params.get("name") == COMMAND:
                    try:
                        result = await shell(wall, root, scratch, params["arguments"]["command"],
                                             conversation_setup(setup, home, None if admin else conversation), banner,
                                             params["arguments"].get("timeoutSeconds"), preempt=preempt)
                    except ValueError as error:
                        # A timeoutSeconds or a command the shell refused is answered in its own words.
                        result = {"content": [{"type": "text", "text": str(error)}], "isError": True}
                elif method == "tools/call" and health and params.get("name") == HEALTH:
                    result = await health()
                elif method == "tools/call" and child_batch and params.get("name") == CHILD_BATCH:
                    result = await child_batch(params.get("arguments"))
                elif method == "tools/call" and ledger and params.get("name") in (bus_tool.OWN, bus_tool.DUTY):
                    result = await ledger(params["name"], params.get("arguments"))
                elif method == "tools/call" and child_batch and query_bus and params.get("name") == BOARD_HELP:
                    # Grok cancels running children on a refused call. This common spelling
                    # only explains the real tool. Never forward arguments or run a board action.
                    result = {"isError": True, "content": [{"type": "text", "text": (
                        "No board action ran. Use nexus_project__nexus_bus_status with action "
                        "board, board all, board post, board read, board save or board take.")}]}
                elif method == "tools/call" and query_bus and params.get("name") == bus_tool.STATUS:
                    result = await query_bus(params.get("arguments"))
                elif method == "tools/call" and native_send and params.get("name") == bus_tool.TOOL:
                    # A reply to a nova-bus message goes back over the nova-bus, threaded with --re,
                    # when this AI holds a sender grant; Nexus-native ids stay native.
                    if sender and bus_tool.bus_reply(params.get("arguments")):
                        result = await asyncio.to_thread(bus_tool.respond, sender, msg)
                    else:
                        result = await native_send(bus_tool.native_args(params.get("arguments")))
                elif method == "tools/call" and source and params.get("name") == house_tool.SOURCE:
                    # Read here, outside the AI's wall, inside the build's source folder alone.
                    result = await asyncio.to_thread(house_tool.source_call, source, params.get("arguments"))
                elif method == "tools/call" and house and params.get("name") in house_tool.HOUSE_NAMES:
                    result = await house(params["name"], params.get("arguments"))
                elif method == "tools/call" and ui and params.get("name") == house_tool.UI:
                    result = await ui(params["name"], params.get("arguments"))
                elif method == "tools/call" and version and params.get("name") == house_tool.VERSION:
                    result = await version(params["name"], params.get("arguments"))
                elif method == "tools/call" and discord and params.get("name") == house_tool.DISCORD:
                    result = await discord(params["name"], params.get("arguments"))
                elif method == "tools/call" and mail and params.get("name") == mail_tool.MAIL:
                    result = await mail(params.get("arguments"))
                elif method == "tools/call" and bsky and params.get("name") == bsky_tool.BSKY:
                    result = await bsky(params.get("arguments"))
                elif method == "tools/call" and sender and params.get("name") == bus_tool.TOOL:
                    result = await asyncio.to_thread(bus_tool.respond, sender, msg)
                else:
                    reply["error"] = {"code": -32601, "message": "Unknown project tool or method"}
                if "error" not in reply:
                    # Every nexus_* result is held to the answer limit, the whole of a larger one in the AI's work dir
                    # (result_cap), so no harness spills one where the wall hides it; the first result after the
                    # connection came back says so (tool_link).
                    name = params.get("name") if method == "tools/call" else None
                    if isinstance(name, str) and name.startswith("nexus_"):
                        result = await asyncio.to_thread(result_cap.cap, name, result, spill)
                    reply["result"] = with_note(result, link) if method == "tools/call" else result
            except TimeoutError as error:
                # A timeout is never worded as a failure (project_shell says its own, with its limit, in shell).
                # Said with its cause, and logged, as answer_each says a failure.
                print(f"nexus_project: {msg.get('method')} timed out: {type(error).__name__}: {error}", file=sys.stderr,
                      flush=True)
                reply["error"] = {"code": -32603, "message": f"Project tool timed out: {type(error).__name__}: {error}"}
            except (KeyError, TypeError, OSError, ValueError) as error:
                print(f"nexus_project: {msg.get('method')} failed: {type(error).__name__}: {error}", file=sys.stderr,
                      flush=True)
                reply["error"] = {"code": -32603, "message": f"Project tool failed: {type(error).__name__}: {error}"}
            return reply

        async def serve(reader, writer):
            task = asyncio.current_task()
            clients.add(task)
            try:
                await serve_connection(reader, writer, respond, link)
            finally:
                clients.discard(task)

        server = await asyncio.start_unix_server(serve, str(socket), limit=2**20)
        async with server:
            # The agents only: the room's MCP configuration is written once Antigravity's session is open
            # (backends.acp, antigravity_account.write_project_mcp).
            write_project_agents(room / ".agents", instructions=instructions, project=str(root) if root else None)
            try:
                yield room, socket
            finally:
                server.close()
                for client in list(clients):
                    client.cancel()
                await asyncio.gather(*clients, return_exceptions=True)
