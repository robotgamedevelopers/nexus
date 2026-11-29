"""Exercise the installed play planner using only packaged inventory and no network targets."""
import concurrent.futures
import json
from pathlib import Path
import subprocess
import sys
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
    print(f"Packaged controller loaded {len(verified)} upstream plays against the synthetic inventory.")

if __name__=="__main__":
    verify(Path(sys.argv[1]).resolve())
