"""Private named accounts shared by the provider sign-in and chat processes."""

import contextlib
import fcntl
import os
import re
import secrets
import stat
import sys
from pathlib import Path

from .git_grant import git_identity_env, no_keychain_env

PROVIDERS = frozenset(("codex", "antigravity", "grok", "muse"))
ACCOUNT = re.compile(r"[A-Za-z0-9_][A-Za-z0-9._-]{0,63}")
RECEIPT = ".nexus-enrolled"
PENDING = ".nexus-enrollment-pending"
DIRECTORY = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW


# A vendor's login prints the sign-in page, and Nexus's window opens it, on the person's Enter on the sign-in card
# (docs/policy.md). The vendor CLI must never open a browser itself: on macOS Codex opens it through LaunchServices
# directly (the webbrowser crate), whatever PATH and BROWSER say, so a login would put a sign-in page in front of the
# person on the server's own screen, unasked. There every login runs in a sandbox that refuses LaunchServices opens
# (lsopen) and allows everything else; elsewhere the PATH stand-ins and BROWSER of enroll.py are what keep it shut.
SANDBOX_EXEC = "/usr/bin/sandbox-exec"
NO_BROWSER_PROFILE = "(version 1)(allow default)(deny lsopen)"


def without_browser(command, platform=None):
    """`command` run so that it cannot open a browser or any other application (macOS: lsopen denied)."""
    command = [str(part) for part in command]
    if (platform or sys.platform) != "darwin":
        return command
    if command[:1] == [SANDBOX_EXEC]:
        return command
    if not os.access(SANDBOX_EXEC, os.X_OK):
        raise ValueError("A vendor login needs /usr/bin/sandbox-exec on macOS, so that it cannot open a browser.")
    return [SANDBOX_EXEC, "-p", NO_BROWSER_PROFILE, *command]


# On Linux Grok and Antigravity run whole inside nexus-sandbox (tools/sandbox): Landlock and seccomp, with the Linux
# form of their macOS profiles (--exec, --net-tcp, --dial-fd). nexus-server names the build's sandbox directory to its
# drivers in NEXUS_SANDBOX_BIN (server/main.cpp, home.h sandboxBinOf: <bin>/sandbox), and nexus-sandbox is staged
# beside it as <bin>/nexus-sandbox (server.cpp, the drivers' sandbox helper).
SANDBOX_BIN = "NEXUS_SANDBOX_BIN"
# What nexus-sandbox passes into its wall by itself: every other name goes with --env (nexus-sandbox help).
WALL_KEEPS = frozenset(("PATH", "HOME", "LANG", "TERM"))


def linux_wall(env=None):
    """This build's nexus-sandbox, from NEXUS_SANDBOX_BIN, or None when the server named none or it is not there."""
    sandbox = (os.environ if env is None else env).get(SANDBOX_BIN, "")
    if not os.path.isabs(sandbox):
        return None
    wall = Path(sandbox).parent / "nexus-sandbox"
    return wall if wall.is_file() and os.access(wall, os.X_OK) else None


def wall_command(wall, binary, *, reads=(), writes=(), net=(), dial_fd=None):
    """`binary` inside nexus-sandbox `wall`: only it runs (--exec), it reads `reads`, writes `writes`, and connects by
    TCP to the ports of `net` only. With `dial_fd`, the driver's socket for its project tools is the harness's
    descriptor 3, and `nexus-sandbox dial` (which may then run too) reaches it: the harness's MCP command
    (mcp_spec)."""
    command = [str(wall), "--exec", str(binary)]
    for path in reads:
        command += ["--read", str(path)]
    for path in writes:
        command += ["--write", str(path)]
    for port in net:
        command += ["--net-tcp", str(port)]
    if dial_fd is not None:
        command += ["--exec", str(wall), "--dial-fd", str(dial_fd)]
    return [*command, "--", str(binary)]


def walled(command, env):
    """`command` with an --env for each name of `env` nexus-sandbox does not pass by itself, when it runs in
    nexus-sandbox; any other command as it is. Every spawn of a harness's command goes through it, with the env it is
    spawned with: a name left out would never reach the harness."""
    command = [str(part) for part in command]
    if not command or Path(command[0]).name != "nexus-sandbox" or "--" not in command:
        return command
    names = [name for name in sorted(env) if name not in WALL_KEEPS]
    return [command[0], *[flag for name in names for flag in ("--env", name)], *command[1:]]


def mcp_spec(socket, wall=None):
    """The command a harness starts for the driver's project tools: `nc -U <socket>` (macOS: its profile allows that
    socket), or inside a Linux wall, where no unix socket is reachable, `nexus-sandbox dial` over the descriptor the
    driver passed (dial.py)."""
    if wall is not None:
        return {"command": str(wall), "args": ["dial"]}
    return {"command": "/usr/bin/nc", "args": ["-U", str(socket)]}


def acp_session_params(cwd, mcp=None):
    """session/new's params for an ACP harness (Grok, Antigravity), the one constructor the parent's session
    (backends.acp) and each Grok child worker's (grok_batch) are both built by, so the two cannot drift. `mcp` is the
    command for the driver's project tools (mcp_spec: nc on the socket, or nexus-sandbox dial in a Linux wall), or None
    for none. ACP's stdio McpServer has four required fields, name, command, args and env, and Grok refuses the whole
    session/new without any one of them ("data did not match any variant of untagged enum McpServer": every child
    worker, 2026-12-14, whose entry was mcp_spec's two)."""
    return {"cwd": cwd, "mcpServers": [{"name": "nexus_project", **mcp, "env": []}] if mcp else []}


class EnrollmentRefused(ValueError):
    """A safe, public failure category for a provider enrollment."""

    def __init__(self, code, reason):
        super().__init__(reason)
        self.code = code


def _open_exact(parent, name, flags):
    # Case-folding filesystems can otherwise open another registered account or receipt.
    fd = os.open(name, flags, dir_fd=parent)
    try:
        if name not in os.listdir(parent):
            raise ValueError("The account path contains a differently spelled directory or receipt.")
        return fd
    except BaseException:
        os.close(fd)
        raise


def home_for(provider, account, create=False):
    if provider not in PROVIDERS or not ACCOUNT.fullmatch(account):
        raise ValueError("Unknown provider or invalid account name.")
    root = Path.home()
    if not root.is_absolute():
        raise ValueError("The server home must be absolute.")
    parts = (".nexus", "server", "harness", provider, account)
    fd = os.open(root, DIRECTORY)
    try:
        for i, part in enumerate(parts):
            if create:
                try:
                    os.mkdir(part, mode=0o700, dir_fd=fd)
                except FileExistsError:
                    pass
            child = _open_exact(fd, part, DIRECTORY)
            os.close(fd)
            fd = child
            info = os.fstat(fd)
            mask = 0o077 if i == len(parts) - 1 else 0o022
            if info.st_uid != os.getuid() or info.st_mode & mask:
                raise ValueError("Unsafe ownership or permissions on the named account path.")
    finally:
        os.close(fd)
    return root.joinpath(*parts)


def nova_stand_ins():
    """The launcher's nova-* stand-ins (policy/nova_steer.py), to go first on a harness's PATH, or None."""
    here = os.environ.get("NEXUS_NOVA_STAND_INS", "")
    return here if os.path.isabs(here) and ":" not in here and os.path.isdir(here) else None


# nova-reserve's machine directory (its default, `nova-reserve help`: DIR is /var/tmp/nova-reserve): the slot locks
# (gate, all, slotN) and capacity every reservation on this machine opens to write, a reservation inside a wall too.
NOVA_RESERVE_DIR = "/var/tmp/nova-reserve"


def nova_reserve_dir(path=NOVA_RESERVE_DIR):
    """nova-reserve's machine directory as an AI's wall grants it: by its real path (macOS: /private/var/tmp/...; the
    wall matches real paths, so /var/tmp/... alone grants nothing), and only when it is a directory itself, never a
    link that could point the grant anywhere else. None when there is none: nova-reserve makes it with its first
    reservation outside a wall, and a wall never writes /var/tmp to let one be made there. Nothing else in /var/tmp
    is granted: the drivers' own sockets are there (git_grant.SOCKET_ROOT)."""
    given = Path(path)
    try:
        real = given.parent.resolve(strict=True) / given.name
        info = os.lstat(real)
    except (OSError, RuntimeError):
        return None
    return real if stat.S_ISDIR(info.st_mode) else None


# Grok cuts an MCP tool result at 20,000 bytes by default and puts the rest in its session's mcp/ folder, under
# GROK_HOME, which the AI's project shell cannot read (grok 1.0.100's own docs: "MCP / `use_tool` results are truncated
# inline (full payload spilled under the session `mcp/` folder). Default is 20_000 bytes. Override via: env
# GROK_MAX_MCP_OUTPUT_BYTES"; Johnny, 2026-12-05: "a file fetch stops around twenty kilobytes. The rest is stored
# where the shell cannot read it"). Every nexus_* answer is already held to the server's answer limit, the whole of a
# larger one in the AI's work dir (result_cap), so Grok is let take that limit whole, with room for JSON's escapes.
GROK_MCP_OUTPUT = "GROK_MAX_MCP_OUTPUT_BYTES"


def grok_mcp_output_bytes(environ=os.environ):
    from . import result_cap
    return 2 * result_cap.limits_from(environ.get(result_cap.ENV), say=lambda _line: None)["answer"]


def process_env(provider, home):
    if provider not in PROVIDERS:
        raise ValueError("Unknown provider.")
    stand_ins = nova_stand_ins()
    env = {
        "HOME": str(home),
        "PATH": f"{stand_ins}:{os.defpath}" if stand_ins else os.defpath,
        "LANG": "en_US.UTF-8",
        "XDG_CONFIG_HOME": str(home / ".config"),
        "XDG_DATA_HOME": str(home / ".local/share"),
        "XDG_CACHE_HOME": str(home / ".cache"),
        "XDG_STATE_HOME": str(home / ".local/state"),
        "BROWSER": "/usr/bin/false",
    }
    if provider == "codex":
        env["CODEX_HOME"] = str(home / ".codex")
    if provider == "antigravity":
        env["TMPDIR"] = str(home / "tmp")
        env["AGY_CLI_FORCE_FILE_TOKEN_STORAGE"] = "1"
    if provider == "muse":
        env["TBH_CREDENTIAL_BACKEND"] = "file"
    if provider == "grok":
        env["GROK_HOME"] = str(home / ".grok")
        # Grok binds each session's local toolset (search_tool and use_tool among it) to a private session folder
        # it makes under the temporary directory. Its sandbox lets it write only its own data directory.
        env["TMPDIR"] = str(home / ".grok/tmp")
        env[GROK_MCP_OUTPUT] = str(grok_mcp_output_bytes())
    # The AI's own git identity, for any command the harness runs itself (git_grant.git_identity_env).
    env.update(git_identity_env(os.environ))
    # No keychain dialog and no prompt from any git the harness or its tools run (git_grant.no_keychain_env).
    env = no_keychain_env(env)
    if "TMPDIR" in env:
        # The tools the harness runs keep their caches in its temporary directory, which its sandbox writes; the
        # harness's own XDG_CACHE_HOME stays where its state is.
        env.update({k: v for k, v in cache_env(env["TMPDIR"], env).items() if k != "XDG_CACHE_HOME"})
    return env


@contextlib.contextmanager
def locked_directory(home, exclusive=False):
    fd = os.open(home, DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH)
        yield fd
    finally:
        os.close(fd)


def _private_marker(fd, name, maximum):
    try:
        marker = _open_exact(fd, name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except FileNotFoundError:
        return None, None
    with os.fdopen(marker, "rb") as stream:
        info = os.fstat(marker)
        if (
            not stat.S_ISREG(info.st_mode)
            or stat.S_IMODE(info.st_mode) != 0o600
            or info.st_uid != os.getuid()
            or info.st_nlink != 1
        ):
            raise ValueError("Invalid enrollment marker.")
        data = stream.read(maximum + 1)
        if len(data) > maximum:
            raise ValueError("Invalid enrollment marker size.")
        return info, data


def read_pending(fd):
    return _private_marker(fd, PENDING, 1024)[1]


def _receipt(fd, provider):
    expected = (provider + "\n").encode()
    info, data = _private_marker(fd, RECEIPT, len(expected))
    if info and data != expected:
        raise ValueError("Invalid provider enrollment receipt.")
    return info


def enrolled(home, provider):
    with locked_directory(home) as fd:
        return _receipt(fd, provider)


def store_receipt(home, provider, *, pending=None):
    if provider not in PROVIDERS:
        raise ValueError("Unknown provider.")
    with locked_directory(home, exclusive=True) as fd:
        if pending is not None:
            current = read_pending(fd)
            if current is None and _receipt(fd, provider):
                os.fsync(fd)
                return
            if current != pending:
                raise ValueError("The pending enrollment changed or was revoked.")
        name = ".nexus-enroll-" + secrets.token_hex(12)
        marker = os.open(name, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600, dir_fd=fd)
        try:
            with os.fdopen(marker, "wb") as stream:
                stream.write((provider + "\n").encode())
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(name, RECEIPT, src_dir_fd=fd, dst_dir_fd=fd)
            os.fsync(fd)
            if pending is not None:
                os.unlink(PENDING, dir_fd=fd)
                os.fsync(fd)
        finally:
            try:
                os.unlink(name, dir_fd=fd)
            except FileNotFoundError:
                pass


def remove_receipt_if_current(home, provider, observed):
    """A refusal from an older chat must never invalidate a newer sign-in."""
    with locked_directory(home, exclusive=True) as fd:
        current = _receipt(fd, provider)
        if current and os.path.samestat(current, observed) and current.st_ctime_ns == observed.st_ctime_ns:
            # A crash recovering a successful login must not restore a subsequently refused grant.
            try:
                os.unlink(PENDING, dir_fd=fd)
            except FileNotFoundError:
                pass
            else:
                os.fsync(fd)
            os.unlink(RECEIPT, dir_fd=fd)
            os.fsync(fd)
            return True
        return False


def cache_env(tmp, env=None):
    """The temporary and cache variables pointed into `tmp`, the AI's own temporary directory, which its wall writes
    (owner, 2026-11-30: file access by allow-list): a tool never reaches for a cache outside the list, as Apple's
    python3 did writing its bytecode under HOME's Library/Caches. TMPDIR, TMPPREFIX (zsh's here-documents),
    PYTHONPYCACHEPREFIX and XDG_CACHE_HOME always; Go's and npm's caches only where `env` names none. The same as the
    Claude driver's env.ts cacheEnv."""
    tmp = str(tmp)
    out = {"TMPDIR": tmp, "TMPPREFIX": f"{tmp}/zsh", "PYTHONPYCACHEPREFIX": f"{tmp}/pycache",
           "XDG_CACHE_HOME": f"{tmp}/cache"}
    env = env or {}
    if "GOCACHE" not in env:
        out["GOCACHE"] = f"{tmp}/go-build"
    if "npm_config_cache" not in env and "NPM_CONFIG_CACHE" not in env:
        out["npm_config_cache"] = f"{tmp}/npm"
    return out
