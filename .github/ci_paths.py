"""Select PR checks from the merge tree. Unknown input costs a full run."""
import json
import os
from pathlib import PurePosixPath
import subprocess
import sys

ALL = frozenset("""
runners macos macos-link server-policy server-policy-rpc python-macos
go-functional go-functional-macos claude-driver tool-schemas linux linux-window
linux-window-program android roadmap fleet-pin schema-generated tailscale
""".split())
WINDOW = {"macos", "linux-window", "linux-window-program", "android"}
SERVER = {"linux", "macos", "macos-link"}
RPC = {"server-policy-rpc", "python-macos", "tool-schemas"}


def checks(path):
    name = PurePosixPath(path).name
    if (path.startswith((".github/", "cmake/", "src/sync/", "src/store/"))
            or name.startswith("CMake") or name.endswith((".cmake", ".lock", ".pin"))
            or "toolchain" in name.lower() or name in {"go.mod", "go.sum", "package-lock.json",
                                                        "Cargo.toml", "package.json"}):
        return ALL
    if path in {"docs/setup.md", "docs/the-code-that-runs-you.md"}:
        return ALL
    if (path in {"README.md", "AGENTS.md", "docs/roadmap.sexp"}
            or (path.startswith("docs/") and path.endswith(".md") and not path.startswith("docs/icon/"))):
        return {"roadmap"}
    if path.startswith("tests/model/"):
        return {"runners", "linux", "macos", "android"}
    if path.startswith("models/"):
        # Configure the model registrations. TLC itself stays nightly.
        return {"runners", "linux"}
    if path.startswith(("src/tailscale/", "tests/tailscale/")):
        return SERVER | WINDOW | {"tailscale"}
    if path.startswith(("src/link/", "tests/link/")):
        return SERVER | WINDOW
    if path.startswith(("src/accounts/", "tests/accounts/")):
        return SERVER | WINDOW
    if path.startswith(("src/server/", "tests/server/")):
        return SERVER
    if path.startswith(("policy/", "src/policy/", "tests/policy/")):
        return SERVER | WINDOW | RPC | {"server-policy", "claude-driver"}
    if path.startswith("drivers/claude/"):
        return {"claude-driver", "tool-schemas", "linux", "macos"}
    if path.startswith("drivers/rpc/"):
        return RPC | {"linux", "macos-link"}
    if path.startswith(("src/driver/", "tests/driver/")):
        return SERVER | RPC | {"claude-driver", "fleet-pin"}
    if path.startswith(("tests/android/", "src/android/", "src/android_", "src/main_android.")):
        return {"android"}
    if path.startswith(("linux/", "src/platform_linux.", "src/hotkey_portal.", "src/dbus_linux.")):
        return {"linux-window", "linux-window-program"}
    if path.startswith(("macos/", "src/platform_mac.", "src/key_forward_mac.")):
        return {"macos"}
    if path.startswith(("src/overlay", "src/prompt_quotes.")):
        return WINDOW | {"linux"}
    if path.startswith(("tests/window/", "tests/ios/", "src/window/", "src/view.",
                        "src/frame_host.", "src/window_", "src/terminals.",
                        "src/remote_terminals.", "src/account_menu.", "src/account_picker.")):
        return WINDOW
    if path.count("/") == 1 and path.startswith("src/") and PurePosixPath(path).stem in {
        "command", "remote", "sprint", "tab_order", "client_home", "client_restart",
        "server_choice", "frame_trace", "transcript_find", "bus_line", "peer_talk",
        "finger_scroll", "model", "touch_pan",
    }:
        return WINDOW | {"linux"}
    if path.count("/") == 1 and path.startswith("src/") and PurePosixPath(path).stem in {
        "main", "clip_write", "chat_markdown", "chat_selection", "native_tabs",
        "font_prefetch", "help_sheet", "ui_layer", "client_bundle", "client_home_keep",
        "url_opener", "signin_forward", "style", "session_menu",
    }:
        return WINDOW
    return ALL


def select(paths):
    chosen = set()
    for path in paths:
        chosen.update(checks(path))
    return sorted(chosen or ALL)


def plan():
    if os.environ["GITHUB_EVENT_NAME"] != "pull_request":
        return sorted(ALL)
    # Depth two includes the actual base of the synthetic merge. Compare trees
    # without rename detection so both directories of a move are covered.
    try:
        parents = subprocess.check_output(["git", "show", "-s", "--format=%P", "HEAD"]).decode().split()
        if parents == [os.environ["BASE_SHA"], os.environ["HEAD_SHA"]]:
            data = subprocess.check_output(["git", "diff", "--no-renames", "--name-only",
                                            "-z", "HEAD^1", "HEAD", "--"])
            return select(os.fsdecode(p) for p in data.split(b"\0") if p)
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
