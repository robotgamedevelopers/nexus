"""Exercise the installed play planner using only packaged inventory and no network targets."""
import concurrent.futures
import json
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
        (profile/"profile.json").write_text(json.dumps({"Play":"up","Steps":["prompt","prompt"],"Minutes":1}))
        grants.write_text("fixture-ai fleet.up.fixture\n")
        run("apply","sequence",ok=False)
        grants.write_text("fixture-ai fleet.up.fixture\nfixture-ai fleet.prompt.fixture\n")
        run("apply","sequence")
        assert finish("sequence")=="finished"
        assert (target/".bashrc").read_text().count("# BEGIN nova-fleet")==1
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
    print(f"Packaged controller loaded {len(verified)} upstream plays. Scoped apply, retries, cancellation, revocation and ordered plays passed on a disposable login.")

if __name__=="__main__":
    verify(Path(sys.argv[1]).resolve())
