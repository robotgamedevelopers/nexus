"""Verify fleet up and its real systemd login service in the offline Linux fixture."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import time


def verify(stage, target_release):
    marker = Path("/run/nexus-disposable-fleet")
    if (os.geteuid() == 0 or socket.gethostname() != "nexus-fixture"
            or not marker.is_file() or marker.read_text() != "offline fixture\n"
            or sorted(p.name for p in Path("/sys/class/net").iterdir()) != ["lo"]):
        raise SystemExit("requires the disposable unprivileged VM login")
    exe = target_release / "bin/nexus-server"
    state = Path.home() / ".nexus/server"
    assert not (state / "current").exists(), "use a fresh fixture login"
    with tempfile.TemporaryDirectory() as t:
        root = Path(t)
        store = root / "fleet-config"
        store.mkdir(mode=0o700)
        profile = store / "profiles/enroll"
        profile.mkdir(parents=True)
        grants = root / "tool-grants"
        grants.touch(mode=0o600)
        build = subprocess.check_output([exe, "builds", "hash", target_release], text=True).strip()
        # First check that the supplied Linux server can serve the release in a
        # temporary home. Use that test's tree hash in the placement evidence.
        candidate = root / "candidate"
        candidate.mkdir()
        child = subprocess.Popen([exe, "serve", "--dir", candidate], env={**os.environ,"HOME":str(root)},
                                 stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        try:
            deadline = time.monotonic()+15
            while time.monotonic() < deadline:
                check = subprocess.run([exe, "status", "--dir", candidate], capture_output=True, text=True)
                if check.returncode == 0 and "SERVING" in check.stdout.splitlines():
                    break
                if child.poll() is not None:
                    raise AssertionError(f"candidate exited before serving: {child.stderr.read()}")
                time.sleep(.1)
            else:
                raise AssertionError("candidate never served")
        finally:
            child.terminate()
            child.wait(timeout=10)
        receipt = f"nexus-test-evidence 1\ntree {build}\nresult pass\nrun isolated guest server health\n"
        (profile / "release.evidence").write_text(receipt)
        archive = profile / "release.tar.gz"
        with tarfile.open(archive, "w:gz") as packed:
            packed.add(target_release, arcname=".")
        with archive.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        (profile / "profile.json").write_text(json.dumps({"play":"up","minutes":5,"releaseSHA256":digest}))
        (profile / "inventory.yml").write_text(json.dumps({"all":{"hosts":{"fresh-login":{
            "ansible_connection":"local","ansible_python_interpreter":str(stage/"drivers/fleet/python/bin/python3.13")}}}}))
        def call(action, key, ok=True):
            result = subprocess.run([stage / "bin/nexus-config", "mcp-call", store, "fixture-ai", root, "1.fixture"],
                                    input=json.dumps({"action":"fleet "+action,"name":"enroll","runId":key}),
                                    capture_output=True, text=True, timeout=15)
            assert (result.returncode == 0) == ok, (action, result.stderr)
            return json.loads(result.stdout)["state"] if ok else None
        call("apply", "first", ok=False)
        grants.write_text("fixture-ai fleet.up.enroll\n")
        for key in ("first","second"):
            call("apply", key)
            deadline = time.monotonic()+270
            while time.monotonic() < deadline:
                result = call("status", key)
                if result not in {"starting","running"}:
                    break
                time.sleep(.25)
            assert result == "finished", (key, result)
            status = subprocess.check_output([state / "current/bin/nexus-server","status","--dir",state],text=True)
            assert "build "+build in status.splitlines()
        assert (Path.home() / ".config/systemd/user/nexus-server.service").is_file()
        installed = state / "current/bin"
        schema = subprocess.check_output([installed / "nexus-config", "schema"], text=True)
        assert "CREATE TABLE" in schema
        check = subprocess.run([installed / "nexus-tools", "mcp-call"], input=json.dumps({
            "action":"check","tool":"fleet"}), text=True, capture_output=True, check=True)
        assert "2.21.6" in check.stdout
        for forbidden in ("postgresql","redis-server","nova-tools"):
            assert shutil.which(forbidden) is None, forbidden
    print("nexus-only enrollment and repeat enrollment served the approved Linux release under systemd.")


if __name__ == "__main__":
    verify(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
