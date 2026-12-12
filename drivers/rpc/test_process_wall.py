"""The process wall end to end on macOS (docs/policy.md "The process wall"): a command launched the way nexus launches
an AI's commands (nexus_sandbox through nexus-nova, and project_shell through nexus-sandbox) reads and writes the
work directory and its TMPDIR, and is refused the home directory, Music and Documents. A functional test: it builds
nexus-sandbox and nexus-nova with Go and runs them under Seatbelt. Its home is a stand-in made inside the working
directory, so it never opens the person's own Music or Documents (that would put up macOS's prompt). The incident,
2026-11-30: an AI's nexus_sandbox call granted --read /Users/glenn, and its find put up Music, Photos and Desktop
prompts on Glenn's screen."""
import asyncio
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


def go():
    found = shutil.which("go") or str(Path.home() / "sdk/bin/go")
    if not os.access(found, os.X_OK):
        raise AssertionError("the process wall's functional test needs Go (on the PATH or ~/sdk/bin/go)")
    return found


class ProcessWall(unittest.IsolatedAsyncioTestCase):
    @classmethod
    def setUpClass(cls):
        # Everything inside the working directory, wherever the checkout is: the stand-in home is not under TMPDIR or
        # the machine's /tmp, which the wall writes; each command is given a TMPDIR and a machine /tmp of its own below
        # the root instead (a checkout under /private/tmp on the Studio, 2026-12-03, put the home inside the wall).
        cwd = Path(os.getcwd()).resolve()
        cls.root = Path(tempfile.mkdtemp(prefix=".process-wall-", dir=cwd)).resolve()
        cls.bin = cls.root / "bin"
        env = {**os.environ, "CGO_ENABLED": "0", "GOTOOLCHAIN": "local", "GOFLAGS": "-buildvcs=false"}
        for tool, name in (("sandbox", "nexus-sandbox"), ("nova", "nexus-nova")):
            subprocess.run([go(), "build", "-trimpath", "-o", str(cls.bin / name), "."], cwd=REPO / "tools" / tool,
                           env=env, check=True, timeout=300)
        cls.home, cls.work, cls.tmp = cls.root / "home", cls.root / "home/NexusWorkspaces/ai", cls.root / "tmp"
        cls.machine_tmp = cls.root / "machine-tmp"
        for folder in (cls.work, cls.tmp, cls.machine_tmp, cls.home / "Music", cls.home / "Documents"):
            folder.mkdir(parents=True)
        (cls.home / "Music/song.m4a").write_text("music\n")
        (cls.home / "Documents/letter.txt").write_text("letter\n")
        (cls.work / "notes.txt").write_text("work\n")

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.root, ignore_errors=True)

    def probe(self, *, list_home=False):
        """A shell line that tries each place and prints what it could do."""
        h, w, t = self.home, self.work, self.tmp
        listing = f"/bin/ls {shlex.quote(str(h))} >/dev/null 2>&1 && echo HOME-LISTED; " if list_home else ""
        return (f"cat {h}/Music/song.m4a >/dev/null 2>&1 && echo MUSIC-READ; "
                f"cat {h}/Documents/letter.txt >/dev/null 2>&1 && echo DOCUMENTS-READ; "
                f"{listing}"
                f"echo x > {h}/Music/new 2>/dev/null && echo MUSIC-WRITTEN; "
                f"cat {w}/notes.txt >/dev/null && echo WORK-READ; "
                f"echo x > {w}/made && echo WORK-WRITTEN; "
                f"echo x > {t}/made && cat {t}/made >/dev/null && echo TMP-WRITTEN; "
                f"echo x > \"$TMPDIR/viaenv\" && echo TMPDIR-WRITTEN; true")

    def assert_walled(self, output):
        for done in ("WORK-READ", "WORK-WRITTEN", "TMP-WRITTEN", "TMPDIR-WRITTEN"):
            self.assertIn(done, output)
        for refused in ("MUSIC-READ", "DOCUMENTS-READ", "HOME-LISTED", "MUSIC-WRITTEN"):
            self.assertNotIn(refused, output)

    def nova(self, arguments):
        env = {"PATH": "/usr/bin:/bin", "HOME": str(self.home), "TMPDIR": str(self.tmp),
               "NEXUS_WALL_READ": f"/usr:{self.work.parent}:{self.tmp}",
               "NEXUS_WALL_WRITE": f"{self.work.parent}:{self.tmp}"}
        return subprocess.run([str(self.bin / "nexus-nova"), "mcp-call", "sandbox", str(self.bin / "nexus-sandbox")],
                              input=json.dumps(arguments), cwd=self.work, env=env, capture_output=True, text=True,
                              timeout=60)

    def test_nexus_sandbox_refuses_a_grant_outside_the_wall(self):
        for read in ([str(self.home)], [str(self.home / "Music")], [str(self.home / "Documents")], ["/"]):
            with self.subTest(read=read):
                res = self.nova({"action": "run", "read": read, "argv": ["/bin/ls", "-d", read[0]]})
                self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
                self.assertIn("outside the process wall", res.stdout)

    def test_nexus_sandbox_inside_the_wall_reads_and_writes_work_and_tmp_only(self):
        grants = {"action": "run", "read": [str(self.work)], "write": [str(self.work), str(self.tmp)], "env": ["TMPDIR"]}
        # Request only metadata if preflight unexpectedly lets this command run.
        res = self.nova({**grants, "argv": ["/bin/ls", "-d", str(self.home)]})
        self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
        self.assertIn("nexus forbids any command that acts on the root directory", res.stdout)
        res = self.nova({**grants, "argv": ["/bin/sh", "-c", self.probe()]})
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assert_walled(res.stdout)

    def walled(self, script):
        """A shell line run by nexus-sandbox itself, writing the work directory only."""
        return subprocess.run([str(self.bin / "nexus-sandbox"), "--write", str(self.work), "--", "/bin/sh", "-c", script],
                              cwd=self.work, env={"PATH": "/usr/bin:/bin", "HOME": str(self.work)}, capture_output=True,
                              text=True, timeout=60)

    def test_the_wall_keeps_out_shared_memory_opt_and_other_processes(self):
        # A process of the same login outside the wall: the walled command neither reads its environment nor signals it.
        outside = subprocess.Popen(["/bin/sleep", "60"])
        self.addCleanup(outside.wait)
        self.addCleanup(outside.kill)
        res = self.walled(f"ls /dev/shm >/dev/null 2>&1 && echo SHM-LISTED; ls /opt >/dev/null 2>&1 && echo OPT-LISTED; "
                          f"cat /proc/{outside.pid}/environ >/dev/null 2>&1 && echo ENVIRON-READ; "
                          f"kill -0 {outside.pid} 2>/dev/null && echo SIGNALLED; echo DONE")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("DONE", res.stdout)
        for refused in ("SHM-LISTED", "OPT-LISTED", "ENVIRON-READ", "SIGNALLED"):
            self.assertNotIn(refused, res.stdout)
        self.assertIsNone(outside.poll())
        if sys.platform == "linux":
            # POSIX shared memory and semaphores (Python's multiprocessing) still work: the command makes, uses and removes
            # its own objects in /dev/shm by name.
            res = self.walled("/usr/bin/python3 -c 'from multiprocessing import Lock, shared_memory\n"
                              "Lock()\ns = shared_memory.SharedMemory(create=True, size=8)\ns.buf[0] = 7\n"
                              "s.close()\ns.unlink()\nprint(\"SHM-OK\")'")
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("SHM-OK", res.stdout)

    async def test_project_shell_reads_and_writes_work_and_tmp_only(self):
        from unittest import mock
        from nexus_rpc import project_tools, roots
        from nexus_rpc.project_tools import shell
        # The machine's /tmp the wall writes: the root's own, so the stand-in home is outside it wherever the checkout is.
        patcher = mock.patch.object(project_tools, "MACHINE_TMP", self.machine_tmp)
        patcher.start()
        self.addCleanup(patcher.stop)
        metadata = f"/bin/ls -d {shlex.quote(str(self.home))}"
        refused = await asyncio.wait_for(shell(self.bin / "nexus-sandbox", self.work, self.tmp, metadata), 60)
        self.assertTrue(refused["isError"])
        self.assertTrue(refused["content"][0]["text"].startswith(roots.RULE))
        if sys.platform == "linux":
            # Check the kernel wall against the synthetic home independently of command preflight.
            with mock.patch.object(roots, "refusal", return_value=None):
                result = await asyncio.wait_for(
                    shell(self.bin / "nexus-sandbox", self.work, self.tmp, self.probe(list_home=True)), 60
                )
        else:
            result = await asyncio.wait_for(shell(self.bin / "nexus-sandbox", self.work, self.tmp, self.probe()), 60)
        text = result["content"][0]["text"]
        self.assertFalse(result["isError"], text)
        self.assert_walled(text)

    @unittest.skipUnless(sys.platform == "darwin", "requires macOS Seatbelt")
    async def test_project_shell_and_substitution_deny_directory_reads(self):
        from unittest.mock import patch
        from nexus_rpc import project_tools
        from test_provider_process_wall import EXPECTED, compile_probe

        probe = self.work / "process-wall-probe"
        compile_probe(probe)
        setup = {"path": project_tools.SYSTEM_PATH, "reads": [], "env": {
            "NEXUS_TEST_ROOM": str(self.work),
            "NEXUS_TEST_OPERATOR_HOME": str(self.home),
            "NEXUS_TEST_PEER_HOME": str(self.home / "Documents"),
        }}
        invocation = shlex.quote(str(probe)) + " --project"
        scripts = (f"/bin/sh -c {shlex.quote(invocation)}", f'output="$({invocation})" && printf "%s\\n" "$output"')
        with patch.object(project_tools, "MACHINE_TMP", self.machine_tmp):
            for script in scripts:
                with self.subTest(script=script):
                    result = await asyncio.wait_for(
                        project_tools.shell(self.bin / "nexus-sandbox", self.work, self.tmp, script, setup=setup), 60
                    )
                    output = result["content"][0]["text"]
                    self.assertFalse(result["isError"], output)
                    for line in [*EXPECTED, "system: denied"]:
                        self.assertIn(line, output.splitlines())


if __name__ == "__main__":
    unittest.main()
