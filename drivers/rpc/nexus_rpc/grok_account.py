"""Account-private Grok device enrollment and text-only ACP, walled whole: sandbox-exec on macOS, nexus-sandbox on Linux."""

import errno
import json
import os
import re
import secrets
import stat
import subprocess
import sys
from contextlib import ExitStack
from datetime import datetime, timedelta, timezone
from pathlib import Path

from .account_runtime import DIRECTORY, linux_wall, process_env, wall_command, walled
from .worker_types import DEFAULT_EFFORT, child_choice, effort_types, model_efforts


LINUX = sys.platform.startswith("linux")
SUPPORTS_LIMIT = (sys.platform == "darwin" and Path("/usr/bin/sandbox-exec").is_file()) or (LINUX and linux_wall() is not None)
# A conversation starts only inside its wall, limited or not (_command): the macOS sandbox, or on Linux nexus-sandbox.
NEEDS_SANDBOX = True
LINUX_WALL = True
# The Grok release whose native model-facing schema has been checked, as its --version prints it.
AUDITED_VERSION = b"grok 1.0.88 (2fe3608f7398)"


def audited(version_output):
    return version_output.strip() in (AUDITED_VERSION, AUDITED_VERSION + b" [stable]")


_ISSUER = "https://auth.x.ai"
_CLIENT_ID = "b1a00492-073a-47ea-816f-4c329264a828"
_MAX_AUTH_BYTES = 1024 * 1024

# A curated profile requires one declared tool. Remove that same tool before
# registration. Grok's hosted searches run at xAI and have no local workspace.
_AGENT = """---
name: nexus-conversation
description: nexus text conversation
discoverSkills: false
agentsMd: false
mcpInheritance: none
injectDefaultTools: false
toolConfig:
  tools:
    - id: GrokBuild:read_file
disallowedTools:
  - GrokBuild:read_file
---
"""

# Grok needs its own OAuth cache and persisted ACP sessions. Its executable
# can read those directly, while the dialogue profile has no local tools.
# The whole process is separately confined to this account's state. This
# includes native plugin discovery, subprocesses, and shared OS credentials.
_SANDBOX = """(version 1)
(deny default)
(import "system.sb")
(allow signal (target self))
(allow process-info* (target self))
(allow process-exec file-read* file-map-executable (literal (param "BINARY")))
(allow file-read-metadata (path-ancestors (param "ROOM")) (path-ancestors (param "BINARY")))
(allow file-read* (literal (param "ACCOUNT")) (subpath (param "ROOM"))
    (literal (param "AGENT")) (literal "/private/etc/hosts")
    (literal "/private/etc/resolv.conf") (literal "/private/var/run/resolv.conf"))
(allow file-read* file-write* (subpath (param "DATA")))
(allow file-ioctl file-read* file-write-data (literal "/dev/tty") (regex #"^/dev/ttys[0-9]+$"))
(allow mach-lookup (global-name "com.apple.SystemConfiguration.configd")
    (global-name "com.apple.dnssd.service"))
(allow network-outbound (literal "/private/var/run/mDNSResponder") (remote tcp "*:443"))
(deny mach-lookup (global-name-prefix "com.apple.securityd")
    (global-name-prefix "com.apple.security.") (global-name-prefix "com.apple.AppSSO"))
"""


# With the driver's MCP server: Grok exposes MCP tools only through its search_tool and use_tool meta-tools, which
# the profile must declare for the served tools to reach the model.
_SERVED_AGENT = (_AGENT.replace("mcpInheritance: none", "mcpInheritance:\n  named: [nexus_project]")
                 .replace("    - id: GrokBuild:read_file\n",
                          "    - id: GrokBuild:read_file\n    - id: GrokBuild:search_tool\n    - id: GrokBuild:use_tool\n", 1))

# The sub-agent type the AI may start. Grok's own general-purpose type has every built-in tool (shell, file writes,
# web, images), so the driver allows a spawn only of this one (project_tools.permission): the served tools and
# nothing else, as its parent has, and no spawn tool of its own (Grok's depth limit is 1 on this route anyway).
WORKER = "nexus-worker"


def _worker_agent(name=WORKER, effort=DEFAULT_EFFORT):
    """The worker type `name`, which runs at `effort`: Grok 1.0.88's AgentDefinition takes `effort` ("Reasoning-effort
    override"; a sub-agent's is applied, or ignored with "subagent reasoning_effort: parse failed, ignoring override")."""
    return (_SERVED_AGENT.replace("name: nexus-conversation", "name: " + name)
            .replace("description: nexus text conversation",
                     f"description: A sub-agent with the same nexus tools as you, at {effort} effort, for work you hand"
                     f" it\neffort: {effort}"))


_WORKER_AGENT = _worker_agent()

# The worker types by effort (the owner, 2026-12-18: children at any effort, medium by default; Grok has one model,
# Grok 4.7, which xAI only versions): nexus-worker at medium, and nexus-worker-<effort> for each effort the account's
# catalog offers its model (worker_types.effort_types). Every one has the same tools as nexus-worker.
_WORKER_TYPE = re.compile(re.escape(WORKER) + r"(?:-([a-z]{1,16}))?\Z")


def worker_effort(type_name):
    """The effort a worker type runs at (nexus-worker: medium; nexus-worker-<effort>: that one), or None for any other
    type: the only types the driver lets a spawn start (project_tools.permission), and the effort /agents shows."""
    match = _WORKER_TYPE.fullmatch(type_name) if isinstance(type_name, str) else None
    return None if match is None else match.group(1) or DEFAULT_EFFORT


def worker_efforts(catalog):
    """{worker type: effort} for the account's `catalog` (catalog.model_catalog), or None with no catalog."""
    return None if catalog is None else effort_types(model_efforts(catalog), WORKER)


def child_line(catalog=None):
    """What a Grok AI is told of its children's effort (child-choice.txt, and the worker types it has)."""
    levels = [e for e in model_efforts(catalog) if e != DEFAULT_EFFORT] if catalog else []
    named = f" ({', '.join(levels)})" if levels else ""
    return (f"\n{child_choice()} nexus-worker runs at medium, nexus-worker-<effort>{named} at that effort;"
            " a nexus_child_batch task takes an effort.")

# Grok's sub-agent tool (the model sees task as spawn_subagent, get_task_output as get_command_or_subagent_output,
# wait_tasks as wait_commands_or_subagents, kill_task as kill_command_or_subagent). Grok refuses a profile with task
# but without get_task_output and kill_task. A sub-agent started in the background outlives the turn: the driver keeps
# the harness for it, and Grok gives the AI its result in a turn of its own (driver.Turn.idle, backends.grok_idle).
_BUS_AGENT = _SERVED_AGENT.replace(
    "    - id: GrokBuild:use_tool\n",
    "    - id: GrokBuild:use_tool\n    - id: GrokBuild:task\n    - id: GrokBuild:get_task_output\n"
    "    - id: GrokBuild:wait_tasks\n    - id: GrokBuild:kill_task\n", 1)


def _prepare(home: Path, *, bus=False, workers=None):
    """The account's room and agent profiles. `workers`: {worker type: effort} (worker_efforts) to write, those no
    longer offered removed; None keeps the typed workers already written (a login, a batch worker's start)."""
    fd = os.open(home, DIRECTORY)
    try:
        for name in (".grok", ".grok/tmp", ".grok/agents", "room"):
            try:
                os.mkdir(name, 0o700, dir_fd=fd)
            except FileExistsError:
                pass
            child = os.open(name, DIRECTORY, dir_fd=fd)
            os.close(child)
        _write(fd, "nexus-bus-agent.md" if bus else "nexus-agent.md", _BUS_AGENT if bus else _AGENT)
        # Grok finds the sub-agent type among the user's agents ($GROK_HOME/agents).
        agents = os.open(".grok/agents", DIRECTORY, dir_fd=fd)
        try:
            _write(agents, WORKER + ".md", _WORKER_AGENT)
            if workers is not None:
                for name, effort in workers.items():
                    if name != WORKER and worker_effort(name) == effort:
                        _write(agents, name + ".md", _worker_agent(name, effort))
                for entry in os.listdir(agents):
                    name = entry[:-3] if entry.endswith(".md") else ""
                    if name.startswith(WORKER + "-") and worker_effort(name) and name not in workers:
                        try:
                            os.unlink(entry, dir_fd=agents)
                        except FileNotFoundError:
                            pass
        finally:
            os.close(agents)
    finally:
        os.close(fd)


def _write(fd, target, content):
    name = ".nexus-agent-" + secrets.token_hex(12)
    writer = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600, dir_fd=fd)
    try:
        with os.fdopen(writer, "w") as f:
            f.write(content)
        os.replace(name, target, src_dir_fd=fd, dst_dir_fd=fd)
    finally:
        try:
            os.unlink(name, dir_fd=fd)
        except FileNotFoundError:
            pass
def project_profile(profile):
    """The sandbox profile with the nexus project tools: Grok starts /usr/bin/nc for its nexus_project MCP server, which
    takes a fork (without it, the server never connects and Grok has only its hosted search) and an exec of nc alone,
    which reaches only the driver's socket."""
    return (profile + "\n(allow process-fork)\n"
            '(allow process-exec file-read* file-map-executable (literal "/usr/bin/nc"))\n'
            '(allow network-outbound (literal (param "SOCKET")))\n')


def _command(binary, home, project_socket=None, dial_fd=None, *, worker=False, workers=None):
    sandbox = Path("/usr/bin/sandbox-exec")
    wall = linux_wall() if LINUX else None
    if LINUX and wall is None:
        raise ValueError("Isolated Grok accounts on Linux need this build's nexus-sandbox (NEXUS_SANDBOX_BIN).")
    if not LINUX and (sys.platform != "darwin" or not sandbox.is_file()):
        raise ValueError("Isolated Grok accounts require the macOS sandbox, or nexus-sandbox on Linux.")
    if wall is not None and project_socket and dial_fd is None:
        raise ValueError("Grok's project tools on Linux need the driver's dial descriptor.")
    _prepare(home, bus=bool(project_socket), workers=workers)
    home = home.resolve(strict=True)
    executable = Path(binary).resolve(strict=True)
    if wall is not None:
        # The profile below, as Linux says it (nexus-sandbox): Grok alone runs, and nexus-sandbox dial for the project
        # tools (the profile's /usr/bin/nc); it reads its account (the room and its agent profiles are in it) and
        # writes only its own data, its temporary directory among it (GROK_HOME, TMPDIR: process_env); TCP to port 443
        # only, on any host. DNS goes over UDP, which the kernel cannot narrow by port: macOS allows mDNSResponder.
        return wall_command(wall, executable, reads=[home], writes=[home / ".grok"], net=["443"],
                            dial_fd=dial_fd if project_socket else None)
    agent_path = (home / ".grok" / "agents" / (WORKER + ".md") if worker
                  else home / ("nexus-bus-agent.md" if project_socket else "nexus-agent.md"))
    paths = {"BINARY": executable, "ACCOUNT": home, "ROOM": home / "room",
             "DATA": home / ".grok", "AGENT": agent_path}
    profile = _SANDBOX
    if project_socket:
        paths["SOCKET"] = project_socket
        profile = project_profile(profile)
    cmd = [str(sandbox)]
    for key, path in paths.items():
        cmd.extend(["-D", f"{key}={path}"])
    return [*cmd, "-p", profile, str(executable)]


def login_command(binary, home: Path) -> list[str]:
    return [*_command(binary, home), "login", "--device-auth"]


def _unique_fields(pairs):
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("Duplicate field in Grok auth data.")
    return fields


def _device_grant(raw):
    store = json.loads(raw.decode("utf-8"), object_pairs_hook=_unique_fields)
    scope = _ISSUER + "::" + _CLIENT_ID
    if not isinstance(store, dict) or set(store) != {scope}:
        return False
    grant = store[scope]
    if (not isinstance(grant, dict) or grant.get("auth_mode") != "oidc"
            or grant.get("oidc_issuer") != _ISSUER or grant.get("oidc_client_id") != _CLIENT_ID
            or not isinstance(grant.get("user_id"), str)
            or not isinstance(grant.get("key"), str) or not grant["key"].strip()):
        return False
    created = datetime.fromisoformat(grant["create_time"])
    expires = (datetime.fromisoformat(grant["expires_at"]) if grant.get("expires_at") is not None
               else created + timedelta(days=30))  # Grok's TTL when the issuer omits expires_in.
    if created.tzinfo is None or expires.tzinfo is None:
        return False
    refresh = grant.get("refresh_token")
    if refresh is not None and not isinstance(refresh, str):
        return False
    return bool(refresh and refresh.strip()) or expires > datetime.now(timezone.utc)


def grant_stamp(home: Path) -> str | None:
    """Identify an existing private xAI device grant using only filesystem metadata."""
    try:
        with ExitStack() as stack:
            account = os.open(home, DIRECTORY)
            stack.callback(os.close, account)
            data = os.open(".grok", DIRECTORY, dir_fd=account)
            stack.callback(os.close, data)
            for directory in (account, data):
                info = os.fstat(directory)
                if info.st_uid != os.getuid() or info.st_mode & 0o077:
                    return None
            fd = os.open("auth.json", os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=data)
            stack.callback(os.close, fd)
            info = os.fstat(fd)
            if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077
                    or info.st_nlink != 1 or not 0 < info.st_size <= _MAX_AUTH_BYTES):
                return None
            with os.fdopen(fd, "rb", closefd=False) as stream:
                raw = stream.read(_MAX_AUTH_BYTES + 1)
            current = os.stat("auth.json", dir_fd=data, follow_symlinks=False)
            if not os.path.samestat(info, current) or current.st_ctime_ns != info.st_ctime_ns:
                raise BlockingIOError(errno.EAGAIN, "Grok is replacing its auth file.")
            if len(raw) != info.st_size or not _device_grant(raw):
                return None
            return f"{info.st_dev}:{info.st_ino}:{info.st_size}:{info.st_mtime_ns}"
    except (ValueError, TypeError, KeyError, OverflowError, RecursionError):
        return None
    except OSError as exc:
        if exc.errno in (errno.ENOENT, errno.ENOTDIR, errno.ELOOP, errno.ENXIO, errno.EISDIR):
            return None
        raise


def chat_command(binary, home: Path, cwd: str, *, project_socket=None, dial_fd=None, worker_models=None) -> list[str]:
    """`worker_models`: the account's model catalog, for its worker types by effort (worker_efforts); None keeps them."""
    cmd = _command(binary, home, project_socket, dial_fd, workers=worker_efforts(worker_models))
    # Grok can fall back to its built-in coding tools on unrecognized profile
    # fields. Permit releases whose native model-facing schema has been checked. On Linux the probe has no dial
    # descriptor (it is passed to the harness's own start only), so it runs in the wall without one.
    probe = _command(binary, home) if LINUX else cmd
    env = process_env("grok", home)
    version = subprocess.run(
        walled([*probe, "--version"], env), env=env, cwd=home / "room",
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
        timeout=5, check=False,
    )
    if version.returncode or not audited(version.stdout):
        raise ValueError("This Grok build has not been verified for isolated conversations.")
    return [*cmd, "agent", "--no-leader", "--agent-profile", str(home / ("nexus-bus-agent.md" if project_socket else "nexus-agent.md")), "stdio"]


def worker_command(binary, home: Path, cwd: str, *, project_socket=None, dial_fd=None) -> list[str]:
    """Start a walled Grok nexus-worker child session (depth 1, served nexus_project tools only, no nesting)."""
    cmd = _command(binary, home, project_socket, dial_fd, worker=True)
    return [*cmd, "agent", "--no-leader", "--agent-profile", str(home / ".grok" / "agents" / (WORKER + ".md")), "stdio"]
