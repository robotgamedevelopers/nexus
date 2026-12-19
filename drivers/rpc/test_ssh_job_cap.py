"""A nexus_ssh job's out file is capped (re-23a887a4, 2026-12-18: three jobs on vision that tailed every
~/.nexus-jobs/*/out, their own among them, fed their output back into itself, grew to 695G, 712G and 980G and filled
the 3.6T disk). The real job script runs under /bin/sh in a temporary base directory (job_command's local_base), with
a small cap; nothing leaves this machine. It waits on the job's files only, each wait bounded."""
import pathlib
import subprocess
import tempfile
import time
import unittest

from nexus_rpc import broker_tools

CAP = 1000
JOB = "00000000000000c1"


class SshJobCap(unittest.TestCase):
    def setUp(self):
        self.saved = broker_tools.JOB_SCRIPT
        broker_tools.JOB_SCRIPT = broker_tools.job_script(cap=CAP, drain=1)
        self.base = pathlib.Path(tempfile.mkdtemp(prefix="nexus-ssh-cap-")).resolve() / "jobs"

    def tearDown(self):
        broker_tools.JOB_SCRIPT = self.saved

    def call(self, verb, seconds, command=None):
        line = broker_tools.job_command(verb, JOB, seconds, command, local_base=self.base)
        done = subprocess.run(["/bin/sh", "-c", line], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=60)
        return broker_tools.job_reply("bench", JOB, seconds, done.returncode, done.stdout)

    def test_a_job_that_writes_past_the_cap_keeps_its_out_file_bounded_and_its_exit(self):
        # 400 KB in many writes, more than any one read of the pipe can hold, then exit 3.
        command = "i=0; while [ $i -lt 400 ]; do head -c 1000 /dev/zero | tr '\\0' x; i=$((i + 1)); done; exit 3"
        self.call("run", 0, command)
        result, said = self.call("wait", 30)
        out = self.base / JOB / "out"
        self.assertEqual(said, "exit 3")
        self.assertLess(out.stat().st_size, 400_000)
        self.assertLessEqual(out.stat().st_size, CAP + 65536)
        self.assertGreaterEqual(out.stat().st_size, CAP)
        self.assertTrue((self.base / JOB / "out.capped").exists())
        self.assertIn("reached its cap", result["content"][0]["text"])

    def test_a_job_under_the_cap_is_whole_and_says_no_cap(self):
        self.call("run", 0, "printf 'all of it\\n'; exit 0")
        result, said = self.call("wait", 30)
        self.assertEqual(said, "exit 0")
        self.assertEqual((self.base / JOB / "out").read_text(), "all of it\n")
        self.assertNotIn("reached its cap", result["content"][0]["text"])
        self.assertIn("all of it", result["content"][0]["text"])

    def test_a_daemon_left_holding_the_pipe_keeps_no_job_running(self):
        # The command ends at once with 4; a child it left behind holds its output open for 4 s. The exit comes
        # home within the drain wait (1 s here), not when the child lets go.
        self.call("run", 0, "(sleep 4 &); echo started; exit 4")
        began = time.monotonic()
        result, said = self.call("wait", 30)
        self.assertEqual(said, "exit 4")
        self.assertLess(time.monotonic() - began, 3.5)
        self.assertIn("started", result["content"][0]["text"])


if __name__ == "__main__":
    unittest.main()
