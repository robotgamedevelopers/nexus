import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


class WakeWalk(unittest.TestCase):
    """wake_walk.py, the trace models/RpcWakeTrace.tla checks (the nightly's tlc_rpc_wake_trace_*), runs and is a pure
    function of its arguments: the same seed writes the same trace, and the walk reaches the wake's steps."""

    def walk(self, folder, name, *args, seed=1):
        out = Path(folder) / name
        done = subprocess.run([sys.executable, "wake_walk.py", str(seed), "400", str(out), *args], cwd=HERE,
                              capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return out.read_text(), json.loads(done.stdout)

    def test_the_same_seed_writes_the_same_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            first, summary = self.walk(folder, "a.tla")
            second, _ = self.walk(folder, "b.tla")
            self.assertEqual(first, second)
            self.assertTrue(first.startswith("-" * 26 + " MODULE RpcWakeTraceData "))
            for step in ("spawn", "finish", "turn-end", "turn-refused", "recover", "wake", "dread", "sread", "stop"):
                self.assertGreater(summary["steps"].get(step, 0), 0, (step, summary))

    def test_a_fault_changes_the_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            good, _ = self.walk(folder, "a.tla")
            for fault in ("running-only", "reap", "refusal-reaps", "recover-ends"):
                bad, _ = self.walk(folder, f"{fault}.tla", f"--faulty-{fault}")
                self.assertNotEqual(good, bad, fault)
            # Seed 5 takes a wake with friend notes ready while the driver holds results (seed 1 does not).
            good, _ = self.walk(folder, "good-5.tla", seed=5)
            bad, _ = self.walk(folder, "repeat-notes-5.tla", "--faulty-repeat-notes", seed=5)
            self.assertNotEqual(good, bad, "repeat-notes")


if __name__ == "__main__":
    unittest.main()
