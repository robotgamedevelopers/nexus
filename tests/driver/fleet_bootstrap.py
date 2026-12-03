"""Run the real release installer and nexus server in a disposable login.

Substitute only the login service manager so this test never installs a host
service. fleet_guest_bootstrap exercises the actual manager inside its VM.
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
from types import SimpleNamespace
from unittest.mock import patch


def verify(stage):
    path = stage / "drivers/fleet/plays/nexus_bootstrap.py"
    spec = importlib.util.spec_from_file_location("bootstrap", path)
    bootstrap = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bootstrap)
    with tempfile.TemporaryDirectory() as t:
        root = Path(t)
        home = root / "home"
        home.mkdir()
        release = root / "release"
        (release / "bin").mkdir(parents=True)
        (release / "drivers").mkdir()
        exe = release / "bin/nexus-server"
        shutil.copy2(stage / "bin/nexus-server", exe)
        shutil.copy2(stage / "formats", release / "formats")
        (release / "drivers/fixture").write_text("isolated server test\n")
        build = subprocess.check_output([exe, "builds", "hash", release], text=True).strip()
        archive = root / "release.tar.gz"
        with tarfile.open(archive, "w:gz") as tar:
            tar.add(release, arcname=".")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        evidence = f"nexus-test-evidence 1\ntree {build}\nresult pass\nrun fixture release health\n"
        running = []
        def supervisor(binary, user_home, state):
            assert user_home == home and state == home / ".nexus/server"
            if not running:
                running.append(subprocess.Popen([binary, "supervise", "--dir", state], env={
                    "HOME":str(home), "PATH":"/usr/bin:/bin"}, start_new_session=True,
                    stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        def attempt(key, pin, proof):
            transfer = root / key
            transfer.mkdir()
            os.link(archive, transfer / archive.name)
            (transfer / "release.evidence").write_text(proof)
            bootstrap.install(transfer, pin)

        state = home / ".nexus/server"
        with patch.object(bootstrap.pwd, "getpwuid", return_value=SimpleNamespace(pw_dir=str(home))), \
             patch.object(bootstrap, "activate", side_effect=supervisor), patch.dict(os.environ, HOME=str(home)):
            try:
                try:
                    attempt("wrong-archive", "0"*64, evidence)
                    raise AssertionError("accepted wrong archive digest")
                except ValueError:
                    pass
                assert not state.exists()
                try:
                    attempt("wrong-evidence", digest, evidence.replace(build, "1"*64))
                    raise AssertionError("accepted unrelated evidence")
                except subprocess.CalledProcessError:
                    pass
                assert not running and not (state / "current/bin/nexus-server").exists()
                attempt("first", digest, evidence)
                attempt("retry", digest, evidence)
                status = subprocess.check_output([exe, "status", "--dir", state], text=True)
                assert f"build {build}" in status and len(running) == 1
            finally:
                for proc in running:
                    if proc.poll() is None:
                        os.killpg(proc.pid, signal.SIGTERM)
                    try:
                        proc.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        os.killpg(proc.pid, signal.SIGKILL)
                        proc.wait()
    print("A real nexus server served the pinned release. Retry, wrong digest and unrelated test evidence passed.")


if __name__ == "__main__":
    verify(Path(sys.argv[1]).resolve())
