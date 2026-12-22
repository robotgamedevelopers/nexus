import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


class GrokBatchWalk(unittest.TestCase):
    """grok_batch_walk.py, the trace models/GrokChildBatchTrace.tla checks (tlc_grok_child_batch_trace_*), runs and is a
    pure function of its arguments: the same seed writes the same trace, a walk reaches every step the model's
    properties are about (a submit, a refusal, a child finished and one refused, each way the host ends, a crash and
    the next driver's restore, with tasks found lost), and each planted fault changes the trace."""

    def walks(self, folder, runs):
        started = {}
        for name, seed, *args in runs:
            out = Path(folder) / f"{name}.tla"
            started[name] = (out, subprocess.Popen(
                [sys.executable, "grok_batch_walk.py", str(seed), "600", str(out), *args], cwd=HERE,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True))
        done = {}
        for name, (out, proc) in started.items():
            stdout, stderr = proc.communicate(timeout=120)
            self.assertEqual(proc.returncode, 0, (name, stderr))
            done[name] = (out.read_text(), json.loads(stdout))
        return done

    def test_the_same_seed_writes_the_same_trace_and_reaches_every_step(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            done = self.walks(folder, [("a", 1), ("b", 1)])
            self.assertEqual(done["a"][0], done["b"][0])
            self.assertTrue(done["a"][0].startswith("-" * 23 + " MODULE GrokChildBatchTraceData "))
            summary = done["a"][1]
            for step in ("submit", "bad", "again", "wait", "finish", "refuse", "stopped", "cancel", "read", "crash", "boot",
                         "end-stop", "end-driver", "end-error", "end-host", "end-cleared"):
                self.assertGreater(summary["steps"].get(step, 0), 0, (step, summary))
            self.assertGreater(summary["lost-seen"], 0)

    def test_a_fault_changes_the_trace(self):
        faults = ("no-persist", "silent-refuse", "clear-reason", "no-sweep", "malformed", "cancel-unstarted",
                  "finish-any-stop")
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            done = self.walks(folder, [("good", 1)] + [(fault, 1, f"--faulty-{fault}") for fault in faults])
            for fault in faults:
                self.assertNotEqual(done["good"][0], done[fault][0], fault)


if __name__ == "__main__":
    unittest.main()
