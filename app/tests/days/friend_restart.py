"""Run app_tool_day with an admin, a working friend, and a third AI sending mail."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

screenshot = runpy.run_path(str(Path(__file__).with_name("pictures.py")))["screenshot"]
binary, root = (Path(p).resolve() for p in sys.argv[1:3])


def run(pair):
    seed, seat = pair
    with tempfile.TemporaryDirectory(prefix="day-restart-") as temp:
        state = Path(temp, "state")
        state.mkdir()
        (state / (seat + ".png")).write_bytes(screenshot(3292, 1176, b"\x20\x40\xc0"))
        env = dict(HOME=temp, TMPDIR=temp, PATH=temp, LANG="C", XDG_CONFIG_HOME=str(state / "config"))
        for phase in ("first", "after"):
            p = subprocess.run([binary, root, state, str(seed), phase], cwd=temp, env=env,
                               text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
            lines = p.stdout.splitlines()
            for line in lines:
                if line.startswith(("BOUNDARY ", "PASS ", "FAIL ", "ADMIN ", "EXCEPTION", "SCENE ", "STATE ")):
                    print(seed, line, flush=True)
            if p.returncode or not any(line.startswith("SCENE " + seat) for line in lines):
                print("STOPPED", seed, seat, phase, p.returncode, flush=True)
                return False
        return True


with ThreadPoolExecutor(3) as pool:
    checks = list(pool.map(run, enumerate(["claude", "codex", "antigravity", "grok", "muse", "claude", "claude"], 311)))
print("FRIENDS", sum(checks), "of", len(checks))
sys.exit(int(not all(checks)))
