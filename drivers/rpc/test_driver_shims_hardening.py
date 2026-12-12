"""Regression tests for security, bounds, and lifecycle hardening across drivers/rpc/ shims."""

import asyncio
import io
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from nexus_rpc import backends, bus_tool, driver, enroll, reach


def _png_bytes(width=2, height=2):
    import zlib
    def chunk(kind, data):
        import binascii
        crc = binascii.crc32(kind + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", crc)
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    raw = b"\x00" + b"\x00\x00\x00\x00" * width
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw * height)) + chunk(b"IEND", b"")


class FakeStreamProc:
    def __init__(self, lines):
        self.pid = 42424
        self.returncode = None
        self.stdin = mock.MagicMock()
        self.stdin.write = mock.MagicMock()
        self.stdin.drain = mock.AsyncMock()
        self.stdout = mock.AsyncMock()
        self.stdout.readline = mock.AsyncMock(side_effect=lines)
        self._transport = mock.MagicMock()

    async def communicate(self):
        return b"", b""


class RpcBoundsTests(unittest.TestCase):
    def test_rpc_read_rejects_nan_nondict_malformed_json_and_bad_steer_id(self):
        for payload in (
            b'{"id":1,"result":{"v":NaN}}\n',
            b'[1, 2, 3]\n',
            b'12345\n',
            b'{bad json\n',
            b'\xff\xfe\n',
        ):
            rpc = driver.Rpc(FakeStreamProc([payload]))
            with self.assertRaises(backends.Failure):
                asyncio.run(rpc.read())

        for bad_id in ("nexus-steer-notnum", "nexus-steer-+1", "nexus-steer-" + "9" * 50):
            line = json.dumps({"id": bad_id, "result": {}}).encode() + b"\n"
            rpc = driver.Rpc(FakeStreamProc([line]))
            rpc.steered = lambda ident, ok: None
            with self.assertRaises(backends.Failure):
                asyncio.run(rpc.read())

    def test_rpc_event_normalizes_non_dict_params(self):
        lines = [
            b'{"method":"session/update","params":["bad"]}\n',
            b'{"method":"session/update","params":"bad"}\n',
        ]
        rpc = driver.Rpc(FakeStreamProc(lines))
        self.assertEqual(asyncio.run(rpc.event()), ("session/update", {}))
        self.assertEqual(asyncio.run(rpc.event()), ("session/update", {}))

    def test_end_harness_tolerates_killpg_permission_error_and_nonpositive_pid(self):
        proc = FakeStreamProc([])
        proc.pid = 42424
        proc.communicate = mock.AsyncMock(side_effect=TimeoutError())
        with (
            mock.patch("asyncio.timeout", return_value=mock.MagicMock(__enter__=lambda s: None, __exit__=lambda s, *a: False)),
            mock.patch("os.killpg", side_effect=PermissionError("zombie pgid")),
        ):
            asyncio.run(driver.end_harness(proc, None, stopped=False, grace=0))

        proc_zero = FakeStreamProc([])
        proc_zero.pid = 0
        proc_zero.communicate = mock.AsyncMock(side_effect=TimeoutError())
        with (
            mock.patch("asyncio.timeout", return_value=mock.MagicMock(__enter__=lambda s: None, __exit__=lambda s, *a: False)),
            mock.patch("os.killpg", side_effect=AssertionError("killpg(0) must never run")),
        ):
            asyncio.run(driver.end_harness(proc_zero, None, stopped=False, grace=0))

    def test_check_commit_kills_process_group_on_timeout(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / ".git").mkdir()
            fake_proc = mock.MagicMock()
            fake_proc.pid = 51515
            fake_proc.communicate.side_effect = subprocess.TimeoutExpired(cmd=["codex"], timeout=10)
            fake_proc.wait = mock.MagicMock()
            fake_proc.__enter__ = lambda s: s
            fake_proc.__exit__ = lambda s, *a: False

            args = SimpleNamespace(
                binary="/bin/codex",
                account_home=Path(tmp),
                cwd=tmp,
                keep_out=[],
                limit=True,
                write_dir=[],
                read_dir=[],
                harness="codex",
                no_sandbox=False,
            )
            fake_provider = SimpleNamespace(commit_probe_command=lambda *a, **kw: ["/bin/sh", "-c", "sleep 60"])
            with (
                mock.patch("subprocess.Popen", return_value=fake_proc),
                mock.patch("nexus_rpc.driver.process_env", return_value={"HOME": tmp, "PATH": "/bin"}),
                mock.patch("os.killpg") as mock_killpg,
            ):
                with self.assertRaises(driver.CheckFailure):
                    driver.check_commit(args, fake_provider)
            mock_killpg.assert_called_once_with(51515, signal.SIGKILL)


class BackendsHardeningTests(unittest.TestCase):
    def test_jpeg_truncated_sof_segment_rejected(self):
        # SOF0 marker with seglen=2 (zero payload bytes) followed by decoy dimensions 5x5.
        bad_jpeg = bytes([0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x02, 0x08, 0x00, 0x05, 0x00, 0x05, 0xFF, 0xD9])
        self.assertIsNone(backends.image_extent(bad_jpeg, "image/jpeg"))

    def test_pasted_images_requires_trailing_boundary(self):
        hex24 = "0123456789abcdef01234567"
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp) / "incoming" / hex24
            d.mkdir(parents=True)
            (d / "shot").write_bytes(_png_bytes(1, 1))
            (d / "shot.png").write_bytes(_png_bytes(3, 4))
            imgs, refused = backends.pasted_images(f"see incoming/{hex24}/shot.png please", tmp)
            self.assertEqual(refused, [])
            self.assertEqual([(rel, k) for rel, k, _ in imgs], [(f"incoming/{hex24}/shot.png", "image/png")])

    def test_quota_and_acp_update_tolerate_nan_and_malformed_payloads(self):
        self.assertIsNone(backends._instant(float("nan")))
        self.assertIsNone(backends._instant(float("inf")))
        self.assertIsNone(backends._instant("2026-12-06T12:00:00"))
        self.assertIsNone(backends.reset_in("Resets in 10m", float("nan")))

        turn = mock.MagicMock()
        turn.harness = "grok"
        turn.sid = "s1"
        turn.agents = None
        turn.resets_at = None
        # Should ignore NaN/Inf safely without crashing round() / int().
        backends.grok_quota(turn, {
            "config": {
                "creditUsagePercent": float("nan"),
                "currentPeriod": {"start": "2026-12-01T00:00:00Z", "end": "2026-12-08T00:00:00Z"},
            }
        })
        turn.quota.assert_not_called()

        # Malformed session/update shapes must not raise AttributeError/KeyError.
        upd = backends.acp_update(turn)
        upd("session/update", {"sessionId": "s1", "update": None})
        upd("session/update", {"sessionId": "s1", "update": {"sessionUpdate": "agent_message_chunk", "content": "text"}})
        self.assertIsNone(backends.codex_started(turn, "turn/started", {"threadId": "s1", "turn": None}))

    def test_muse_turn_handles_malformed_turn_completed_without_keyerror(self):
        turn = mock.MagicMock()
        turn.sid = "s1"
        turn.agents = mock.MagicMock()
        turn.agents.update.return_value = []
        turn.steering = mock.AsyncMock()
        turn.steered_end = mock.AsyncMock()
        events = [
            ("turn/completed", {"sessionId": "s1"}),
            ("turn/completed", {"sessionId": "s1", "turnId": "t1"}),
        ]
        rpc = mock.MagicMock()
        rpc.event = mock.AsyncMock(side_effect=events)
        with mock.patch.object(backends, "muse_owed", new=mock.AsyncMock()), \
             mock.patch.object(backends, "muse_recovered", new=mock.AsyncMock()), \
             mock.patch.object(backends, "muse_slots", new=mock.AsyncMock()):
            with self.assertRaises(backends.Failure):
                asyncio.run(backends.muse_turn(rpc, turn, "t1"))


class BusToolHardeningTests(unittest.TestCase):
    def test_subject_byte_limit_enforced(self):
        # 1500 4-byte emoji = 1500 chars <= 4096, but 6000 UTF-8 bytes > 4096.
        emoji_subj = "\U0001f680" * 1500
        with self.assertRaises(ValueError):
            bus_tool.send("emma@127.0.0.1:6379", {"to": "rowan", "subject": emoji_subj, "body": "hi"})

    def test_main_loop_handles_bad_json_nondict_and_null_params(self):
        script = "\n".join([
            "{not json",
            "123",
            json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": None}),
            json.dumps({"jsonrpc": "2.0", "id": 2, "method": "ping"}),
            "",
        ])
        proc = subprocess.run(
            [sys.executable, "-m", "nexus_rpc.bus_tool", "emma@127.0.0.1:6379"],
            input=script,
            text=True,
            capture_output=True,
            cwd=str(Path(__file__).resolve().parent),
            timeout=10,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        rows = [json.loads(ln) for ln in proc.stdout.strip().splitlines()]
        self.assertEqual(len(rows), 4)
        self.assertEqual(rows[0]["error"]["code"], -32700)
        self.assertEqual(rows[1]["error"]["code"], -32600)
        self.assertIn("error", rows[2])
        self.assertEqual(rows[3], {"id": 2, "jsonrpc": "2.0", "result": {}})


class ReachAndEnrollHardeningTests(unittest.TestCase):
    def test_reach_tail_closes_pipe_on_fdopen_failure(self):
        closed_fds = []
        real_close = os.close
        def spy_close(fd):
            closed_fds.append(fd)
            return real_close(fd)
        with (
            mock.patch("os.pipe", return_value=(100, 101)),
            mock.patch("os.fdopen", side_effect=OSError("fdopen fail")),
            mock.patch("os.close", side_effect=spy_close) if False else mock.patch("os.close") as mclose,
        ):
            with self.assertRaises(OSError):
                asyncio.run(reach.Tail.open())
            self.assertTrue({100, 101}.issubset({call.args[0] for call in mclose.call_args_list}))

    def test_reach_log_text_ignores_symlinks_and_fifos(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "home"
            log_dir = home / ".gemini" / "antigravity-cli" / "log"
            log_dir.mkdir(parents=True)
            secret = Path(tmp) / "secret.txt"
            secret.write_text("token may still be valid\n")
            os.symlink(secret, log_dir / "01-link.log")
            os.mkfifo(log_dir / "02-pipe.log")
            good = log_dir / "03-real.log"
            good.write_text("clean log line\n")
            txt = reach.log_text("antigravity", home, since=0.0)
            self.assertNotIn("token may still be valid", txt)
            self.assertIn("clean log line", txt)

    def test_enroll_login_start_closes_master_on_value_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            login = enroll.Login("codex", "a1", Path(tmp), ["/bin/false"], {"HOME": tmp, "PATH": "/bin"})
            with (
                mock.patch("pty.openpty", return_value=(200, 201)),
                mock.patch("termios.tcgetattr", side_effect=ValueError("bad tty")),
                mock.patch("os.close") as mclose,
            ):
                login.start()
            self.assertEqual({call.args[0] for call in mclose.call_args_list}, {200, 201})

    def test_portal_handler_sets_socket_timeout(self):
        self.assertTrue(hasattr(enroll.Handler, "setup"))
        sock = mock.MagicMock()
        sock.makefile.return_value = io.BytesIO()
        handler = object.__new__(enroll.Handler)
        handler.request = sock
        handler.client_address = ("127.0.0.1", 12345)
        handler.server = mock.MagicMock()
        with mock.patch("http.server.BaseHTTPRequestHandler.setup", return_value=None):
            handler.setup()
        sock.settimeout.assert_called_once()
        self.assertGreater(sock.settimeout.call_args.args[0], 0)


if __name__ == "__main__":
    unittest.main()
