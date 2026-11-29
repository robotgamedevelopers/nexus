"""Exercise the installed reservation helper and its project sandbox with disposable sessions."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

def verify(stage):
    with tempfile.TemporaryDirectory() as t:
        root=Path(t)
        state=root/"state"
        state.mkdir(mode=0o700)
        project=root/"project"
        project.mkdir()
        outside=root/"outside"
        outside.write_text("private fixture")
        grant=state/"tool-grants"
        grant.touch(mode=0o600)
        def start(action,session="1",cwd=project,**args):
            p=subprocess.Popen([stage/"bin/nexus-reserve","mcp-call",state/"reserve"/session,"test-ai",cwd],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
            p.stdin.write(json.dumps(dict(action=action,**args)))
            p.stdin.close()
            return p
        def result(p,ok=True):
            p.wait(timeout=14)
            out,err=p.stdout.read(),p.stderr.read()
            assert (p.returncode==0)==ok,(p.returncode,err,out)
            return json.loads(out) if ok else err
        run=lambda **kw: result(start("run",**kw))
        assert "sandbox.run" in result(start("run",argv=["/bin/pwd"]),False)
        grant.write_text("test-ai sandbox.run\n")
        result(start("sandbox",cwd=root,argv=["/bin/pwd"]),False)
        good=run(argv=["/bin/pwd"])
        assert good["exit"]==0 and str(project) in good["output"]
        blocked=result(start("sandbox",argv=["/bin/cat",str(outside)]))
        assert blocked["exit"]!=0 and "private fixture" not in blocked["output"]
        result(start("run",slots=2,argv=["/bin/true"]),False)
        long=start("run",argv=["/bin/sh","-c","echo ready > ready; sleep 6"])
        def ready():
            deadline=time.monotonic()+5
            while not (project/"ready").exists() and time.monotonic()<deadline:
                time.sleep(.05)
            assert (project/"ready").exists()
        ready()
        assert run(session="2",argv=["/bin/true"])["state"]=="busy"
        assert run(argv=["/bin/true"])["state"]=="busy"
        held=result(start("status"))["your_lease"]
        result(start("release",lease=held["token"]),False)
        grant.write_text("")
        assert "revoked" in result(long,False)
        assert result(start("status"))["available"]==1
        grant.write_text("test-ai sandbox.run\n")
        assert run(session="2",exclusive=True,argv=["/bin/sh","-c","exit 7"])["exit"]==7
        assert "timed out" in result(start("sandbox",seconds=1,argv=["/bin/sleep","10"]),False)
    print("Packaged reservation jobs passed grant checks, isolation, exclusive access, revocation, timeout and exit status.")

if __name__=="__main__":
    verify(Path(sys.argv[1]).resolve())
