"""Muse approvals left unasked (driver.Rpc.decide, Rpc.sweep): Aurora's wedge of 2026-12-18, replayed from
fixtures/muse-1.4.25-approval-burst-unasked.json. No real time, sockets or network: the harness is a scripted pipe, a
quiet stream is the pipe raising TimeoutError (what asyncio.wait_for raises at APPROVAL_QUIET_SECONDS), and the clock
is a list the test moves."""

import asyncio
import contextlib
import io
import json
import unittest
from pathlib import Path

from nexus_rpc import driver
from nexus_rpc.backends import Failure
from nexus_rpc.driver import DECIDE, PENDING, Rpc

FIXTURE = json.loads((Path(__file__).parent / "fixtures/muse-1.4.25-approval-burst-unasked.json").read_text())
ROOT = FIXTURE["root_session"]
UNASKED = FIXTURE["unasked"]
PENDING_ROWS = FIXTURE["pending"]
SERVED = {"project_shell", "nexus_bus_send"}
QUIET = object()    # the stream says nothing for APPROVAL_QUIET_SECONDS
END = {"jsonrpc": "2.0", "method": "item/updated", "params": {"sessionId": ROOT, "item": {}}}


class Out:
    def __init__(self, script):
        self.script = list(script)

    async def readline(self):
        if not self.script:
            return b""
        line = self.script.pop(0)
        if line is QUIET:
            raise TimeoutError
        return json.dumps(line).encode() + b"\n"


class In:
    def __init__(self):
        self.sent = []

    def write(self, data):
        self.sent.append(json.loads(data))

    async def drain(self):
        pass


class Proc:
    def __init__(self, script):
        self.stdin, self.stdout = In(), Out(script)


def rpc_for(script, *, harness="muse", now=None):
    proc = Proc(script)
    rpc = Rpc(proc, harness=harness)
    rpc.project_session, rpc.project_methods = ROOT, set(SERVED)
    if now is not None:
        rpc.clock = lambda: now[0]
    return rpc, proc.stdin.sent


def decides(sent):
    return [m for m in sent if m.get("method") == "approval/decide"]


def pending_answer(n, rows):
    return {"jsonrpc": "2.0", "id": f"{PENDING}{n}", "result": {"sessionId": ROOT, "approvals": rows}}


class TheWedge(unittest.TestCase):
    def test_the_recorded_burst_asked_three_of_four(self):
        # The receipt of the wedge: the root turn's approval opened (Requested at 04:50:01.756, seq 28745) and Muse
        # logged an intake for every decide the driver sent, and none for it.
        log = FIXTURE["session_log"]
        opened = [r["payload"]["event"]["pending_action_id"] for r in log
                  if r["payload"].get("kind") == "approval" and r["payload"]["event"].get("kind") == "requested"]
        decided = [r["payload"]["record"]["approval_id"] for r in log
                   if r["payload_type"] == "runtime.approval_command_intake.received"]
        self.assertEqual(len(opened), 4)
        self.assertIn(UNASKED, opened)
        self.assertEqual(sorted(decided), sorted(a for a in opened if a != UNASKED))
        self.assertEqual([m["params"]["approvalId"] for m in FIXTURE["wire"]], [a for a in opened if a != UNASKED])

    def test_without_a_sweep_the_unasked_approval_is_never_decided(self):
        # The driver as it was: it answers what it is asked, and nothing asks it about the fourth.
        rpc, sent = rpc_for([*FIXTURE["wire"], END], harness=None)
        self.assertEqual(asyncio.run(rpc.read()), END)
        self.assertEqual([m["params"]["approvalId"] for m in decides(sent)],
                         [m["params"]["approvalId"] for m in FIXTURE["wire"]])
        self.assertNotIn(UNASKED, [m["params"]["approvalId"] for m in decides(sent)])


class Sweep(unittest.TestCase):
    def test_a_quiet_stream_reads_the_pending_approvals_and_decides_the_unasked_one(self):
        now = [0.0]
        script = [*FIXTURE["wire"], QUIET, pending_answer(1, PENDING_ROWS), END]
        rpc, sent = rpc_for(script, now=now)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(asyncio.run(rpc.read()), END)
        asked = [m["params"]["approvalId"] for m in FIXTURE["wire"]]
        listing = [m for m in sent if m.get("method") == "approval/listPending"]
        self.assertEqual(listing, [{"jsonrpc": "2.0", "id": f"{PENDING}1", "method": "approval/listPending",
                                    "params": {"sessionId": ROOT}}])
        # Each approval decided once: the three asked when asked, the unasked one from the listing, after it.
        ids = [m["params"]["approvalId"] for m in decides(sent)]
        self.assertEqual(ids, [*asked, UNASKED])
        last = decides(sent)[-1]
        self.assertGreater(sent.index(last), sent.index(listing[0]))
        self.assertEqual({k: v for k, v in last["params"].items() if k != "commandId"},
                         {"sessionId": ROOT, "approvalId": UNASKED, "choiceId": "allow_once",
                          "requirementId": {"approvalId": UNASKED, "sourceIndex": 0}})
        self.assertIn(f"approval {UNASKED} for mcp__nexus__nexus_bus_send came with no approval/request", err.getvalue())
        self.assertIn("approval/listPending", err.getvalue())

    def test_a_busy_stream_is_swept_on_schedule(self):
        now = [0.0]
        steady = [{"jsonrpc": "2.0", "method": "item/delta", "params": {"sessionId": ROOT}}]
        rpc, sent = rpc_for([*steady, *steady, pending_answer(1, [PENDING_ROWS[3]]), END], now=now)

        async def run():
            await rpc.read()                                    # the first read starts the schedule
            now[0] += driver.APPROVAL_SWEEP_SECONDS - 1
            await rpc.read()                                    # not yet due
            self.assertEqual([m for m in sent if m.get("method") == "approval/listPending"], [])
            now[0] += 1
            return await rpc.read()                             # due: the sweep, its answer, then the event
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(asyncio.run(run()), END)
        self.assertEqual([m["id"] for m in sent if m.get("method") == "approval/listPending"], [f"{PENDING}1"])
        self.assertEqual([m["params"]["approvalId"] for m in decides(sent)], [UNASKED])

    def test_only_a_muse_session_with_served_tools_is_swept(self):
        for harness, session in (("grok", ROOT), ("muse", None)):
            rpc, sent = rpc_for([QUIET, END], harness=harness)
            rpc.project_session = session
            with self.assertRaises(TimeoutError):
                asyncio.run(rpc.read())
            self.assertEqual(sent, [])


class Requested(unittest.TestCase):
    def test_the_view_event_decides_an_approval_whose_request_never_came(self):
        event = {"jsonrpc": "2.0", "method": "approval/requested", "params": PENDING_ROWS[3]}
        rpc, sent = rpc_for([event])
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(asyncio.run(rpc.read()), event)     # read on like any event
        self.assertEqual([m["params"]["approvalId"] for m in decides(sent)], [UNASKED])
        self.assertIn("from approval/requested", err.getvalue())

    def test_an_approval_is_decided_once_however_the_driver_hears_of_it(self):
        request = FIXTURE["wire"][0]
        approval = request["params"]["approvalId"]
        event = {"jsonrpc": "2.0", "method": "approval/requested", "params": request["params"]}
        script = [request, event, QUIET, pending_answer(1, [request["params"]]), END]
        rpc, sent = rpc_for(script)
        self.assertEqual(asyncio.run(rpc.read()), event)
        self.assertEqual(asyncio.run(rpc.read()), END)
        self.assertEqual([m["params"]["approvalId"] for m in decides(sent)], [approval])
        # The receipt still answers the request itself.
        self.assertIn({"jsonrpc": "2.0", "id": request["id"], "result": {}}, sent)

    def test_a_later_stage_of_the_same_approval_is_decided_again(self):
        request = FIXTURE["wire"][0]
        stage2 = {**request["params"], "currentRequirementId": {**request["params"]["currentRequirementId"],
                                                                 "sourceIndex": 1}}
        rpc, sent = rpc_for([request, {**request, "id": 950, "params": stage2}, END])
        asyncio.run(rpc.read())
        self.assertEqual([m["params"]["requirementId"]["sourceIndex"] for m in decides(sent)], [0, 1])

    def test_a_resolved_approval_is_forgotten(self):
        request = FIXTURE["wire"][0]
        approval = request["params"]["approvalId"]
        resolved = {"jsonrpc": "2.0", "method": "approval/resolved", "params": {"approvalId": approval}}
        rpc, _ = rpc_for([request, resolved])
        asyncio.run(rpc.read())
        self.assertNotIn(approval, rpc.decided)


class Refused(unittest.TestCase):
    def test_a_refused_decide_is_said_and_decided_again_at_the_next_sweep(self):
        refusal = {"jsonrpc": "2.0", "id": f"{DECIDE}1", "error": {"code": -32053, "message": "stale requirement"}}
        event = {"jsonrpc": "2.0", "method": "approval/requested", "params": PENDING_ROWS[3]}
        script = [event, refusal, QUIET, pending_answer(1, [PENDING_ROWS[3]]), END]
        rpc, sent = rpc_for(script)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            asyncio.run(rpc.read())
            self.assertEqual(asyncio.run(rpc.read()), END)
        self.assertEqual([m["params"]["approvalId"] for m in decides(sent)], [UNASKED, UNASKED])
        self.assertIn(f"refused approval/decide for approval {UNASKED} (mcp__nexus__nexus_bus_send)", err.getvalue())
        self.assertIn("stale requirement", err.getvalue())

    def test_a_closed_stream_still_fails(self):
        rpc, _ = rpc_for([])
        with self.assertRaises(Failure):
            asyncio.run(rpc.read())


if __name__ == "__main__":
    unittest.main()
