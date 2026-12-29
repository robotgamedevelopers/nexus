"""Install by starting a different executable against the same application home."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile


def run(old, new, repo, scenario, mode, seed):
    with tempfile.TemporaryDirectory(prefix="nexus-quit-update-") as tmp:
        state = Path(tmp) / 'state'
        state.mkdir()
        env = dict(os.environ, HOME=tmp, TMPDIR=tmp, XDG_CONFIG_HOME=str(state / 'config'))
        failed = []
        # Carry ordinary work across both changes. The last launch watches for late replays.
        for i, program in enumerate([old, new, old]):
            phase = f"{scenario}-{mode}-{i}"
            result = subprocess.run([program, repo, state, seed, phase], cwd=tmp, env=env, check=False)
            expected = -signal.SIGKILL if mode == 'kill' and i < 2 else 0
            if result.returncode != expected:
                raise RuntimeError(f"{phase} exited {result.returncode}, expected {expected}")
            report = state / f'report{i}'
            if int(report.read_text()):
                failed.append(phase)
        if failed:
            raise SystemExit(f"Failed {scenario} {mode} {seed} at {failed}")


if __name__ == '__main__':
    run(*sys.argv[1:])
