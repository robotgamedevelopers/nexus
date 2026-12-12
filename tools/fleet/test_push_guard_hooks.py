"""The push guard's hooks, as nexus packages them (stage.py's bindings over the pinned push-guard role), never run a
hook of the repository's own; the only checks they run are gates, read-only copies pinned by sha256, each in the one
repository it names. The hooks run as the host's login wherever git runs with core.hooksPath naming them (the admin
AI's shell, the person's git in an AI's repository), and an AI writes its own .git/hooks, so a hook of the guard's that
ran the repository's would run the AI's code as the host's login.

  python3 -I tools/fleet/test_push_guard_hooks.py --source NOVA_TOOLS_CHECKOUT

Installs the hooks directory as the staged role's tasks do (pre-push from its template; for each gate its copy in
gates/, its line in gates.tsv and the gate hook under its name), with a stand-in guard, into a temporary directory. Two
repositories have every hook name planted in their .git/hooks, each making a marker; one is named by two gates (a
pre-commit refusing code outside history/, as rowan-new's does, and a commit-msg), reached through a link. With
core.hooksPath naming the directory it commits, checks out, merges, rebases and pushes in both: no marker may appear,
the guard runs on every push, a push it refuses does not reach the remote, the gates run and refuse in their
repository alone, and a gate whose copy is changed or missing is refused, never run. When the checkout holds
stage.PUSH_GUARD_OVERLAY_REV (CI fetches it), the overlay must be that commit's files byte for byte. Runs git on local
repositories only; no network. Exit 0 passed, 1 failed, 2 could not run.
"""
import argparse
import hashlib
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


def staged_role(stage, source, temp):
    """The push-guard role as stage.py stages it: the pin's plays with nexus's bindings applied."""
    plays = temp / "plays"
    for rel, data in pinned_files(source, stage.REV, stage.PREFIX).items():
        if rel.parts[0] not in {"templates", "group_vars", "roles", "tla"} and not (len(rel.parts) == 1 and rel.suffix in {".yml", ".tsv", ".json"}):
            continue
        dest = plays / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    stage.bind_nexus_helpers(plays)
    return plays / "roles/push-guard"


def overlay_differences(stage, source):
    """The overlay's files against the upstream commit it is copied from: None when the checkout lacks that commit."""
    rev = getattr(stage, "PUSH_GUARD_OVERLAY_REV", None)
    if rev is None:
        return ["stage.py lays no push-guard overlay"]
    if subprocess.run(["git", "-C", str(source), "cat-file", "-e", rev + "^{commit}"], capture_output=True).returncode != 0:
        return None
    upstream = pinned_files(source, rev, stage.PREFIX)
    wrong = []
    for path in sorted(stage.PUSH_GUARD_OVERLAY.rglob("*")):
        if path.is_file():
            rel = path.relative_to(stage.PUSH_GUARD_OVERLAY)
            if upstream.get(rel) != path.read_bytes():
                wrong.append(str(rel))
    return wrong


GATE_LINE = "{{ g.hook }}\t{{ g.sha256 }}\t{{ g.root }}\n"


def install(role, hooks, guard, rules, gates):
    """What the role's tasks put in the hooks directory: pre-push from its template, and for each gate (hook, root,
    file) its copy at gates/<sha256> (0555), its line of gates.tsv from that template, and files/gate under its hook
    name. Each name the role still copies a chaining hook to gets it too, so an old role is caught."""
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
        return
    if not (role / "templates/gates.tsv.j2").exists():
        return  # a role with no gates: the checks below say what is missing
    lines = (role / "templates/gates.tsv.j2").read_text().splitlines(keepends=True)
    head = [l for l in lines if l.startswith("#")]
    if lines != head + ["{% for g in nova_push_guard_gates %}\n", GATE_LINE, "{% endfor %}\n"]:
        raise ValueError("gates.tsv.j2 is not the form this test renders: " + "".join(lines))
    (hooks / "gates").mkdir()
    table = "".join(head)
    for hook, root, data in gates:
        sha = hashlib.sha256(data).hexdigest()
        (hooks / "gates" / sha).write_bytes(data)
        (hooks / "gates" / sha).chmod(0o555)
        table += GATE_LINE.replace("{{ g.hook }}", hook).replace("{{ g.sha256 }}", sha).replace("{{ g.root }}", str(root))
        (hooks / hook).write_bytes((role / "files/gate").read_bytes())
        (hooks / hook).chmod(0o555)
    (hooks / "gates.tsv").write_text(table)
    (hooks / "gates.tsv").chmod(0o444)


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

    stage = load("fleet_stage", HERE / "stage.py")
    with tempfile.TemporaryDirectory(prefix="push-guard-hooks-") as t:
        temp = Path(t).resolve()
        try:
            role = staged_role(stage, args.source.resolve(), temp)
            overlay = overlay_differences(stage, args.source.resolve())
        except (subprocess.CalledProcessError, OSError) as e:
            print(f"test_push_guard_hooks: cannot stage the role: {e}", file=sys.stderr)
            return 2
        overlay_rev = getattr(stage, "PUSH_GUARD_OVERLAY_REV", "(none)")[:10]
        if overlay is None:
            print(f"skip the overlay is nova-tools {overlay_rev}'s: the checkout lacks that commit")
        else:
            check(overlay == [], f"the overlay is nova-tools {overlay_rev}'s, byte for byte"
                  + (f", not {', '.join(overlay)}" if overlay else ""))
        markers = temp / "markers"
        markers.mkdir()
        guard_log, gate_log = temp / "guard.log", temp / "gate.log"
        guard = temp / "guard"
        # The stand-in for nexus-config pre-push: reads git's lines, says it ran, refuses when REFUSE names a file.
        guard.write_text(f'#!/bin/sh\ncat > /dev/null\necho "guard $*" >> "{guard_log}"\n[ ! -e "{temp}/refuse" ]\n')
        guard.chmod(0o755)
        remote, repo, other = temp / "remote.git", temp / "repo", temp / "other"
        link = temp / "repo-link"
        # rowan-new's pre-commit refuses code outside history/; these log each run so a gate run elsewhere shows.
        pre_commit = (f'#!/bin/sh\necho "pre-commit $(pwd -P)" >> "{gate_log}"\n'
                      "code=$(git diff --cached --name-only --diff-filter=ACR | grep -E '\\.(py|sh|go)$' | grep -v '^history/' || true)\n"
                      'if [ -n "$code" ]; then echo "pre-commit: code in the self: $code" >&2; exit 1; fi\n').encode()
        commit_msg = f'#!/bin/sh\necho "commit-msg $(pwd -P)" >> "{gate_log}"\n[ -f "$1" ]\n'.encode()
        hooks = temp / "hooks"
        install(role, hooks, guard, temp / "rules", [("pre-commit", link, pre_commit), ("commit-msg", link, commit_msg)])

        env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": str(temp), "GIT_CONFIG_NOSYSTEM": "1",
               "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
               "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com", "GIT_CONFIG_COUNT": "1",
               "GIT_CONFIG_KEY_0": "core.hooksPath", "GIT_CONFIG_VALUE_0": str(hooks)}

        def git(cwd, *argv, ok=True):
            r = subprocess.run(["git", "-C", str(cwd), *argv], env=env, capture_output=True, text=True)
            if ok and r.returncode != 0:
                raise RuntimeError(f"git {' '.join(argv)}: {r.returncode} {r.stderr}")
            return r

        def gate_runs():
            return gate_log.read_text().splitlines() if gate_log.exists() else []

        git(temp, "init", "-q", "--bare", "-b", "main", str(remote))
        for r in (repo, other):
            git(temp, "init", "-q", "-b", "main", str(r))
        link.symlink_to(repo)
        # The remote is the host's own here: a push into a local repository runs its receive-pack with git's local
        # transport, which drops GIT_CONFIG_* and so runs that repository's hooks whatever the guard is.
        for r in (repo, other):
            for name in PLANTED:
                hook = r / ".git/hooks" / name
                hook.write_text(f'#!/bin/sh\ntouch "{markers}/{r.name}-{name}"\nexit 0\n')
                hook.chmod(0o755)
        git(repo, "remote", "add", "origin", str(remote))
        try:
            for r in (repo, other):
                (r / "a").write_text("a\n")
                git(r, "add", "a")
                git(r, "commit", "-q", "-m", "first")
                git(r, "checkout", "-q", "-b", "side")
                (r / "b").write_text("b\n")
                git(r, "add", "b")
                git(r, "commit", "-q", "-m", "side")
                git(r, "checkout", "-q", "main")
                (r / "c").write_text("c\n")
                git(r, "add", "c")
                git(r, "commit", "-q", "-m", "main")
                git(r, "merge", "-q", "--no-edit", "side")
                git(r, "checkout", "-q", "side")
                git(r, "rebase", "-q", "main")
                git(r, "commit", "-q", "--amend", "--no-edit")
                git(r, "checkout", "-q", "main")
                git(r, "gc", "-q", "--auto")
        except RuntimeError as e:
            check(False, f"plain git work goes through with the guard's hooks: {e}")
        runs = gate_runs()
        real = str(repo.resolve())
        check(len(runs) > 0 and all(line.endswith(" " + real) for line in runs),
              "the gates ran in the repository they name, reached through a link, and nowhere else")
        check(any(line.startswith("pre-commit ") for line in runs) and any(line.startswith("commit-msg ") for line in runs),
              "both gates ran")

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

        # The pre-commit gate refuses in its repository, and only there.
        (repo / "tool.py").write_text("print(1)\n")
        git(repo, "add", "tool.py")
        code = git(repo, "commit", "-q", "-m", "code", ok=False)
        check(code.returncode != 0 and "code in the self" in code.stderr, "the gate refuses a commit in its repository")
        (repo / "history").mkdir()
        (repo / "history/old.py").write_text("print(0)\n")
        git(repo, "rm", "-q", "--cached", "tool.py")
        git(repo, "add", "history/old.py")
        check(git(repo, "commit", "-q", "-m", "history", ok=False).returncode == 0, "the gate passes a clean commit")
        (other / "tool.py").write_text("print(1)\n")
        git(other, "add", "tool.py")
        before = len(gate_runs())
        check(git(other, "commit", "-q", "-m", "code", ok=False).returncode == 0 and len(gate_runs()) == before,
              "no gate runs in a repository no gate names")

        # A gate whose copy no longer hashes to its pin (changed, then missing) is refused, never run.
        copy = hooks / "gates" / hashlib.sha256(pre_commit).hexdigest()
        if copy.exists():
            copy.chmod(0o755)
        copy.parent.mkdir(exist_ok=True)
        copy.write_text(f'#!/bin/sh\ntouch "{markers}/tampered-gate"\n')
        (repo / "e.md").write_text("e\n")
        git(repo, "add", "e.md")
        tampered = git(repo, "commit", "-q", "-m", "tampered", ok=False)
        check(tampered.returncode != 0 and "is not the pinned one" in tampered.stderr,
              "a gate whose copy is changed is refused (fails closed)")
        copy.unlink()
        missing = git(repo, "commit", "-q", "-m", "missing", ok=False)
        check(missing.returncode != 0 and "its copy missing): refused" in missing.stderr,
              "a gate whose copy is missing is refused (fails closed)")

        ran = sorted(p.name for p in markers.iterdir())
        check(ran == [], "no hook of the repository's own ran, and no changed gate" + (f": {', '.join(ran)}" if ran else ""))
        extra = sorted(p.name for p in hooks.iterdir() if p.name not in {"pre-push", "pre-commit", "commit-msg", "gates", "gates.tsv"})
        check(extra == [], "the hooks directory holds pre-push and the gates' hooks alone" + (f", not {', '.join(extra)}" if extra else ""))
        tasks = (role / "tasks/main.yml").read_text()
        check(not re.search(r"^\s+src: chain\s*$", tasks, re.M), "no task copies the chain hook")
        check(not (role / "files/chain").exists(), "the staged role ships no chain hook")
        for name in ("templates/pre-push.j2", "files/gate"):
            text = (role / name).read_text() if (role / name).exists() else "--git-dir (missing)"
            check("--git-common-dir" not in text and "--git-dir" not in text and "/hooks/" not in text,
                  f"{name} names no repository hook")
        pin, write = tasks.find("GATE-PIN"), tasks.find("- name: the hooks directory\n")
        check("checksum_algorithm: sha256" in tasks and 0 <= pin < write,
              "the role refuses a gate whose file is not its pin before it writes anything")

    if failures:
        print(f"test_push_guard_hooks: {len(failures)} check(s) failed", file=sys.stderr)
        return 1
    print("test_push_guard_hooks: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
