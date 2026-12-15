"""Exercise the packaged vault using disposable slots and generated keys."""
import asyncio
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "drivers/rpc"))
from nexus_rpc import broker_tools

def check_fleet(exe, root, job, value):
    # Exercise the same broker, vault binary and remote script as production.
    # The transport runs the receiving shell in a disposable fleet home.
    fleet = root / "fleet-home"
    fleet.mkdir()
    digest = hashlib.sha256(value).hexdigest()
    program = ("import hashlib,os,sys; v=os.environb[b'SHARED']; "
               "os.write(1,v); os.write(2,v); "
               "sys.exit(0 if hashlib.sha256(v).hexdigest()==sys.argv[1] else 90)")
    job.write_text(json.dumps({"fleet": True, "keys": ["SHARED"], "argv": [sys.executable, "-c", program, digest]}))
    calls = []
    async def transport(argv, cwd, timeout, **kwargs):
        calls.append(argv)
        assert value not in os.fsencode(str(argv))
        assert argv[0] in ("/usr/bin/ssh", "/bin/sh")
        with mock.patch.dict(os.environ, {"HOME": str(fleet)}):
            return await broker_tools.run(["/bin/sh", "-c", argv[-1]], cwd, timeout, **kwargs)

    def invoke(ai="fixture", slot="first", **fields):
        binding = (str(exe), str(root / "vault" / ai / slot), str(root))
        args = {"action": "run", "host": "bench", "secret": "SHARED", "vaultJob": "check", **fields}
        with mock.patch.object(broker_tools, "fleet_machines", return_value=[("bench", ""), ("another", ""), ("here", "")]), \
                mock.patch.object(broker_tools, "this_machine", side_effect=lambda host: host == "here"):
            result = asyncio.run(broker_tools.call("nexus_ssh", args, ai=ai, home=str(root), registry=binding,
                                                   runner=transport))
        assert value not in os.fsencode(str(result))
        return result

    result = invoke(timeoutSeconds=10)
    assert not result["isError"] and result["content"][0]["text"].startswith("Exit 0\n"), result
    assert not invoke(host="another")["isError"]
    local = invoke(host="here", timeoutSeconds=0)
    assert not local["isError"], local
    local_job = local["content"][0]["text"].split("Fleet job ")[1].split()[0]
    local_dir = root / "fleet-jobs/fixture/first" / local_job
    assert local_dir.is_dir()
    wait_args = {"action": "wait", "host": "here", "job": local_job, "timeoutSeconds": 10}
    with mock.patch.object(broker_tools, "fleet_machines", return_value=[("here", "")]), \
            mock.patch.object(broker_tools, "this_machine", return_value=True):
        result = asyncio.run(broker_tools.call("nexus_ssh", wait_args, ai="fixture", home=str(root),
                                               registry=(str(exe),str(root/"vault/fixture/first")), runner=transport))
    assert result["content"][0]["text"].startswith("Exit 0\n"), result
    assert invoke(slot="second")["isError"]
    assert invoke(ai="different")["isError"]
    assert invoke(secret="UNLISTED")["isError"]
    assert invoke(account="second")["isError"]
    assert invoke(command="printenv")["isError"]
    count = len(calls)
    assert invoke(host="off-fleet")["isError"] and len(calls) == count
    for record in (fleet / ".nexus-jobs").rglob("*"):
        if record.is_file():
            assert value not in record.read_bytes()
            if record.name == "out":
                assert not record.read_bytes()


def check(bin_dir):
    exe = bin_dir / "nexus-secrets"
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        def invoke(args, data=b"", ok=True):
            proc = subprocess.run([exe, *args], input=data, capture_output=True, env={}, timeout=20)
            assert (proc.returncode == 0) == ok, (args[0], args[-1], proc.stderr)
            return proc.stdout
        def popup(account, action, name=None, value=b"", ai="fixture", ok=True):
            args = ["popup", root, ai, account, action]
            payload = invoke(args + ([name] if name else []), value, ok)
            if ok:
                header, payload = payload.split(b"\n", 1)
                assert header == f"NEXUS-VAULT {len(payload)}".encode()
            return payload
        def mcp(action, ok=True, **args):
            return invoke(["mcp-call", root/"vault/fixture/first"], json.dumps(dict(action=action, **args)).encode(), ok)
        acl = root/"tool-grants"
        acl.touch(mode=0o600)
        acl.write_text("different secrets.init\n")
        mcp("init", False)
        acl.write_text("".join(f"fixture secrets.{verb}\n" for verb in ("init","seat.add","seat.remove","grant","exec.check")))
        mcp("init")
        mcp("init")
        for slot, value in (("first", b"one synthetic fixture"), ("second", b"two synthetic fixture")):
            popup(slot, "set", "SHARED", value)
            assert popup(slot, "names") == b"SHARED"
            assert popup(slot, "show", "SHARED") == value
        assert popup("first", "show", "SHARED") == b"one synthetic fixture"
        assert popup("first", "names", ai="different") == b""
        assert mcp("names") == b"SHARED"
        mcp("names", False, account="second")
        mcp("show", False, name="SHARED")
        assert b"/secrets set NEW" in mcp("set", name="NEW")
        assert b"NEW" not in mcp("names")
        key = root/"recipient.key"
        cmd = bin_dir/"nexus-age-keygen"
        subprocess.run([cmd, "-pq", "-o", key], capture_output=True, check=True)  # the vault is post-quantum: a classic seat key is refused as mixed
        public = subprocess.run([cmd, "-y", key], check=True, capture_output=True).stdout.decode().strip()
        mcp("seat add", seat="unused", publicKey=public)
        mcp("seat remove", seat="unused")
        assert b"unused" not in mcp("seat list")
        mcp("seat add", seat="recipient", publicKey=public)
        assert b"recipient" in mcp("seat list")
        mcp("grant", seat="recipient", publicKey=public, names=["SHARED"])
        # Upstream preserves the grant ledger until the operator retires it.
        mcp("seat remove", False, seat="recipient")
        mcp("seat remove", False, seat="owner")
        job = root/"vault-jobs/fixture/first/check.json"
        # Each directory the job is read through is the login's own and writable by no one else (runJob refuses
        # otherwise), made so whatever the umask: mkdir's parents=True gives the parents the umask's mode, and a
        # login's umask of 002 left vault-jobs and vault-jobs/fixture group-writable (hetzner1: "vault operation failed").
        for part in (root/"vault-jobs", root/"vault-jobs/fixture", job.parent):
            part.mkdir(mode=0o700, exist_ok=True)
            part.chmod(0o700)
        job.touch(mode=0o600)
        job.write_text(json.dumps({"argv":["/bin/sh","-c","test \"$SHARED\" = \"one synthetic fixture\" && echo \"$SHARED\""],"keys":["SHARED"]}))
        assert mcp("exec", name="check") == b"Done."
        check_fleet(exe, root, job, b"one synthetic fixture")
        mcp("exec", False, name="check")  # a fleet record cannot execute locally
        acl.write_text("different secrets.exec.check\n")
        mcp("exec", False, name="check")
        popup("../first", "names", ok=False)
        for path in (root/"vault").rglob("*"):
            if path.is_file():
                data = path.read_bytes()
                assert b"one synthetic fixture" not in data and b"two synthetic fixture" not in data
    print("Packaged vault passed isolation, encryption, permissions, seats, grant and approved job checks.")

if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
