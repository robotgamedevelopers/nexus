"""Grok and Antigravity, the vendors' own Linux programs, inside nexus-sandbox up to the person's sign-in step: each login
prints its sign-in page, each conversation's harness starts in its wall and answers that it needs a sign-in, and the
driver's check passes the harness step and asks for the sign-in. No credential is used and no sign-in is made.

Linux only, with the packaged wall (NEXUS_TEST_SANDBOX) and the vendors' programs: NEXUS_TEST_GROK_BINARY (Grok's
grok-<version>-linux-<arch> from x.ai/cli) and NEXUS_TEST_AGY_BINARY (Antigravity's `antigravity` from its
linux_<arch> manifest). No CI machine carries them (.github/python-no-runner-tests.txt); a missing one fails the test.
These reach the vendors' sign-in services, as a login does."""

import json
import os
import select
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEADLINE = 60


def need(var):
    path = os.environ.get(var, "")
    if not (os.path.isfile(path) and os.access(path, os.X_OK)):
        raise AssertionError(f"this test needs {var} naming an executable file, and it is {path!r}")
    return path


def setUpModule():
    if not sys.platform.startswith("linux"):
        raise AssertionError("these tests run the vendors' Linux programs in nexus-sandbox: run them on Linux")
    wall = need("NEXUS_TEST_SANDBOX")
    if Path(wall).name != "nexus-sandbox":
        raise AssertionError("NEXUS_TEST_SANDBOX must name a file called nexus-sandbox, as a build stages it")
    # Where nexus-server names its sandbox directory to its drivers; nexus-sandbox is beside it (account_runtime).
    global SAVED
    SAVED = os.environ.get("NEXUS_SANDBOX_BIN")
    os.environ["NEXUS_SANDBOX_BIN"] = str(Path(wall).parent / "sandbox")


def tearDownModule():
    if SAVED is None:
        os.environ.pop("NEXUS_SANDBOX_BIN", None)
    else:
        os.environ["NEXUS_SANDBOX_BIN"] = SAVED


SAVED = None


class Process:
    """A walled harness, read line by line from stdout and stderr together."""

    def __init__(self, command, env, cwd):
        self.proc = subprocess.Popen(command, env=env, cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, start_new_session=True)
        self.seen = b""

    def until(self, predicate, what):
        end = time.monotonic() + DEADLINE
        buffered = b""
        while time.monotonic() < end:
            ready, _, _ = select.select([self.proc.stdout], [], [], 1)
            if not ready:
                continue
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            if not chunk:
                break
            self.seen += chunk
            buffered += chunk
            while b"\n" in buffered:
                line, buffered = buffered.split(b"\n", 1)
                found = predicate(line)
                if found:
                    return found
            found = predicate(buffered)
            if found:
                return found
        raise AssertionError(f"no {what} within {DEADLINE} s; the harness said:\n" + self.seen.decode(errors="replace"))

    def send(self, message):
        self.proc.stdin.write(json.dumps(message).encode() + b"\n")
        self.proc.stdin.flush()

    def call(self, ident, method, params):
        self.send({"jsonrpc": "2.0", "id": ident, "method": method, "params": params})

        def answer(line):
            try:
                message = json.loads(line)
            except ValueError:
                return None
            return message if isinstance(message, dict) and message.get("id") == ident else None
        return self.until(answer, f"answer to {method}")

    def close(self):
        try:
            os.killpg(self.proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        self.proc.wait()
        self.proc.stdin.close()
        self.proc.stdout.close()


class Walled(unittest.TestCase):
    def setUp(self):
        from nexus_rpc import account_runtime
        self.runtime = account_runtime
        self.home = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve() / "acct"
        self.home.mkdir(mode=0o700)

    def start(self, harness, command, env):
        self.assertEqual(Path(command[0]).name, "nexus-sandbox", "the harness starts inside the wall")
        process = Process(self.runtime.walled(command, env), env, self.home / "room")
        self.addCleanup(process.close)
        return process

    def test_grok_login_prints_its_device_page_inside_the_wall(self):
        from nexus_rpc import grok_account
        binary = need("NEXUS_TEST_GROK_BINARY")
        command = grok_account.login_command(binary, self.home)
        process = self.start("grok", command, self.runtime.process_env("grok", self.home))
        page = process.until(lambda line: b"https://" in line and line, "device sign-in page")
        self.assertIn(b"x.ai", page)

    def test_grok_conversation_starts_in_the_wall_and_needs_a_sign_in(self):
        from nexus_rpc import grok_account
        binary = need("NEXUS_TEST_GROK_BINARY")
        # chat_command runs Grok's --version in the wall too, and refuses a release that is not the audited one.
        command = grok_account.chat_command(binary, self.home, str(self.home / "room"))
        env = self.runtime.process_env("grok", self.home)
        env["GROK_AGENT"] = "nexus-conversation"
        process = self.start("grok", command, env)
        init = process.call(1, "initialize", {"protocolVersion": 1, "clientCapabilities": {}})
        self.assertIn("result", init, init)
        session = process.call(2, "session/new", {"cwd": str(self.home / "room"), "mcpServers": []})
        self.assertIn("error", session, session)
        self.assertRegex(json.dumps(session["error"]).lower(), "auth|sign|login|credential")

    def test_antigravity_login_prints_its_google_page_inside_the_wall(self):
        from nexus_rpc import antigravity_account
        binary = need("NEXUS_TEST_AGY_BINARY")
        command = antigravity_account.login_command(binary, self.home)
        process = self.start("antigravity", command, self.runtime.process_env("antigravity", self.home))
        page = process.until(lambda line: b"https://accounts.google.com" in line and line, "Google sign-in page")
        self.assertIn(b"oauth", page.lower())

    def test_antigravity_conversation_starts_in_the_wall_and_needs_a_sign_in(self):
        from nexus_rpc import antigravity_account
        binary = need("NEXUS_TEST_AGY_BINARY")
        command = antigravity_account.chat_command(binary, self.home, str(self.home / "room"))
        process = self.start("antigravity", command, self.runtime.process_env("antigravity", self.home))
        init = process.call(1, "initialize", {"protocolVersion": 1, "clientCapabilities": {}})
        self.assertIn("result", init, init)
        session = process.call(2, "session/new", {"cwd": str(self.home / "room"), "mcpServers": []})
        self.assertIn("error", session, session)
        self.assertRegex(json.dumps(session["error"]).lower(), "auth")
        cfg = json.loads((self.home / ".gemini/config/config.json").read_text())
        self.assertIs(cfg["userSettings"]["useAiCredits"], True)
        logs = "".join(f.read_text(errors="replace") for f in (self.home / ".gemini/antigravity-cli/log").glob("*.log"))
        self.assertNotIn("failed to parse user config", logs.lower())


class DriverCheck(unittest.TestCase):
    """The driver's own check, as nexus-server runs it, on an account not yet signed in: the harness step passes (the
    wall is there and this kernel holds it) and the check asks for the sign-in, never says the AI cannot run here."""

    def test_the_check_asks_for_the_sign_in(self):
        for harness, var in (("grok", "NEXUS_TEST_GROK_BINARY"), ("antigravity", "NEXUS_TEST_AGY_BINARY")):
            with self.subTest(harness=harness), tempfile.TemporaryDirectory() as root, \
                    tempfile.TemporaryFile() as instructions:
                workspace = Path(root) / "workspace"
                workspace.mkdir()
                instructions.write(b"Standing instructions.")
                instructions.seek(0)
                run = subprocess.run(
                    [sys.executable, "-m", "nexus_rpc.driver", harness, "--binary", need(var), "--account", "sample",
                     "--cwd", str(workspace), "--startup-context-fd", str(instructions.fileno()), "--check"],
                    cwd=HERE, pass_fds=[instructions.fileno()], stdin=subprocess.DEVNULL, capture_output=True,
                    text=True, timeout=DEADLINE, env={**os.environ, "HOME": root})
                lines = [json.loads(line) for line in run.stdout.splitlines()]
                self.assertIn("limit", lines[0]["features"], "a walled harness keeps a limit on Linux")
                self.assertEqual((lines[1]["code"], lines[1]["check"]), ("no-credential", "account"), run.stdout)


if __name__ == "__main__":
    unittest.main()
