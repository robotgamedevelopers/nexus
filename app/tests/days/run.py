"""Run one synthetic desktop day, including a real process cut and a cold open."""

import argparse
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile


def run(binary, repo, seed):
    with tempfile.TemporaryDirectory(prefix=f"nexus-day-{seed}-") as temp:
        root = Path(temp)
        state = root / "state"
        state.mkdir()
        env = dict(os.environ, HOME=temp, TMPDIR=temp, XDG_CONFIG_HOME=str(root / "config"))

        def phase(which):
            # Inherit the test's output. CTest prints the seed and last action on failure.
            return subprocess.run(
                [binary, repo, state, str(seed), which], cwd=root, env=env,
                check=False,
            ).returncode

        print(f"Desktop day {seed}", flush=True)
        status = phase("first")
        if status != -signal.SIGKILL or not (state / "seq").is_file():
            raise RuntimeError(f"Seed {seed} did not reach its planned cut (exit {status})")
        status = phase("after")
        if status:
            raise RuntimeError(f"Seed {seed} failed after reopening (exit {status})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("repo", type=Path)
    parser.add_argument("seeds", nargs="+", type=int)
    args = parser.parse_args()
    failed = []
    for seed in args.seeds:
        try:
            run(args.binary.resolve(), args.repo.resolve(), seed)
        except RuntimeError as error:
            print(f"FAIL seed {seed}: {error}", file=sys.stderr, flush=True)
            failed.append(seed)
    if failed:
        raise SystemExit(f"Failed seeds {failed}")
