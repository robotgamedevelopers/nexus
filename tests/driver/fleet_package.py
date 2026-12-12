"""Exercise the installed play planner using only packaged inventory and no network targets."""
import concurrent.futures
import getpass
import hashlib
import json
import platform
from pathlib import Path
import subprocess
import sys
import time
import tempfile

def verify(stage):
    tool=stage/"bin/nexus-tools"
    def call(action,name=""):
        return subprocess.run([tool,"mcp-call"], input=json.dumps(dict(action=action,tool="fleet",name=name)), text=True,capture_output=True,timeout=15,env={"PATH":"/usr/bin:/bin"})
    check=call("check")
    assert check.returncode==0 and "2.21.6" in check.stdout,(check.stdout,check.stderr)
    plays=[line.split()[0] for line in call("plays").stdout.splitlines() if line.strip()]
    def preview(name):
        result=call("plan",name)
        assert result.returncode==0 and "tasks:" in result.stdout,(name,result.stderr,result.stdout[-500:])
        return name
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        verified=list(pool.map(preview,plays))
    assert len(verified)==19
    assert call("plan","../other").returncode and call("plan","requirements").returncode
    config=stage/"bin/nexus-config"
    schema = subprocess.check_output([config, "schema"], text=True)
    assert "CREATE TABLE" in schema
    catalog_schema = subprocess.run([tool, "mcp-call"], input=json.dumps({"tool":"config", "action":"schema"}),
                                    text=True, check=True, capture_output=True).stdout
    assert schema.strip() == catalog_schema.strip()

    with tempfile.TemporaryDirectory() as temp:
        root=Path(temp)
        store=root/"fleet-config"
        profile=store/"profiles"/"fixture"
        profile.mkdir(parents=True,mode=0o700)
        store.chmod(0o700)
        target=root/"disposable-login"
        target.mkdir()
        (profile/"profile.json").write_text(json.dumps({"Play":"prompt","Minutes":1}))
        (profile/"inventory.yml").write_text(json.dumps({"all":{"hosts":{"fixture":{"ansible_connection":"local","ansible_python_interpreter":str(stage/"drivers/fleet/python/bin/python3.13"),"ansible_remote_tmp":str(root/"ansible-tmp")}},"children":{"windows":{"hosts":{}}}}}))
        (profile/"vars.json").write_text(json.dumps({"nova_home":str(target),"nova_prompt_shell":"/bin/zsh"}))
        grants=root/"tool-grants"
        grants.touch(mode=0o600)
        def run(action,key="first",actor="fixture-ai",scope="1.first",ok=True):
            result=subprocess.run([config,"mcp-call",store,actor,target,scope],input=json.dumps(dict(action="fleet "+action,runId=key,name="fixture")),capture_output=True,text=True,timeout=8)
            assert (result.returncode==0)==ok,(action,result.stderr,result.stdout)
            return json.loads(result.stdout)["state"] if ok else None
        def finish(key):
            deadline=time.monotonic()+45
            while time.monotonic()<deadline:
                state=run("status",key)
                if state not in {"starting","running"}:
                    return state
                time.sleep(.2)
            raise AssertionError("job did not finish")
        run("apply",ok=False)
        grants.write_text("fixture-ai fleet.prompt.fixture\n")
        run("apply",actor="ungranted",ok=False)
        assert run("apply")=="starting"
        assert run("apply") in {"starting","running","finished"}
        assert finish("first")=="finished"
        assert "fixture" in (target/".bashrc").read_text()
        assert "fixture" in (target/".zshrc").read_text()
        assert run("apply")=="finished"
        run("status",actor="ungranted",ok=False)
        run("status",scope="2.first",ok=False)
        run("cancel",scope="1.second",ok=False)
        run("apply",key="second")
        run("cancel",key="second")
        assert finish("second")=="cancelled"
        run("apply",key="third")
        grants.write_text("")
        assert finish("third")=="revoked"
        run("apply",key="../other",ok=False)
        (profile / "profile.json").write_text(json.dumps({"play":"up","minutes":1}))
        grants.write_text("fixture-ai fleet.up.fixture\n")
        run("apply", "missing-release", ok=False)
        (profile/"profile.json").write_text(json.dumps({"Play":"up","Steps":["prompt","prompt"],"Minutes":1}))
        grants.write_text("fixture-ai fleet.up.fixture\n")
        run("apply","sequence",ok=False)
        grants.write_text("fixture-ai fleet.up.fixture\nfixture-ai fleet.prompt.fixture\n")
        run("apply","sequence")
        assert finish("sequence")=="finished"
        assert (target/".bashrc").read_text().count("# BEGIN nova-fleet")==1
        # A runner-only install skips the optional bench component. Install a local
        # checksummed asset, then prove a modified source cannot replace it.
        inventory_path = profile / "inventory.yml"
        inventory = json.loads(inventory_path.read_text())
        groups = inventory["all"]["children"]
        groups.update(bench={"hosts": {}}, services={"hosts": {}}, runner={"hosts": {"fixture": {}}})
        inventory_path.write_text(json.dumps(inventory))
        original_vars = (profile / "vars.json").read_text()
        dist = root / "release-fixture"
        dist.mkdir()
        arch = {"aarch64": "arm64", "x86_64": "amd64"}.get(platform.machine(), platform.machine())
        asset = dist / f"demo_local_{platform.system().lower()}_{arch}"
        contents = b"fixture package content\n"
        asset.write_bytes(contents)
        (dist / "SHA256SUMS").write_text(f"{hashlib.sha256(contents).hexdigest()}  {asset.name}\n")
        (profile / "vars.json").write_text(json.dumps(dict(
            nova_home=str(target), nova_bin_dir=str(target / "bin"), nova_tools_names=["demo"],
            nova_tools_version="local", nova_tools_local_dir=str(dist), github_runner_user=getpass.getuser())))
        (profile / "profile.json").write_text(json.dumps({"play": "install", "minutes": 1}))
        grants.write_text("fixture-ai fleet.install.fixture\n")
        run("apply", "install")
        assert finish("install") == "finished"
        assert (target / "bin/demo").read_bytes() == contents
        asset.write_bytes(b"changed fixture")
        run("apply", "invalid-digest")
        assert finish("invalid-digest") == "failed"
        assert (target / "bin/demo").read_bytes() == contents
        runner = target / "fixture-runner"
        runner.mkdir()
        (profile / "profile.json").write_text(json.dumps({"play": "ci-rules", "minutes": 1}))
        (profile / "vars.json").write_text(json.dumps(dict(
            ci_rules_dirs=[str(runner)], ci_rules_become=False,
            github_runner_ci_limit_seconds=90, github_runner_ci_push_branches=["main", "release/*"])))
        grants.write_text("fixture-ai fleet.ci-rules.fixture\n")
        run("apply", "ci-rules")
        assert finish("ci-rules") == "finished"
        assert (runner / ".nova-ci-rules/push-branches").read_text() == "main release/*\n"
        assert "ACTIONS_RUNNER_HOOK_JOB_STARTED" in (runner / ".env").read_text()
        # Install the release's actual push hook, then exercise it through git's
        # normal pre-push path against an offline bare repository.
        (profile / "profile.json").write_text(json.dumps({"play": "push-guard", "minutes": 1}))
        (profile / "vars.json").write_text(json.dumps(dict(
            nova_home=str(target), nexus_guard_binary=str(config),
            nova_push_guard_people=["owner@example.invalid"], nova_push_guard_markers=["AI-MARKER"])))
        grants.write_text("fixture-ai fleet.push-guard.fixture\n")
        run("apply", "push-guard")
        assert finish("push-guard") == "finished"
        hooks = target / ".config/nova-fleet/git-hooks"
        repo, remote = root / "project", root / "remote.git"
        git_env = {"HOME": str(target), "PATH": "/usr/bin:/bin", "GIT_CONFIG_NOSYSTEM": "1",
                   "GIT_TERMINAL_PROMPT": "0", "GIT_ALLOW_PROTOCOL": "file"}
        def git(cwd, *args, ok=True):
            result = subprocess.run(["git", *args], cwd=cwd, env=git_env, text=True,
                                    capture_output=True, timeout=10)
            assert (result.returncode == 0) == ok, (args, result.stderr)
            return result
        git(root, "init", "--bare", str(remote))
        git(root, "init", "-b", "main", str(repo))
        git(repo, "config", "core.hooksPath", str(hooks))
        git(repo, "config", "user.name", "Fixture")
        git(repo, "config", "user.email", "owner@example.invalid")
        own = repo / ".git/hooks/pre-push"
        # The repository's own hooks never run from the guard's (docs/security.md, "The push guard").
        own.write_text('#!/bin/sh\ncat > .git/fixture-forwarded\n')
        own.chmod(0o755)
        (repo / ".git/hooks/pre-commit").write_text('#!/bin/sh\ntouch .git/fixture-forwarded\n')
        (repo / ".git/hooks/pre-commit").chmod(0o755)
        git(repo, "commit", "--allow-empty", "-m", "plain fixture")
        git(repo, "push", str(remote), "main")
        assert not (repo / ".git/fixture-forwarded").exists()
        assert sorted(p.name for p in hooks.iterdir()) == ["gates", "gates.tsv", "pre-push"]
        before = git(remote, "rev-parse", "refs/heads/main").stdout
        git(repo, "commit", "--allow-empty", "-m", "AI-MARKER")
        rejected = git(repo, "push", str(remote), "main", ok=False)
        assert "nexus refused commit" in rejected.stderr
        assert git(remote, "rev-parse", "refs/heads/main").stdout == before
        assert not (repo / ".git/fixture-forwarded").exists()
        git(repo, "config", "user.email", "fixture-ai@example.invalid")
        git(repo, "commit", "--amend", "--allow-empty", "--no-edit", "--reset-author")
        git(repo, "push", str(remote), "main")
        (profile / "vars.json").write_text(original_vars)
        # An operator may pin inventory rows instead of duplicating host settings.
        (profile/"inventory.yml").unlink()
        def catalog(action,**kwargs):
            p=subprocess.run([config,"mcp-call",store,"fixture-ai"],input=json.dumps(dict(action=action,**kwargs)),capture_output=True,text=True,check=True)
            return p.stdout
        grants.write_text("fixture-ai config.machine.add\nfixture-ai config.machine.set\nfixture-ai fleet.prompt.fixture\n")
        catalog("machine add",name="fixture",fields={"user":"test","roles":"bench"})
        catalog("machine add",name="unselected",fields={"user":"test","roles":"bench"})
        pins=json.loads(catalog("fleet targets"))
        (profile/"profile.json").write_text(json.dumps({"play":"prompt","minutes":1,"approvedHosts":{"fixture":pins["fixture"]}}))
        vars_path=profile/"vars.json"
        variables=json.loads(vars_path.read_text())
        variables.update(ansible_connection="local",ansible_python_interpreter=str(stage/"drivers/fleet/python/bin/python3.13"),ansible_remote_tmp=str(root/"ansible-tmp"))
        vars_path.write_text(json.dumps(variables))
        run("apply","from-catalog")
        assert finish("from-catalog")=="finished"
        assert "unselected" not in (target/".bashrc").read_text()
        catalog("machine set",name="fixture",fields={"address":"192.0.2.20"})
        run("apply","changed-record")
        assert finish("changed-record")=="inventory_changed"
    print(f"Packaged controller loaded {len(verified)} upstream plays. Scoped apply, install checksums, runner hooks, Git push policy, cancellation and ordered plays passed on a disposable login.")

if __name__=="__main__":
    verify(Path(sys.argv[1]).resolve())
