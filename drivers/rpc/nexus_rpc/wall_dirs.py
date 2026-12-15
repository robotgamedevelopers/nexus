"""An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir),
as every RPC harness's wall takes them (project_tools.extra_dirs, codex_account.permission_settings): the launcher
checked them (policy/ai_identity.py directory_refusal) and the driver checks them again here, before it grants one,
on the same rules: its own real path (on macOS in the case it has on disk), off the floor (wall_floor.py, from
policy/wall_floor.txt), and strictly inside no directory an AI writes (NEXUS_AI_WRITERS, the one list the server and
the launcher hand on)."""
import os
from pathlib import Path
import sys

from .wall_floor import FLOOR

WRITERS_VARIABLE = "NEXUS_AI_WRITERS"


def fold(path):
    """On macOS, whose file systems ignore case by default, a path in one case: a fold only ever refuses more."""
    return str(path).lower() if sys.platform == "darwin" else str(path)


def under(path, root):
    path, root = fold(path), fold(root)
    return path == root or root == "/" or path.startswith(root.rstrip("/") + "/")


def real_path(path):
    """Every link resolved and, on macOS, each component in its case on disk (F_GETPATH), which os.path.realpath does
    not give."""
    real = os.path.realpath(path)
    if sys.platform == "darwin":
        import fcntl
        try:
            fd = os.open(real, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
        except OSError:
            return real
        try:
            named = fcntl.fcntl(fd, fcntl.F_GETPATH, bytes(1024)).split(b"\0", 1)[0].decode()
            return named or real
        except OSError:
            return real
        finally:
            os.close(fd)
    return real


def writers(environ=None):
    """The directories an AI writes, as the launcher handed them on (empty when it handed none: a driver run by hand)."""
    value = (os.environ if environ is None else environ).get(WRITERS_VARIABLE, "")
    return [p for p in value.split(":") if os.path.isabs(p) and p != "/"]


def refusal(item, home=None, environ=None):
    """Why the configured directory `item` is not granted, or ""."""
    if not isinstance(item, str) or not os.path.isabs(item) or not Path(item).is_dir():
        return "is not an existing absolute directory"
    real = real_path(item)
    if real != os.path.normpath(item):
        return f"is not its own real path (it is {real}); name the directory itself in ais.json"
    home = str(Path.home()) if home is None else home
    for h in {os.path.normpath(home), os.path.realpath(home)}:
        if under(h, real):
            return "is the home directory or holds it"
        for store in FLOOR:
            if under(real, h + "/" + store) or under(h + "/" + store, real):
                return f"is, holds or is inside ~/{store}, which no AI's wall reaches"
    for w in writers(environ):
        for form in {os.path.normpath(w), os.path.realpath(w)}:
            if fold(form) != fold(real) and under(real, form):
                return f"is inside {form}, a directory an AI writes, which could put a link in its place"
    return ""
