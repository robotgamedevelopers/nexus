"""The push guard's hooks, as nexus packages them (stage.py's bindings over the pinned push-guard role), never run a
hook of the repository's own. The hooks run as the host's login wherever git runs with core.hooksPath naming them
(the admin AI's shell, the person's git in an AI's repository), and an AI writes its own .git/hooks, so a hook of the
guard's that ran the repository's would run the AI's code as the host's login.

  python3 -I tools/fleet/test_push_guard_hooks.py --source NOVA_TOOLS_CHECKOUT

Installs the hooks directory as the role does (pre-push from its template; each name the role still copies a hook
to), with a stand-in guard, into a temporary directory. In a repository with every hook name planted in its .git/hooks,
each making a marker, it commits, checks out, merges, rebases and pushes with core.hooksPath naming the directory:
no marker may appear, the guard runs on every push, and a push it refuses does not reach the remote. Runs git on
local repositories only; no network. Exit 0 passed, 1 failed, 2 could not run.
"""
import argparse
import importlib.util
import io
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def pinned_files(source, rev, prefix):
    raw = subprocess.check_output(["git", "-C", str(source), "archive", rev, prefix])
    files = {}
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as archive:
        for item in archive.getmembers():
            if item.isfile():
                files[Path(item.name).relative_to(prefix)] = archive.extractfile(item).read()
    return files


def staged_role(source, temp):
    """The push-guard role as stage.py stages it: the pin's plays with nexus's bindings applied."""
    stage = load("fleet_stage", HERE / "stage.py")
    plays = temp / "plays"
    for rel, data in pinned_files(source, stage.REV, stage.PREFIX).items():
        if rel.parts[0] not in {"templates", "group_vars", "roles", "tla"} and not (len(rel.parts) == 1 and rel.suffix in {".yml", ".tsv", ".json"}):
            continue
        dest = plays / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    stage.bind_nexus_helpers(plays)
    return plays / "roles/push-guard"


def install(role, hooks, guard, rules):
    """What the role's tasks put in the hooks directory: pre-push from its template, and the role's chain file under
    each name of nova_push_guard_chain when a task still copies it there."""
    hooks.mkdir()
    template = (role / "templates/pre-push.j2").read_text()
    text = (template.replace("{{ nexus_guard_binary | quote }}", str(guard))
            .replace("{{ nova_push_guard_rules | quote }}", str(rules)))
    if "{{" in text or "{%" in text:
        raise ValueError("pre-push.j2 holds a template expression this test does not render: " + text)
    (hooks / "pre-push").write_text(text)
    (hooks / "pre-push").chmod(0o755)
    tasks = (role / "tasks/main.yml").read_text()
    if re.search(r"^\s+src: chain\s*$", tasks, re.M):
        defaults = (role / "defaults/main.yml").read_text()
        names = re.search(r"^nova_push_guard_chain:\s*\[([^\]]*)\]", defaults, re.M | re.S).group(1)
        for name in [n.strip() for n in names.split(",") if n.strip()]:
            (hooks / name).write_bytes((role / "files/chain").read_bytes())
            (hooks / name).chmod(0o755)


# Every hook name git runs (githooks(5)), each planted in the repository's own .git/hooks.
PLANTED = ["applypatch-msg", "pre-applypatch", "post-applypatch", "pre-commit", "pre-merge-commit", "prepare-commit-msg",
           "commit-msg", "post-commit", "pre-rebase", "post-checkout", "post-merge", "pre-push", "pre-receive", "update",
           "proc-receive", "post-receive", "post-update", "reference-transaction", "push-to-checkout", "pre-auto-gc",
           "post-rewrite", "sendemail-validate", "fsmonitor-watchman", "p4-changelist", "p4-prepare-changelist",
           "p4-post-changelist", "p4-pre-submit", "post-index-change"]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, required=True, help="a nova-tools checkout holding the pinned commit")
    args = parser.parse_args()
    failures = []

    def check(cond, what):
        print(("ok   " if cond else "FAIL ") + what)
        if not cond:
            failures.append(what)

    with tempfile.TemporaryDirectory(prefix="push-guard-hooks-") as t:
        temp = Path(t).resolve()
        try:
            role = staged_role(args.source.resolve(), temp)
        except (subprocess.CalledProcessError, OSError) as e:
            print(f"test_push_guard_hooks: cannot stage the role: {e}", file=sys.stderr)
            return 2
        markers = temp / "markers"
        markers.mkdir()
        guard_log = temp / "guard.log"
        guard = temp / "guard"
        # The stand-in for nexus-config pre-push: reads git's lines, says it ran, refuses when REFUSE names a file.
        guard.write_text(f'#!/bin/sh\ncat > /dev/null\necho "guard $*" >> "{guard_log}"\n[ ! -e "{temp}/refuse" ]\n')
        guard.chmod(0o755)
        hooks = temp / "hooks"
        install(role, hooks, guard, temp / "rules")

        env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": str(temp), "GIT_CONFIG_NOSYSTEM": "1",
               "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
               "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com", "GIT_CONFIG_COUNT": "1",
               "GIT_CONFIG_KEY_0": "core.hooksPath", "GIT_CONFIG_VALUE_0": str(hooks)}

        def git(cwd, *argv, ok=True):
            r = subprocess.run(["git", "-C", str(cwd), *argv], env=env, capture_output=True, text=True)
            if ok and r.returncode != 0:
                raise RuntimeError(f"git {' '.join(argv)}: {r.returncode} {r.stderr}")
            return r

        remote, repo = temp / "remote.git", temp / "repo"
        git(temp, "init", "-q", "--bare", "-b", "main", str(remote))
        git(temp, "init", "-q", "-b", "main", str(repo))
        # The remote is the host's own here: a push into a local repository runs its receive-pack with git's local
        # transport, which drops GIT_CONFIG_* and so runs that repository's hooks whatever the guard is.
        for name in PLANTED:
            hook = repo / ".git/hooks" / name
            hook.write_text(f'#!/bin/sh\ntouch "{markers}/{name}"\nexit 0\n')
            hook.chmod(0o755)
        git(repo, "remote", "add", "origin", str(remote))
        (repo / "a").write_text("a\n")
        git(repo, "add", "a")
        git(repo, "commit", "-q", "-m", "first")
        git(repo, "checkout", "-q", "-b", "side")
        (repo / "b").write_text("b\n")
        git(repo, "add", "b")
        git(repo, "commit", "-q", "-m", "side")
        git(repo, "checkout", "-q", "main")
        (repo / "c").write_text("c\n")
        git(repo, "add", "c")
        git(repo, "commit", "-q", "-m", "main")
        git(repo, "merge", "-q", "--no-edit", "side")
        git(repo, "checkout", "-q", "side")
        git(repo, "rebase", "-q", "main")
        git(repo, "commit", "-q", "--amend", "--no-edit")
        git(repo, "checkout", "-q", "main")
        git(repo, "gc", "-q", "--auto")
        pushed = git(repo, "push", "-q", "origin", "main", ok=False)
        check(pushed.returncode == 0, "a push the guard allows goes through")
        check(guard_log.exists() and guard_log.read_text().startswith("guard "), "the guard ran on the push")
        head = git(repo, "rev-parse", "main").stdout.strip()
        check(git(remote, "rev-parse", "main").stdout.strip() == head, "the remote has what was pushed")

        (temp / "refuse").write_text("")
        (repo / "d").write_text("d\n")
        git(repo, "add", "d")
        git(repo, "commit", "-q", "-m", "refused")
        refused = git(repo, "push", "-q", "origin", "main", ok=False)
        check(refused.returncode != 0, "a push the guard refuses fails")
        check(git(remote, "rev-parse", "main").stdout.strip() == head, "a refused push leaves the remote as it was")
        check(guard_log.read_text().count("guard ") == 2, "the guard ran on each push")

        ran = sorted(p.name for p in markers.iterdir())
        check(ran == [], "no hook of the repository's own ran" + (f": {', '.join(ran)}" if ran else ""))
        extra = sorted(p.name for p in hooks.iterdir() if p.name != "pre-push")
        check(extra == [], "the hooks directory holds pre-push alone" + (f", not {', '.join(extra)}" if extra else ""))
        tasks = (role / "tasks/main.yml").read_text()
        check(not re.search(r"^\s+src: chain\s*$", tasks, re.M), "no task copies the chain hook")
        check(not (role / "files/chain").exists(), "the staged role ships no chain hook")
        check("hooks/" not in (role / "templates/pre-push.j2").read_text(), "pre-push names no repository hook")

    if failures:
        print(f"test_push_guard_hooks: {len(failures)} check(s) failed", file=sys.stderr)
        return 1
    print("test_push_guard_hooks: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
