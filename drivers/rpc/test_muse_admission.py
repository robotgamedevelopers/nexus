"""Muse's host command admission (driver.harness_busy, Rpc._call, Rpc.read, Turn.steer_busy): Aurora's driver of
2026-12-20 15:26Z, whose turn/start Muse refused with "host command admission capacity 4 is exhausted" while seven
sub-agents' approvals held its slots; the refusal ended the turn and the driver, and the sub-agents with it. Muse's
limit is in its own binary (no setting); nexus sets none of its own on this path but the 1024 child agents (owner,
2026-12-20: "There is only one limit, 1024 max child agents."). So a command Muse cannot admit waits and is sent
again until it is admitted: never a failure, never a count of tries. The harness here is a scripted peer that answers
what the driver writes; no vendor, network or socket."""

import asyncio
import io
import json
import unittest
from contextlib import redirect_stderr
from types import SimpleNamespace
from unittest.mock import patch

from nexus_rpc import driver, subagent_limit
from nexus_rpc.backends import Failure
from nexus_rpc.driver import DECIDE, PENDING, Rpc

ROOT = "session-root"
# Muse 1.4.25's words (the Studio's server log, 2026-12-20T15:26:05Z) in its MSP error row for `overloaded`
# (`muse schema generate-json-schema`: code -32001, retryable).
FULL = {"code": -32001, "message": "host command admission capacity 4 is exhausted", "data": {"kind": "overloaded"}}
# The same words with no typed detail, and Muse's other retryable admission kind.
FULL_WORDS = {"code": -32000, "message": "host command admission capacity 4 is exhausted"}
BACKPRESSURED = {"code": -32031, "message": "backpressured", "data": {"kind": "backpressured"}}


class Peer:
    """A Muse host that refuses the first `busy` writes of each method with `error`, then admits them."""

    def __init__(self, busy, error=FULL, methods=("turn/start",)):
        self.busy = dict.fromkeys(methods, busy)
        self.error = error
        self.sent = []
        self.lines = asyncio.Queue()

    def write(self, data):
        msg = json.loads(data)
        self.sent.append(msg)
        method = msg.get("method")
        if "id" not in msg or method is None:
            return
        if self.busy.get(method, 0) > 0:
            self.busy[method] -= 1
            self.lines.put_nowait({"jsonrpc": "2.0", "id": msg["id"], "error": self.error})
        elif method == "turn/start":
            self.lines.put_nowait({"jsonrpc": "2.0", "method": "turn/started",
                                   "params": {"sessionId": ROOT, "turnId": "t1"}})
            self.lines.put_nowait({"jsonrpc": "2.0", "id": msg["id"], "result": {"turnId": "t1"}})
        elif method == "approval/listPending":
            self.lines.put_nowait({"jsonrpc": "2.0", "id": msg["id"], "result": {"sessionId": ROOT, "approvals": [
                {"sessionId": ROOT, "approvalId": "a1", "toolName": "mcp__nexus__project_shell",
                 "currentRequirementId": {"stage": 1}, "choices": [{"id": "allow_once"}]}]}})
        else:
            self.lines.put_nowait({"jsonrpc": "2.0", "id": msg["id"], "result": {}})

    async def drain(self):
        pass

    async def readline(self):
        return json.dumps(await self.lines.get()).encode() + b"\n"


class Proc:
    def __init__(self, peer):
        self.stdin = self.stdout = peer


def rpc_for(peer, harness="muse"):
    return Rpc(Proc(peer), harness=harness)


FAST = patch.object(driver, "ADMISSION_WAITS", (0.0, 0.001))


class Classified(unittest.TestCase):
    def test_muse_admission_refusals_are_busy(self):
        for err in (FULL, FULL_WORDS, BACKPRESSURED, {"code": -32001, "message": "x"}):
            with self.subTest(err=err):
                self.assertTrue(driver.harness_busy("muse", err))

    def test_not_busy(self):
        self.assertFalse(driver.harness_busy("codex", FULL))            # Muse's own words only
        self.assertFalse(driver.harness_busy("muse", {"code": -32030, "message": "commandRejected"}))
        self.assertFalse(driver.harness_busy("muse", {**FULL, "data": {"kind": "overloaded", "retryable": False}}))
        self.assertFalse(driver.harness_busy("muse", None))

    def test_waits_are_pacing_not_a_count(self):
        # Every try past the table waits its last entry: there is no try after which the driver gives up.
        last = driver.ADMISSION_WAITS[-1]
        for tries in (len(driver.ADMISSION_WAITS), 100, 10**6):
            self.assertEqual(driver.admission_wait(tries), last)


class TurnStartWaitsForAdmission(unittest.TestCase):
    def call(self, peer, method="turn/start", params=None):
        rpc = rpc_for(peer)
        params = params or {"sessionId": ROOT, "commandId": "first", "input": [], "displayText": "go"}

        async def run():
            return await rpc.call(method, params, quota_provider="muse")
        with FAST, redirect_stderr(io.StringIO()) as err:
            return asyncio.run(run()), rpc, err.getvalue()

    def test_aurora_turn_start_survives_the_refusal(self):
        # 2026-12-20 15:26:05Z: the refusal that ended Aurora's turn and driver. Now the turn starts once Muse admits it.
        peer = Peer(busy=3)
        result, rpc, log = self.call(peer)
        self.assertEqual(result, {"turnId": "t1"})
        starts = [m for m in peer.sent if m.get("method") == "turn/start"]
        self.assertEqual(len(starts), 4)
        # Each try is a new command: the refused ones were never admitted.
        self.assertEqual(len({m["params"]["commandId"] for m in starts}), 4)
        self.assertEqual(rpc.admission_waits, 3)
        self.assertIn("waits for the harness's admission", log)
        self.assertIsNone(rpc.calling)

    def test_no_count_of_refusals_ends_the_call(self):
        # The only admission limit on this path is the 1024 child agents: Muse's refusals are waited out, however many.
        peer = Peer(busy=500)
        result, rpc, _ = self.call(peer)
        self.assertEqual(result, {"turnId": "t1"})
        self.assertEqual(rpc.admission_waits, 500)

    def test_words_alone_and_backpressure_wait_too(self):
        for err in (FULL_WORDS, BACKPRESSURED):
            with self.subTest(err=err):
                result, _, _ = self.call(Peer(busy=2, error=err))
                self.assertEqual(result, {"turnId": "t1"})

    def test_events_read_while_waiting_are_kept(self):
        peer = Peer(busy=1)
        peer.lines.put_nowait({"jsonrpc": "2.0", "method": "item/updated", "params": {"sessionId": ROOT}})
        result, rpc, _ = self.call(peer)
        self.assertEqual(result, {"turnId": "t1"})
        self.assertIn(("item/updated", {"sessionId": ROOT}), list(rpc.events))

    def test_many_notifications_while_waiting_never_end_the_turn(self):
        # Sub-agents report while the turn waits for Muse's admission: their number never ends the turn (this was a
        # failure at 4096 kept notifications, "The harness sent too many pending notifications.").
        peer = Peer(busy=1)
        for i in range(5000):
            peer.lines.put_nowait({"jsonrpc": "2.0", "method": "item/updated", "params": {"sessionId": ROOT, "n": i}})
        with patch.object(driver, "ADMISSION_WAITS", (1.0,)):
            result, rpc, _ = self.call(peer)
        self.assertEqual(result, {"turnId": "t1"})
        self.assertGreaterEqual(len(rpc.events), 5000)

    def test_muse_ceiling_is_the_vendors(self):
        # Muse 1.4.25 itself refuses agents.execution_capacity over 64 at startup (checked on the Studio 2026-12-20:
        # 64 serves; 65 and 1025 exit with "refusing run: the JSON type does not fit this setting"); nexus hands it the
        # most it takes, never less than the AI's own limit allows.
        self.assertEqual(subagent_limit.muse_capacity(1024), 64)
        self.assertEqual(subagent_limit.muse_capacity(7), 8)

    def test_any_other_refusal_still_fails(self):
        peer = Peer(busy=1, error={"code": -32030, "message": "command rejected"})
        with self.assertRaises(Failure):
            self.call(peer)

    def test_other_harnesses_unchanged(self):
        peer = Peer(busy=1)
        rpc = rpc_for(peer, harness="codex")
        with self.assertRaises(Failure):
            asyncio.run(rpc.call("turn/start", {}, quota_provider="codex"))


class DecideWaitsForAdmission(unittest.TestCase):
    def test_refused_decide_is_decided_again_soon(self):
        # A decide Muse could not admit is decided again within ADMISSION_REDECIDE_SECONDS, never left for the
        # APPROVAL_SWEEP_SECONDS sweep while its sub-agent's tool call waits.
        peer = Peer(busy=1, methods=("approval/decide",))
        probe = {"jsonrpc": "2.0", "method": "probe", "params": {}}
        write = peer.write

        def write_then_probe(data):     # each decide's answer is followed by a notification, so read returns
            write(data)
            if json.loads(data).get("method") == "approval/decide":
                peer.lines.put_nowait(probe)
        peer.write = write_then_probe
        rpc = rpc_for(peer)
        rpc.project_session, rpc.project_methods = ROOT, {"project_shell"}
        now = [0.0]
        rpc.clock = lambda: now[0]
        rows = [{"sessionId": ROOT, "approvalId": "a1", "toolName": "mcp__nexus__project_shell",
                 "currentRequirementId": {"stage": 1}, "choices": [{"id": "allow_once"}]}]

        async def run():
            rpc.last_sweep = 0.0
            peer.lines.put_nowait({"jsonrpc": "2.0", "id": f"{PENDING}0",
                                   "result": {"sessionId": ROOT, "approvals": rows}})
            self.assertEqual(await rpc.read(), probe)        # the decide was refused: Muse could not admit it
            self.assertEqual(rpc.sweep_due, driver.ADMISSION_REDECIDE_SECONDS)
            self.assertNotIn("a1", rpc.decided)
            now[0] = driver.ADMISSION_REDECIDE_SECONDS      # well before APPROVAL_SWEEP_SECONDS
            self.assertEqual(await rpc.read(), probe)        # swept, decided again, admitted
            self.assertIsNone(rpc.sweep_due)
        with patch("nexus_rpc.project_tools.muse_choice", return_value="allow_once"), \
                redirect_stderr(io.StringIO()) as err:
            asyncio.run(run())
        methods = [m.get("method") for m in peer.sent]
        self.assertEqual(methods, ["approval/decide", "approval/listPending", "approval/decide"])
        decides = [m for m in peer.sent if m.get("method") == "approval/decide"]
        self.assertNotEqual(decides[0]["params"]["commandId"], decides[1]["params"]["commandId"])
        self.assertTrue(all(m["id"].startswith(DECIDE) for m in decides))
        self.assertIn("waits for Muse's admission", err.getvalue())
        self.assertNotIn("refused approval/decide", err.getvalue())
        self.assertEqual(rpc.admission_waits, 1)


class SteerWaitsForAdmission(unittest.TestCase):
    def test_steer_offered_again_not_held_as_refused(self):
        # 2026-12-07 15:28Z: Muse refused a turn/steer the same way, and the message was held back as refused until
        # the next turn. Now it is offered again, a new command, until Muse admits it.
        peer = Peer(busy=2, methods=("turn/steer",))
        peer.write_plain = peer.write

        def write(data):
            peer.write_plain(data)
            if json.loads(data).get("method") == "turn/steer":
                peer.lines.put_nowait({"jsonrpc": "2.0", "method": "probe", "params": {}})
        peer.write = write
        rpc = rpc_for(peer)

        async def run():
            with patch.object(driver, "emit"):
                turn = driver.Turn(SimpleNamespace(harness="muse", cwd="/tmp", model="", effort=""), "first", 1)
                turn.take_steer(1, "please also check the logs", person=True)
                await turn.steering(rpc, "turn/steer", lambda text: {
                    "commandId": backends_uuid7(), "sessionId": ROOT, "expectedTurnId": "t1",
                    "input": [{"type": "text", "text": text}]})
                for _ in range(3):      # each try: its answer read (busy, busy, admitted)
                    await rpc.read()
                    await asyncio.sleep(0.01)
                return turn
        with FAST, redirect_stderr(io.StringIO()) as err:
            turn = asyncio.run(run())
        steers = [m for m in peer.sent if m.get("method") == "turn/steer"]
        self.assertEqual(len(steers), 3)
        self.assertEqual(len({m["params"]["commandId"] for m in steers}), 3)
        self.assertEqual(turn.refused, set())
        self.assertEqual(turn.steers, [])           # taken in
        self.assertEqual(rpc.admission_waits, 2)
        self.assertIn("a steer waits for Muse's admission", err.getvalue())


def backends_uuid7():
    from nexus_rpc.backends import uuid7
    return uuid7()


class OneLimit(unittest.TestCase):
    def test_the_child_agent_limit_is_1024(self):
        # The owner's one limit (2026-12-20: "There is only one limit, 1024 max child agents. Set intentionally high
        # so we don't hit it."), what the server hands every driver unless ais.json says otherwise.
        self.assertEqual(subagent_limit.DEFAULT, 1024)
        self.assertEqual(subagent_limit.MOST, 1024)
        self.assertEqual(subagent_limit.parse("1024"), 1024)


if __name__ == "__main__":
    unittest.main()
