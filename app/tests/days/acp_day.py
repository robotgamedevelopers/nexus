"""Run with absolute paths to app_engine_days_test and the source root."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(seed, seat):
    good = True
    with tempfile.TemporaryDirectory(prefix="settings-day-") as temp:
        state = Path(temp, "state")
        state.mkdir()
        (state / (seat + ".settings")).touch()
        env = dict(os.environ, HOME=temp, TMPDIR=temp, XDG_CONFIG_HOME=str(state / "config"))
        for phase in ("limit", "limit-after"):
            proc = subprocess.run([sys.argv[1], sys.argv[2], state, str(seed), phase],
                                  cwd=temp, env=env, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True, timeout=90)
            lines = proc.stdout.splitlines()
            for line in lines:
                if line.startswith(("PASS ", "FAIL ", "ACP ", "EXCEPTION ", "STATE ", "SEND ")):
                    print(line, flush=True)
            if proc.returncode or not any(line.startswith("ACP " + seat) for line in lines):
                good = False
                if not any(line.startswith("ACP ") for line in lines):
                    break
        log = state / (seat + ".io")
        if log.exists():
            for line in log.read_text().splitlines():
                if line.startswith(("SET ", "EFFECTIVE ", "SPAWN ")):
                    print(seat, line)
    return good


results = [run(401, "grok"), run(402, "antigravity")]
sys.exit(0 if all(results) else 1)
