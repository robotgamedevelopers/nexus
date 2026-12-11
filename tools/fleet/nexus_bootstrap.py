"""Install a hash-pinned, tested nexus release as the remote login."""
import fcntl
import hashlib
import os
from pathlib import Path
import platform
import pwd
import re
import stat
import subprocess
import sys
import tarfile
import tempfile
import time


def run(*args, check=True, timeout=90):
    return subprocess.run(args, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                          check=check, timeout=timeout)


def install_unit(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_symlink():
        raise ValueError("service definition is a symlink")
    try:
        fd = os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    except FileNotFoundError:
        fd = -1
    if fd >= 0:
        try:
            if not stat.S_ISREG(os.fstat(fd).st_mode):
                raise ValueError("service definition is not a regular file")
            existing = os.fdopen(fd, "r", encoding="utf-8")
        except BaseException:
            os.close(fd)
            raise
        with existing:
            if existing.read() != content:
                raise ValueError("the installed service definition differs from this release")
        return
    # Link publishes a complete file, and cannot replace an existing service.
    with tempfile.NamedTemporaryFile(dir=path.parent, mode="w", encoding="utf-8") as unit:
        unit.write(content)
        unit.flush()
        os.fsync(unit.fileno())
        os.link(unit.name, path)


def activate(exe, home, state):
    uid = str(os.getuid())
    if platform.system() == "Darwin":
        label = "com.robotgamedevelopers.nexus-server"
        definition = run(exe, "supervise", "unit", "--kind", "launchd", "--dir", state).stdout
        path = home / "Library/LaunchAgents" / (label + ".plist")
        install_unit(path, definition)
        domain = "gui/" + uid
        if run("launchctl", "print", domain + "/" + label, check=False).returncode:
            run("launchctl", "bootstrap", domain, path)
    elif platform.system() == "Linux":
        runtime = "/run/user/" + uid
        os.environ["XDG_RUNTIME_DIR"] = runtime
        os.environ["DBUS_SESSION_BUS_ADDRESS"] = "unix:path=" + runtime + "/bus"
        if run("loginctl", "show-user", uid, "--property=Linger", "--value", check=False).stdout.strip() != "yes":
            run("loginctl", "enable-linger", uid)
        definition = run(exe, "supervise", "unit", "--kind", "systemd", "--dir", state).stdout
        install_unit(home / ".config/systemd/user/nexus-server.service", definition)
        run("systemctl", "--user", "daemon-reload")
        run("systemctl", "--user", "enable", "--now", "nexus-server.service")
    else:
        raise ValueError("unsupported target service manager")


def install(transfer, expected):
    if not re.fullmatch("[a-f0-9]{64}", expected):
        raise ValueError("invalid release digest")
    archive = transfer / "release.tar.gz"
    if archive.is_symlink():
        raise ValueError("release archive is a symlink")
    if not hasattr(tarfile, "data_filter"):
        raise ValueError("the login needs Python with safe archive extraction")
    tree = transfer / "tree"
    # Hash and extract from a single open file descriptor to prevent TOCTOU swaps.
    fd = os.open(archive, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    try:
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise ValueError("release archive is not a regular file")
        stream = os.fdopen(fd, "rb")
    except BaseException:
        os.close(fd)
        raise
    with stream:
        digest = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
        if digest.hexdigest() != expected:
            raise ValueError("release digest mismatch")
        stream.seek(0)
        tree.mkdir(mode=0o700)
        with tarfile.open(fileobj=stream, mode="r:gz") as packed:
            packed.extractall(tree, filter="data")
    evidence = transfer / "release.evidence"
    if evidence.is_symlink() or not evidence.is_file():
        raise ValueError("invalid release evidence")
    source = tree / "bin/nexus-server"
    if source.is_symlink() or not source.is_file():
        raise ValueError("invalid release server binary")
    home = Path(pwd.getpwuid(os.getuid()).pw_dir)
    os.environ["HOME"] = str(home)
    target = run(source, "builds", "hash", tree).stdout.strip()
    if not re.fullmatch("[a-f0-9]{64}", target):
        raise ValueError("invalid release tree")
    state = home / ".nexus/server"
    if state.is_symlink():
        raise ValueError("server state directory is a symlink")
    state.mkdir(parents=True, exist_ok=True, mode=0o700)
    lock_path = state / "fleet-enroll.lock"
    if lock_path.is_symlink():
        raise ValueError("enrollment lock is a symlink")
    lock_fd = os.open(lock_path, os.O_WRONLY | os.O_CREAT | getattr(os, "O_NOFOLLOW", 0), 0o600)
    try:
        if not stat.S_ISREG(os.fstat(lock_fd).st_mode):
            raise ValueError("enrollment lock is not a regular file")
        lock = os.fdopen(lock_fd, "a")
    except BaseException:
        os.close(lock_fd)
        raise
    with lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        run(source, "builds", "place", tree, "--evidence", evidence, "--dir", state, timeout=600)
        current = state / "current/bin/nexus-server"
        if not current.exists():
            run(source, "builds", "current", target, "--dir", state)
        activate(current, home, state)
        deadline = time.monotonic() + 30
        while True:
            status = run(current, "status", "--dir", state, check=False)
            if status.returncode == 0 and "SERVING" in status.stdout.splitlines():
                break
            if time.monotonic() >= deadline:
                raise RuntimeError("nexus service did not start")
            time.sleep(0.25)
        if "build " + target not in status.stdout.splitlines():
            run(current, "handover", target, "--dir", state, timeout=610)
        status = run(current, "status", "--dir", state).stdout.splitlines()
        if "SERVING" not in status or "build " + target not in status:
            raise RuntimeError("nexus is not serving the approved release")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: nexus_bootstrap.py <sha256>")
    install(Path(__file__).resolve().parent, sys.argv[1])
