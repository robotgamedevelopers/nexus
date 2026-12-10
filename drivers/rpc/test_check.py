"""The driver's --check: everything a start does that reaches no model, network or shared file (docs/driver-protocol.md)."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from nexus_rpc import account_runtime

HERE = Path(__file__).resolve().parent
HARNESSES = ("codex", "antigravity", "grok", "muse")
# Walled whole by nexus-sandbox on Linux (account_runtime.wall_command), as by sandbox-exec on a Mac.
LINUX_WALLED = ("antigravity", "grok")
# Codex, Antigravity and Grok keep a limited AI to its directory with the macOS sandbox; Muse with its own flags.
MACOS_SANDBOX = sys.platform == "darwin" and Path("/usr/bin/sandbox-exec").is_file()


def can_limit(harness):
    return harness == "muse" or MACOS_SANDBOX


def tree(root):
    """Every path below root with its size and modification time: a check writes nothing."""
    found = {}
    for folder, dirs, files in os.walk(root):
        for name in dirs + files:
            path = os.path.join(folder, name)
            info = os.lstat(path)
            found[path] = (info.st_size, info.st_mtime_ns)
    return found


class Check(unittest.TestCase):
    def check(self, harness, *args, receipt=True, version=None, cwd=None, env=None, git=False, commit=None,
              session=None, more=None):
        """Runs the driver as the server's health check does; returns its lines, status and the account home. more:
        the arguments, made from the temporary HOME, a test adds (the AI's memory directory)."""
        with tempfile.TemporaryDirectory() as root:
            account = Path(root) / ".nexus/server/harness" / harness / "sample"
            account.mkdir(parents=True, mode=0o700)
            if receipt:
                account_runtime.store_receipt(account, harness)
            if version:
                (account / "version-mode").write_text(version)
            workspace = Path(root) / "workspace"
            workspace.mkdir()
            if cwd:
                workspace = cwd(Path(root))
            if git:
                (workspace / ".git/hooks").mkdir(parents=True)
                (workspace / ".git/config").write_text("[core]\n")
            if commit:
                (account / "commit-mode").write_text(commit)
            if session:
                (account / "session-refused").write_text(session)
            fake = Path(root) / harness
            fake.write_text("#!" + sys.executable + "\n" + (HERE / "fake_harness.py").read_text())
            fake.chmod(0o700)
            before = tree(root)
            with tempfile.TemporaryFile() as instructions:
                instructions.write(b"Standing instructions from a synthetic home.")
                instructions.seek(0)
                run = subprocess.run(
                    [sys.executable, "-c", "from test_driver import run_fixture; run_fixture()", harness,
                     "--binary", str(fake), "--account", "sample", "--cwd", str(workspace),
                     "--startup-context-fd", str(instructions.fileno()), *args,
                     *(more(Path(root)) if more else []), "--check"],
                    cwd=HERE, pass_fds=[instructions.fileno()], stdin=subprocess.DEVNULL,
                    capture_output=True, text=True, timeout=30,
                    # No build's sandbox unless the test names one: on Linux, Grok and Antigravity then have no wall.
                    env={**os.environ, "HOME": root, "NEXUS_SANDBOX_BIN": "", **(env or {})})
            try:
                workspace.chmod(0o700)
            except OSError:
                pass
            # The commit probe makes and removes a lock file in .git, which moves the directory's own time only; Muse's
            # session probe (--check-provider only) starts a session as a turn would, and Muse keeps it in the account's
            # own state. The fake harness is Python, and its bytecode goes where a walled AI's caches go, the harness's
            # own temporary directory (account_runtime.cache_env, PYTHONPYCACHEPREFIX): the fake's own, not the
            # check's. So a new bytecode directory, what holds it, and the directories it was made in are left out.
            provider = harness == "muse" and "--check-provider" in args
            caches = [p for p in tree(root) if p.endswith("/tmp/pycache") and p not in before]

            def cache(p):
                return any(c == p or c.startswith(p + os.sep) or p.startswith(c + os.sep) for c in caches)

            def kept(found):
                return {p: v for p, v in found.items() if p != str(workspace / ".git") and not cache(p)
                        and not (provider and (p == str(account) or p.startswith(str(account) + os.sep)))}
            self.assertEqual(kept(tree(root)), kept(before), "a check writes no file")
            lines = [json.loads(line) for line in run.stdout.splitlines()]
            self.assertEqual(lines[0]["kind"], "hello", run.stdout + run.stderr)
            self.assertIn("check", lines[0]["features"])
            self.assertEqual(len(lines), 2, run.stdout + run.stderr)
            return lines[0], lines[1], run.returncode

    def failed(self, harness, check, *args, code="other", **options):
        _, line, status = self.check(harness, *args, **options)
        self.assertEqual((line["kind"], line["code"], line.get("check")), ("error", code, check), line)
        self.assertEqual(status, 1)
        self.assertTrue(line["cause"] and line["fix"])
        return line

    def test_the_memory_directory_is_checked_as_a_start_opens_it_and_never_made(self):
        # nexus's own place, missing: ready, and the check makes nothing (the tree is compared); a directory ais.json
        # names, missing, or one no AI may use: not ready, at the definition step, as the Claude driver's check says.
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                _, line, status = self.check(harness, more=lambda root: [
                    "--memory-dir", str(root / ".nexus/server/ais/stella/memory")])
                self.assertEqual((line, status), ({"kind": "ready"}, 0))
                for more in (lambda root: ["--memory-dir", str(root / "kept/memory")],
                             lambda root: ["--memory-dir", str(root)]):
                    line = self.failed(harness, "definition", more=more)
                    self.assertIn("memory directory", line["cause"])

    def test_muse_refusing_session_start_is_named(self):
        # Muse starts a session with no model turn: the check starts one as a turn would, and a refusal says Muse's
        # own reason (2026-11-29: a turn said only that Muse refused session/start).
        line = self.failed("muse", "session", "--check-provider", session="refuse")
        self.assertIn("workspace root is not allowed", line["cause"])

    def test_a_check_reaches_the_provider_only_when_asked(self):
        # The server's rechecks run on a clock, so they never reach the provider: without --check-provider no check
        # starts a session or touches the account's state, and a Muse that would refuse one is still ready here (the
        # owner, 2026-11-30: "I'd like to use use the account ethically, without attempting to circumvent any limits
        # or try to put any additional load onto anthropic's services."; src/server/ai_readiness.h).
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                _, line, status = self.check(harness, session="refuse")
                self.assertEqual((line, status), ({"kind": "ready"}, 0))

    def test_a_refusal_carries_the_harness_words(self):
        from nexus_rpc.driver import refused
        self.assertEqual(refused("session/start", {"code": -1, "message": "workspace\nroot  denied"}),
                         "The harness refused session/start: workspace root denied")
        self.assertEqual(refused("session/start", {}), "The harness refused session/start.")
        self.assertEqual(len(refused("x", {"message": "y" * 1000})), len("The harness refused x: ") + 300)

    def test_grok_can_start_its_project_tools(self):
        # Grok starts /usr/bin/nc for its nexus_project MCP server, which needs a fork: without one the tools never
        # connect and Grok has only its hosted search (2026-11-29).
        from nexus_rpc import grok_account
        profile = grok_account.project_profile(grok_account._SANDBOX)
        self.assertIn("(allow process-fork)", profile)
        self.assertIn('(literal "/usr/bin/nc")', profile)
        self.assertNotIn("(allow process-fork)", grok_account._SANDBOX)
        if not MACOS_SANDBOX:
            return
        import socket, threading
        with tempfile.TemporaryDirectory(dir="/tmp") as root:
            root = Path(root).resolve()
            for name in ("room", ".grok"):
                (root / name).mkdir()
            (root / "agent.md").write_text("")
            path = root / "mcp"
            server = socket.socket(socket.AF_UNIX)
            server.bind(str(path))
            server.listen(1)
            def answer():
                connection, _ = server.accept()
                connection.sendall(b"ready\n")
                connection.close()
            threading.Thread(target=answer, daemon=True).start()
            command = ["/usr/bin/sandbox-exec"]
            for key, value in {"BINARY": "/bin/bash", "ACCOUNT": root, "ROOM": root / "room", "DATA": root / ".grok",
                               "AGENT": root / "agent.md", "SOCKET": path}.items():
                command += ["-D", f"{key}={value}"]
            run = subprocess.run([*command, "-p", profile, "/bin/bash", "-c", f"/usr/bin/nc -U {path} </dev/null"],
                                 capture_output=True, text=True, timeout=10)
            server.close()
            self.assertEqual((run.returncode, run.stdout.strip()), (0, "ready"), run.stderr)

    def test_codex_can_commit_in_its_own_checkout(self):
        # Codex keeps a workspace root's .git read-only unless its profile names it: the check asks Codex's own sandbox
        # to make and remove a lock file there, limited or not (the night of 2026-11-29: index.lock refused).
        for limit in ((), ("--limit", "cwd")):
            with self.subTest(limit=limit):
                if limit and not can_limit("codex"):
                    continue
                _, line, status = self.check("codex", *limit, git=True)
                self.assertEqual((line, status), ({"kind": "ready"}, 0))

    def test_codex_refused_its_git_cannot_commit(self):
        line = self.failed("codex", "commit", git=True, commit="refuse")
        self.assertTrue(line["path"].endswith("/workspace/.git"), line)
        self.assertEqual(line["errno"], "EPERM")
        self.assertIn("cannot commit", line["cause"])

    def test_the_profile_names_git_writable_and_its_hooks_and_config_not(self):
        from nexus_rpc import codex_account
        with tempfile.TemporaryDirectory() as root:
            workspace = Path(root) / "work"
            (workspace / ".git/hooks").mkdir(parents=True)
            (workspace / ".git/config").write_text("")
            for limited in (False, True):
                _, profile, _ = codex_account.permission_settings(Path(root) / "account", workspace, limited=limited)
                filesystem = profile[1]
                git = workspace.resolve() / ".git"
                self.assertIn(json.dumps(str(git)) + '="write"', filesystem)
                self.assertIn(json.dumps(str(git / "hooks")) + '="read"', filesystem)
                self.assertIn(json.dumps(str(git / "config")) + '="read"', filesystem)
                self.assertIn(json.dumps(str(git / "commondir")) + '="read"', filesystem)
                self.assertIn(json.dumps(str(workspace.resolve() / ".mcp.json")) + '="read"', filesystem)
                self.assertIn(json.dumps(str(workspace.resolve() / ".claude")) + '="read"', filesystem)
            empty_ws = Path(root) / "empty-work"
            empty_ws.mkdir()
            _, empty_profile, _ = codex_account.permission_settings(Path(root) / "account", empty_ws)
            for rel in (".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"):
                self.assertIn(json.dumps(str(empty_ws.resolve() / rel)) + '="read"', empty_profile[1])
            command = codex_account.commit_probe_command("/bin/codex", Path(root) / "account", workspace)
            self.assertEqual(command[:2], ["/bin/codex", "sandbox"])
            self.assertEqual(command[-3:], ["/bin/sh", "-c", codex_account.COMMIT_PROBE])
            self.assertIsNone(codex_account.commit_probe_command("/bin/codex", Path(root) / "account", Path(root)))

    def test_a_good_start_is_ready(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                hello, line, status = self.check(harness)
                self.assertEqual(hello["harness"], harness)
                self.assertEqual((line, status), ({"kind": "ready"}, 0))

    def test_a_tool_a_harness_refuses_fails_the_tools_step(self):
        # nexus_sprint's action pattern as it shipped on 2026-11-30: Antigravity refused the toolbox and Emma's every
        # session ended before a turn. The check (an install's canary runs it from the new build) names the tool, for
        # every harness: a tool is listed to every one.
        lookahead = r"^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$"
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "tools", env={"NEXUS_TEST_PLANT_SPRINT_PATTERN": lookahead})
                self.assertIn("nexus_sprint", line["cause"])

    def test_the_tools_step_reads_patterns_by_keyword(self):
        from nexus_rpc import tool_check
        good = {"type": "object", "properties": {"pattern": {"type": "string"}, "a": {"pattern": "^[a-z]+$"}}}
        self.assertEqual(tool_check.problems([{"name": "t", "inputSchema": good}]), [])
        for bad in (r"^(?=a)", r"(?<!a)b", r"(?>a)", r"(a)\1", r"a*+"):
            with self.subTest(pattern=bad):
                schema = {"type": "object", "properties": {"x": {"items": {"pattern": bad}}}}
                self.assertEqual(len(tool_check.problems([{"name": "t", "inputSchema": schema}])), 1)
        self.assertEqual(tool_check.problems([{"name": "t", "inputSchema": {"type": "string"}}]),
                         ["t: its arguments are not an object"])
        self.assertEqual(tool_check.problems(tool_check.every_tool()), [])

    def test_limit_is_listed_where_it_can_be_enforced(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                hello, line, status = self.check(harness, "--limit", "cwd", "--keep-out", "/extra")
                self.assertEqual("limit" in hello["features"], can_limit(harness))
                if can_limit(harness):
                    self.assertEqual((line, status), ({"kind": "ready"}, 0))
                else:
                    self.assertEqual((line["code"], line["check"], status), ("other", "limit", 1))

    def missing_wall(self, harness):
        """Where this machine's check says the harness's missing wall should be, with no sandbox in the build: the
        macOS sandbox, or on Linux nexus-sandbox for Grok and Antigravity (whose name is all a build without
        NEXUS_SANDBOX_BIN can say)."""
        if sys.platform.startswith("linux") and harness in LINUX_WALLED:
            return "nexus-sandbox"
        return "/usr/bin/sandbox-exec"

    def test_a_harness_needing_its_wall_fails_without_it(self):
        # The fixture stands in for the sandbox the real start needs; this test asks for the machine's own answer.
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                _, line, status = self.check(harness, env={"NEXUS_TEST_REAL_SANDBOX": "1"})
                if harness == "muse" or MACOS_SANDBOX:
                    self.assertEqual((line, status), ({"kind": "ready"}, 0))
                else:
                    self.assertEqual((line["check"], line["path"], line["errno"], status),
                                     ("harness", self.missing_wall(harness), "ENOENT", 1))

    def test_no_wall_is_said_before_a_missing_login(self):
        # A harness that runs only inside its wall, on a machine without it, with no login yet: the check names the
        # wall, not a sign-in that could never let it run.
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                _, line, status = self.check(harness, receipt=False,
                                             env={"NEXUS_TEST_REAL_SANDBOX": "1"})
                if harness == "muse" or MACOS_SANDBOX:
                    self.assertEqual((line["code"], line["check"], status), ("no-credential", "account", 1))
                else:
                    self.assertEqual((line["code"], line["check"], line["path"], status),
                                     ("other", "harness", self.missing_wall(harness), 1))

    def test_on_linux_grok_and_antigravity_are_ready_in_a_wall_the_kernel_holds_and_named_when_it_cannot(self):
        # Linux: the build's nexus-sandbox (a script here that answers check as the real one does) says whether this
        # kernel holds the wall; a kernel that cannot gets its reason, never a sign-in. On a Mac the macOS sandbox is
        # the wall and nexus-sandbox's answer is never asked: ready either way.
        linux = sys.platform.startswith("linux")
        for answer, status in (("CHECK OK backend=landlock abi=8 net=enforceable note=none", 0),
                               ("CHECK FAILED backend=landlock abi=3 reason=landlock abi 3 is below 6", 1)):
            with tempfile.TemporaryDirectory() as bin_dir:
                (Path(bin_dir) / "sandbox").mkdir()
                wall = Path(bin_dir) / "nexus-sandbox"
                wall.write_text(f"#!/bin/sh\necho '{answer}'\nexit {status}\n")
                wall.chmod(0o755)
                for harness in LINUX_WALLED:
                    with self.subTest(harness=harness, status=status):
                        _, line, code = self.check(harness, env={"NEXUS_TEST_REAL_SANDBOX": "1",
                                                                 "NEXUS_SANDBOX_BIN": f"{bin_dir}/sandbox"})
                        if status == 0 or not linux:
                            self.assertEqual((line, code), ({"kind": "ready"}, 0))
                        else:
                            self.assertEqual((line["check"], line["path"], code), ("harness", str(wall), 1))
                            self.assertIn("landlock abi 3 is below 6", line["cause"])

    def test_a_cwd_that_cannot_be_listed(self):
        def locked(root):
            folder = root / "locked"
            folder.mkdir()
            folder.chmod(0)
            return folder
        if os.geteuid() == 0:
            # chmod does not stop root: the fixture's os.listdir refuses the folder as macOS privacy would.
            options = {"cwd": lambda root: root / "workspace", "env": {"NEXUS_TEST_LISTDIR_EPERM": "workspace"}}
            expected = "EPERM"
        else:
            options = {"cwd": locked}
            expected = "EACCES"
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "cwd", **options)
                self.assertEqual(line["errno"], expected)
                self.assertTrue(line["path"].endswith(("/locked", "/workspace")), line)
                self.assertIn(line["path"], line["cause"])

    def test_macos_privacy_is_named(self):
        options = {"cwd": lambda root: root / "workspace", "env": {"NEXUS_TEST_LISTDIR_EPERM": "workspace"}}
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "cwd", **options)
                self.assertEqual(line["errno"], "EPERM")
                if sys.platform == "darwin":
                    self.assertIn("macOS privacy refused", line["cause"])
                    self.assertIn("(Operation not permitted)", line["cause"])
                else:
                    self.assertNotIn("macOS", line["cause"])

    def test_a_missing_cwd(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "cwd", cwd=lambda root: root / "absent")
                self.assertEqual(line["errno"], "ENOENT")

    def test_a_missing_account(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "account", code="no-credential", receipt=False)
                self.assertEqual(line["account"], "sample")
                self.assertIn("config sign-in sample", line["fix"])

    def test_a_harness_ended_by_a_signal(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "harness", version="signal")
                self.assertEqual(line["signal"], 15)
                self.assertTrue(line["path"].endswith("/" + harness))

    def test_a_harness_that_exits_non_zero(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "harness", version="status")
                self.assertEqual(line["status"], 3)

    def test_a_slow_harness_misses_the_deadline(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "harness", version="slow", env={"NEXUS_TEST_CHECK_DEADLINE": "0.5"})
                self.assertEqual(line["errno"], "ETIMEDOUT")

    def test_a_missing_harness_program(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                line = self.failed(harness, "harness", "--binary", "/nonexistent/" + harness)
                self.assertEqual((line["path"], line["errno"]), ("/nonexistent/" + harness, "ENOENT"))

    def test_bad_arguments_and_definition(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                self.failed(harness, "arguments", "--keep-out", "/data")
                self.failed(harness, "arguments", "--unknown-option")
                self.failed(harness, "definition", "--startup-context-fd", "1")


if __name__ == "__main__":
    unittest.main()
