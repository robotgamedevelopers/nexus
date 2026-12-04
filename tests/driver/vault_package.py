"""Exercise the packaged vault using disposable slots and generated keys."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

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
