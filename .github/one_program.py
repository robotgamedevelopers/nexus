"""Check the programs outside CMake's EXECUTABLE targets (docs/builds.md, One program)."""
import argparse
import re
import subprocess
import sys
from pathlib import Path


def git(*args):
    return subprocess.check_output(["git", *args], text=True)


def exceptions(check, setup):
    # Use the actual lists rather than maintaining copies here. Refuse unfamiliar
    # syntax so a change to either format cannot silently drop the check.
    targets = re.search(r"set\(allowed\s+([^)]*)\)", re.sub(r"#[^\n]*", "", check))
    helpers = re.search(r"\bkHelpers\s*=\s*\{(.*?)\}\s*;", setup, re.S)
    if not targets or not helpers:
        raise ValueError("cannot read one_program_check.cmake allowed or setup.cpp kHelpers")
    entry = r'\{\s*"([^"]+)"\s*,\s*"[^"]*"\s*\}'
    if re.sub(entry, "", helpers[1]).strip(" ,\n\t\r"):
        raise ValueError("unrecognized setup helper entry")
    return ({"target " + name for name in targets[1].split()} |
            {"bin/" + name for name in re.findall(entry, helpers[1])})


def inventory(rev):
    programs = exceptions(git("show", rev + ":tests/build/one_program_check.cmake"),
                          git("show", rev + ":src/server/setup.cpp"))
    # A link to the one program or to a stand-in is another name, not a new program.
    for record in git("ls-tree", "-rz", rev, "--", "drivers", "src").split("\0"):
        if not record.startswith("100755 "):
            continue
        path = record.split("\t", 1)[1]
        if "tests" not in Path(path).parts:
            programs.add(path)
    # Go helpers are custom commands, not executable targets. Count each
    # package once even if main moves to another source or splits by platform.
    result = subprocess.run(["git", "grep", "-lzE", r"^func[[:space:]]+main[[:space:]]*\(",
                             rev, "--", "*.go"], capture_output=True, text=True)
    if result.returncode not in (0, 1):  # grep returns 1 for no matches
        result.check_returncode()
    for match in result.stdout.split("\0"):
        if not match:
            continue
        source = Path(match.split(":", 1)[1])
        if not source.name.endswith("_test.go") and not {"tests", "testdata", "vendor"}.intersection(source.parts):
            programs.add("Go " + str(source.parent))
    return programs


def app_extras(app):
    # The loadable client module is a library. Only the module named by this
    # build's marker gets the exception, not every file in PlugIns.
    main = app / "Contents/MacOS/Nexus"
    if not main.is_file() or main.is_symlink() or not main.stat().st_mode & 0o111:
        raise ValueError(f"missing executable {main}")
    allowed = {main}
    marker = app / "Contents/Resources/client-module.txt"
    if marker.exists():
        _, revision = marker.read_text().splitlines()
        if not re.fullmatch("[0-9a-f]{64}", revision):
            raise ValueError(f"bad module revision in {marker}")
        allowed.add(app / f"Contents/PlugIns/nexus-client-{revision}.bundle")
    return {str(path.relative_to(app)) for path in app.rglob("*")
            if path not in allowed and not path.is_symlink() and path.is_file() and path.stat().st_mode & 0o111}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path)
    mode.add_argument("--base")
    args = parser.parse_args()
    extra = app_extras(args.app) if args.app else inventory("HEAD") - inventory(args.base)
    if extra:
        for name in sorted(extra):
            print(f"one_program:FAIL {name}: make it a nexus verb or MCP tool", file=sys.stderr)
        return 1
    print("one program: no additional executable")
    return 0


if __name__ == "__main__":
    sys.exit(main())
