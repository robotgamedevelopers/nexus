"""How every nexus_* tool's answer is given, for the RPC drivers (drivers/claude/src/result-cap.ts is its twin for
Claude; both hold the same limits and the same words, and each driver's unit tests pin them; docs/policy.md, "A tool
answer too large for one turn").

An answer up to the answer limit is given whole. A larger one is given as its head, then one note: the full size, the
path of a file in the AI's own work dir holding the whole of it, how to read it, and how to ask the tool for less. The
file is in the work dir because every harness's wall reads it (the AI's TMPDIR is not inside Codex's wall); the wall
is never widened for it. The folder (SPILL_PREFIX) holds a .gitignore of "*", so git never shows it; a driver keeps
its newest `keep` files, and the server's housekeeping removes a quiet folder (docs/housekeeping.md). A file that
cannot be written is said in the note, and the answer is then cut at the answer limit as before: never silently.

Why 64 KiB: a harness writes an MCP result larger than its limit (Claude Code's MAX_MCP_OUTPUT_TOKENS, 25,000 tokens
by default) to a file of its own, outside the AI's wall, and gives the AI only the file's name. 64 KiB of the text
these tools return (English, JSON, tables; about 3 to 4 bytes a token) is about 16,000 to 22,000 tokens: under that
limit with room for the note. The limits are the server policy's (server_limits tool_*), given to the driver as
NEXUS_TOOL_ANSWER."""

import os
import re
import secrets
import sys
import threading
from pathlib import Path

# The largest answer given whole, in UTF-8 bytes of text (server_limits tool_answer_bytes's default).
CAP = 64 * 1024
# The defaults of every limit: the server's (src/policy/limits.h ServerLimits), used when NEXUS_TOOL_ANSWER is absent.
DEFAULT_LIMITS = {"answer": CAP, "head": 8 * 1024, "file": 64 * 1024 * 1024, "keep": 32}
ENV = "NEXUS_TOOL_ANSWER"
# The folder in the work dir that holds a driver's spilled answers (housekeeping.h kSpillPrefix).
SPILL_PREFIX = ".nexus-spill-"

# How to get less from a tool whose help shows narrowing arguments, by tool; others get GENERAL_HINT.
NARROWING_HINTS = {
    "nexus_sprint": "Name one record: action show with args [<name>]; for the queue, action queue with args [\"--state\", "
                    "<state>] or [\"--json\"] (nova-sprint help show, help queue).",
    "nexus_registry": "Read one record: args [<kind>, \"show\", <name>]; history takes --max <n> (nova-config help).",
    "nexus_config": "Read one record: action \"<kind> show\" with name; history takes limit and since.",
}
GENERAL_HINT = "Ask for less: name one record, or use the verb's own filter or paging arguments (its help lists them)."


def limits_from(value, say=None):
    """The limits in `value` ("answer=<bytes>,head=<bytes>,file=<bytes>,keep=<count>", as the server writes it), or the
    defaults when it is absent. A value this cannot read is said (to `say`, else standard error) and the defaults used."""
    if not value:
        return dict(DEFAULT_LIMITS)
    out = dict(DEFAULT_LIMITS)
    try:
        for item in value.split(","):
            key, number = item.split("=", 1)
            if key not in out or not number.isdigit() or int(number) < 1:
                raise ValueError(item)
            out[key] = int(number)
        if out["head"] > out["answer"]:
            raise ValueError("head is more than answer")
    except ValueError as error:
        line = f"nexus_rpc: {ENV}={value!r} cannot be read ({error}); the default tool answer limits are used"
        (say or (lambda text: print(text, file=sys.stderr, flush=True)))(line)
        return dict(DEFAULT_LIMITS)
    return out


def hint(tool):
    return NARROWING_HINTS.get(tool, GENERAL_HINT)


def spilled_notice(tool, full_bytes, shown_bytes, path, file_bytes):
    """The note that ends the head of an answer whose whole is in the file at `path` (its first `file_bytes`)."""
    cut = f" (its first {file_bytes} bytes: the file holds no more)" if full_bytes > file_bytes else ""
    return (f"\n\n[Output too large for one answer: {full_bytes} bytes, of which the first {shown_bytes} are above. "
            f"The whole output is in {path}{cut}. Read it with your file-reading tool, or in your shell with "
            f"sed -n '1,200p' '{path}' or grep. {hint(tool)}]")


def notice(tool, full_bytes, why, answer=CAP):
    """The note that ends an answer cut at `answer` bytes because its whole could not be kept in a file: `why`."""
    return (f"\n\n[Output too large for one answer: {full_bytes} bytes; only its start is shown, {answer} bytes with "
            f"this note. The whole output could not be kept in a file for you: {why}. {hint(tool)}]")


def utf8_prefix(text, size):
    """The longest prefix of `text` that is at most `size` UTF-8 bytes, cut between characters, never inside one."""
    data = text.encode("utf-8", errors="surrogatepass")
    if len(data) <= size:
        return text
    cut = max(0, size)
    while cut > 0 and data[cut] & 0xC0 == 0x80:  # data[cut] is a continuation byte: back to its character's lead byte
        cut -= 1
    return data[:cut].decode("utf-8", errors="surrogatepass")


def _size(text):
    return len(text.encode("utf-8", errors="surrogatepass"))


class Spill:
    """A driver's folder of whole answers, made in `work_dir` at the first one. `suffix` names the folder (random)."""

    def __init__(self, work_dir, limits=None, suffix=None, say=None):
        self.work_dir = str(work_dir) if work_dir else ""
        self.limits = dict(limits or DEFAULT_LIMITS)
        self._suffix = suffix or (lambda: secrets.token_hex(6))
        self._say = say or (lambda text: print(text, file=sys.stderr, flush=True))
        self.folder = None
        self.count = 0
        self.files = []
        self._lock = threading.Lock()  # cap runs off the loop (asyncio.to_thread): one write at a time

    def _make(self):
        folder = Path(self.work_dir) / (SPILL_PREFIX + self._suffix())
        folder.mkdir(mode=0o700)
        (folder / ".gitignore").write_text("*\n")  # git never shows the folder, the .gitignore included
        self.folder = folder

    def write(self, tool, text):
        """The path of a new file holding `text` (its first `file` bytes), or raises OSError or ValueError with why."""
        with self._lock:
            return self._write(tool, text)

    def _write(self, tool, text):
        if not self.work_dir or not os.path.isabs(self.work_dir):
            raise ValueError("this driver has no work dir to keep it in")
        data = utf8_prefix(text, self.limits["file"]).encode("utf-8", errors="surrogatepass")
        self.count += 1
        name = f"{self.count}-{re.sub(r'[^A-Za-z0-9_.-]', '_', tool)[:64]}.txt"
        for attempt in (0, 1):
            if self.folder is None:
                self._make()
            path = self.folder / name
            try:
                fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            except FileNotFoundError:
                if attempt:
                    raise
                self.folder, self.files = None, []  # housekeeping took a quiet folder: a new one
                continue
            with os.fdopen(fd, "wb") as out:
                out.write(data)
            break
        self.files.append(path)
        while len(self.files) > self.limits["keep"]:
            old = self.files.pop(0)
            try:
                old.unlink()
            except FileNotFoundError:
                pass
            except OSError as error:
                self._say(f"nexus_rpc: an old spilled tool answer {old} could not be removed: {error}; housekeeping "
                          f"removes its folder once it is quiet")
        return str(path)


def cap(tool, result, spill=None):
    """`result` as the AI is given it: the same object when its text fits the answer limit; otherwise its head and the
    note that names the file holding the whole (spill), or, when that cannot be written, the text cut at the answer
    limit and a note that says why. Other parts are kept."""
    if not isinstance(result, dict) or not isinstance(result.get("content"), list):
        return result
    limits = spill.limits if spill is not None else DEFAULT_LIMITS
    parts = result["content"]
    is_text = [isinstance(p, dict) and p.get("type") == "text" and isinstance(p.get("text"), str) for p in parts]
    full = sum(_size(p["text"]) for p, t in zip(parts, is_text) if t)
    if full <= limits["answer"]:
        return result
    try:
        if spill is None:
            raise ValueError("this driver has no work dir to keep it in")
        path = spill.write(tool, "\n".join(p["text"] for p, t in zip(parts, is_text) if t))
    except (OSError, ValueError) as error:
        why = str(error) if isinstance(error, ValueError) else f"{type(error).__name__}: {error}"
        end = notice(tool, full, why, limits["answer"])
        room = limits["answer"] - _size(end)
    else:
        room = max(0, min(limits["head"], limits["answer"] - _size(spilled_notice(tool, full, 0, path, limits["file"]))
                          - 16))
        end = spilled_notice(tool, full, _shown(parts, is_text, room), path, limits["file"])
    content, noticed = [], False
    for part, text in zip(parts, is_text):
        if not text:
            content.append(part)
        elif noticed:
            continue
        elif _size(part["text"]) <= room:
            content.append(part)
            room -= _size(part["text"])
        else:
            content.append({**part, "text": utf8_prefix(part["text"], room) + end})
            noticed = True
    return {**result, "content": content}


def _shown(parts, is_text, room):
    """How many bytes of text the head holds when cut at `room` (cap's walk, counted)."""
    shown = 0
    for part, text in zip(parts, is_text):
        if not text:
            continue
        size = _size(part["text"])
        if size <= room:
            shown, room = shown + size, room - size
        else:
            return shown + _size(utf8_prefix(part["text"], room))
    return shown


def spill_for(work_dir, environ=os.environ):
    """The Spill of a driver working in `work_dir`, with the limits the server gave it."""
    return Spill(work_dir, limits_from(environ.get(ENV)))
