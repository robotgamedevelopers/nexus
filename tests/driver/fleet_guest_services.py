"""Exercise the packaged services play on an offline, disposable systemd guest."""
import argparse
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time


def verify(stage):
    # This fixture installs a system unit and starts it. Require the dedicated
    # guest, its disposable marker, and loopback-only networking before doing so.
    marker = Path("/run/nexus-disposable-fleet")
    if not (os.geteuid() == 0 and socket.gethostname() == "nexus-fixture"
            and marker.is_file() and marker.read_text() == "offline fixture\n"
            and sorted(p.name for p in Path("/sys/class/net").iterdir()) == ["lo"]):
        raise SystemExit("requires the dedicated disposable offline nexus VM")
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        store = root / "fleet-config"
        profile = store / "profiles/services"
        store.mkdir(mode=0o700)
        profile.mkdir(parents=True)
        grants = root / "tool-grants"
        grants.write_text("fixture-ai config.machine.add\nfixture-ai config.service.add\n"
                          "fixture-ai fleet.services.services\n")
        grants.chmod(0o600)
        def call(action, **params):
            result = subprocess.run([stage / "bin/nexus-config", "mcp-call", store, "fixture-ai",
                                     root, "1.fixture"], input=json.dumps(dict(action=action, **params)),
                                    capture_output=True, text=True, timeout=15)
            assert result.returncode == 0, (action, result.stderr)
            return result.stdout
        call("machine add", name="vm", fields={"user":"root","os":"linux","roles":"services"})
        receipt = root / "unit-ran"
        program = root / "fixture-service"
        program.write_text('#!/bin/sh\ntouch "$1" || exit 1\nexec /bin/sleep 120\n')
        program.chmod(0o700)
        call("service add", name="qualification", fields={"machine":"vm", "enabled":"true", "keepalive":"true",
             "argv":json.dumps([str(program), str(receipt)])})
        pins = json.loads(call("fleet targets"))
        (profile / "profile.json").write_text(json.dumps({"play":"services", "minutes":2,
                                                        "approvedHosts":{"vm":pins["vm"]}}))
        (profile / "vars.json").write_text(json.dumps({"ansible_connection":"local",
            "ansible_python_interpreter":str(stage / "drivers/fleet/python/bin/python3.13"),
            "nova_systemd_scope":"system", "nova_home":str(root), "nova_service_only":["qualification"]}))
        request = {"name":"services","runId":"units"}
        call("fleet apply", **request)
        deadline = time.monotonic() + 125
        while time.monotonic() < deadline:
            state = json.loads(call("fleet status", **request))["state"]
            if state not in {"starting","running"}:
                break
            time.sleep(0.3)
        assert state == "finished", state
        unit = Path("/etc/systemd/system/nova-service-qualification.service")
        assert unit.is_file() and str(receipt) in unit.read_text()
        assert receipt.exists(), "systemd never ran the fixture command"
        subprocess.run(["systemctl", "stop", unit.name], check=True, timeout=10)
        print("Native fleet inventory produced a real systemd unit and the guest ran the fixture command.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", type=Path)
    verify(parser.parse_args().stage.resolve())
