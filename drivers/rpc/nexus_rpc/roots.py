"""The root rule (docs/policy.md, "No command acts on a root"), for the commands nexus runs for an AI itself.

No command acts on the root directory, the home directory, /Users, /Volumes, /Library, /System or a directory above
the AI's own; mdfind is refused anywhere. The owner, 2026-11-30, after an AI's `find / -name tla2tools.jar` walked the
disk and put up macOS's "access your Apple Music" prompt: "find / is explicitly forbidden" and "also anything that acts
on the root dir is forbidden". The allow-list wall is what keeps such a command from reaching a private folder; this
refuses it before it runs, with the reason.

The same rule as drivers/claude/src/roots.ts and tools/nova/roots.go; tests/wall/root-commands.txt is the corpus all
three answer (test_roots.py).
"""
import os
import posixpath
import re

FORBIDDEN_ROOTS = ("/", "/Users", "/Volumes", "/Library", "/System", "/home", "/private", "/private/var")
FIRMLINK = "/System/Volumes/Data"
SEARCH_TOOLS = {"grep", "egrep", "fgrep", "rg", "ag"}
SHELLS = {"sh", "bash", "zsh", "dash"}
CMD_WRAPPERS = {"env", "command", "exec", "nohup", "nice", "time", "builtin"}
RULE = ("nexus forbids any command that acts on the root directory, the home directory, /Users, /Volumes, /Library, "
        "/System or a directory above your own (find, ls, du, stat, cd, globs such as /*, and mdfind anywhere): such a "
        "walk reaches private folders and puts up macOS privacy prompts. Locate a program with `command -v <name>` or a "
        "known path, and search only inside your own directory or /tmp.")
_PATHLIKE = re.compile(r"^(/|~|\.|\$HOME|\$\{HOME)")
_ENV_ASSIGN = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*=")
_HEREDOC = re.compile(r"<<-?\s*['\"]?([A-Za-z_][A-Za-z0-9_]*)['\"]?")


def simple_commands(line):
    """The words of each simple command in a shell line: quotes kept together, a here-document's body dropped."""
    out, words, word, in_word, heredoc = [], [], "", False, None
    i = 0

    def flush():
        nonlocal word, in_word
        if in_word:
            words.append(word)
        word, in_word = "", False

    def end():
        nonlocal words
        flush()
        if words:
            out.append(words)
        words = []

    while i < len(line):
        c = line[i]
        if c == "\n" and heredoc is not None:
            end()
            m = re.compile(r"\n[\t ]*" + re.escape(heredoc) + r"[\t ]*(\n|$)").search(line, i)
            i = len(line) if m is None else m.end() - (1 if m.group(1) else 0)
            heredoc = None
            continue
        if c == "#" and not in_word:
            nl = line.find("\n", i)
            i = len(line) if nl < 0 else nl - 1
        elif c == "\\" and i + 1 < len(line):
            i += 1
            word += line[i]
            in_word = True
        elif c == "'":
            close = line.find("'", i + 1)
            stop = len(line) if close < 0 else close
            word += line[i + 1:stop]
            in_word = True
            i = stop
        elif c == '"':
            in_word = True
            j = i + 1
            while j < len(line):
                if line[j] == "\\" and j + 1 < len(line) and line[j + 1] in '"\\$`':
                    word += line[j + 1]
                    j += 2
                    continue
                if line[j] == '"':
                    break
                word += line[j]
                j += 1
            i = j
        elif c == "<" and line[i + 1:i + 2] == "<" and line[i + 2:i + 3] != "<":
            flush()
            m = _HEREDOC.match(line, i)
            if m:
                heredoc = m.group(1)
                i = m.end() - 1
            else:
                i += 1
        elif c in ";&|()`\n":
            end()
        elif c in " \t":
            flush()
        else:
            word += c
            in_word = True
        i += 1
    end()
    return out


def _real(path):
    try:
        return os.path.realpath(path, strict=True)
    except OSError:
        return None


def landing(raw, cwd, home, realpath=_real):
    """Where a path spelling lands from cwd: ~ and $HOME expanded, .. taken, the firmlink folded, a link resolved."""
    p = raw
    if p.startswith("${HOME") and len(p) > len("${HOME"):
        if p == "${HOME}" or p.startswith("${HOME}/"):
            p = home + p[len("${HOME}"):]
        elif not (p[len("${HOME")].isalnum() or p[len("${HOME")] == "_"):
            p = home
    else:
        for h in ("$HOME", "~"):
            if p == h or p.startswith(h + "/"):
                p = home + p[len(h):]
                break
        if p.startswith("~") and p != "~" and not p.startswith("~/"):
            p = home
    at = posixpath.normpath(posixpath.join(cwd, p))
    if at.startswith("//"):
        at = "/" + at.lstrip("/")
    at = realpath(at) or at
    if at == FIRMLINK:
        return "/"
    if at.startswith(FIRMLINK + "/"):
        at = at[len(FIRMLINK):]
    return at


def _path_of(word):
    w = word
    eq = w.find("=")
    if w.startswith("-") and eq > 0:
        w = w[eq + 1:]
    if not _PATHLIKE.match(w):
        return None
    glob = next((idx for idx, ch in enumerate(w) if ch in "*?[" or (ch == "{" and (idx == 0 or w[idx - 1] != "$"))), -1)
    if glob >= 0:
        fixed = w[:glob]
        w = ("/" if fixed == "/" else fixed[:-1]) if fixed.endswith("/") else posixpath.dirname(fixed or ".")
    return w


def _unwrap_command(words):
    i = 0
    while i < len(words):
        if _ENV_ASSIGN.match(words[i]):
            i += 1
            continue
        base = posixpath.basename(words[i])
        if base not in CMD_WRAPPERS:
            break
        i += 1
        while i < len(words):
            w = words[i]
            if w == "--":
                i += 1
                break
            if base == "env" and _ENV_ASSIGN.match(w):
                i += 1
                continue
            if w.startswith("-"):
                i += 1
                if w in ("-u", "-C", "-S", "-n") and i < len(words):
                    i += 1
                continue
            break
    return words[i:]


def _has_explicit_search_pattern_flag(args):
    for w in args:
        if w == "--":
            break
        if (w.startswith("-e") or w.startswith("-f") or
                w == "--regexp" or w.startswith("--regexp=") or
                w == "--file" or w.startswith("--file=")):
            return True
    return False


def refusal(line, cwd, ai_dir, home, realpath=_real, _depth=0):
    """Why the rule refuses a shell line run in cwd by the AI whose directory is ai_dir, or None."""
    def refuse(what):
        return f"{RULE} (refused: {what})"

    if "\x00" in line or "\x00" in cwd or "\x00" in ai_dir or "\x00" in home:
        return refuse("command or path contains embedded NUL byte")

    own = realpath(ai_dir) or ai_dir
    real_home = realpath(home) or home

    def forbidden(at):
        if at in FORBIDDEN_ROOTS or at in (home, real_home):
            return True
        return at != own and (at == "/" or own.startswith(at + "/"))

    here = landing(cwd, "/", home, realpath)
    if forbidden(here):
        return refuse(f"the command would run in {here}")
    for raw_words in simple_commands(line):
        words = _unwrap_command(raw_words)
        if not words:
            continue
        name = posixpath.basename(words[0])
        if name == "mdfind":
            return refuse("mdfind searches the whole machine")
        if name in SHELLS and _depth < 8:
            for k in range(1, len(words) - 1):
                fl = words[k]
                if fl == "--":
                    break
                if fl.startswith("-") and not fl.startswith("--") and "c" in fl:
                    why = refusal(words[k + 1], here, ai_dir, home, realpath, _depth + 1)
                    if why is not None:
                        return why
                    break
        if name in ("cd", "pushd"):
            target = next((w for w in words[1:] if not w.startswith("-")), "~")
            at = landing(target, here, home, realpath)
            if forbidden(at):
                return refuse(f"{' '.join(words)} goes to {at}")
            here = at
            continue
        args = words[1:]
        if name in SEARCH_TOOLS and not _has_explicit_search_pattern_flag(args):
            first = next((k for k, w in enumerate(args) if not w.startswith("-")), None)
            if first is not None:
                del args[first]
        for w in args:
            p = _path_of(w)
            if p is None:
                if w.startswith("-") or "=" in w or realpath(posixpath.join(here, w)) is None:
                    continue
                p = w
            at = landing(p, here, home, realpath)
            if forbidden(at):
                return refuse(f"{w} is {at}")
    return None
