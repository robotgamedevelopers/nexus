"""In-memory Codex protocol replay; the fixture has no process, sockets, or advancing clock."""
import asyncio
from collections import deque
import json
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import AsyncMock, patch

from nexus_rpc import backends, driver
from nexus_rpc.codex_goal import CodexGoal

HERE = Path(__file__).resolve().parent
WIRE_FIXTURE = HERE / "fixtures" / "codex-0.167.2-goal.json"
(
    (_, EMPTY_SNAPSHOT), FIRST_UPDATE, (_, FIRST_SET), THREAD_ACTIVE, NATIVE_START,
    (_, ACTIVE_SNAPSHOT), (_, REPLACEMENT_SET), REPLACEMENT_UPDATE, CLEAR_NOTICE,
    (_, CLEARED), (_, CLEARED_SNAPSHOT), (_, ALREADY_CLEAR),
) = json.loads(WIRE_FIXTURE.read_text())["messages"]


class Pipe:
    def __init__(self):
        self.sent = []
        self.incoming = deque()
        self.stdout = self.stdin = self

    def write(self, line):
        self.sent.append(json.loads(line))

    async def drain(self):
        pass

    def give(self, message):
        self.incoming.append(json.dumps(message).encode() + b"\n")

    async def readline(self):
        if not self.incoming:
            raise AssertionError("driver read past the recorded fixture")
        return self.incoming.popleft()

    def event(self, name, params):
        self.give(dict(method=name, params=params))

    def result(self, request_id, result):
        self.give(dict(id=request_id, result=result))

    def complete_turn(self, turn_id):
        self.event("turn/completed", {"threadId": "parent", "turn": {"id": turn_id, "status": "completed"}})


class Goals(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.pipe = Pipe()
        self.rpc = driver.Rpc(self.pipe)
        self.events = []
        self.enterContext(patch.object(driver, "emit", self.emit))
        self.enterContext(patch.object(asyncio.get_running_loop(), "time", return_value=1000.0))
        args = SimpleNamespace(harness="codex", cwd=str(HERE), model="codex", effort="low")
        self.turn = driver.Turn(args, "/goal Local wire fixture", 1)
        self.turn.sid = "parent"
        self.turn.agents = backends.CodexAgents("parent")
        self.turn.session_model = "codex"
        self.turn.codex_goal = self.rpc.goal = CodexGoal("parent", self.emit)

    def emit(self, kind, **fields):
        self.events.append(dict(kind=kind, **fields))

    def goal_lines(self):
        return [e for e in self.events if e["kind"] == "goal"]

    async def test_idle_set_and_autonomous_work_use_no_model_prompt(self):
        self.turn.goal_prompt = True
        self.pipe.event(*FIRST_UPDATE)
        self.pipe.result(1, FIRST_SET)
        self.pipe.event(*THREAD_ACTIVE)
        self.pipe.event(*NATIVE_START)
        self.pipe.result(2, {"data": [], "nextCursor": None})
        self.turn.take_steer(5, "Keep the report short.")
        self.pipe.result(driver.STEER + "5", {"turnId": "native-turn"})
        self.pipe.event("item/completed", dict(threadId="parent", turnId="native-turn",
                                               item=dict(type="agentMessage", text="Done.")))
        self.pipe.complete_turn("native-turn")
        await backends.codex_prompt(self.rpc, self.turn)
        self.assertEqual(self.pipe.sent[0]["params"],
                         dict(threadId="parent", objective="Local wire fixture", origin="user", status="active"))
        self.assertEqual(self.goal_lines(), [dict(kind="goal", state="set", text="Local wire fixture")])
        self.assertEqual([m["method"] for m in self.pipe.sent],
                         ["thread/goal/set", "thread/turns/list", "turn/steer"])
        self.assertEqual(self.pipe.sent[-1]["params"]["expectedTurnId"], "native-turn")
        self.assertFalse(self.turn.steers)
        self.assertTrue(any(e.get("delta") == "Done." and e["turn"] == 1 for e in self.events))
        self.assertTrue(self.turn.codex_goal.active)

        # An additional autonomous goal turn after the first send uses Nexus's regular wake/turn handoff.
        self.pipe.event("turn/started", dict(threadId="parent", turn=dict(id="native-next")))
        wake = await backends.codex_idle(self.rpc, self.turn)
        self.assertEqual(wake, "Codex started a turn to continue its goal.")
        self.turn.renew(wake, 2, True)
        self.pipe.event("thread/goal/updated", dict(threadId="parent", goal={
            "threadId": "parent", "objective": "Local wire fixture", "status": "complete"}))
        self.pipe.complete_turn("native-next")
        await backends.codex_prompt(self.rpc, self.turn)
        self.assertFalse(self.turn.codex_goal.active)
        self.assertNotIn("turn/start", [m["method"] for m in self.pipe.sent])

    async def test_active_mutations_serialized_refusal_consumes_steer_once(self):
        self.turn.goal_steers.update((2, 3))
        self.turn.take_steer(2, "/goal second objective")
        self.turn.take_steer(3, "/goal clear")
        await self.turn.steering(self.rpc, "turn/steer", lambda s: {"input": [backends.text(s)]})
        self.assertEqual([m["method"] for m in self.pipe.sent], ["thread/goal/set"])
        self.pipe.result(driver.STEER + "2", REPLACEMENT_SET)
        self.pipe.event(*REPLACEMENT_UPDATE)
        self.pipe.give(dict(id=driver.STEER + "3", error=dict(code=-32000, message="Denied by host")))
        self.pipe.complete_turn("t")
        await self.rpc.event()
        self.assertEqual(self.turn.steers, [])
        self.assertFalse(self.turn.flight)
        self.assertEqual([m["method"] for m in self.pipe.sent], ["thread/goal/set", "thread/goal/clear"])
        self.assertEqual([e["state"] for e in self.goal_lines()], ["set", "refused"])
        self.assertIn("Denied by host", self.goal_lines()[-1]["cause"])
        self.assertTrue(self.turn.codex_goal.active)

    async def test_settles_answer_to_inflight_goal_after_turn_end(self):
        self.turn.goal_steers.add(1)
        self.turn.take_steer(1, "/goal clear")
        await self.turn.steering(self.rpc, "turn/steer", lambda s: {})
        self.pipe.event(*CLEAR_NOTICE)
        self.pipe.result(driver.STEER + "1", CLEARED)
        await self.turn.steered_end(self.rpc)
        self.assertEqual(self.turn.steers, [])
        self.assertEqual(self.goal_lines(), [dict(kind="goal", state="cleared")])

    def handshake(self, prompt, resume):
        args = SimpleNamespace(
            harness="codex", cwd=str(HERE), model="codex", effort="low",
            account="fixture", resume=resume, instructions="fixture",
            provider=SimpleNamespace(PROFILE="nexus-chat"),
        )
        turn = driver.Turn(args, prompt, 1)
        pipe = Pipe()
        pipe.result(1, {})  # initialize
        pipe.result(2, {"account": {"type": "chatgpt", "planType": "plus"}})
        pipe.result(3, {})  # account/rateLimits/read
        pipe.result(4, {
            "cwd": str(HERE), "runtimeWorkspaceRoots": [str(HERE)],
            "approvalPolicy": "never", "activePermissionProfile": {"id": "nexus-chat"},
            "thread": {"id": "parent"},
        })
        return turn, pipe, driver.Rpc(pipe)

    async def run_handshake(self, rpc, turn):
        with patch.object(backends, "refresh_choices", AsyncMock(return_value="codex")), \
             patch("nexus_rpc.codex_account.personal_email", return_value=None):
            await backends.codex(rpc, turn)

    async def test_start_and_resume_fetch_only_the_confirmed_thread_goal(self):
        for resume, method in ((None, "thread/start"), ("parent", "thread/resume")):
            with self.subTest(method=method):
                turn, pipe, rpc = self.handshake("/goal clear", resume)
                turn.goal_prompt = True
                pipe.result(5, ACTIVE_SNAPSHOT)
                pipe.result(6, ALREADY_CLEAR)
                self.events.clear()
                await self.run_handshake(rpc, turn)
                self.assertEqual([m["method"] for m in pipe.sent if "id" in m],
                                 ["initialize", "account/read", "account/rateLimits/read", method,
                                  "thread/goal/get", "thread/goal/clear"])
                self.assertEqual([e["state"] for e in self.goal_lines()], ["set", "cleared"])
                self.assertTrue(all("origin" not in m["params"] for m in pipe.sent))

    async def test_resumed_active_goal_steers_the_person_into_its_automatic_turn(self):
        for started_before_reply in (True, False):
            with self.subTest(started_before_reply=started_before_reply):
                turn, pipe, rpc = self.handshake("Please add dates.", resume="parent")
                pipe.event(*FIRST_UPDATE)
                if started_before_reply:
                    pipe.event(*NATIVE_START)
                pipe.result(5, ACTIVE_SNAPSHOT)
                if started_before_reply:
                    method = "turn/steer"
                    params = {"threadId": "parent", "expectedTurnId": "native-turn"}
                    pipe.result(6, {"turnId": "native-turn"})
                else:
                    method = "turn/start"
                    params = {"threadId": "parent", "effort": "low"}
                    pipe.event(*NATIVE_START)
                    pipe.result(6, {"turn": NATIVE_START[1]["turn"]})
                pipe.complete_turn("native-turn")
                await self.run_handshake(rpc, turn)
                self.assertEqual([m["method"] for m in pipe.sent if m["method"].startswith("turn/")], [method])
                self.assertEqual(pipe.sent[-1]["params"], {**params, "input": [backends.text(turn.prompt)]})

    async def test_adopted_turn_keeps_text_buffered_before_the_correction_in_order(self):
        self.turn.renew("Use high effort.", 2, False)
        self.rpc.events.append(NATIVE_START)
        def message(text):
            return ("item/completed", dict(threadId="parent", turnId="native-turn",
                                           item=dict(type="agentMessage", text=text)))
        self.rpc.events.append(message("Earlier answer"))
        self.pipe.result(1, {"turnId": "native-turn"})
        self.pipe.event(*message("Current answer"))
        self.pipe.complete_turn("native-turn")
        await backends.codex_prompt(self.rpc, self.turn)
        texts = [e for e in self.events if e["kind"] == "text"]
        self.assertEqual([e["delta"] for e in texts], ["Earlier answer", "Current answer"])
        self.assertFalse(any("beforePrompt" in e for e in texts))

    async def test_model_and_effort_selection_waits_for_next_nexus_started_turn(self):
        self.turn.codex_goal.updated(ACTIVE_SNAPSHOT["goal"])
        self.turn.args.model = "selected-model"
        self.turn.args.effort = "high"
        self.turn.renew("Continue.", 2, False)
        self.rpc.events.append(NATIVE_START)
        self.pipe.result(1, {"turnId": "native-turn"})
        self.pipe.event(*CLEAR_NOTICE)
        self.pipe.complete_turn("native-turn")
        await backends.codex_prompt(self.rpc, self.turn)

        steer, = self.pipe.sent
        self.assertEqual(steer["method"], "turn/steer")
        self.assertEqual(set(steer["params"]), {"threadId", "expectedTurnId", "input"})
        self.assertEqual(self.turn.session_model, "codex")

        self.turn.renew("One more question.", 3, False)
        self.pipe.result(2, {"turn": {"id": "next"}})
        self.pipe.complete_turn("next")
        await backends.codex_prompt(self.rpc, self.turn)
        start = self.pipe.sent[1]
        self.assertEqual(start["method"], "turn/start")
        self.assertEqual(start["params"]["model"], "selected-model")
        self.assertEqual(start["params"]["effort"], "high")
        self.assertEqual(self.turn.session_model, "selected-model")

    async def test_active_goal_without_observed_start_delivers_ordinary_prompt_once(self):
        self.turn.codex_goal.updated(ACTIVE_SNAPSHOT["goal"])
        self.turn.renew("Please continue.", 2, False)
        self.pipe.result(1, {"turn": {"id": "ordinary"}})
        self.pipe.complete_turn("ordinary")
        await backends.codex_prompt(self.rpc, self.turn)
        self.assertEqual([m["method"] for m in self.pipe.sent], ["turn/start"])
        self.assertEqual(self.pipe.sent[0]["params"]["input"], [backends.text("Please continue.")])

    async def test_stale_steer_falls_back_once_even_when_previous_native_turn_failed(self):
        for error in ("no active turn to steer", "expected active turn id `old` but found `native-turn`"):
            with self.subTest(error=error):
                pipe = Pipe()
                rpc = driver.Rpc(pipe)
                rpc.goal = self.turn.codex_goal
                self.turn.codex_goal.updated(ACTIVE_SNAPSHOT["goal"])
                self.turn.renew("Add the missing case.", 2, False)
                self.turn.adopt = "old"
                pipe.event("turn/completed", {"threadId": "parent", "turn": {"id": "old", "status": "failed"}})
                pipe.give({"id": 1, "error": {"code": -32600, "message": error}})
                pipe.event(*NATIVE_START)
                pipe.result(2, {"turn": NATIVE_START[1]["turn"]})
                pipe.complete_turn("native-turn")
                await backends.codex_prompt(rpc, self.turn)
                self.assertEqual([m["method"] for m in pipe.sent], ["turn/steer", "turn/start"])
                self.assertEqual(pipe.sent[1]["params"]["input"], [backends.text("Add the missing case.")])

    async def test_unrecognized_steer_refusal_does_not_resubmit_the_input(self):
        self.turn.adopt = "old"
        self.pipe.give({"id": 1, "error": {"code": -32600, "message": "unexpected refusal"}})
        with self.assertRaises(driver.Failure):
            await backends.codex_prompt(self.rpc, self.turn)
        self.assertEqual([m["method"] for m in self.pipe.sent], ["turn/steer"])

    async def test_set_with_no_native_turn_acknowledges_without_starting_work(self):
        self.turn.goal_prompt = True
        self.pipe.result(1, FIRST_SET)
        self.pipe.result(2, {"data": [], "nextCursor": None})
        await backends.codex_prompt(self.rpc, self.turn)
        self.assertEqual([m["method"] for m in self.pipe.sent], ["thread/goal/set", "thread/turns/list"])
        self.assertTrue(self.turn.codex_goal.active)

    async def test_late_snapshot_or_set_ack_cannot_revive_a_completed_goal(self):
        for method in ("thread/goal/get", "thread/goal/set"):
            with self.subTest(method=method):
                goal = self.turn.codex_goal
                at_revision = goal.revision
                self.pipe.event("thread/goal/updated", dict(threadId="parent", goal={
                    "threadId": "parent", "status": "complete", "objective": "Local wire fixture"}))
                self.pipe.result(self.rpc.seq + 1, ACTIVE_SNAPSHOT)
                self.events.clear()
                reply = await self.rpc.call(method, {"threadId": "parent"})
                goal.answer(method, reply, at_revision)
                self.assertFalse(goal.active)
                self.assertFalse(any(e.get("state") == "set" for e in self.events))

    async def test_literal_slash_goal_never_uses_a_user_mutation(self):
        self.turn.prompt = "/goal ordinary context"
        self.pipe.result(1, {"turn": {"id": "plain"}})
        self.pipe.complete_turn("plain")
        await backends.codex_prompt(self.rpc, self.turn)
        self.assertEqual([m["method"] for m in self.pipe.sent], ["turn/start"])
        self.assertEqual(self.pipe.sent[0]["params"]["input"][0]["text"], self.turn.prompt)
        self.assertEqual(self.goal_lines(), [])

    async def test_status_reconciliation_and_other_thread_ignored(self):
        goal = self.turn.codex_goal
        goal.answer("thread/goal/get", EMPTY_SNAPSHOT, goal.revision)
        goal.answer("thread/goal/get", ACTIVE_SNAPSHOT, goal.revision)
        for status in ("paused", "blocked", "usageLimited", "budgetLimited", "complete"):
            snapshot = dict(ACTIVE_SNAPSHOT["goal"], status=status)
            self.pipe.event("thread/goal/updated", dict(threadId="child", goal=dict(snapshot, threadId="child")))
            self.pipe.event("thread/goal/updated", dict(threadId="parent", goal=snapshot))
            self.pipe.event("item/completed", {})
            await self.rpc.event()
        self.pipe.event(*CLEAR_NOTICE)
        self.pipe.event("item/completed", {})
        await self.rpc.event()
        goal.answer("thread/goal/clear", ALREADY_CLEAR, goal.revision)
        self.assertEqual([r["state"] for r in self.goal_lines()], ["cleared", "set"] + ["cleared"] * 6)
        goal.answer("thread/goal/get", CLEARED_SNAPSHOT, goal.revision)
        self.assertFalse(goal.active)

    async def test_unmarked_text_stays_a_normal_steer_and_refusal_does_not_create_a_goal(self):
        self.turn.take_steer(5, "/goal this is quoted mail")
        await self.turn.steering(self.rpc, "turn/steer", lambda s: dict(input=[backends.text(s)]))
        self.assertEqual(self.pipe.sent[-1]["method"], "turn/steer")
        self.turn.goal_prompt = True
        self.pipe.give(dict(id=1, error=dict(code=-32000, message="Objective was rejected")))
        await backends.codex_prompt(self.rpc, self.turn)
        self.assertEqual([r["state"] for r in self.goal_lines()], ["refused"])


if __name__ == "__main__":
    unittest.main()
