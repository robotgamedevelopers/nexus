import asyncio
import errno
import json
import os
import subprocess
import tempfile
import threading
import unittest
from unittest import mock
from contextlib import asynccontextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from nexus_rpc.account_runtime import process_env, without_browser
from nexus_rpc.backends import Failure, uuid7
from nexus_rpc.driver import Rpc
from nexus_rpc.muse_account import (
    chat_command,
    grant_stamp,
    login_command,
    settle_session_subagents,
    staged_login,
    subscription_tier,
)


class AccountTests(unittest.TestCase):
    def test_rejects_unsafe_room(self):
        with tempfile.TemporaryDirectory() as d:
            home = Path(d)
            (home / "room").symlink_to(home)
            with self.assertRaises(Failure):
                chat_command("muse", home, d)

    def test_muse_is_told_project_shell_writes_while_its_own_writes_are_off(self):
        # Muse runs with its own shell and writes off and tells the model so; on Studio, 2026-11-29, Aurora took her
        # session for read-only and ran no git, though project_shell writes in her home.
        from nexus_rpc.project_tools import TOOL
        with tempfile.TemporaryDirectory() as d:
            self.assertIn("--disable-write", chat_command("muse", Path(d), d))
        self.assertIn("with write access", TOOL["description"])
        self.assertIn("git commit, pull and push", TOOL["description"])

    def test_stamp_accepts_only_private_oauth_files(self):
        with tempfile.TemporaryDirectory() as d:
            home = Path(d)
            self.assertIsNone(grant_stamp(home))
            config = home / ".config" / "muse"
            config.mkdir(parents=True)
            auth = config / "auth.json"
            auth.write_text('{"providers":{"meta":{"mechanism":"api_key","access_token":"fixture"}}}')
            auth.chmod(0o600)
            self.assertIsNone(grant_stamp(home))
            auth.write_text('{"providers":{"meta":{"mechanism":"oauth","access_token":"fixture"}}}')
            info = auth.stat()
            self.assertEqual(grant_stamp(home), f"{info.st_dev}:{info.st_ino}:{info.st_size}:{info.st_mtime_ns}")
            auth.chmod(0o644)
            self.assertIsNone(grant_stamp(home))
            auth.rename(config / "previous")
            auth.symlink_to(config / "previous")
            self.assertIsNone(grant_stamp(home))

    def test_uncertain_subscription_preserves_login(self):
        class MissingStatus:
            async def call(self, method, params):
                if method == "account/read":
                    return {"state": "accountLogin", "credentialRequired": True}
                return {"tierName": "old observation"}

        with self.assertRaises(Failure) as refused:
            asyncio.run(subscription_tier(MissingStatus()))
        self.assertFalse(refused.exception.revoked)

    def test_settle_session_subagents_closes_recovery_pending_and_reopened_children_only(self):
        sid = "01a24dcc-eb12-74e1-80a9-31a8064f82a7"
        with tempfile.TemporaryDirectory() as d:
            home = Path(d)
            sdir = home / ".local/share/muse/sessions/2026/12/06" / sid
            sdir.mkdir(parents=True, mode=0o700)
            sfile = sdir / "session.jsonl"

            def ev(seq, pt, rec):
                return json.dumps({
                    "schema_version": 1, "id": uuid7(), "stream": {"kind": "session", "id": sid},
                    "sequence": seq, "recorded_at": 1_700_000_000_000_000 + seq,
                    "record_type": "event", "durability": "durable", "causation_id": None,
                    "payload_type": pt, "payload_schema_version": 1,
                    "payload": {"kind": "subagent_control", "record": rec},
                })

            initial = [
                ev(1, "subagent.control.spawn_accepted", {"kind": "spawn_accepted", "subagent_id": "subagent-1"}),
                ev(2, "subagent.control.status_updated", {"kind": "status_updated", "subagent_id": "subagent-1", "control_status": "running"}),
                ev(3, "subagent.control.result_ready", {"kind": "result_ready", "subagent_id": "subagent-1"}),
                ev(4, "subagent.control.spawn_accepted", {"kind": "spawn_accepted", "subagent_id": "subagent-2"}),
                ev(5, "subagent.control.status_updated", {"kind": "status_updated", "subagent_id": "subagent-2", "control_status": "running"}),
                ev(6, "subagent.control.recovery_available", {"kind": "recovery_available", "subagent_id": "subagent-2"}),
                ev(7, "subagent.control.owner_state_changed", {"kind": "owner_state_changed", "subagent_id": "subagent-2", "owner_state": "closed"}),
                ev(8, "subagent.control.spawn_accepted", {"kind": "spawn_accepted", "subagent_id": "subagent-3"}),
                ev(9, "subagent.control.result_ready", {"kind": "result_ready", "subagent_id": "subagent-3"}),
                ev(10, "subagent.control.attempt_admitted", {"kind": "attempt_admitted", "subagent_id": "subagent-3"}),
                ev(11, "subagent.control.status_updated", {"kind": "status_updated", "subagent_id": "subagent-3", "control_status": "running"}),
                ev(12, "subagent.control.spawn_accepted", {"kind": "spawn_accepted", "subagent_id": "subagent-4"}),
                ev(13, "subagent.control.status_updated", {"kind": "status_updated", "subagent_id": "subagent-4", "control_status": "closed"}),
            ]
            sfile.write_text("\n".join(initial) + "\n", encoding="utf-8")

            settled = settle_session_subagents(home, sid)
            self.assertEqual(settled, ["subagent-2", "subagent-3"])
            lines = [json.loads(line) for line in sfile.read_text(encoding="utf-8").splitlines()]
            self.assertEqual(len(lines), len(initial) + 2)
            self.assertEqual([lines[-2]["sequence"], lines[-1]["sequence"]], [14, 15])
            for row, expected_id in zip(lines[-2:], ("subagent-2", "subagent-3")):
                self.assertEqual(row["payload_type"], "subagent.control.status_updated")
                self.assertEqual(row["payload"]["record"], {
                    "kind": "status_updated", "subagent_id": expected_id, "control_status": "closed",
                })
            # Idempotent on a second call before another turn runs.
            before = sfile.read_bytes()
            self.assertEqual(settle_session_subagents(home, sid), [])
            self.assertEqual(sfile.read_bytes(), before)

    def test_settle_session_subagents_respects_active_lock_torn_tail_and_symlinks(self):
        import fcntl

        sid = "01a24dcc-eb12-74e1-80a9-31a8064f82a7"
        record = json.dumps({
            "schema_version": 1, "id": uuid7(), "stream": {"kind": "session", "id": sid},
            "sequence": 1, "recorded_at": 1_700_000_000_000_001, "record_type": "event",
            "durability": "durable", "causation_id": None,
            "payload_type": "subagent.control.spawn_accepted", "payload_schema_version": 1,
            "payload": {"kind": "subagent_control", "record": {"kind": "spawn_accepted", "subagent_id": "subagent-1"}},
        })
        with tempfile.TemporaryDirectory() as d:
            home = Path(d)
            sdir = home / ".local/share/muse/sessions/2026/12/06" / sid
            sdir.mkdir(parents=True, mode=0o700)
            sfile = sdir / "session.jsonl"
            sfile.write_text(record + "\n", encoding="utf-8")

            # Active .session.lock held by a running Muse host: skip without modifying.
            lock_fd = os.open(sdir / ".session.lock", os.O_CREAT | os.O_RDWR, 0o600)
            try:
                fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                self.assertEqual(settle_session_subagents(home, sid), [])
                self.assertEqual(len(sfile.read_text(encoding="utf-8").splitlines()), 1)
            finally:
                fcntl.flock(lock_fd, fcntl.LOCK_UN)
                os.close(lock_fd)

            # Torn final line without trailing newline: skip without modifying.
            sfile.write_text(record + "\n{\"torn\":", encoding="utf-8")
            self.assertEqual(settle_session_subagents(home, sid), [])
            self.assertTrue(sfile.read_text(encoding="utf-8").endswith("{\"torn\":"))

            # Symlinked session.jsonl: refused by O_NOFOLLOW.
            target = home / "outside.jsonl"
            target.write_text(record + "\n", encoding="utf-8")
            sfile.unlink()
            sfile.symlink_to(target)
            self.assertEqual(settle_session_subagents(home, sid), [])
            self.assertEqual(len(target.read_text(encoding="utf-8").splitlines()), 1)

            # Invalid session_id path traversal: refused before opening.
            self.assertEqual(settle_session_subagents(home, "../outside"), [])

    @mock.patch("time.time", return_value=1_800_000_000.0)     # the clock its closed records are stamped with
    def test_settle_session_subagents_reports_a_rewound_session_and_its_dangling_admissions(self, _clock):
        import fcntl

        # Constructed, not recorded: the record shapes Aurora's session.jsonl showed on 2026-12-21 and 12-22 (Rowan,
        # from the incident's notes). Muse resumed her session from an older checkpoint (prior_turn_count 74, then
        # 65), its sub-agent id counter went back with it, and each spawn whose reused id collided was admitted and
        # never started.
        sid = "01a24dcc-eb12-74e1-80a9-31a8064f82a7"
        with tempfile.TemporaryDirectory() as d:
            home = Path(d)
            sdir = home / ".local/share/muse/sessions/2026/12/21" / sid
            sdir.mkdir(parents=True, mode=0o700)
            sfile = sdir / "session.jsonl"
            seq = [0]

            def row(pt, payload):
                seq[0] += 1
                return json.dumps({
                    "schema_version": 1, "id": uuid7(), "stream": {"kind": "session", "id": sid},
                    "sequence": seq[0], "recorded_at": 1_700_000_000_000_000 + seq[0],
                    "record_type": "event", "durability": "durable", "causation_id": None,
                    "payload_type": pt, "payload_schema_version": 1, "payload": payload,
                })

            def control(kind, child, **rec):
                return row(f"subagent.control.{kind}", {"kind": "subagent_control",
                                                         "record": {"kind": kind, "subagent_id": child, **rec}})

            def resumed(turns, nested=False):
                payload = {"kind": "session_resumed"}
                if nested:
                    payload["record"] = {"kind": "resumed", "prior_turn_count": turns}
                else:
                    payload["prior_turn_count"] = turns
                return row("session.resumed", payload)

            def failed_spawn(child):
                return [control("spawn_accepted", child), control("resume_context_recorded", child),
                        control("attempt_admitted", child),
                        row("tool_batch.effect.terminal",
                            {"kind": "tool_batch_effect", "record": {"kind": "terminal"}})]

            lines = [
                resumed(70),
                # A child that started and finished: no dangling admission.
                control("spawn_accepted", "subagent-130"), control("attempt_admitted", "subagent-130"),
                control("start_attested", "subagent-130"), control("child_session_bound", "subagent-130"),
                control("status_updated", "subagent-130", control_status="running"),
                control("result_ready", "subagent-130"),
                resumed(74, nested=True),
                resumed(65),
                *failed_spawn("subagent-131"), *failed_spawn("subagent-132"),
                # One closed before (by this driver's settle): its admission still never started.
                *failed_spawn("subagent-133"),
                control("status_updated", "subagent-133", control_status="closed"),
                # One admitted again and started this time: not dangling.
                *failed_spawn("subagent-134"), control("start_attested", "subagent-134"),
                control("status_updated", "subagent-134", control_status="running"),
                # One admitted, started and finished, then admitted again and started: not dangling.
                control("spawn_accepted", "subagent-135"), control("attempt_admitted", "subagent-135"),
                control("start_attested", "subagent-135"), control("result_ready", "subagent-135"),
                control("attempt_admitted", "subagent-135"), control("start_attested", "subagent-135"),
                control("status_updated", "subagent-135", control_status="running"),
                # Records before the first that sets its state add a child once, so it is not counted three times.
                control("resume_context_recorded", "subagent-136"), control("resume_context_recorded", "subagent-136"),
                control("attempt_admitted", "subagent-136"),
            ]
            sfile.write_text("\n".join(lines) + "\n", encoding="utf-8")

            # Held by a running Muse host (its .session.lock): nothing read, nothing written, nothing said.
            lock_fd = os.open(sdir / ".session.lock", os.O_CREAT | os.O_RDWR, 0o600)
            try:
                fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                with self.assertNoLogs(level="WARNING"):
                    locked = settle_session_subagents(home, sid)
                self.assertEqual((locked, locked.rewound, locked.dangling), ([], None, []))
                self.assertEqual(len(sfile.read_text(encoding="utf-8").splitlines()), len(lines))
            finally:
                fcntl.flock(lock_fd, fcntl.LOCK_UN)
                os.close(lock_fd)

            unclosed = ("subagent-131", "subagent-132", "subagent-134", "subagent-135", "subagent-136")
            with self.assertLogs(level="WARNING") as logged:
                settled = settle_session_subagents(home, sid)
            self.assertEqual(settled, list(unclosed))
            self.assertEqual(settled.rewound, (74, 65))
            self.assertEqual(settled.dangling, ["subagent-131", "subagent-132", "subagent-133", "subagent-136"])
            # What the read saw is the driver's log's alone, one plain line each: nothing here goes to the AI.
            self.assertEqual([record.getMessage() for record in logged.records][:2], [
                f"muse: session {sid}: its turn count went down (prior_turn_count 74, then 65)",
                f"muse: session {sid}: 4 sub-agent admissions in its log never started"])
            # Only the closed records it always wrote, one a child: nothing new for what it saw.
            written = [json.loads(line) for line in sfile.read_text(encoding="utf-8").splitlines()[len(lines):]]
            self.assertEqual([r["payload"]["record"] for r in written], [
                {"kind": "status_updated", "subagent_id": child, "control_status": "closed"} for child in unclosed])
            # The next host's read: nothing left to close, and the same facts, with nothing written.
            before = sfile.read_bytes()
            with self.assertLogs(level="WARNING") as logged:
                again = settle_session_subagents(home, sid)
            self.assertEqual(len(logged.records), 2)
            self.assertEqual(again, [])
            self.assertEqual((again.rewound, again.dangling),
                             ((74, 65), ["subagent-131", "subagent-132", "subagent-133", "subagent-136"]))
            self.assertEqual(sfile.read_bytes(), before)

            # A later resume that counts up again is no rewind.
            with sfile.open("a", encoding="utf-8") as f:
                f.write(resumed(66) + "\n")
            with self.assertLogs(level="WARNING") as logged:
                self.assertIsNone(settle_session_subagents(home, sid).rewound)
            self.assertEqual([record.getMessage() for record in logged.records],
                             [f"muse: session {sid}: 4 sub-agent admissions in its log never started"])

            # A record too deep for the parser (made to raise, since how deep it goes is the build's): nothing read,
            # nothing written, nothing raised.
            before = sfile.read_bytes()
            with mock.patch("nexus_rpc.muse_account.json.loads", side_effect=RecursionError):
                unread = settle_session_subagents(home, sid)
            self.assertEqual((unread, unread.rewound, unread.dangling), ([], None, []))
            self.assertEqual(sfile.read_bytes(), before)

    def test_settle_session_subagents_reports_nothing_when_it_cannot_read(self):
        sid = "01a24dcc-eb12-74e1-80a9-31a8064f82a7"
        with tempfile.TemporaryDirectory() as d:
            settled = settle_session_subagents(Path(d), sid)
            self.assertEqual((settled, settled.rewound, settled.dangling), ([], None, []))
            settled = settle_session_subagents(Path(d), "../outside")
            self.assertEqual((settled, settled.rewound, settled.dangling), ([], None, []))


BINARY = os.environ.get("NEXUS_TEST_MUSE_BINARY")


class MetaFixture(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers.get("Content-Length", "0")))
        self.server.requests.append(self.path)
        status = 200
        if self.path == "/oidc/device/authorization/":
            result = {"device_code": "fixture", "user_code": "TEST-CODE", "interval": 1,
                      "expires_in": 60, "verification_uri": "https://auth.meta.com/oauth/device/"}
        elif self.path == "/oidc/device/token/" and self.server.deny_login:
            status, result = 400, {"error": "access_denied"}
        elif self.path == "/oidc/device/token/":
            result = {"access_token": "fixture-access", "refresh_token": "fixture-refresh",
                      "token_type": "Bearer", "expires_in": 3600}
        elif self.path == "/muse-code/key" and self.server.mint_unavailable:
            status, result = 503, {"error": "temporarily_unavailable"}
        elif self.path == "/muse-code/key":
            result = {"api_key": "fixture-key", "base_url": self.server.origin,
                      "is_subs_active": self.server.subscribed, "subs_tier_name": "Fixture"}
        else:
            status, result = 404, {}
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(result).encode())


@unittest.skipUnless(BINARY, "set NEXUS_TEST_MUSE_BINARY to a native Muse with MSP usage/refresh")
class NativeMuseTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name).resolve()
        self.env = process_env("muse", self.home)
        self.env.update({"http_proxy": "http://127.0.0.1:1", "https_proxy": "http://127.0.0.1:1",
                         "NO_PROXY": "127.0.0.1,localhost"})

    @asynccontextmanager
    async def host(self, *, echo=False, original_settings=False):
        cmd = chat_command(BINARY, self.home, self.home / "room")
        if echo:
            cmd[cmd.index("meta")] = "echo"
        if original_settings:
            cmd = [BINARY, "serve", "--provider", "echo"]
        p = await asyncio.create_subprocess_exec(*cmd, env=self.env, cwd=self.home / "room",
                                                 stdin=-1, stdout=-1, stderr=subprocess.DEVNULL)
        try:
            rpc = Rpc(p)
            await rpc.call("initialize", {"clientInfo": {"name": "nexus", "version": "1"},
                                          "capabilities": {"experimentalApi": True}})
            await rpc.notify("initialized", {})
            yield rpc
        finally:
            p.stdin.close()
            try:
                await asyncio.wait_for(p.wait(), 3)
            except asyncio.TimeoutError:
                p.kill()
                await p.wait()

    def issuer(self):
        fixture = ThreadingHTTPServer(("127.0.0.1", 0), MetaFixture)
        fixture.origin = "http://127.0.0.1:" + str(fixture.server_port)
        fixture.requests = []
        fixture.subscribed = True
        fixture.deny_login = False
        fixture.mint_unavailable = False
        threading.Thread(target=fixture.serve_forever, daemon=True).start()
        self.addCleanup(fixture.server_close)
        self.addCleanup(fixture.shutdown)
        self.env.update({"TBH_AUTH_BASE_URL": fixture.origin, "TBH_MINT_BASE_URL": fixture.origin})
        return fixture

    async def test_real_login_and_cold_subscription_without_model_turn(self):
        fixture = self.issuer()
        async with self.host() as rpc:
            with self.assertRaises(Failure) as signed_out:
                await subscription_tier(rpc)
            self.assertTrue(signed_out.exception.revoked)
        login = await asyncio.create_subprocess_exec(*without_browser(login_command(BINARY, self.home)),
                                                    env=self.env, cwd=self.home,
                                                    stdin=-3, stdout=-3, stderr=-3)
        self.assertEqual(await asyncio.wait_for(login.wait(), 10), 0)
        async with self.host() as rpc:
            self.assertEqual(await subscription_tier(rpc), "Fixture")
        fixture.deny_login = True
        denied = await asyncio.create_subprocess_exec(*without_browser(login_command(BINARY, self.home)),
                                                     env=self.env, cwd=self.home, stdin=-3, stdout=-3, stderr=-3)
        self.assertNotEqual(await asyncio.wait_for(denied.wait(), 10), 0)
        async with self.host() as rpc:
            self.assertEqual(await subscription_tier(rpc), "Fixture")
        fixture.subscribed = False
        async with self.host() as rpc:
            with self.assertRaisesRegex(Failure, "no active subscription"):
                await subscription_tier(rpc)
        self.assertEqual(fixture.requests, ["/oidc/device/authorization/", "/oidc/device/token/",
                                            "/muse-code/key", "/muse-code/key", "/oidc/device/authorization/",
                                            "/oidc/device/token/", "/muse-code/key", "/muse-code/key"])

    async def test_approved_login_survives_mint_outage_and_missing_receipt(self):
        from nexus_rpc import enroll, muse_account
        from nexus_rpc.account_runtime import enrolled

        fixture = self.issuer()
        fixture.mint_unavailable = True
        with staged_login(self.home) as (stage, promote):
            env = {**self.env, **process_env("muse", stage)}
            login = await asyncio.create_subprocess_exec(*without_browser(login_command(BINARY, stage)),
                                                        env=env, cwd=stage, stdin=-3, stdout=-3, stderr=-3)
            self.assertNotEqual(await asyncio.wait_for(login.wait(), 12), 0)
            self.assertIsNotNone(grant_stamp(stage))
            runner = enroll.Login("muse", "fixture", self.home, login_command(BINARY, stage), env,
                                  login_home=stage, promote=promote, module=muse_account, binary=BINARY)
            with mock.patch.object(muse_account, "process_env", return_value=env):
                with self.assertRaises(OSError) as unavailable:
                    await asyncio.to_thread(runner.commit)
                self.assertEqual(unavailable.exception.errno, errno.EAGAIN)
        self.assertFalse(enrolled(self.home, "muse"))
        self.assertIsNotNone(grant_stamp(stage))
        fixture.mint_unavailable = False
        with mock.patch.object(muse_account, "process_env", return_value=env):
            # Crash after native validation and promotion but before receipt publication.
            with mock.patch.object(enroll, "store_receipt", side_effect=OSError(errno.EIO, "interrupted")):
                with self.assertRaises(OSError):
                    await asyncio.to_thread(enroll.recover, self.home, "muse", muse_account, BINARY)
        self.assertIsNotNone(grant_stamp(self.home))
        self.assertFalse(enrolled(self.home, "muse"))
        self.assertTrue(enroll.recover(self.home, "muse", muse_account, BINARY))
        self.assertTrue(enrolled(self.home, "muse"))
        self.assertEqual(fixture.requests.count("/oidc/device/authorization/"), 1)
        self.assertEqual(fixture.requests.count("/oidc/device/token/"), 1)

    async def test_unsubscribed_replacement_keeps_original_grant(self):
        from nexus_rpc import enroll, muse_account

        fixture = self.issuer()
        fixture.subscribed = False
        config = self.home / ".config" / "muse"
        config.mkdir(parents=True)
        original = config / "auth.json"
        original.write_text('{"providers":{"meta":{"mechanism":"oauth","access_token":"old-fixture"}}}')
        original.chmod(0o600)
        prior = grant_stamp(self.home)
        with staged_login(self.home) as (stage, promote):
            env = {**self.env, **process_env("muse", stage)}
            command = without_browser(login_command(BINARY, stage))
            login = await asyncio.create_subprocess_exec(*command, env=env, cwd=stage, stdin=-3, stdout=-3, stderr=-3)
            self.assertEqual(await asyncio.wait_for(login.wait(), 10), 0)
            runner = enroll.Login("muse", "fixture", self.home, command, env, login_home=stage,
                                  promote=promote, module=muse_account, binary=BINARY, prior=prior)
            with mock.patch.object(muse_account, "process_env", return_value=env):
                with self.assertRaisesRegex(ValueError, "did not qualify"):
                    await asyncio.to_thread(runner.commit)
        self.assertEqual(grant_stamp(self.home), prior)
        self.assertFalse(stage.exists())

    async def test_empty_toolset_replaces_old_session_toolset_on_resume(self):
        session_id = None
        for original in (True, False):
            async with self.host(echo=True, original_settings=original) as rpc:
                if original:
                    session = await rpc.call("session/start", {"workspaceRoot": str(self.home / "room"),
                                                               "commandId": uuid7(), "approvalMode": "denyUnmatched"})
                else:
                    session = await rpc.call("session/resume", {"sessionId": session_id, "commandId": uuid7()})
                session_id = session["session"]["sessionId"]
                await rpc.call("view/subscribe", {"sessionId": session_id, "after": session["viewCursor"]})
                await rpc.call("turn/start", {"sessionId": session_id, "commandId": uuid7(),
                                              "input": [{"type": "text", "text": "Fixture echo."}]})
                while True:
                    method, params = await asyncio.wait_for(rpc.event(), 10)
                    if method == "turn/completed" and params["sessionId"] == session_id:
                        self.assertEqual(params["terminal"], "completed")
                        break
        session_log, = self.home.glob(f".local/share/muse/sessions/*/*/*/{session_id}/session.jsonl")
        events = [json.loads(line).get("payload", {}).get("event", {}) for line in session_log.read_text().splitlines()]
        rosters = [event for event in events if isinstance(event, dict) and "toolset" in event]
        self.assertTrue(rosters[0]["toolset"]["active_tools"])
        self.assertEqual(rosters[-1]["toolset"], {"source": "settings", "mode": "named", "active_tools": []})
        self.assertEqual(rosters[-1]["reminder_roster"]["agents"], [])

    async def test_project_room_pins_subagent_spawn_to_spark_while_parent_stays_wonder(self):
        seen = []

        def model_row(mid, effort, *, default=False):
            return {"id": mid, "object": "model", "created": 1, "owned_by": "meta", "metadata": {"muse-code": {
                "name": mid, "description": mid, "family": "muse", "release_date": "2026-01-01", "is_hidden": False,
                "roles": ["default"] if default else [], "modalities": {"input": ["text"], "output": ["text"]},
                "limit": {"context": 200000, "output": 32000}, "cost": {"input": 1.0, "output": 1.0, "cached": 0.1},
                "options": {"reasoningEffort": effort, "forceReasoning": False, "include": [],
                            "temperature": None, "top_p": None},
                "variants": [{"selector": tier, "description": tier, "options": {"reasoningEffort": tier}}
                             for tier in ("low", "medium", "high")],
            }}}

        class ScriptedMeta(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                body = json.dumps({"object": "list", "data": [
                    model_row("muse-wonder-1.0", "high", default=True),
                    model_row("muse-spark-1.3", "medium"),
                ]}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                req = json.loads(self.rfile.read(int(self.headers["Content-Length"])).decode())
                idx = len(seen)
                seen.append((req.get("model"), (req.get("reasoning") or {}).get("effort")))
                rid = f"r_{idx}"
                if idx == 0:
                    args = json.dumps({"command_id": "c1", "role": "probe", "objective": "report model"})
                    item = {"id": "fc1", "type": "function_call", "status": "completed",
                            "call_id": "call1", "name": "subagent_spawn", "arguments": args}
                    events = [
                        {"type": "response.created", "response": {"id": rid, "object": "response",
                                                                  "status": "in_progress", "model": req.get("model"), "output": []}},
                        {"type": "response.output_item.added", "output_index": 0,
                         "item": {**item, "status": "in_progress", "arguments": ""}},
                        {"type": "response.function_call_arguments.done", "output_index": 0,
                         "item_id": "fc1", "arguments": args},
                        {"type": "response.output_item.done", "output_index": 0, "item": item},
                        {"type": "response.completed", "response": {"id": rid, "object": "response",
                                                                    "status": "completed", "model": req.get("model"),
                                                                    "output": [item],
                                                                    "usage": {"input_tokens": 5, "output_tokens": 5, "total_tokens": 10}}},
                    ]
                else:
                    msg = {"id": f"m{idx}", "type": "message", "role": "assistant", "status": "completed",
                           "content": [{"type": "output_text", "text": "ok", "annotations": []}]}
                    events = [
                        {"type": "response.created", "response": {"id": rid, "object": "response",
                                                                  "status": "in_progress", "model": req.get("model"), "output": []}},
                        {"type": "response.output_item.added", "output_index": 0, "item": msg},
                        {"type": "response.output_item.done", "output_index": 0, "item": msg},
                        {"type": "response.completed", "response": {"id": rid, "object": "response",
                                                                    "status": "completed", "model": req.get("model"),
                                                                    "output": [msg],
                                                                    "usage": {"input_tokens": 5, "output_tokens": 5, "total_tokens": 10}}},
                    ]
                wire = "".join(f"event: {ev['type']}\ndata: {json.dumps({**ev, 'sequence_number': i})}\n\n"
                               for i, ev in enumerate(events)).encode() + b"data: [DONE]\n\n"
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(wire)))
                self.end_headers()
                self.wfile.write(wire)

        server = ThreadingHTTPServer(("127.0.0.1", 0), ScriptedMeta)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        port = server.server_address[1]

        cmd = [*chat_command(BINARY, self.home, self.home / "room", project_socket=self.home / "mcp"),
               "-c", f'endpoint_transport.base_url="http://127.0.0.1:{port}/v1"']
        env = {**{k: v for k, v in self.env.items() if "PROXY" not in k.upper()},
               "META_API_KEY": "fixture-key", "NO_PROXY": "127.0.0.1,localhost"}
        proc = await asyncio.create_subprocess_exec(*cmd, env=env, cwd=self.home / "room",
                                                    stdin=-1, stdout=-1, stderr=subprocess.DEVNULL)
        try:
            rpc = Rpc(proc)
            await rpc.call("initialize", {"clientInfo": {"name": "nexus", "version": "1"},
                                          "capabilities": {"experimentalApi": True, "requestedCapabilities": ["sessionMcp"]}})
            await rpc.notify("initialized", {})
            started = await rpc.call("session/start", {"commandId": uuid7(), "workspaceRoot": str(self.home / "room"),
                                                       "approvalMode": "promptUnmatched", "modelId": "muse-wonder-1.0"})
            sid = started["session"]["sessionId"]
            await rpc.call("view/subscribe", {"sessionId": sid, "after": started["viewCursor"]})
            await rpc.call("turn/start", {"sessionId": sid, "commandId": uuid7(), "displayText": "spawn",
                                          "input": [{"type": "text", "text": "spawn"}], "reasoningEffort": "high"})
            completed = 0
            while completed < 2:
                method, params = await asyncio.wait_for(rpc.event(), 10)
                if method == "turn/completed" and params.get("sessionId") == sid:
                    completed += 1
        finally:
            if proc.returncode is None:
                proc.kill()
            await proc.communicate()

        self.assertIn(("muse-wonder-1.0", "high"), seen)
        self.assertIn(("muse-spark-1.3", "medium"), seen)
        self.assertEqual(seen[0], ("muse-wonder-1.0", "high"))

    async def test_settle_session_subagents_frees_ghost_slots_after_host_crash(self):
        import time

        mode = ["hang_child"]
        spawn_outcomes = []
        sent_prompts = set()

        def model_row(mid, effort, *, default=False):
            return {"id": mid, "object": "model", "created": 1, "owned_by": "meta", "metadata": {"muse-code": {
                "name": mid, "description": mid, "family": "muse", "release_date": "2026-01-01", "is_hidden": False,
                "roles": ["default"] if default else [], "modalities": {"input": ["text"], "output": ["text"]},
                "limit": {"context": 200000, "output": 32000}, "cost": {"input": 1.0, "output": 1.0, "cached": 0.1},
                "options": {"reasoningEffort": effort, "forceReasoning": False, "include": [],
                            "temperature": None, "top_p": None},
                "variants": [{"selector": tier, "description": tier, "options": {"reasoningEffort": tier}}
                             for tier in ("low", "medium", "high")],
            }}}

        counter = [0]

        class ScriptedMeta(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                body = json.dumps({"object": "list", "data": [
                    model_row("muse-wonder-1.0", "high", default=True),
                    model_row("muse-spark-1.3", "medium"),
                ]}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                req = json.loads(self.rfile.read(int(self.headers["Content-Length"])).decode())
                idx = counter[0]
                counter[0] += 1
                rid = f"r_{idx}"
                users = [str(it.get("content")) for it in req.get("input", [])
                         if isinstance(it, dict) and it.get("role") == "user"]
                last_u = users[-1] if users else ""
                is_child = any("Role: " in u for u in users)
                for it in req.get("input", []):
                    if isinstance(it, dict) and it.get("type") == "function_call_output" and str(it.get("call_id", "")).startswith("sp_"):
                        spawn_outcomes.append((it["call_id"], json.loads(it["output"]).get("status"),
                                               json.loads(it["output"]).get("reason")))
                if is_child and mode[0] == "hang_child":
                    time.sleep(5.0)
                    return
                if not is_child and last_u.startswith("SPAWN_") and last_u not in sent_prompts:
                    sent_prompts.add(last_u)
                    cid = f"sp_{last_u}"
                    args = json.dumps({"command_id": f"cmd_{last_u}", "role": "worker", "objective": "work"})
                    item = {"id": f"fc_{idx}", "type": "function_call", "status": "completed",
                            "call_id": cid, "name": "subagent_spawn", "arguments": args}
                    events = [
                        {"type": "response.created", "response": {"id": rid, "object": "response",
                                                                  "status": "in_progress", "model": req.get("model"), "output": []}},
                        {"type": "response.output_item.added", "output_index": 0,
                         "item": {**item, "status": "in_progress", "arguments": ""}},
                        {"type": "response.function_call_arguments.done", "output_index": 0,
                         "item_id": f"fc_{idx}", "arguments": args},
                        {"type": "response.output_item.done", "output_index": 0, "item": item},
                        {"type": "response.completed", "response": {"id": rid, "object": "response",
                                                                    "status": "completed", "model": req.get("model"),
                                                                    "output": [item],
                                                                    "usage": {"input_tokens": 5, "output_tokens": 5, "total_tokens": 10}}},
                    ]
                else:
                    msg = {"id": f"m_{idx}", "type": "message", "role": "assistant", "status": "completed",
                           "content": [{"type": "output_text", "text": "ok", "annotations": []}]}
                    events = [
                        {"type": "response.created", "response": {"id": rid, "object": "response",
                                                                  "status": "in_progress", "model": req.get("model"), "output": []}},
                        {"type": "response.output_item.added", "output_index": 0, "item": msg},
                        {"type": "response.output_item.done", "output_index": 0, "item": msg},
                        {"type": "response.completed", "response": {"id": rid, "object": "response",
                                                                    "status": "completed", "model": req.get("model"),
                                                                    "output": [msg],
                                                                    "usage": {"input_tokens": 5, "output_tokens": 5, "total_tokens": 10}}},
                    ]
                wire = "".join(f"event: {ev['type']}\ndata: {json.dumps({**ev, 'sequence_number': i})}\n\n"
                               for i, ev in enumerate(events)).encode() + b"data: [DONE]\n\n"
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(wire)))
                self.end_headers()
                self.wfile.write(wire)

        server = ThreadingHTTPServer(("127.0.0.1", 0), ScriptedMeta)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        port = server.server_address[1]
        env = {**{k: v for k, v in self.env.items() if "PROXY" not in k.upper()},
               "META_API_KEY": "fixture-key", "NO_PROXY": "127.0.0.1,localhost"}

        async def open_host():
            cmd = [*chat_command(BINARY, self.home, self.home / "room", project_socket=self.home / "mcp"),
                   "-c", f'endpoint_transport.base_url="http://127.0.0.1:{port}/v1"',
                   "-c", "agents.execution_capacity=2"]
            proc = await asyncio.create_subprocess_exec(*cmd, env=env, cwd=self.home / "room",
                                                        stdin=-1, stdout=-1, stderr=subprocess.DEVNULL)
            rpc = Rpc(proc)
            await rpc.call("initialize", {"clientInfo": {"name": "nexus", "version": "1"},
                                          "capabilities": {"experimentalApi": True, "requestedCapabilities": ["sessionMcp"]}})
            await rpc.notify("initialized", {})
            return proc, rpc

        # Host 1: spawn subagent-1 under capacity=2 (1 root + 1 child) and terminate host mid-flight.
        p1, r1 = await open_host()
        try:
            started = await r1.call("session/start", {"commandId": uuid7(), "workspaceRoot": str(self.home / "room"),
                                                      "approvalMode": "promptUnmatched", "modelId": "muse-wonder-1.0"})
            sid = started["session"]["sessionId"]
            await r1.call("view/subscribe", {"sessionId": sid, "after": started["viewCursor"]})
            await r1.call("turn/start", {"sessionId": sid, "commandId": uuid7(), "displayText": "SPAWN_1",
                                         "input": [{"type": "text", "text": "SPAWN_1"}]})
            while True:
                method, params = await asyncio.wait_for(r1.event(), 10)
                if method == "item/updated" and (params.get("item") or {}).get("controlStatus") == "running":
                    break
        finally:
            p1.kill()
            await p1.communicate()

        # Settle before Host 2 starts (as Turn.run does): subagent-1 folds to closed and SPAWN_2 is accepted.
        mode[0] = "normal"
        self.assertEqual(settle_session_subagents(self.home, sid), ["subagent-1"])
        p2, r2 = await open_host()
        try:
            resumed = await r2.call("session/resume", {"commandId": uuid7(), "sessionId": sid,
                                                       "excludeItems": True, "missingInputAssets": "report"})
            await r2.call("view/subscribe", {"sessionId": sid, "after": resumed["viewCursor"]})
            listed = await r2.call("subagent/list", {"sessionId": sid})
            self.assertEqual([(row["subagentId"], row["controlStatus"]) for row in listed["subagents"]],
                             [("subagent-1", "closed")])
            turn = await r2.call("turn/start", {"sessionId": sid, "commandId": uuid7(), "displayText": "SPAWN_2",
                                                "input": [{"type": "text", "text": "SPAWN_2"}]})
            completed = 0
            while completed < 2:
                method, params = await asyncio.wait_for(r2.event(), 10)
                if method == "turn/completed" and params.get("sessionId") == sid:
                    completed += 1
        finally:
            p2.kill()
            await p2.communicate()

        self.assertIn(("sp_SPAWN_2", "accepted", None), spawn_outcomes)
