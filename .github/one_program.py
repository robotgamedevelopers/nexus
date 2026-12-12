"""Check the program inventory and the products staged outside CMake executable targets."""
import argparse
import ast
import configparser
import hashlib
import json
import posixpath
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

MANIFEST = "tests/build/one_program_allowed.txt"
CHECK = "tests/build/one_program_check.cmake"


def git(*args):
    return subprocess.check_output(["git", *args], text=True)


def verify_checker(data):
    # A new CMake exemption outside set(allowed ...) would be invisible to
    # the target inventory. Review the entire checker when changing the pin.
    if hashlib.sha256(data).hexdigest() != "66c7f43e0e61673e552fd18215be51a3e068f09b9eff88be2327880cccd30a23":
        raise ValueError("one-program CMake checker differs from its reviewed revision")


def exceptions(check, setup):
    # Only one literal set and the IN_LIST read. An append, another set, or
    # variable expansion would make this inventory differ from CMake's.
    check = re.sub(r"#[^\n]*", "", check)
    targets = re.search(r"set\(allowed\s+([\w.\s+-]+)\)", check)
    helpers = re.search(r"\bkHelpers\s*=\s*\{(.*?)\}\s*;", setup, re.S)
    if not targets or not helpers:
        raise ValueError("cannot read literal CMake allowed or setup.cpp kHelpers")
    rest = check.replace(targets[0], "", 1).replace("target IN_LIST allowed", "", 1)
    rest = rest.replace('file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/one_program_allowed.txt" watch_tests '
                        'REGEX "^watch-test ")', "", 1).replace("IN_LIST watch_tests", "", 1)
    if re.search(r"\b(?:allowed|watch_tests)\b", rest):
        raise ValueError("unexpected mutation or reference to CMake allowed")
    entry = r'\{\s*"([^"]+)"\s*,\s*"[^"]*"\s*\}'
    if re.sub(entry, "", helpers[1]).strip(" ,\n\t\r"):
        raise ValueError("unrecognized setup helper entry")
    return ({"target " + name for name in targets[1].split()} |
            {"bin/" + name for name in re.findall(entry, helpers[1])} |
            {"bin/" + name for name in re.findall(r'writeFile\(bin\s*\+\s*"/([^"]+)"', setup)})


def tree(rev):
    # Read committed modes and blob bytes, including symlinks. Do not inspect
    # the working directory, untracked builds or the runner's link targets.
    records = []
    for line in git("ls-tree", "-rz", rev).split("\0"):
        if not line:
            continue
        meta, path = line.split("\t", 1)
        mode, kind, oid = meta.split()
        if kind == "blob":
            records.append((path, mode, oid))
    blobs = subprocess.check_output(["git", "cat-file", "--batch"],
                                    input="".join(oid + "\n" for _, _, oid in records).encode())
    files = {}
    offset = 0
    for path, mode, oid in records:
        end = blobs.index(b"\n", offset)
        got, kind, size = blobs[offset:end].decode().split()
        if got != oid or kind != "blob":
            raise ValueError(f"cannot read {path}")
        offset = end + 1 + int(size) + 1
        files[path] = mode, blobs[end + 1:offset - 1]
    return files


def resolve(files, path):
    seen = set()
    while True:
        if path not in files and any(name.startswith(path + "/") for name in files):
            raise ValueError(f"unsupported directory symlink to {path}")
        if path in seen or path not in files:
            raise ValueError(f"cyclic or out-of-tree link to {path}")
        seen.add(path)
        mode, data = files[path]
        if mode != "120000":
            return mode, data
        path = posixpath.normpath(posixpath.join(posixpath.dirname(path), data.decode()))


# Literal shell invocations and argv lists such as {"python3", "-I", "-m", "nexus_rpc.driver"}.
LAUNCH = re.compile(
    r"""\b(node|python(?:3(?:\.\d+)?)?|sys\.executable)\b(?:["']?\s*,\s*\[?\s*|[ \t]+)["']?"""
    r"""(?:-+\w+["', \t]+)*?(-m["', \t]+[\w.]+|[\w./@${}-]+\.(?:py|[cm]?js)\b)"""
)


def packaging(path, text):
    if path.name in ("Cargo.toml", "pyproject.toml"):
        # TOML permits inline arrays of tables as well as [[bin]].
        try:
            import tomllib
        except ImportError:  # Apple developer Python 3.9
            from pip._vendor import tomli as tomllib
        config = tomllib.loads(text)
        if path.name == "Cargo.toml":
            for kind in ("bin", "example"):
                for command in config.get(kind, []):
                    yield f"Cargo {kind} {path} {command.get('name', '-')} {command.get('path', '-')}"
        else:
            for group in ("scripts", "gui-scripts"):
                for key, value in config.get("project", {}).get(group, {}).items():
                    yield f"Python {path} {group} {key} {value}"
    if path.name == "setup.cfg":
        config = configparser.ConfigParser(interpolation=None)
        config.read_string(text)
        for group in ("console_scripts", "gui_scripts", "scripts"):
            section = "options" if group == "scripts" else "options.entry_points"
            for value in config.get(section, group, fallback="").splitlines():
                if value.strip():
                    yield f"Python {path} {group} {value.strip()}"
    if path.name == "setup.py":
        # Never import or execute setup.py. Count a computed declaration too.
        for keyword in ast.walk(ast.parse(text)):
            if isinstance(keyword, ast.keyword) and keyword.arg in ("scripts", "entry_points"):
                yield f"Python {path} {keyword.arg} {ast.dump(keyword.value)}"
    if path.suffix == ".swift":
        if re.search(r"@main\b", text) or path.name == "main.swift":
            yield f"Swift {path}"
        for target in re.findall(r'\.executableTarget\s*\(\s*name:\s*"([^"]+)"', text):
            yield f"Swift {path} {target}"


# Shell launches in build recipes and script bodies. Quoted argv arrays
# are separate so e.g. JSON fields named "env" are not shell commands.
SHELL = re.compile(
    r"""(?:^[ \t]*|[;|&]\s*|\bCOMMAND\s+|\bexec\s+|\s-E\s+)["']?(?:/usr)?(?:/bin/)?"""
    r"""(sh|bash|zsh|env)["']?\s+([^\n]+)""", re.M)
ARGV = re.compile(
    r"""["']((?:/usr)?(?:/bin/)?(?:sh|bash|zsh|env))["']\s*,\s*[\[{]?\s*"""
    r"""((?:(?:"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')\s*,?\s*)+)""")
WORD = re.compile(r'''"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|[^\s,"']+''')


def shell_commands(text, script):
    for pattern in ((SHELL, ARGV) if script else (ARGV,)):
        for match in pattern.finditer(text):
            interpreter = posixpath.basename(match[1])
            if pattern == ARGV:
                prefix = text[:match.start()].rstrip()
                if prefix.endswith(":") or (match[1] == "env" and prefix.endswith((",", ": ("))):
                    # A mapping value or a field name in a record, not argv[0].
                    continue
            for arg in WORD.findall(match[2]):
                word = arg[1:-1] if arg.startswith(("'", '"')) else arg
                if word == "=":  # an assignment in an embedded script
                    break
                if not word or word.startswith("-") or re.match(r"^\w+=", word):
                    continue
                if interpreter == "env":
                    if posixpath.basename(word) in ("sh", "bash", "zsh"):
                        interpreter = posixpath.basename(word)
                        continue
                    if word.endswith("_env}"):
                        continue
                yield interpreter + " " + word
                break


# Count inline launch sites by file, interpreter and flag. Adding a second
# -c in a file already using one must fail, but editing its body is allowed.
INLINE = re.compile(
    r"""\b(python(?:3(?:\.\d+)?)?|sys\.executable|node|bash|zsh|sh)\b"""
    r"""(?:["',\s\[{]+-\w+)*?["',\s\[{]+(-[ilx]*c|-e|--eval)["',\s]+(?=\S)""")
SHELL_API = re.compile(r"""\b(system|popen)\s*\(\s*("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')""")
SHELL_TRUE = re.compile(
    r"""\b(?:run|call|check_call|check_output|Popen)\s*\(\s*("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')"""
    r"""[^)]*?\bshell\s*=\s*True\b""")


def inline_commands(text):
    if "-c" in text or "-e" in text or "-lc" in text or "-ic" in text:
        for match in INLINE.finditer(text):
            yield f"{match[1]} {match[2]}"
    if "system" in text or "popen" in text:
        for match in SHELL_API.finditer(text):
            yield match[1]
    if "shell" in text and "True" in text:
        for _ in SHELL_TRUE.finditer(text):
            yield "shell=True"


def entry_points(name, mode, data):
    path = Path(name)
    if mode == "100755" or data.startswith(b"#!"):
        yield name
    if b"\0" in data:
        return
    text = data.decode("utf-8", "replace")
    yield from packaging(path, text)
    if path.suffix == ".py" and (path.name == "__main__.py" or re.search(
            r"""__name__\s*(?:==\s*|\.startswith\(\s*)['"]__main|['"]__main__['"]\s*==\s*__name__""", text)):
        yield "Python " + name
    if path.suffix == ".go":
        uncommented = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)
        if re.search(r"\bfunc\s+main\s*\(", uncommented):
            yield "Go " + str(path.parent)
    if re.search(r"(?:^|/)src/(main\.rs|bin/[^/]+\.rs|bin/[^/]+/main\.rs)$", name):
        yield "Rust " + name
    if path.name == "package.json":
        package = json.loads(text)
        for hook in package.get("scripts", {}):
            if re.fullmatch(r"(?:pre|post)?(?:install|uninstall|prepare|pack|publish|publishOnly|start|stop|restart|version|shrinkwrap)", hook):
                yield f"npm lifecycle {name} {hook}"
        bins = package.get("bin", {})
        if isinstance(bins, str):
            bins = {package["name"]: bins}
        for command, target in bins.items():
            yield f"npm {name} {command} {target}"
    if name == "cmake/sandbox.cmake":
        for output in re.findall(r"BUILD_BYPRODUCTS\s+\$\{nexus_sandbox_dir\}/(\S+)", text):
            yield "bin/sandbox/" + output
    if path.suffix in (".md", ".sexp", ".txt") and path.name != "CMakeLists.txt":
        return
    make = path.name.lower() in ("makefile", "gnumakefile") or path.suffix == ".mk"
    if make:
        text = re.sub(r"(?m)^\t[ @+-]*", "", text).replace("$(SHELL)", "sh")
    for command, count in Counter(inline_commands(text)).items():
        for index in range(1, count + 1):
            yield f"inline {name} {command} {index}"
    script = make or path.name == "CMakeLists.txt" or path.suffix in (".cmake", ".sh", ".bash", ".zsh", "")
    if script or (path.suffix in (".cpp", ".c", ".h", ".mm", ".py") and ("sh" in text or "env" in text)):
        for launch in shell_commands(text, script):
            yield f"launch {name} {launch}"
    if not any(token in text for token in ("node", "python", "sys.executable")):
        return
    for match in LAUNCH.finditer(text):
        command = re.sub(r"""["', \t]+""", " ", match[2])
        yield f"launch {name} {match[1]} {command}"


def inventory(rev):
    files = tree(rev)
    programs = exceptions(files[CHECK][1].decode(), files["src/server/setup.cpp"][1].decode())
    for name in ("watch/CMakeLists.txt", "watch/tests/CMakeLists.txt"):
        if name in files:
            for target, source in re.findall(
                    r"add_executable\((watch_\w+)\s+EXCLUDE_FROM_ALL\s+([\w/]+[.]cpp)\)",
                    files[name][1].decode()):
                programs.add(f"watch-test {target} {Path(name).parent / source}")
    for name in files:
        if not name.startswith((".github/", "tests/")):
            programs.update(entry_points(name, *resolve(files, name)))
    return programs


def allowed(text):
    entries = set()
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        if line.startswith("inline "):
            key, count = line.rsplit(" ", 1)
            # Expand counts so a reduction is a strict subset.
            if not re.fullmatch("[1-9][0-9]{0,3}", count):
                raise ValueError(f"invalid launch count: {line}")
            entries.update(f"{key} {i}" for i in range(1, int(count) + 1))
        else:
            entries.add(line.strip())
    return entries


def check_inventory(base):
    verify_checker(subprocess.check_output(["git", "show", "HEAD:" + CHECK]))
    listed = allowed(git("show", "HEAD:" + MANIFEST))
    previous = allowed(git("show", base + ":" + MANIFEST)) if git("ls-tree", base, MANIFEST) else inventory(base)
    current = inventory("HEAD")
    # Once a program disappears it must leave the list in the same PR.
    return violations(current, listed, previous)


def violations(current, listed, previous):
    return (current - listed) | (listed - previous) | {"stale " + entry for entry in listed - current}


def executable_files(root):
    for path in root.rglob("*"):
        if path.is_symlink():
            path.resolve(strict=True).relative_to(root.resolve())
        if path.is_file() and path.stat().st_mode & 0o111:
            yield str(path.relative_to(root))


def app_extras(app):
    main = "Contents/MacOS/Nexus"
    files = set(executable_files(app))
    if (app / main).is_symlink() or main not in files:
        raise ValueError(f"missing executable {main}")
    permitted = {main}
    marker = app / "Contents/Resources/client-module.txt"
    if marker.exists():
        _, revision = marker.read_text().splitlines()
        if not re.fullmatch("[0-9a-f]{64}", revision):
            raise ValueError(f"bad module revision in {marker}")
        permitted.add(f"Contents/PlugIns/nexus-client-{revision}.bundle")
    return files - permitted


def sandbox_extras(root, names):
    # Setup recursively copies this tree to bin/sandbox on Linux.
    return {"bin/sandbox/" + name for name in executable_files(root)} ^ {
        name for name in names if name.startswith("bin/sandbox/")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path)
    mode.add_argument("--sandbox", type=Path)
    mode.add_argument("--base")
    args = parser.parse_args()
    if args.app:
        extra = app_extras(args.app)
    elif args.sandbox:
        extra = sandbox_extras(args.sandbox, allowed(Path(MANIFEST).read_text()))
    else:
        extra = check_inventory(args.base)
    for name in sorted(extra):
        print(f"one_program:FAIL {name}: make it a nexus verb or MCP tool", file=sys.stderr)
    return int(bool(extra))


if __name__ == "__main__":
    sys.exit(main())
