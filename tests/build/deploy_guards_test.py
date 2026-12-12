#!/usr/bin/env python3
"""tools/nexus-deploy-main's guards, each block run exactly as the script holds it (security audit r1, supply chain):

  deploy_ancestry         a commit that does not contain the last deployed one is refused (main moved back or
                          rewritten), unless ALLOW_ROLLBACK=1; no record and an unknown record are refused too
  policy_runtime_update   a runtime that cannot import this commit's policy gets every old module back, none half new
  install_login_tools     the ssh gate and the receiver already installed are replaced whole by this commit's; one
                          absent stays absent; a copy that does not parse leaves the old one
  npm ci                  runs with --ignore-scripts

Pure: files in a temporary folder, its own git repository, no network.
  python3 -I tests/build/deploy_guards_test.py <repository>
"""
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile

GIT_ENV = {"GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_NOSYSTEM": "1", "GIT_AUTHOR_NAME": "t",
           "GIT_AUTHOR_EMAIL": "t@t", "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@t"}
failures = []


def expect(what, ok):
    if not ok:
        failures.append(what)
        print("deploy_guards: not as expected: " + what)


def block(text, name):
    m = re.search(r"^# BEGIN " + name + r"\b[^\n]*\n.*?^# END " + name + r"\b[^\n]*\n", text, re.S | re.M)
    if not m:
        sys.exit(f"deploy_guards:FAIL tools/nexus-deploy-main has no {name} block")
    return m.group(0)


def bash(script, cwd, env=None):
    full = dict(os.environ, **GIT_ENV, **(env or {}))
    r = subprocess.run(["bash", "-c", script], cwd=cwd, env=full, capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def git(repo, *args):
    return subprocess.run(["git", "-C", str(repo), *args], env=dict(os.environ, **GIT_ENV), check=True,
                          capture_output=True, text=True).stdout.strip()


def commit(repo, name):
    (repo / name).write_text(name + "\n")
    git(repo, "add", name)
    git(repo, "commit", "-q", "-m", name)
    return git(repo, "rev-parse", "HEAD")


def ancestry(text, tmp):
    lib = tmp / "ancestry.sh"
    lib.write_text(block(text, "deploy_ancestry"))
    repo = tmp / "repo"
    repo.mkdir()
    git(repo, "init", "-q")
    a = commit(repo, "a")
    b = commit(repo, "b")
    git(repo, "checkout", "-q", "-b", "side", a)
    c = commit(repo, "c")

    def run(last, head, env=None):
        return bash(f'source "{lib}"; deploy_ancestry "{last}" "{head}"', repo, env)

    rc, out = run(a, b)
    expect(f"ancestry: a descendant deploys ({out})", rc == 0 and out == "")
    rc, out = run(b, b)
    expect(f"ancestry: the same commit deploys again ({out})", rc == 0)
    rc, out = run(b, a)
    expect(f"ancestry: an older commit is refused ({out})", rc != 0 and "does not contain the last deployed" in out)
    rc, out = run(b, c)
    expect(f"ancestry: a rewritten history is refused ({out})", rc != 0 and "ALLOW_ROLLBACK=1" in out)
    rc, out = run("", b)
    expect(f"ancestry: no record is refused ({out})", rc != 0 and "no record" in out)
    rc, out = run("0123456789abcdef0123456789abcdef01234567", b)
    expect(f"ancestry: an unknown record is refused ({out})", rc != 0 and "not in this checkout" in out)
    rc, out = run(b, a, {"ALLOW_ROLLBACK": "1"})
    expect(f"ancestry: ALLOW_ROLLBACK=1 deploys an older commit and says so ({out})",
           rc == 0 and "ALLOW_ROLLBACK=1: deploying" in out)
    rc, out = run("", b, {"ALLOW_ROLLBACK": "1"})
    expect(f"ancestry: ALLOW_ROLLBACK=1 deploys a first commit ({out})", rc == 0)


def policy_runtime(text, tmp):
    lib = tmp / "policy.sh"
    lib.write_text(block(text, "policy_runtime_update"))
    checkout = tmp / "checkout"
    (checkout / "policy").mkdir(parents=True)
    (checkout / "drivers/rpc/nexus_rpc").mkdir(parents=True)
    runtime = tmp / "runtime"
    sp = runtime / "lib/python3.13/site-packages"
    (sp / "nexus_rpc").mkdir(parents=True)
    (runtime / "bin").mkdir()
    python = runtime / "bin/python"
    # The runtime's python: imports from its own site-packages (-I would hide them from a plain python3).
    python.write_text(f'#!/bin/sh\n[ "$1" = -I ] && shift\nPYTHONPATH="{sp}" exec python3 "$@"\n')
    python.chmod(0o755)

    def plant_old():
        for f in ("nexus_policy.py", "ai_identity.py", "nova_steer.py"):
            (sp / f).write_text("OLD = 1\n")
        shutil.rmtree(sp / "nexus_rpc")
        (sp / "nexus_rpc").mkdir()
        (sp / "nexus_rpc/__init__.py").write_text("OLD = 1\n")

    def plant_new(good):
        for f in ("nexus_policy.py", "ai_identity.py"):
            (checkout / "policy" / f).write_text("NEW = 1\n")
        (checkout / "policy/nova_steer.py").write_text("NEW = 1\n" if good else "raise ImportError('broken')\n")
        (checkout / "drivers/rpc/nexus_rpc/__init__.py").write_text("NEW = 1\n")
        (checkout / "drivers/rpc/nexus_rpc/added.py").write_text("NEW = 1\n")

    plant_old()
    plant_new(good=False)
    rc, out = bash(f'source "{lib}"; policy_runtime_update "{runtime}" "{tmp}/bak1"', checkout)
    expect(f"policy: a runtime that cannot import the new policy fails ({out})", rc != 0 and "back in place" in out)
    for f in ("nexus_policy.py", "ai_identity.py", "nova_steer.py"):
        expect(f"policy: {f} is the old one after a failed import", (sp / f).read_text() == "OLD = 1\n")
    expect("policy: nexus_rpc is the old one after a failed import",
           (sp / "nexus_rpc/__init__.py").read_text() == "OLD = 1\n" and not (sp / "nexus_rpc/added.py").exists())

    plant_new(good=True)
    rc, out = bash(f'source "{lib}"; policy_runtime_update "{runtime}" "{tmp}/bak2"', checkout)
    expect(f"policy: a good policy installs ({out})", rc == 0)
    expect("policy: the new modules are in place", (sp / "nova_steer.py").read_text() == "NEW = 1\n"
           and (sp / "nexus_rpc/added.py").exists())
    expect("policy: the old modules are kept", (tmp / "bak2/nova_steer.py").read_text() == "OLD = 1\n")


def login_tools(text, tmp, root):
    lib = tmp / "tools.sh"
    lib.write_text(block(text, "install_login_tools"))
    src = tmp / "src"
    (src / "tools").mkdir(parents=True)
    shutil.copyfile(root / "tools/nexus-ios-gate", src / "tools/nexus-ios-gate")
    shutil.copyfile(root / "tools/nexus-receive", src / "tools/nexus-receive")
    bin_dir = tmp / "bin"
    bin_dir.mkdir()
    (bin_dir / "nexus-ios-gate").write_text("#!/bin/sh\n# an old gate\nexec \"$SHELL\" -l -c \"$SSH_ORIGINAL_COMMAND\"\n")
    (bin_dir / "nexus-ios-gate").chmod(0o700)

    rc, out = bash(f'source "{lib}"; install_login_tools "{src}" "{bin_dir}"', tmp)
    expect(f"tools: install exits 0 ({out})", rc == 0)
    gate = bin_dir / "nexus-ios-gate"
    expect("tools: the installed gate is this commit's", gate.read_bytes() == (src / "tools/nexus-ios-gate").read_bytes())
    expect("tools: the gate is mode 755", stat.S_IMODE(gate.stat().st_mode) == 0o755)
    expect("tools: an absent receiver stays absent", not (bin_dir / "nexus-receive").exists())
    expect("tools: no temporary file is left", not [p for p in bin_dir.iterdir() if p.name.startswith(".")])

    rc, out = bash(f'source "{lib}"; install_login_tools "{src}" "{bin_dir}"', tmp)
    expect(f"tools: a second run changes nothing and says nothing ({out})", rc == 0 and out == "")

    kept = gate.read_bytes()
    (src / "tools/nexus-ios-gate").write_text("#!/bin/sh\nif then fi (\n")
    rc, out = bash(f'source "{lib}"; install_login_tools "{src}" "{bin_dir}"', tmp)
    expect(f"tools: a gate that does not parse is refused ({out})", rc != 0 and "does not parse" in out)
    expect("tools: the old gate stays after a refusal", gate.read_bytes() == kept)
    expect("tools: no temporary file is left after a refusal",
           not [p for p in bin_dir.iterdir() if p.name.startswith(".")])


def main():
    root = Path(sys.argv[1]).resolve()
    text = (root / "tools/nexus-deploy-main").read_text()
    expect("npm ci runs with --ignore-scripts", "npm ci --ignore-scripts)" in text and
           not re.search(r"npm ci\)", text))
    def before(a, b):
        return -1 < text.find(a) < text.find(b)
    expect("deploy_ancestry is called before the build", before('deploy_ancestry "$(cat', "ninja -C build-release"))
    expect("the login tools are installed only after the server serves",
           before('[ "$IRC" -eq 0 ] ||', 'install_login_tools "$PWD"'))
    with tempfile.TemporaryDirectory(prefix="nexus-deploy-guards-") as td:
        tmp = Path(td)
        for name, fn in (("ancestry", ancestry), ("policy", policy_runtime)):
            (tmp / name).mkdir()
            fn(text, tmp / name)
        (tmp / "tools").mkdir()
        login_tools(text, tmp / "tools", root)
    if failures:
        sys.exit(f"deploy_guards:FAIL {len(failures)} not as expected")
    print("deploy_guards: ancestry, policy runtime rollback, login tools and npm --ignore-scripts as expected")


if __name__ == "__main__":
    main()
