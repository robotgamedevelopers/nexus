"""An AI's own memory directory, as the server names it with --memory-dir (docs/accounts.md, "Where an AI's memory
lives"): ais.json's "memory" for the AI when it gives one, else nexus's own place for it, ~/.nexus/server/ais/<AI>/memory.
The AI's shell writes that one directory and nothing beside or above it (project_tools.shell_command, Codex's profile in
codex_account.permission_settings). Nexus itself never writes in it; the driver only makes nexus's own place, empty,
when it is missing. The same rules as the Claude driver's (drivers/claude/src/memory.ts openMemoryDir)."""

import os
import re
from pathlib import Path

from . import wall_dirs

# Where nexus keeps each AI's own state under HOME (src/server/home.h kAIsUnderHome).
AIS_UNDER_HOME = (".nexus", "server", "ais")
_NAME = re.compile(r"[A-Za-z0-9_][A-Za-z0-9._-]{0,63}")
FIX = ('correct the AI\'s "memory" in ais.json, or remove it to use nexus\'s own place for the AI\'s memory '
       '(docs/accounts.md, "Where an AI\'s memory lives"), and run `nexus-server config reload`')


class MemoryRefused(ValueError):
    """Why the AI's memory directory cannot be used, and how to fix it."""

    def __init__(self, cause, fix=FIX):
        super().__init__(f"{cause}; {fix}")
        self.cause = cause
        self.fix = fix


def _under(path, root):
    return path == root or path.is_relative_to(root)


def is_default(directory, home):
    """Whether `directory` is nexus's own place for an AI's memory under `home`: the one form the driver makes."""
    top = Path(home).joinpath(*AIS_UNDER_HOME)
    directory = Path(directory)
    return directory.name == "memory" and directory.parent.parent == top and bool(
        _NAME.fullmatch(directory.parent.name))


def refusal(directory, home):
    """Why `directory` cannot be an AI's memory with HOME `home`, or None: never the root, the home directory or above
    it, ~/.ssh, or any of ~/.nexus but nexus's own place for an AI's memory (the logins' directory among it)."""
    directory, home = Path(directory), Path(home)
    if directory == Path("/") or _under(home, directory):
        return f"{directory} is {'the home directory' if directory == home else 'the root or above the home directory'}"
    if _under(directory, home / ".ssh"):
        return f"{directory} is in ~/.ssh"
    if _under(directory, home / ".nexus") and not is_default(directory, home):
        return (f"{directory} is in ~/.nexus, where only nexus's own place for an AI's memory "
                f"(~/{'/'.join(AIS_UNDER_HOME)}/<AI>/memory) may be")
    return None


ROOT_FIX = ('put the directory itself at that name, or name the real directory as its "memory" in ais.json '
            '(docs/accounts.md), and start it again')


def open_memory_dir(directory, home=None, *, make=True, keep_out=(), uid=None):
    """The AI's memory directory, by the real path its check found (wall_dirs.grant_root): made (owner only, empty)
    first when it is nexus's own place and missing (`make`; a check makes nothing and gives it as named), else
    MemoryRefused. One ais.json names must already be
    there: a mistyped name is refused, never made empty in its place. Never in or holding a keep-out.

    The wall grants it to write by name at every start (the driver opens it only for an AI inside the wall), so it is
    the directory itself (wall_dirs.root_refusal): a link at its name or in its path, something that is no directory,
    or another user's directory is refused, and never resolved and granted as what it names, nor made through."""
    home = str(Path.home() if home is None else home)
    if not directory or not os.path.isabs(directory) or not os.path.isabs(home):
        raise MemoryRefused(f"the AI's memory directory {directory} is not an absolute path, or HOME is not set")
    path = Path(os.path.normpath(directory))
    if os.path.lexists(path):
        why = wall_dirs.root_refusal(str(path), uid)
        if why:
            raise MemoryRefused(f"the AI's memory directory {path} {why}: {wall_dirs.ROOT_RULE}", ROOT_FIX)
    try:
        real_home = Path(home).resolve(strict=True)
    except OSError:
        real_home = Path(home)
    if not path.exists():
        if not is_default(path, home):
            raise MemoryRefused(f"the AI's memory directory {path} does not exist", f"make it, or {FIX}")
        if not make:
            return path
        try:
            for part in [*reversed(path.parents), path]:
                if not part.exists():
                    part.mkdir(mode=0o700)
        except OSError as e:
            raise MemoryRefused(f"cannot make the AI's memory directory {path} ({e.strerror or 'error'})",
                                f"make it with `mkdir -p -m 700 {path}`") from None
    if not path.is_dir():
        raise MemoryRefused(f"the AI's memory directory {path} is not a directory")
    # As it stands now, made or found: resolved this once, and that checked path is the one given (and granted),
    # never the name resolved again, which could find another directory there by then.
    real, why = wall_dirs.grant_root(str(path), uid)
    if why:
        raise MemoryRefused(f"the AI's memory directory {path} {why}: {wall_dirs.ROOT_RULE}", ROOT_FIX)
    real = Path(real)
    why = refusal(path, Path(home)) or refusal(real, real_home)
    if why:
        raise MemoryRefused(f"the AI's memory directory cannot be used: {why}")
    for out in keep_out:
        kept = Path(out).resolve()
        if _under(real, kept) or _under(kept, real):
            raise MemoryRefused(f"the AI's memory directory {real} is, holds or is inside the kept-out {kept}")
    if real.stat().st_uid != os.getuid():
        raise MemoryRefused(f"the AI's memory directory {real} belongs to another user")
    return real
