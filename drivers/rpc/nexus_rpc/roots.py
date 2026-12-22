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
AWK_TOOLS = {"awk", "gawk", "mawk", "nawk"}
SED_TOOLS = {"sed", "gsed"}
RULE = ("nexus forbids any command that acts on the root directory, the home directory, /Users, /Volumes, /Library, "
        "/System or a directory above your own (find, ls, du, stat, cd, globs such as /*, and mdfind anywhere): such a "
        "walk reaches private folders and puts up macOS privacy prompts. Locate a program with `command -v <name>` or a "
        "known path, and search only inside your own directory or /tmp.")
_PATHLIKE = re.compile(r"^(/|~|\.|\$HOME|\$\{HOME\})")
_HEREDOC = re.compile(r"<<-?\s*['\"]?([A-Za-z_][A-Za-z0-9_]*)['\"]?")


SED_LONG = {"--expression": "-e", "--file": "-f"}
AWK_LONG = {"--file": "-f", "--exec": "-f", "--source": "-e", "--field-separator": "-F", "--assign": "-v"}


def without_scripts(name, args):
    """A script tool's words less its program text, which is no path (awk's /[0-9]+/ read as a glob on /,
    re-91323d0f): the first operand unless an option gives the program (-f or -E names a file, -e is the text), each
    -e's value, awk's -F and -v values, and BSD sed's empty -i suffix; the long forms (--expression=, --file=,
    --source= ...) the same as the short. A program file stays a path. Any other command's words as they are. The
    same as roots.ts withoutScripts and roots.go withoutScripts."""
    awk, sed = name in AWK_TOOLS, name in SED_TOOLS
    if not awk and not sed:
        return args
    out, program, options, i = [], True, True, 0
    while i < len(args):
        w = args[i]
        i += 1
        if options and w == "--":
            options = False
            continue
        if options and len(w) > 1 and w.startswith("-"):
            flag, attached = w[:2], len(w) > 2
            if w.startswith("--"):
                long, eq, _ = w.partition("=")
                flag, attached = (SED_LONG if sed else AWK_LONG).get(long, w), bool(eq)
            is_file = flag == "-f" or (awk and flag == "-E")
            is_text = flag == "-e" or (awk and flag in ("-F", "-v"))
            if is_file or flag == "-e":
                program = False
            if is_text:
                if not attached:
                    i += 1
                continue
            out.append(w)
            if is_file and not attached and i < len(args):
                out.append(args[i])
                i += 1
            if sed and w == "-i" and i < len(args) and args[i] == "":
                i += 1
            continue
        if program:
            program = False
            continue
        out.append(w)
    return out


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
        if c == "\\" and i + 1 < len(line):
            i += 1
            word += line[i]
            in_word = True
        elif c in "'\"":
            close = line.find(c, i + 1)
            stop = len(line) if close < 0 else close
            word += line[i + 1:stop]
            in_word = True
            i = stop
        elif c == "<" and line[i + 1:i + 2] == "<" and line[i + 2:i + 3] != "<":
            flush()
            m = _HEREDOC.match(line, i)
            if m:
                heredoc = m.group(1)
                i = m.end() - 1
            else:
                i += 1
        elif c in ";&|()\n":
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
    for h in ("${HOME}", "$HOME", "~"):
        if p == h or p.startswith(h + "/"):
            p = home + p[len(h):]
            break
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
    glob = min((w.find(g) for g in "*?[" if g in w), default=-1)
    if glob >= 0:
        fixed = w[:glob]
        w = ("/" if fixed == "/" else fixed[:-1]) if fixed.endswith("/") else posixpath.dirname(fixed or ".")
    return w


def refusal(line, cwd, ai_dir, home, realpath=_real):
    """Why the rule refuses a shell line run in cwd by the AI whose directory is ai_dir, or None."""
    own = realpath(ai_dir) or ai_dir
    real_home = realpath(home) or home

    def forbidden(at):
        if at in FORBIDDEN_ROOTS or at in (home, real_home):
            return True
        return at != own and (at == "/" or own.startswith(at + "/"))

    def refuse(what):
        return f"{RULE} (refused: {what})"

    here = landing(cwd, "/", home, realpath)
    if forbidden(here):
        return refuse(f"the command would run in {here}")
    for words in simple_commands(line):
        name = posixpath.basename(words[0])
        if name == "mdfind":
            return refuse("mdfind searches the whole machine")
        if name in ("cd", "pushd"):
            target = next((w for w in words[1:] if not w.startswith("-")), "~")
            at = landing(target, here, home, realpath)
            if forbidden(at):
                return refuse(f"{' '.join(words)} goes to {at}")
            here = at
            continue
        args = without_scripts(name, words[1:])
        if name in SEARCH_TOOLS and "-e" not in args:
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
