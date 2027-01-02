"""The health check's look at an AI's directory held, as macOS holds one while any program's privacy dialog for that
volume waits for a person (Studio, 2027-01-01: held on the server's own loop, it kept the server from answering for ten
minutes). A real nexus-server, its looks held from its start by a file (server/test_seams.h NEXUS_TEST_LOOK_HOLD): it
says it serves and a window links and sends; past the look's deadline the AI is unknown, with why, never not ready; and
once the look is let go the AI is checked again by itself.

    look_held_functional.py <nexus-server> <fake driver> <merge_probe> <socket temp dir>
"""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from merge_functional import Nexus, read  # noqa: E402

# The line each check's verdict leaves in the server's log.
FOUND = r"nexus-server: health: ada \S+"


def run(n):
    hold = n.home / "hold-look"
    hold.touch()
    n.env["NEXUS_TEST_LOOK_HOLD"] = str(hold)
    n.start()       # a window links: with the look on the server's loop, it never did
    status = subprocess.run([n.binary, "status"], env=n.env, capture_output=True, text=True, timeout=5)
    assert "SERVING" in status.stdout, status.stdout + status.stderr
    session = n.create("ada")
    n.send(session, "/info")
    n.until(lambda: any("**Session info**" in e["t"] for s in n.sessions() for e in s["entries"]), "an answer")
    log = n.home / "server-output"
    n.until(lambda: "did not open within" in read(log), "the look timed out", 30)
    said = [line for line in read(log).splitlines() if "did not open within" in line]
    assert any("ada" in line for line in said), said
    assert "not ready" not in read(log), read(log)
    at = len(read(log))
    hold.unlink()
    # Well before the recheck of an AI unknown (fifteen minutes): its look came back, so it is checked again.
    n.until(lambda: re.search(FOUND, read(log)[at:]), "ada checked again once its directory opened")
    for held in ("did not open within", "still waiting for it to open"):
        assert held not in read(log)[at:], read(log)[at:]


def main():
    binary, driver, probe, temp = sys.argv[1:5]
    os.makedirs(temp, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="look-", dir=temp) as directory:
        n = Nexus(Path(directory), binary, driver, probe)
        try:
            run(n)
        finally:
            (n.home / "hold-look").unlink(missing_ok=True)
            n.stop()
    print("look_held_functional: ok")


if __name__ == "__main__":
    main()
