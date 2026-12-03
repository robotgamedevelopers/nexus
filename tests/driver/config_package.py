"""Run every config operation on disposable state using the shipped helper."""
import concurrent.futures
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

def check(binary):
    # The fleet's bench logins run with umask 0002 (a group of one's own), CI's runners with 0022: run as a bench
    # does, so a file this test writes with the default mode is group-writable here too.
    os.umask(0o002)
    fixtures = {
        "machine": ("bench", {"user":"tester","os":"darwin"}),
        "service": ("build", {"machine":"bench","keepalive":"true","argv":'["/bin/true"]'}),
        "harness": ("claude", {"display_name":"Claude"}),
        "friend": ("rowan", {"harness":"claude"}),
        "provider": ("p1", {"url":"https://example.invalid","api":"openai"}),
        "model": ("p1/m", {}),
        "rented": ("box", {"provider":"latitude","purpose":"fixture","rented_by":"fixture","rented_at":"2026-11-13T00:00:00Z"}),
    }
    updates={"machine":{"note":"updated"},"service":{"seat":"bench"},"harness":{"display_name":"Updated"},"friend":{"model":"updated"},"provider":{"url":"https://new.example.invalid"},"model":{"note":"updated"},"rented":{"purpose":"updated"}}
    with tempfile.TemporaryDirectory() as temp:
        root=Path(temp)
        grants=root/"tool-grants"
        grants.touch(mode=0o600)
        def call(action, ok=True, **kwargs):
            p=subprocess.run([binary,"mcp-call",root/"fleet-config","tester"],input=json.dumps(dict(action=action,**kwargs)),capture_output=True,text=True,timeout=12)
            assert (p.returncode==0)==ok,(action,p.stderr)
            return p.stdout
        project=root/"project"
        project.mkdir()
        def git(*args):
            return subprocess.run(["git","-c","user.name=Fixture","-c","user.email=fixture@example.invalid","-c","commit.gpgsign=false",*args],cwd=project,check=True,capture_output=True,text=True).stdout.strip()
        git("init")
        git("commit","--allow-empty","-m","First")
        first=git("rev-parse","HEAD")
        git("commit","--allow-empty","-m","Second","-m","Test AI marker")
        def guard(rev):
            return subprocess.run([binary,"mcp-call",root/"fleet-config","tester",project],input=json.dumps({"action":"fleet commit-guard","name":rev}),capture_output=True,text=True)
        assert guard("HEAD").returncode
        rules=root/"fleet-config"/"commit-guard"
        rules.write_text("person fixture@example.invalid\nmarker test ai marker\n")
        # The guard refuses rules anyone but their owner can change (tools/config/guard.go readGuardRules).
        assert "invalid commit-guard rules file" in guard(first).stderr
        rules.chmod(0o644)
        assert json.loads(guard(first).stdout)=={"ok":True,"checked":1,"refused":[]}
        assert json.loads(guard(first+"..HEAD").stdout)=={"ok":False,"checked":1,"refused":[git("rev-parse","HEAD")]}
        assert guard("--all").returncode and guard("../other").returncode
        grants.write_text("other config.machine.add\n")
        call("machine add",False,name="bench",fields={"user":"tester"})
        grants.write_text("".join(f"tester config.{kind}.{op}\n" for kind in fixtures for op in ("add","set","remove")))
        call("machine add",False,name="bench",fields={"user":"tester","actor":"someone"})
        call("machine add",name="dry",fields={"user":"tester"},dryRun=True)
        call("machine show",False,name="dry")
        for kind,(name,fields) in fixtures.items():
            call(kind+" add",name=name,fields=fields)
            assert name in call(kind+" list")
            assert name in call(kind+" show",name=name)
            call(kind+" set",name=name,fields=updates[kind])
        report=json.loads(call("fleet rented"))
        assert report["total"]["Machines"]==1 and report["total"]["Unknown"]==1
        call("rented set",name="box",fields={"price":"1.25","price_from":"provider","return_by":"2026-11-14T00:00:00Z"})
        report=json.loads(call("fleet rented"))
        assert report["total"]["Rate"]==1.25 and report["machines"][0]["Name"]=="box"
        assert report["total"]["Cost"]==report["machines"][0]["Cost"]
        assert report["total"]["Unknown"]==0
        assert "bench" in call("inventory")
        assert "tester" in call("history",kind="machine",name="bench")
        snapshot=json.loads(call("friend watch"))
        assert snapshot["directory"]["friends"]["rowan"]["display_name"]=="Updated"
        with concurrent.futures.ThreadPoolExecutor() as pool:
            future=pool.submit(call,"friend watch",after=snapshot["cursor"],waitSeconds=3)
            call("friend set",name="rowan",fields={"model":"next"})
            assert json.loads(future.result())["directory"]["friends"]["rowan"]["model"]=="next"
            list(pool.map(lambda i: call("machine add",name=f"node-{i}",fields={"user":"tester"}),range(4)))
        call("machine remove",False,name="bench")
        for kind in reversed(fixtures):
            call(kind+" remove",name=fixtures[kind][0],reason="fixture cleanup")
        grants.write_text("")
        call("machine remove",False,name="node-0")
        assert all(f"node-{i}" in call("machine list") for i in range(4))
    print("Fleet config matrix passed for seven record types, revisions, isolation of grants, watch and inventory.")

if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
