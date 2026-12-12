"""Check the program inventory and the products staged outside CMake executable targets."""
import argparse
import json
import posixpath
import re
import subprocess
import sys
from pathlib import Path

MANIFEST = "tests/build/one_program_allowed.txt"
CHECK = "tests/build/one_program_check.cmake"


def git(*args):
    return subprocess.check_output(["git", *args], text=True)


def exceptions(check, setup):
    # Only one literal set and the IN_LIST read. An append, another set, or
    # variable expansion would make this inventory differ from CMake's.
    check = re.sub(r"#[^\n]*", "", check)
    targets = re.search(r"set\(allowed\s+([\w.\s+-]+)\)", check)
    helpers = re.search(r"\bkHelpers\s*=\s*\{(.*?)\}\s*;", setup, re.S)
    if not targets or not helpers:
        raise ValueError("cannot read literal CMake allowed or setup.cpp kHelpers")
    rest = check.replace(targets[0], "", 1).replace("target IN_LIST allowed", "", 1)
    if re.search(r"\ballowed\b", rest):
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


def entry_points(name, mode, data):
    path = Path(name)
    if mode == "100755" or data.startswith(b"#!"):
        yield name
    if b"\0" in data:
        return
    text = data.decode("utf-8", "replace")
    if path.suffix == ".py" and (path.name == "__main__.py" or re.search(
            r"""(?m)^\s*if\s*\(?\s*(?:__name__\s*==\s*['"]__main__['"]|['"]__main__['"]\s*==\s*__name__)""", text)):
        yield "Python " + name
    if path.suffix == ".go" and re.search(r"(?m)^\s*func\s+main\s*\(", text):
        yield "Go " + str(path.parent)
    if path.name == "Cargo.toml":
        for block in re.findall(r"(?ms)^\s*\[\[\s*bin\s*\]\](.*?)(?=^\s*\[|\Z)", text):
            fields = dict(re.findall(r"""(?m)^\s*(name|path)\s*=\s*['"]([^'"]+)['"]""", block))
            if not fields:
                raise ValueError(f"unreadable [[bin]] in {name}")
            yield f"Cargo {name} {fields.get('name', '-')} {fields.get('path', '-')}"
    if re.search(r"(?:^|/)src/(main\.rs|bin/[^/]+\.rs|bin/[^/]+/main\.rs)$", name):
        yield "Rust " + name
    if path.name == "package.json":
        package = json.loads(text)
        bins = package.get("bin", {})
        if isinstance(bins, str):
            bins = {package["name"]: bins}
        for command, target in bins.items():
            yield f"npm {name} {command} {target}"
    if name == "cmake/sandbox.cmake":
        for output in re.findall(r"BUILD_BYPRODUCTS\s+\$\{nexus_sandbox_dir\}/(\S+)", text):
            yield "bin/sandbox/" + output
    if path.suffix in (".md", ".sexp", ".txt"):
        return
    for match in LAUNCH.finditer(text):
        command = re.sub(r"""["', \t]+""", " ", match[2])
        yield f"launch {name} {match[1]} {command}"


def inventory(rev):
    files = tree(rev)
    programs = exceptions(files[CHECK][1].decode(), files["src/server/setup.cpp"][1].decode())
    for name in files:
        if not name.startswith((".github/", "tests/")):
            programs.update(entry_points(name, *resolve(files, name)))
    return programs


def allowed(text):
    return {line.strip() for line in text.splitlines() if line.strip() and not line.startswith("#")}


def check_inventory(base):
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
