"""Synthetic launch contracts. Neither the helper nor a vendor process runs in these tests."""

import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import AsyncMock, Mock, patch

from nexus_rpc import account_runtime, backends, grok_account, muse_account, refresh_catalog


# The release's literal Grok profile and project suffix, before the shared profile builder.
GROK_PROFILE = (Path(__file__).parent / "fixtures/grok-db87c4c8.sb").read_bytes()
PROJECT_SUFFIX = """
(allow process-fork)
(allow process-exec file-read* file-map-executable (literal "/usr/bin/nc"))
(allow network-outbound (literal (param "SOCKET")))
"""


class MuseWall(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.home = self.root / "isolated"
        self.home.mkdir(mode=0o700)
        self.exe = self.root / "vendor"
        self.exe.touch()
        self.wall = self.root / "nexus-sandbox"
        self.write = [self.home / path for path in
                      (".config/muse", ".local/share/muse", ".local/state/muse", ".cache/muse", "tmp")]
        self.socket = str(self.root / "tools")
        self.cwd = self.root / "project"

    def command(self, linux, **options):
        with patch.object(muse_account, "LINUX", linux, create=True), \
                patch.object(muse_account, "linux_wall", return_value=self.wall, create=True), \
                patch("sys.platform", "linux" if linux else "darwin"), \
                patch.object(Path, "is_file", return_value=True):
            command = muse_account.chat_command(self.exe, self.home, self.cwd, **options)
            self.assertNotEqual(command[0], str(self.exe), "a conversation must launch through its wall")
            return command

    def test_linux_uses_the_shared_launcher_and_only_dials_for_tools(self):
        self.assertTrue(getattr(muse_account, "NEEDS_SANDBOX", False))
        self.assertTrue(muse_account.LINUX_WALL)
        for tools in (False, True):
            command = self.command(True, project_socket=self.socket if tools else None, dial_fd=8)
            expected = [str(self.wall), "--exec", str(self.exe), "--read", str(self.home)]
            for directory in self.write:
                expected.extend(["--write", str(directory)])
            expected.extend(["--net-tcp", "443"])
            if tools:
                expected.extend(["--exec", str(self.wall), "--dial-fd", "8"])
            expected.extend(["--", str(self.exe)])
            self.assertEqual(command[:len(expected)], expected)
            self.assertEqual(command[len(expected)], "serve")
            self.assertIn("--disable-shell", command)
            self.assertIn("--disable-write", command)
        with self.assertRaisesRegex(ValueError, "dial descriptor"):
            self.command(True, project_socket=self.socket)

    def test_grok_generated_profile_matches_the_release_byte_for_byte(self):
        self.assertEqual(grok_account._SANDBOX.encode(), GROK_PROFILE)
        self.assertEqual(grok_account.project_profile(grok_account._SANDBOX).encode(),
                         GROK_PROFILE + PROJECT_SUFFIX.encode())

    def test_mac_uses_the_same_private_profile_with_muse_state_only(self):
        for tools in (False, True):
            command = self.command(False, project_socket=self.socket if tools else None)
            self.assertEqual(command[0], "/usr/bin/sandbox-exec")
            i = command.index("-p")
            params = dict(entry.split("=", 1) for entry in command[2:i:2])
            expected = dict(zip(("CONFIG", "DATA", "STATE", "CACHE", "TMP"), map(str, self.write)))
            expected.update(BINARY=str(self.exe), ACCOUNT=str(self.home), ROOM=str(self.home / "room"))
            if tools:
                expected["SOCKET"] = self.socket
            self.assertEqual(params, expected)
            # The only differences from the pinned Grok policy are its named agent and state roots.
            profile = GROK_PROFILE.decode().replace('(literal (param "AGENT")) ', '').replace(
                '(subpath (param "DATA"))',
                '(subpath (param "CONFIG")) (subpath (param "DATA")) (subpath (param "STATE")) '
                '(subpath (param "CACHE")) (subpath (param "TMP"))')
            self.assertEqual(command[i + 1], profile + PROJECT_SUFFIX if tools else profile)
            self.assertEqual(command[i + 2:i + 4], [str(self.exe), "serve"])
            self.assertIn("(deny default)", profile)
            self.assertNotIn('(param "AGENT")', profile)

    def test_both_platforms_keep_the_same_private_write_roots(self):
        linux = self.command(True)
        mac = self.command(False)
        env = account_runtime.process_env("muse", self.home)
        self.assertEqual(env["TMPDIR"], str(self.home / "tmp"))
        self.assertTrue(all(directory.is_dir() for directory in self.write))
        for roots in ([Path(linux[i+1]) for i, flag in enumerate(linux) if flag == "--write"],
                      [Path(p.split("=", 1)[1]) for p in mac[2:mac.index("-p"):2]
                       if p.split("=", 1)[0] in ("CONFIG", "DATA", "STATE", "CACHE", "TMP")]):
            for target, allowed in ((self.home / ".local/share/muse/sessions/item", True),
                                    (self.home / "tmp/item", True), (self.home / "room/item", False),
                                    (self.home / ".local/share/muse-other/item", False),
                                    (self.root / "other/item", False), (self.cwd / "item", False)):
                self.assertEqual(any(target.is_relative_to(root) for root in roots), allowed, target)

    def test_account_discovery_uses_the_same_private_scratch_as_a_turn(self):
        class Captured(Exception):
            pass

        async def inline(fn, *args):
            return fn(*args)

        with patch.object(muse_account, "LINUX", True), patch.object(muse_account, "linux_wall", return_value=self.wall), \
                patch.object(refresh_catalog.asyncio, "to_thread", new=inline), \
                patch.object(refresh_catalog.asyncio, "create_subprocess_exec", new=AsyncMock(side_effect=Captured)) as start:
            with self.assertRaises(Captured):
                refresh_catalog.account_catalog("muse", self.exe, self.home).send(None)
        args, kwargs = start.await_args
        tmp = str(self.home / "tmp")
        self.assertEqual(kwargs["env"].get("TMPDIR"), tmp)
        self.assertEqual(kwargs["env"].get("PYTHONPYCACHEPREFIX"), tmp + "/pycache")
        self.assertEqual(args[0], str(self.wall))
        self.assertIn(("--write", tmp), list(zip(args, args[1:])))
        self.assertIn(("--env", "TMPDIR"), list(zip(args, args[1:])))
        self.assertTrue((self.home / "tmp").is_dir())

    def test_new_and_resumed_sessions_use_the_drivers_selected_transport(self):
        # Stop at dispatch. Every await completes synchronously, with no event loop, socket or provider.
        class Captured(Exception):
            pass

        for wall in (None, self.wall):
            spec = account_runtime.mcp_spec(self.socket, wall)
            turn = SimpleNamespace(account="fixture", model="fixture", resume="previous", cwd=str(self.home / "room"),
                                   credential=Mock(), provider=SimpleNamespace(subscription_tier=AsyncMock()),
                                   missing=Mock(), project_socket=self.socket, mcp_spec=spec)
            rpc = SimpleNamespace(call=AsyncMock(), notify=AsyncMock())
            with patch.object(backends, "refresh_choices", new=AsyncMock()), \
                    patch.object(backends, "uuid7", return_value="fixture"), \
                    patch.object(backends, "session", new=AsyncMock(side_effect=Captured)) as dispatch:
                with self.assertRaises(Captured):
                    backends.muse(rpc, turn).send(None)
                for method, opts in dispatch.await_args.args[1:3]:
                    self.assertEqual(opts["config"]["mcpServers"]["nexus"],
                                     {"transport": "stdio", **spec, "framing": "lineDelimitedJson"}, method)

    def test_missing_platform_helper_never_returns_a_bare_command(self):
        self.wall = None
        with self.assertRaisesRegex(ValueError, "nexus-sandbox"):
            self.command(True)
        with patch.object(muse_account, "LINUX", False, create=True), patch.object(Path, "is_file", return_value=False), \
                self.assertRaisesRegex(ValueError, "macOS sandbox"):
            muse_account.chat_command(self.exe, self.home, self.cwd)
