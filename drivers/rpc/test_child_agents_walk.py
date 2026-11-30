import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


class ChildAgentsWalk(unittest.TestCase):
    """child_agents_walk.py, the trace models/RpcChildAgentsTrace.tla checks (tlc_rpc_child_agents_trace_*), runs and is
    a pure function of its arguments: the same seed writes the same trace, each seed's harness reaches every step the
    model's properties are about (a start, an end reported and one never reported, the turn's end however it ends, a
    kept host and its release, the driver's crash), and each planted fault changes the trace."""

    def walk(self, folder, name, seed, *args):
        out = Path(folder) / name
        done = subprocess.run([sys.executable, "child_agents_walk.py", str(seed), "600", str(out), *args], cwd=HERE,
                              capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return out.read_text(), json.loads(done.stdout)

    def test_the_same_seed_writes_the_same_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            first, summary = self.walk(folder, "a.tla", 1)
            second, _ = self.walk(folder, "b.tla", 1)
            self.assertEqual(first, second)
            self.assertTrue(first.startswith("-" * 23 + " MODULE RpcChildAgentsTraceData "))
            self.assertEqual(summary["harness"], "codex")

    def test_each_harness_reaches_every_step(self):
        common = ("send", "start", "finish-untold", "complete", "read", "end", "fail", "serve", "crash", "restart")
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            for seed, harness in ((1, "codex"), (2, "grok"), (3, "muse"), (4, "antigravity")):
                trace, summary = self.walk(folder, f"{harness}.tla", seed)
                self.assertEqual(summary["harness"], harness)
                steps = common + (("release", "finish-told") if harness != "antigravity" else ())
                for step in steps:
                    self.assertGreater(summary["steps"].get(step, 0), 0, (harness, step, summary))
                self.assertIn(f"TraceKeeps == {'FALSE' if harness == 'antigravity' else 'TRUE'}", trace)
                self.assertEqual("keep |-> TRUE" in trace, harness != "antigravity", harness)

    def test_a_fault_changes_the_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            good, _ = self.walk(folder, "a.tla", 1)
            for fault in ("zero-on-success", "blind"):
                bad, _ = self.walk(folder, f"{fault}.tla", 1, f"--faulty-{fault}")
                self.assertNotEqual(good, bad, fault)


if __name__ == "__main__":
    unittest.main()
