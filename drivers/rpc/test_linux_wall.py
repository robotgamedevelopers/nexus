"""Grok and Antigravity walled whole on Linux by nexus-sandbox: the command each is started with, the env it is given by
name, the project tools' MCP command, the check's answer per platform, and the driver's end of the dial (dial.py).
Nothing here runs a vendor program or reaches a network; the nexus-sandbox here is a script that answers check."""

import asyncio
import os
import socket
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from nexus_rpc import account_runtime, antigravity_account, codex_account, dial, driver, grok_account


def send(wall_fd, fd):
    """One byte with fd attached, on the wall's end, as nexus-sandbox dial sends it (dial.go)."""
    with socket.socket(fileno=os.dup(wall_fd)) as end:
        socket.send_fds(end, [b"\0"], [fd])


def fake_build(root, answer="CHECK OK backend=landlock abi=8 net=enforceable note=none", status=0):
    """A build's bin directory: the sandbox directory NEXUS_SANDBOX_BIN names, and nexus-sandbox beside it, a script
    that answers check as the real one does."""
    bin_dir = Path(root) / "bin"
    (bin_dir / "sandbox").mkdir(parents=True)
    wall = bin_dir / "nexus-sandbox"
    wall.write_text(f"#!/bin/sh\necho '{answer}'\nexit {status}\n")
    wall.chmod(0o755)
    return {account_runtime.SANDBOX_BIN: str(bin_dir / "sandbox")}, wall


class WallHelpers(unittest.TestCase):
    def setUp(self):
        self.root = self.enterContext(tempfile.TemporaryDirectory())

    def test_the_wall_is_found_beside_the_sandbox_directory_and_nowhere_else(self):
        env, wall = fake_build(self.root)
        self.assertEqual(account_runtime.linux_wall(env), wall)
        self.assertIsNone(account_runtime.linux_wall({}))
        self.assertIsNone(account_runtime.linux_wall({account_runtime.SANDBOX_BIN: "bin/sandbox"}))
        wall.chmod(0o644)
        self.assertIsNone(account_runtime.linux_wall(env), "a nexus-sandbox that cannot run is none")

    def test_walled_names_every_env_the_wall_does_not_pass_by_itself(self):
        env = {"PATH": "/bin", "HOME": "/h", "LANG": "C", "GROK_HOME": "/h/.grok", "TMPDIR": "/h/.grok/tmp"}
        command = ["/b/nexus-sandbox", "--exec", "/b/grok", "--", "/b/grok", "agent"]
        self.assertEqual(account_runtime.walled(command, env),
                         ["/b/nexus-sandbox", "--env", "GROK_HOME", "--env", "TMPDIR", "--exec", "/b/grok", "--",
                          "/b/grok", "agent"])
        # Not a wall's command: as it is.
        self.assertEqual(account_runtime.walled(["/usr/bin/sandbox-exec", "-p", "x", "/b/grok"], env),
                         ["/usr/bin/sandbox-exec", "-p", "x", "/b/grok"])

    def test_the_mcp_command_is_nc_or_the_walls_dial(self):
        self.assertEqual(account_runtime.mcp_spec("/s/sock"), {"command": "/usr/bin/nc", "args": ["-U", "/s/sock"]})
        self.assertEqual(account_runtime.mcp_spec("/s/sock", Path("/b/nexus-sandbox")),
                         {"command": "/b/nexus-sandbox", "args": ["dial"]})


class LinuxCommands(unittest.TestCase):
    """Each harness's command on Linux, built on any machine: the wall's flags are the macOS profile's grants."""

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.env, self.wall = fake_build(self.root)
        self.home = self.root / "home"
        self.home.mkdir(mode=0o700)
        self.binary = self.root / "vendor"
        self.binary.write_text("#!/bin/sh\n")
        self.binary.chmod(0o755)
        for module in (grok_account, antigravity_account):
            self.enterContext(patch.object(module, "LINUX", True))
            self.enterContext(patch.object(module, "linux_wall", lambda: self.wall))

    def flags(self, command):
        cut = command.index("--")
        return command[:cut], command[cut + 1:]

    def test_grok_runs_alone_reads_its_account_writes_its_data_and_reaches_port_443(self):
        command = grok_account._command(str(self.binary), self.home)
        wall, rest = self.flags(command)
        self.assertEqual(wall, [str(self.wall), "--exec", str(self.binary), "--read", str(self.home),
                                "--write", str(self.home / ".grok"), "--net-tcp", "443"])
        self.assertEqual(rest, [str(self.binary)])

    def test_grok_with_project_tools_may_run_the_dial_and_has_the_descriptor(self):
        command = grok_account._command(str(self.binary), self.home, "/s/sock", 7)
        wall, _ = self.flags(command)
        self.assertEqual(wall[-4:], ["--exec", str(self.wall), "--dial-fd", "7"])
        with self.assertRaisesRegex(ValueError, "dial descriptor"):
            grok_account._command(str(self.binary), self.home, "/s/sock")

    def test_antigravity_reads_its_account_writes_data_and_tmp_and_has_its_own_listener(self):
        command = antigravity_account.login_command(str(self.binary), self.home)
        wall, rest = self.flags(command)
        self.assertEqual(wall, [str(self.wall), "--exec", str(self.binary), "--read", str(self.home),
                                "--write", str(self.home / ".gemini"), "--write", str(self.home / "tmp"),
                                "--net-tcp", "443", "--net-tcp", "ephemeral"])
        self.assertEqual(rest, [str(self.binary), "acp", "--disable-telemetry", "--gemini-dir",
                                str(self.home / ".gemini"), "--cli_dir_name=.", "--login"])
        room = self.home / "room" / "project-1"
        room.mkdir(parents=True)
        command = antigravity_account.chat_command(str(self.binary), self.home, str(room), project_socket="/s/sock",
                                                   dial_fd=5)
        wall, rest = self.flags(command)
        self.assertEqual(wall[-4:], ["--exec", str(self.wall), "--dial-fd", "5"])
        self.assertNotIn(str(room), wall, "a project's room is inside the account, which is read already")
        self.assertEqual(rest[-3:], ["--agent", "nexus-project", "--sandbox"])

    def test_without_the_wall_neither_starts(self):
        for module in (grok_account, antigravity_account):
            with self.subTest(module=module.__name__), patch.object(module, "linux_wall", lambda: None):
                with self.assertRaisesRegex(ValueError, "nexus-sandbox"):
                    module.login_command(str(self.binary), self.home)


class CheckPerPlatform(unittest.TestCase):
    """The check's harness step: what it says on each platform, for a harness walled on Linux and for Codex."""

    def setUp(self):
        self.root = self.enterContext(tempfile.TemporaryDirectory())

    def check(self, provider, harness, platform, env):
        args = SimpleNamespace(harness=harness, no_sandbox=False)
        driver.check_sandbox(args, provider, False, platform=platform, env=env)

    def test_linux_with_a_wall_this_kernel_holds_is_ready(self):
        env, _ = fake_build(self.root)
        with patch.dict(os.environ, env):
            for provider, harness in ((grok_account, "grok"), (antigravity_account, "antigravity")):
                with self.subTest(harness=harness):
                    self.check(provider, harness, "linux", env)

    def test_linux_whose_kernel_cannot_hold_the_wall_says_nexus_sandboxs_reason(self):
        env, wall = fake_build(self.root, "CHECK FAILED backend=landlock abi=3 reason=landlock abi 3 is below 6", 1)
        with patch.dict(os.environ, env), self.assertRaises(driver.CheckFailure) as caught:
            self.check(grok_account, "grok", "linux", env)
        self.assertIn("landlock abi 3 is below 6", str(caught.exception))
        self.assertIn("wsl --update", caught.exception.fix)
        self.assertEqual(caught.exception.fields, {"path": str(wall), "status": 1})

    def test_linux_with_no_wall_in_the_build_names_where_it_should_be(self):
        env, wall = fake_build(self.root)
        wall.unlink()
        with self.assertRaises(driver.CheckFailure) as caught:
            self.check(antigravity_account, "antigravity", "linux", env)
        self.assertEqual(caught.exception.fields, {"path": str(wall), "errno": "ENOENT"})
        self.assertIn("nexus-sandbox", str(caught.exception))

    def test_no_mac_text_where_linux_runs_it_and_codex_keeps_its_own(self):
        with self.assertRaises(driver.CheckFailure) as caught:
            self.check(grok_account, "grok", "win32", {})
        self.assertIn("on Linux, nexus-sandbox", str(caught.exception))
        self.assertIn("WSL2", caught.exception.fix)
        with self.assertRaises(driver.CheckFailure) as caught:
            self.check(codex_account, "codex", "linux", {})
        self.assertEqual(caught.exception.fix, "Run this AI on a Mac, where the sandbox Codex needs is available.")


class DialRelay(unittest.IsolatedAsyncioTestCase):
    """The driver's end of --dial-fd: each descriptor the wall sends is joined to the project socket, both ways, with
    each end passed on; anything that is not a unix stream socket is refused. The wall's side (nexus-sandbox dial) is
    played by the test: one byte with one end of a fresh socketpair attached, as dial.go sends it."""

    async def asyncSetUp(self):
        self.root = self.enterContext(tempfile.TemporaryDirectory(dir=os.environ.get("NEXUS_SOCKET_ROOT")))
        self.path = os.path.join(self.root, "s")
        self.seen = []

        async def echo(reader, writer):
            while line := await reader.readline():
                self.seen.append(line)
                writer.write(b"re:" + line)
                await writer.drain()
            writer.close()

        self.server = await asyncio.start_unix_server(echo, self.path)
        self.addAsyncCleanup(self.close)

    async def close(self):
        self.server.close()
        await self.server.wait_closed()

    def dial(self, wall_fd):
        mine, theirs = socket.socketpair()
        send(wall_fd, theirs.fileno())
        theirs.close()
        mine.setblocking(False)
        return mine

    async def test_two_dials_reach_the_socket_each_on_its_own(self):
        loop = asyncio.get_running_loop()
        async with dial.dial_link(self.path) as fd:
            a, b = self.dial(fd), self.dial(fd)
            await loop.sock_sendall(a, b"one\n")
            await loop.sock_sendall(b, b"two\n")
            self.assertEqual(await asyncio.wait_for(loop.sock_recv(a, 64), 5), b"re:one\n")
            self.assertEqual(await asyncio.wait_for(loop.sock_recv(b, 64), 5), b"re:two\n")
            a.shutdown(socket.SHUT_WR)
            self.assertEqual(await asyncio.wait_for(loop.sock_recv(a, 64), 5), b"", "the end is passed on both ways")
            a.close()
            b.close()
        self.assertEqual(sorted(self.seen), [b"one\n", b"two\n"])

    async def test_a_descriptor_that_is_not_a_unix_stream_socket_is_refused(self):
        with tempfile.TemporaryFile() as f:
            async with dial.dial_link(self.path) as fd:
                with self.assertLogs(level="WARNING") as logs:
                    send(fd, f.fileno())
                    for _ in range(100):
                        if logs.records:
                            break
                        await asyncio.sleep(0)
                self.assertIn("refused", logs.output[0])
        self.assertEqual(self.seen, [])


class RealDial(unittest.IsolatedAsyncioTestCase):
    """The packaged wall's own dial (NEXUS_TEST_SANDBOX, built from tools/sandbox as ci.yml builds it) reaching the
    project socket through the driver's end: on Linux, a line sent into a walled `nexus-sandbox dial` comes back from
    the socket's server; on macOS --dial-fd is refused, the profile saying the same (a unix socket is reachable)."""

    async def test_a_dial_inside_the_wall_reaches_the_project_socket(self):
        from test_project_tools import built
        wall = built("NEXUS_TEST_SANDBOX", "nexus-sandbox", "tools/sandbox")
        root = self.enterContext(tempfile.TemporaryDirectory(dir=os.environ.get("NEXUS_SOCKET_ROOT")))
        path = os.path.join(root, "s")

        async def echo(reader, writer):
            while line := await reader.readline():
                writer.write(b"re:" + line)
                await writer.drain()
            writer.close()

        server = await asyncio.start_unix_server(echo, path)
        async with server, dial.dial_link(path) as fd:
            proc = await asyncio.create_subprocess_exec(
                wall, "--read", root, "--exec", wall, "--dial-fd", str(fd), "--", wall, "dial", cwd=root,
                stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
                pass_fds=(fd,))
            out, err = await asyncio.wait_for(proc.communicate(b"hello\n"), 20)
        if sys.platform.startswith("linux"):
            self.assertEqual((proc.returncode, out), (0, b"re:hello\n"), err.decode())
        else:
            self.assertEqual(proc.returncode, 2, err.decode())
            self.assertIn(b"--dial-fd is Linux only", err)


if __name__ == "__main__":
    unittest.main()
