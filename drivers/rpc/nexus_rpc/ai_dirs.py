"""What the Codex, Grok, Antigravity and Muse drivers tell an AI, once per conversation, of its memory and of where it
works.

The memory is one directory that belongs to the AI, the same on every account it runs on and in every conversation
(docs/accounts.md, "Where an AI's memory lives"). The server names it with --memory-dir and the driver checks and makes
it (memory.open_memory_dir); the AI's own sandbox (Codex's permission profile, the project shell's wall) writes that
one directory. None of these harnesses has a memory setting the AI's own directory can be given to (docs/accounts.md,
"Memory on Codex, Grok, Antigravity and Muse"), so the driver gives the AI its memory index, MEMORY.md, in the startup
text it sends once per conversation.
"""

import os
import stat
from pathlib import Path

# The memory's index, as Claude names its own (Claude's auto-memory MEMORY.md).
INDEX = "MEMORY.md"
# The most of the index the startup text carries: about the size of Claude's own MEMORY.md budget, small beside the
# 256 KiB the startup text may be, and enough for an index of a few hundred one-line entries.
INDEX_CAP = 16 * 1024


class Refused(ValueError):
    """Why a start is refused over the AI's memory, and the one action that fixes it."""

    def __init__(self, cause, fix, path=""):
        super().__init__(cause)
        self.fix = fix
        self.path = path


def _index(directory, cap):
    """The index's text, at most `cap` bytes cut at a line's end, and its whole size; (None, 0) when there is none.
    Opened once, never through a link: a link in the AI's directory must not hand the driver, which runs outside the
    AI's sandbox, a file the AI could not read itself."""
    try:
        dir_fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    except OSError:
        return None, 0
    try:
        fd = os.open(INDEX, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=dir_fd)
    except OSError:
        return None, 0
    finally:
        os.close(dir_fd)
    with os.fdopen(fd, "rb") as f:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode):
            return None, 0
        data = f.read(cap + 1)
    if b"\0" in data:
        return None, info.st_size
    if len(data) > cap:
        data = data[:cap]
        data = data[:data.rfind(b"\n") + 1] if b"\n" in data else b""
    return data.decode("utf-8", errors="replace"), max(info.st_size, len(data))


def memory_text(directory, reachable, cap=INDEX_CAP):
    """What the startup text says of the AI's memory `directory`: where it is, how the AI reaches it (`reachable`:
    whether a tool of the AI's writes it this conversation), and its index, MEMORY.md, at most `cap` bytes."""
    lines = [f"\n\nYour memory is the directory {directory}. It is yours: the same on every account you run on and in "
             "every conversation, and nexus keeps no other copy."]
    if reachable:
        lines.append(" Read and write it by its full path with your shell and file tools; keep its index in "
                     f"{INDEX} there, one line per note, and it is given to you here at the start of every "
                     "conversation.")
    else:
        lines.append(" No tool of yours reaches it in this conversation, so its index below is all of it you have.")
    text, size = _index(directory, cap)
    if text is None and size:
        lines.append(f" Its {INDEX} is not text, so it is not shown.")
    elif text is None:
        lines.append(f" It has no {INDEX} yet.")
    else:
        lines.append(f" Its {INDEX}, as it stood when this conversation began:\n\n{text.rstrip()}")
        if size > len(text.encode()):
            lines.append(f"\n\n[{INDEX} was cut here at {len(text.encode())} of its {size} bytes; "
                         f"read the rest in {directory}/{INDEX}.]")
    return "".join(lines)


def place_text(work_dir, start_dir):
    """What the startup text says of where the AI works (docs/accounts.md, "Where a sub-agent starts"): its work
    directory `work_dir`, resolved, is its one place; the folder its harness starts in, `start_dir`, when another, is
    only the harness's private chat folder."""
    work = Path(work_dir).resolve()
    text = (f"\n{work} is your one working place, on every account and in every conversation: your project shell "
            "starts there, and so does every sub-agent's, so give a sub-agent the full paths it needs there.")
    if start_dir and Path(start_dir).resolve() != work:
        text += (f" The folder your harness itself starts in, {start_dir}, is only its private chat folder for this "
                 "conversation (a room nexus keeps in the account's harness home): keep nothing there, and never "
                 "give it to a sub-agent as a place to work.")
    return text
