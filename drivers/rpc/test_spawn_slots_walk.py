import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


class SpawnSlotsWalk(unittest.TestCase):
    """spawn_slots_walk.py, the trace models/SpawnSlotsTrace.tla checks (tlc_rpc_spawn_slots_trace_*), runs and is a pure
    function of its arguments: the same seed writes the same trace, the walks reach every step, and a fault changes
    the trace."""

    def walk(self, folder, name, seed, *args):
        out = Path(folder) / name
        done = subprocess.run([sys.executable, "spawn_slots_walk.py", str(seed), "150", str(out), *args], cwd=HERE,
                              capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return out.read_text(), json.loads(done.stdout)

    def test_the_same_seed_writes_the_same_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            first, _ = self.walk(folder, "a.tla", 1)
            second, _ = self.walk(folder, "b.tla", 1)
            self.assertEqual(first, second)
            self.assertTrue(first.startswith("-" * 24 + " MODULE SpawnSlotsTraceData "))
            seen = {}
            for seed in (1, 2, 3, 4):
                for step, n in self.walk(folder, f"{seed}.tla", seed)[1]["steps"].items():
                    seen[step] = seen.get(step, 0) + n
            for step in ("spawn", "refuse", "free", "disown", "start", "finish", "restart", "conflict"):
                self.assertGreater(seen.get(step, 0), 0, (step, seen))

    def test_each_seed_reaches_the_stuck_states(self):
        # A trace check that never reaches a state says nothing of it. Each seed TLC checks
        # (tlc_rpc_spawn_slots_trace_seed_1 to _4) has a spawn fail with the conflict; the stuck line owed and said;
        # a new host after a stuck one (stuck back to "no" on a restart); and the free-slot line said on a host that
        # is not stuck.
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            for seed in (1, 2, 3, 4):
                trace, summary = self.walk(folder, f"{seed}.tla", seed)
                rows = [row for row in trace.splitlines() if row.lstrip().startswith("[op |-> ")]
                self.assertGreater(summary["steps"].get("conflict", 0), 0, (seed, summary))
                for state in ("owed", "said"):
                    self.assertTrue(any(f'stuck |-> "{state}"' in row for row in rows), (seed, state))
                self.assertTrue(any("told |-> TRUE" in row for row in rows), seed)
                self.assertTrue(any("said |-> TRUE" in row and 'stuck |-> "no"' in row for row in rows), seed)
                after = [n for n, row in enumerate(rows) if 'op |-> "restart"' in row and n
                         and 'stuck |-> "no"' not in rows[n - 1]]
                self.assertTrue(after, seed)
                for n in after:
                    self.assertIn('stuck |-> "no"', rows[n], seed)

    def test_a_fault_changes_the_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            good, _ = self.walk(folder, "a.tla", 1)
            for fault in ("deaf", "lost", "kept", "twice", "unseen"):
                bad, _ = self.walk(folder, f"{fault}.tla", 1, f"--faulty-{fault}")
                self.assertNotEqual(good, bad, fault)


if __name__ == "__main__":
    unittest.main()
