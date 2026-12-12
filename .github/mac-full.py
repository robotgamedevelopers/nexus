"""Choose Mac coverage from the PR merge tree, even on sparse checkouts."""
import os
from pathlib import PurePosixPath
import subprocess
import sys


def mac_full(paths, scope):
    for raw in paths:
        name = raw.lower()
        path = PurePosixPath(name)
        if (name.startswith((".github/", "cmake/", "macos/", "ios/", "watch/", "policy/",
                             "app/wall/", "app/store/", "app/users/", "app/application/",
                             "app/window/", "app/ui_kit/", "core/platform/", "core/window/",
                             "app/runtime/", "app/cutover/", "app/broker/", "app/tests/",
                             "src/", "tests/window/", "tests/link/"))
                or name in {"tests/tiers.txt", "app/migration/v1_parsers.cpp"}
                or path.name in {"cmakelists.txt", "cargo.toml", "cargo.lock"}
                or path.suffix in {".m", ".mm", ".swift", ".plist", ".entitlements", ".cmake", ".metal"}
                or any(word in name for word in ("macos", "darwin", "apple", "xcode", "seatbelt", "posix"))):
            return True
        if path.suffix in {".md", ".tla", ".cfg"}:
            continue
        # Restore each standalone build when its source or a shared dependency changes.
        # Keep unrelated standalone builds off the Mac for a focused layer edit.
        if name.startswith(("core/", "app/common/", "app/vault/", "app/jobs/", "app/engine/", "app/starlark/",
                            "game/prelude/", "app/cmake/")):
            return True
        if any(name.startswith(prefix + "/") for prefix in scope.split(",")):
            return True
        if not name.startswith(("app/", "game/", "docs/", "models/", "linux/", "windows/")):
            return True
    return False


def self_test():
    for path in ("runner.mm", "Info.plist", "app/store/posix_fs.cpp", "policy/native/src/lib.rs",
                 "app/wall/wall.cpp", "app/sync/CMakeLists.txt", "core/platform/posix.cpp",
                 ".github/workflows/app-bus.yml", "app/bus/bus.cpp", "game/macos/foo.cpp", "tests/tiers.txt",
                 "app/broker/policy.cpp", "app/migration/v1_parsers.cpp"):
        if not mac_full(["docs/note.md", path], "app/bus"):
            raise SystemExit("missing full Mac coverage for " + path)
    if mac_full(["docs/note.md", "app/sync/sync.cpp", "models/Example.tla"], "app/bus"):
        raise SystemExit("unrelated change selected the standalone Mac bus build")


if __name__ == "__main__":
    self_test()
    full = True
    if os.environ.get("GITHUB_EVENT_NAME") == "pull_request":
        try:
            # Checkout depth 2 contains both parents. Disable rename detection so deletes
            # and both names of a move count. A failed comparison always keeps the Mac.
            diff = subprocess.check_output(["git", "diff", "--no-renames", "--name-only",
                                            "-z", "HEAD^1", "HEAD", "--"])
            paths = os.fsdecode(diff).split("\0")
            full = mac_full([p for p in paths if p], sys.argv[1])
        except (OSError, subprocess.CalledProcessError):
            print("::warning::Cannot determine changed paths, keeping all Mac checks")
    print("Mac coverage:", "full" if full else "focused")
    with open(os.environ["GITHUB_OUTPUT"], "a") as output:
        print("full=" + str(full).lower(), file=output)
