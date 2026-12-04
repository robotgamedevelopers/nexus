import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


class ToolLinkWalk(unittest.TestCase):
    """tool_link_walk.py, the trace models/ToolLinkTrace.tla checks (tlc_rpc_tool_link_trace_*), runs and is a pure
    function of its arguments: the same seed writes the same trace, the walks reach every step, and a fault changes
    the trace."""

    def walk(self, folder, name, seed, *args):
        out = Path(folder) / name
        done = subprocess.run([sys.executable, "tool_link_walk.py", str(seed), "150", str(out), *args], cwd=HERE,
                              capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return out.read_text(), json.loads(done.stdout)

    def test_the_same_seed_writes_the_same_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            first, _ = self.walk(folder, "a.tla", 1)
            second, _ = self.walk(folder, "b.tla", 1)
            self.assertEqual(first, second)
            self.assertTrue(first.startswith("-" * 24 + " MODULE ToolLinkTraceData "))
            seen = {}
            for seed in (1, 2, 3, 4):
                for step, n in self.walk(folder, f"{seed}.tla", seed)[1]["steps"].items():
                    seen[step] = seen.get(step, 0) + n
            for step in ("forfeit", "close", "hear", "drop", "take", "read", "turn"):
                self.assertGreater(seen.get(step, 0), 0, (step, seen))

    def test_a_fault_changes_the_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            good, _ = self.walk(folder, "a.tla", 1)
            for fault in ("deaf", "stale", "silent"):
                bad, _ = self.walk(folder, f"{fault}.tla", 1, f"--faulty-{fault}")
                self.assertNotEqual(good, bad, fault)


if __name__ == "__main__":
    unittest.main()
