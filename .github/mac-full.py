"""Keep both Mac tier_pr jobs when the PR touches Apple code or its build."""
import os
import subprocess
import sys


def mac_path(path):
    path = path.lower()
    return (path.startswith((".github/", "macos/", "cmake/", "policy/", "src/policy/",
                             "tests/policy/", "tests/build/", "tools/sandbox/", "docs/icon/apple/"))
            or path.endswith((".m", ".mm", ".swift", ".plist", ".entitlements", ".cmake",
                              "cmakelists.txt", "posix_fs.cpp"))
            or path == "tests/tiers.txt"
            or any(part in path for part in ("darwin", "macos", "_mac.", "_apple.")))


def full(base, head):
    diff = subprocess.check_output(["git", "diff", "--no-renames", "--name-only", "-z", base, head, "--"])
    paths = [os.fsdecode(name) for name in diff.split(b"\0") if name]
    if any(map(mac_path, paths)):
        return True
    # An edit inside an existing Apple branch need not touch its guard. Read both
    # trees so deleting or moving the last such branch still selects the Mac.
    if paths:
        result = subprocess.run(["git", "--literal-pathspecs", "grep", "-IqE",
                                 "__APPLE__|__MACH__|target_os.*macos|sys.platform.*darwin",
                                 base, head, "--", *paths])
        return result.returncode != 1  # Only a clean no-match allows narrowing.
    return False


def self_test():
    for path in ("src/window.mm", "macos/Info.plist", "src/store/posix_fs.cpp",
                 "tests/policy/wall.cpp", "tools/sandbox/wall_darwin.go",
                 "policy/native/src/lib.rs", "tests/server/CMakeLists.txt", ".github/workflows/ci.yml"):
        if not mac_path(path):
            raise SystemExit(f"missing full Mac selection for {path}")
    if mac_path("docs/setup.md"):
        raise SystemExit("docs alone should keep the narrow selection")
    # Editing a shared file with an Apple guard also needs the full split.
    from unittest.mock import patch
    with patch("subprocess.check_output", return_value=b"src/shared.cpp\0"), patch("subprocess.run") as grep:
        for code, expected in ((0, True), (1, False), (2, True)):
            grep.return_value.returncode = code
            if full("old", "new") != expected or grep.call_args[0][0][-4:] != ["old", "new", "--", "src/shared.cpp"]:
                raise SystemExit("wrong Apple guard selection")


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test()
    else:
        print("true" if full(*sys.argv[1:]) else "false")
