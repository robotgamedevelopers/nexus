"""Run the server's config remote command without a running server or remote transport."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check(binary, root):
    env = {"HOME": str(root), "PATH": os.environ["PATH"], "LC_ALL": "C", "GIT_CONFIG_NOSYSTEM": "1",
           "GIT_CONFIG_GLOBAL": os.devnull}
    server = root / "server"
    repo = server / "nexus-config"
    repo.mkdir(parents=True)

    def git(*args):
        subprocess.run(["git", "-C", str(repo), "-c", "user.name=fixture", "-c",
                        "user.email=fixture@example.invalid", *args], env=env, check=True)

    def status(*args):
        return subprocess.check_output([binary, "config", "remote", *args, "--dir", str(server)],
                                       env=env, text=True, timeout=15)

    git("init", "-q", "-b", "main")
    git("commit", "-q", "--allow-empty", "-m", "first")
    assert status() == "none\n"
    # The destination does not exist. Display only what is known locally, even on the first push.
    destination = str(root / "absent.git")
    git("remote", "add", "origin", destination)
    assert status() == f"{destination}\n1 commit waiting (no local origin/main yet)\n"
    git("update-ref", "refs/remotes/origin/main", "HEAD")
    assert status() == f"{destination}\n0 commits waiting (local origin/main)\n"
    git("commit", "-q", "--allow-empty", "-m", "upgrade")
    git("commit", "-q", "--allow-empty", "-m", "second edit")
    assert status() == f"{destination}\n2 commits waiting (local origin/main)\n"
    assert not Path(destination).exists()

    # Re-selecting the same destination preserves progress. Switching to an empty bare
    # repository must not inherit the last two commits the old count said were waiting.
    assert status(destination) == ""
    assert status() == f"{destination}\n2 commits waiting (local origin/main)\n"
    empty = str(root / "empty.git")
    git("init", "-q", "--bare", empty)
    assert status(empty) == ""
    assert status() == f"{empty}\n3 commits waiting (no local origin/main yet)\n"

    # Simulate a manually configured pair of push targets. No helper or transport runs.
    git("config", "--add", "remote.origin.pushurl", empty)
    git("config", "--add", "remote.origin.pushurl", "https://fixture@example.invalid/config?private=fixture")
    assert status() == (f"{empty}\npush: {empty}\npush: https://example.invalid/config\n"
                        "3 commits waiting (no local origin/main yet)\n")

    # Neither display path may cut the string at a delimiter inside userinfo.
    for malformed in ("https://fixture?rest@example.invalid/repo", "https://fixture#rest@example.invalid/repo",
                      "https://fixture@/repo", "https://fixture@:443/repo", "https:///repo"):
        git("config", "--replace-all", "remote.origin.pushurl", malformed)
        assert status() == f"{empty}\npush: [redacted remote]\n3 commits waiting (no local origin/main yet)\n"
        git("config", "remote.origin.url", malformed)
        assert status() == "[redacted remote]\n3 commits waiting (no local origin/main yet)\n"
        git("config", "remote.origin.url", empty)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as scratch:
        check(sys.argv[1], Path(scratch))
