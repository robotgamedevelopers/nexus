"""Keep the full Mac split unless the diff contains only prose and TLA+ files."""
import os
import subprocess
import sys


def narrow_path(path):
    # Shared sources can call Apple APIs without a platform guard.
    return ((path.startswith("docs/") and not path.startswith("docs/icon/") and path.endswith(".md"))
            or (path.startswith("models/") and path.endswith((".tla", ".cfg"))))


def full(base, head):
    # Count both paths of a move. Only a complete, nonempty diff can narrow.
    try:
        diff = subprocess.check_output(["git", "diff", "--no-renames", "--name-only", "-z", base, head, "--"])
    except (OSError, subprocess.CalledProcessError):
        return True
    if not diff.endswith(b"\0"):
        return True
    return not all(narrow_path(os.fsdecode(name)) for name in diff[:-1].split(b"\0"))


def self_test():
    from unittest.mock import patch

    with patch("subprocess.check_output") as changes:
        changes.return_value = b"docs/setup.md\0models/Example.tla\0models/witnesses/WExample.cfg\0"
        if full("old", "new"):
            raise SystemExit("prose and model changes should keep the narrow selection")
        for path in ("src/window.mm", "macos/Info.plist", "src/store/posix_fs.cpp",
                     "tests/policy/wall.cpp", "tools/sandbox/wall_darwin.go",
                     "policy/native/src/lib.rs", "tests/server/CMakeLists.txt", ".github/workflows/ci.yml",
                     "src/server/bus_attachment.cpp", "src/tab_order.cpp", "src/setup.cpp",
                     "src/new.cpp", "docs/icon/apple/Contents.json", "docs/icon/apple/README.md",
                     "models/helper.py", "unknown/path"):
            changes.return_value = os.fsencode(path) + b"\0docs/setup.md\0"
            if not full("old", "new"):
                raise SystemExit(f"missing full Mac selection for {path}")
        for output in (b"", b"docs/setup.md"):
            changes.return_value = output
            if not full("old", "new"):
                raise SystemExit("empty or truncated diff must keep the full Mac split")
        changes.side_effect = subprocess.CalledProcessError(1, "git")
        if not full("old", "new"):
            raise SystemExit("failed diff must keep the full Mac split")


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test()
    else:
        print("true" if full(*sys.argv[1:]) else "false")
