"""Select PR checks from the merge tree. Unknown input costs a full run."""
import json
import os
import re
from pathlib import PurePosixPath
import subprocess
import sys

ALL = frozenset("""
runners macos macos-link server-policy server-policy-rpc python-macos
go-functional go-functional-macos claude-driver tool-schemas linux linux-window
linux-window-program android roadmap fleet-pin schema-generated tailscale
""".split())
# Each OS may skip only paths outside its build. A new job has no exemptions.
MAC = {"macos", "macos-link", "python-macos", "go-functional-macos"}
LINUX = {"runners", "server-policy", "server-policy-rpc", "go-functional",
         "claude-driver", "tool-schemas", "linux", "linux-window",
         "linux-window-program", "android", "fleet-pin", "schema-generated"}
SKIP_MAC = ("linux/", "android/", "windows/")
SKIP_LINUX = ("macos/",)


def can_skip(path):
    name = PurePosixPath(path).name
    if (path.startswith((".github/", "cmake/", "src/sync/", "src/store/", "docs/icon/"))
            or name.startswith("CMake") or name.endswith((".cmake", ".lock", ".pin"))
            or "toolchain" in name.lower()
            or name in {"go.mod", "go.sum", "package-lock.json", "Cargo.toml", "package.json"}
            or path in {"docs/setup.md", "docs/the-code-that-runs-you.md",
                        "docs/nova-tools.md", "docs/tailscale.md", "docs/ROADMAP.md", "AGENTS.md"}):
        return set()
    if (path in {"README.md", "docs/roadmap.sexp"}
            or (path.startswith("docs/") and path.endswith(".md"))):
        return ALL - {"roadmap"}

    # Match direct children only. A shared subdirectory may use the same basename.
    skip = set()
    if path.startswith(SKIP_MAC) or re.fullmatch(
            r"src/(?:android_[^/]+|[^/]+_(?:linux|win)[.][a-zA-Z0-9]+)", path):
        skip.update(MAC)
    if path.startswith(SKIP_LINUX) or re.fullmatch(r"src/[^/]+_mac[.][a-zA-Z0-9]+", path):
        skip.update(LINUX)
    # Both legs of the standalone shim build only src/tailscale. Neither
    # consumes platform-specific app files. Mixed shared changes still run both.
    if skip:
        skip.add("tailscale")
    return skip


def select(paths):
    omitted = None
    for path in paths:
        allowed = can_skip(path)
        omitted = allowed if omitted is None else omitted.intersection(allowed)
        if not omitted:
            break
    return sorted(ALL - (omitted or set()))


def plan():
    if os.environ["GITHUB_EVENT_NAME"] != "pull_request":
        return sorted(ALL)
    # Depth two includes the actual base of the synthetic merge. Compare trees
    # without rename detection so both directories of a move are covered.
    try:
        parents = subprocess.check_output(["git", "show", "-s", "--format=%P", "HEAD"]).decode().split()
        if parents == [os.environ["BASE_SHA"], os.environ["HEAD_SHA"]]:
            data = subprocess.check_output(["git", "diff", "--no-renames", "--name-status",
                                            "-z", "HEAD^1", "HEAD", "--"])
            # Other checks validate referenced files exist. A move, deletion,
            # addition or type change needs all checks even for prose.
            fields = data.split(b"\0")
            if fields.pop() == b"" and len(fields) % 2 == 0 and all(
                    status == b"M" for status in fields[::2]):
                return select(os.fsdecode(p) for p in fields[1::2])
            return sorted(ALL)
    except subprocess.CalledProcessError:
        pass
    print("::warning::Cannot verify PR merge parents or paths, running all checks")
    return sorted(ALL)


def prune(needs):
    """Return only proven path skips. Keep selected skips for the verdict."""
    if set(needs) != ALL | {"paths"} or needs["paths"]["result"] != "success":
        raise ValueError("incomplete job results or failed path selection")
    selected = json.loads(needs["paths"]["outputs"]["jobs"])
    if not isinstance(selected, list) or not selected or not set(selected) <= ALL:
        raise ValueError("invalid job selection")
    return {job for job in ALL.difference(selected) if needs[job]["result"] == "skipped"}


def verdict():
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import everywhere

    needs = json.loads(os.environ["NEEDS"])
    skipped = prune(needs)
    print("Skipped by path:", ", ".join(sorted(skipped)) or "none")
    os.environ["NEEDS"] = json.dumps({k: v for k, v in needs.items() if k not in skipped})
    # The API also lists downstream jobs that are still waiting for this verdict.
    excluded = skipped | {"roadmap-publish", "ci-gate"}
    return everywhere.main(["everywhere.py", "ci-everywhere", "2m", ",".join(sorted(excluded))])


if __name__ == "__main__":
    if sys.argv[1:] == ["verdict"]:
        sys.exit(verdict())
    jobs = json.dumps(plan())
    print("Selected", jobs)
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as out:
        print("jobs=" + jobs, file=out)
