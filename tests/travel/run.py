"""Run from the checkout with python3 tests/travel/run.py /path/to/nexus-engine.

Uses the existing synthetic loopback trip fixture. Go and the gateway module
dependencies must already be installed. A skipped engine test fails this run.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()
    engine = args.engine.resolve()
    if not engine.is_file() or not os.access(engine, os.X_OK):
        parser.error("engine must name an executable file")
    if args.repeat < 1:
        parser.error("--repeat must be positive")

    gateway = Path(__file__).resolve().parents[2] / "gateway"
    env = dict(os.environ, NEXUS_TEST_ENGINE=str(engine), GOPROXY="off",
               GOTOOLCHAIN="local", GOWORK="off")
    for attempt in range(1, args.repeat + 1):
        print(f"Loopback trip {attempt}/{args.repeat}", flush=True)
        result = subprocess.run(
            ["go", "test", "-json", "-timeout=90s", "-count=1", "-run", "^TestEngine$", "."],
            cwd=gateway, env=env, stdout=subprocess.PIPE, text=True,
        )
        passed = False
        skipped = False
        for line in result.stdout.splitlines():
            event = json.loads(line)
            if "Output" in event:
                sys.stdout.write(event["Output"])
            if event.get("Test") == "TestEngine" and event["Action"] == "pass":
                passed = True
            if event["Action"] == "skip":
                skipped = True
        if result.returncode or skipped or not passed:
            sys.exit("Trip failed, skipped or missing. Check the engine and Go fixture.")


if __name__ == "__main__":
    main()
