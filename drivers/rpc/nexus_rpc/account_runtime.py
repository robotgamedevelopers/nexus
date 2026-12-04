"""Private named accounts shared by the provider sign-in and chat processes."""

import contextlib
import fcntl
import os
import re
import secrets
import stat
import sys
from pathlib import Path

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


# No direct ssh for an AI that is not the admin (n2-ai-no-ssh; Glenn, 2026-12-04: "I would like us to remove shell
# access to ssh for AIs inside nexus"): ssh goes through the nexus_ssh tool, which the server runs. Each harness's
# sandbox holds it by construction, and these are the pieces the RPC harnesses share (docs/ai-users.md, "No direct
# ssh"): the macOS rules, the ssh agent's variable, and the stand-ins first on a walled PATH.

# The system's ssh programs (tools/sandbox sshClients): never run and never read, so never copied out and run.
SSH_CLIENTS = ("/usr/bin/ssh", "/usr/bin/scp", "/usr/bin/sftp", "/usr/bin/slogin", "/usr/bin/ssh-add",
               "/usr/bin/ssh-agent", "/usr/bin/ssh-keyscan")

# Seatbelt rules, the last of a profile so no grant reopens them: no outbound TCP or UDP to port 22 on any host ("*"
# is every address, 127.0.0.1, ::1 and this machine's own among them; measured on mini-m5, 2026-12-04), the system's
# ssh programs neither run nor read, and no key file named ID_* read (any case, as Seatbelt matches: id_ed25519 too; a
# name with a dot after it, id_map.go or id_rsa.pub, is no key and is read). The same as nexus-sandbox --no-ssh's.
NO_SSH_RULES = ('(deny network-outbound (remote ip "*:22"))\n'
                "(deny file-read-data process-exec* " + " ".join(f'(literal "{c}")' for c in SSH_CLIENTS) + ")\n"
                '(deny file-read-data (regex #"/ID_[^/.]*$"))\n')

# Where the login's own keys are, under HOME: ~/.ssh and nova-secrets' store (its ID_<NAME> keys among the rest).
SSH_KEY_DIRS = (".ssh", ".config/nova-secrets")


def ssh_key_dirs(home=None):
    """SSH_KEY_DIRS under the login's home (HOME and the password database's, as given and resolved), once each."""
    homes = [Path(home)] if home else [Path.home()]
    try:
        import pwd
        homes.append(Path(pwd.getpwuid(os.getuid()).pw_dir))
    except (KeyError, ImportError):
        pass
    out = []
    for h in homes:
        for name in SSH_KEY_DIRS:
            for form in (h / name, h.resolve() / name):
                if form not in out:
                    out.append(form)
    return out


# What ssh, scp and sftp say in a walled AI's shell (ssh_stand_ins): its keys stay out of every sandbox (Glenn,
# 2026-11-29) and port 22 is closed there (n2-ai-no-ssh), so the real programs could only fail.
_SSH_STAND_IN = """#!/bin/sh
# Written by the Nexus rpc driver (account_runtime.ssh_stand_ins): {program} in your sandbox.
echo "{program}: there is no ssh in your sandbox, by design: no ssh keys, no ssh agent, and port 22 is closed. Use the \\
nexus_ssh tool, which the nexus server runs: {use}. For a long build, run waits up to timeoutSeconds and returns a job \\
id to wait on; the command is never stopped. git pull and git push to GitHub work here as they are \\
(git@github.com:owner/repo, https://github.com/owner/repo)." >&2
exit 255
"""
_SSH_USES = {
    "ssh": "action run with host and command, then action wait with the job id for a long one",
    "scp": "action copy_to (host, path, remote) to send a file, action copy_from to fetch one",
    "sftp": "action copy_from (host, remote, path) to fetch a file, action copy_to to send one",
    "slogin": "action run with host and command, then action wait with the job id for a long one",
}


def ssh_stand_ins(folder):
    """ssh, scp, sftp and slogin for a walled shell's PATH, first, in `folder`: each says to use nexus_ssh, which the
    server runs outside the wall, and exits 255 as ssh does when it cannot connect (Emma, 2026-12-01: a script that
    shells out to `ssh <bench>` failed with an opaque key-permission error). git reaches GitHub through its grant
    (git_grant.py), never ssh; a GIT_SSH_COMMAND the AI sets is git's own."""
    Path(folder).mkdir(mode=0o700, exist_ok=True)
    for program, use in _SSH_USES.items():
        path = Path(folder) / program
        path.write_text(_SSH_STAND_IN.format(program=program, use=use))
        path.chmod(0o700)
    return Path(folder)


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
