"""Start the actual desktop listener and render its snapshot in the Mac bundle."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def check(engine, repo, app, root):
    state, client, pair = root / "server", root / "client", root / "pair"
    config = state / "nexus-config"
    command = [engine, "desktop-server", "--repo-root", repo, "--ready-file", pair,
               "--state-dir", state, "--max-ms", "45000", "--port", "0"]
    session = ["--desktop-session", "1"]
    for invalid in ([], session + ["--text-session", "1"], session + ["--port", "65536"],
                    session + ["--print-connect"], session + ["--max-ms", "1s"]):
        result = subprocess.run(command + invalid, timeout=5, stdout=subprocess.DEVNULL)
        if result.returncode != 2 or state.exists() or pair.exists():
            raise RuntimeError("invalid arguments reached desktop startup")

    for directory in (client, config, state / "work/alpha", state / "accounts/fixture"):
        directory.mkdir(parents=True)
    binary = config / "claude"
    binary.write_text("#!/bin/sh\nexit 1\n")
    binary.chmod(0o700)
    fixtures = {
        "accounts.json": {"version": 3, "owner": "pat", "accounts": [
            {"name": "fixture", "provider": "claude", "billing": "subscription"}]},
        "ais.json": {"version": 2, "ais": [
            {"name": "alpha", "accounts": ["fixture"], "admin": True}]},
        "driver-launch.json": {"version": 1, "binaries": {"claude": str(binary)}},
    }
    for name, data in fixtures.items():
        (config / name).write_text(json.dumps(data))
    with subprocess.Popen(command + session, stdout=subprocess.DEVNULL) as server:
        try:
            deadline = time.monotonic() + 12
            while not pair.is_file():
                if server.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("desktop listener failed to start")
                time.sleep(0.05)
            if pair.stat().st_mode & 0o077 or (state / "link.key").exists():
                raise RuntimeError("expected a private, separate desktop pairing")
            if app:
                output = subprocess.check_output(
                    [app, "--remote-window", "--headless", "--once", "--state-dir", client,
                     "--repo-root", repo, "--connect-file", pair, "--fold-peer-talk"],
                    text=True, timeout=35)
                if "remote window ok: SSP snapshot and IOSurface 960x600" not in output:
                    raise RuntimeError("remote frame missing")
                if server.poll() is not None:
                    raise RuntimeError("closing the desktop stopped the server")
        finally:
            if server.poll() is None:
                server.terminate()
                try:
                    server.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    server.kill()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        check(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) == 4 else None, Path(directory))
