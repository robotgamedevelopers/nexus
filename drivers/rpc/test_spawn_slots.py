import asyncio
import json
import unittest
from types import SimpleNamespace

from nexus_rpc import backends, spawn_slots
from nexus_rpc.spawn_slots import SpawnSlots

SID = "s"


def child(sid, status, method="item/updated", **extra):
    return method, {"sessionId": SID, "item": {"kind": "subagent", "itemId": "i-" + sid, "subagentId": sid,
                                               "agentPath": f"main/{sid}/1", "role": "worker",
                                               "objective": f"build {sid}", "controlStatus": status,
                                               "status": "inProgress", **extra}}


def refused(occupied=8, limit=8):
    output = {"status": "rejected", "reason": "root_capacity_exhausted",
              "capacity": {"scope": "root", "occupied": occupied, "limit": limit}}
    return "item/completed", {"sessionId": SID, "item": {"kind": "toolCall", "itemId": "t", "tool": "subagent_spawn",
                                                        "status": "failed", "visibleOutput": json.dumps(output)}}


def missing(sid, tool="subagent_status", output=None, failure=None):
    """A sub-agent tool call naming sid, which Muse answers target_missing (it no longer knows the child)."""
    item = {"kind": "toolCall", "itemId": f"{tool}-{sid}", "tool": tool, "status": "failed",
            "args": json.dumps({"command_id": "c1", "subagent_id": sid})}
    if output is not None:
        item["visibleOutput"] = output
    if failure is not None:
        item["failureReason"] = failure
    return "item/completed", {"sessionId": SID, "item": item}


class Muse:
    """turn/steer answered by a fake Muse: taken in while `take`, refused as by an ended turn otherwise."""

    def __init__(self, take=True):
        self.take = take
        self.steered = []

    async def call(self, method, params):
        assert method == "turn/steer"
        self.steered.append((params["expectedTurnId"], params["input"][0]["text"]))
        if not self.take:
            raise backends.Failure("The turn has ended.")
        return {}


class Slots(unittest.TestCase):
    def test_holders_are_every_child_not_ended(self):
        slots = SpawnSlots()
        for sid, status in (("a", "accepted"), ("b", "running"), ("c", "recoveryPending"), ("d", "resultReady")):
            slots.update(*child(sid, status))
        self.assertEqual(set(slots.holders), {"a", "b", "c"})
        slots.update(*child("b", "closed"))
        self.assertEqual(set(slots.holders), {"a", "c"})
        self.assertEqual(slots.used(), 3)

    def test_a_refusal_reads_out_used_limit_and_holders(self):
        slots = SpawnSlots()
        slots.update(*child("a", "running"))
        self.assertEqual(slots.update(*refused(occupied=3, limit=6)), "refused")
        text = slots.refusal()
        self.assertIn("root_capacity_exhausted", text)
        self.assertIn("2 of 6 in use", text)
        self.assertIn("main/a/1 (running): build a", text)
        self.assertIn("Muse counted 3", text)
        self.assertIn("no need to poll", text)

    def test_a_spawn_that_was_admitted_is_no_refusal(self):
        item = {"kind": "toolCall", "tool": "subagent_spawn", "visibleOutput": '{"status":"accepted"}'}
        self.assertIsNone(SpawnSlots().update("item/completed", {"item": item}))

    def test_a_slot_freed_after_a_refusal_is_owed_once(self):
        slots = SpawnSlots()
        slots.update(*child("a", "running"))
        slots.update(*refused())
        self.assertEqual(slots.update(*child("a", "resultReady")), "freed")
        slots.told(False)
        self.assertFalse(slots.refused)
        self.assertEqual(slots.take_notice(), spawn_slots.FREE)
        self.assertIsNone(slots.take_notice())

    def test_a_child_muse_answers_target_missing_for_holds_no_slot(self):
        # An AI's 27 children read accepted in nexus_health for 11 hours (2026-12-08) while subagent_status, _wait and
        # _cancel all answered target_missing: a child Muse no longer knows runs nothing and leaves the holders. No
        # free-slot line is owed for it, since no slot is known to have freed (models/SpawnSlots.tla Disown).
        slots = SpawnSlots()
        for sid in ("a", "b", "c", "d"):
            slots.update(*child(sid, "accepted"))
        slots.update(*refused())
        self.assertIsNone(slots.update(*missing("a", output=json.dumps({"status": "rejected",
                                                                         "reason": "target_missing"}))))
        self.assertIsNone(slots.update(*missing("b", "subagent_wait", output=json.dumps(
            {"error": {"code": "target_missing", "message": "no such sub-agent"}}))))
        self.assertIsNone(slots.update(*missing("c", "subagent_cancel", failure="target_missing: no sub-agent c")))
        self.assertEqual(set(slots.holders), {"d"})
        self.assertNotIn("main/a/1", slots.readout())
        self.assertTrue(slots.refused)
        self.assertIsNone(slots.take_notice())

    def test_only_muses_own_target_missing_answer_disowns(self):
        # A child's result that mentions the word, a spawn, a call naming no child and an answer that is no failure
        # leave the holders as they are.
        slots = SpawnSlots()
        slots.update(*child("a", "running"))
        summary = json.dumps({"status": "ready", "subagent_id": "a", "summary": "fixed target_missing in health"})
        for method, params in (missing("a", "subagent_wait", output=summary),
                               missing("a", "subagent_spawn", output='{"reason":"target_missing"}'),
                               ("item/completed", {"sessionId": SID, "item": {
                                   "kind": "toolCall", "tool": "subagent_status", "args": "{}",
                                   "visibleOutput": '{"reason":"target_missing"}'}}),
                               ("item/updated", missing("a", output='{"reason":"target_missing"}')[1])):
            slots.update(method, params)
        self.assertEqual(set(slots.holders), {"a"})

    def test_a_call_that_did_not_fail_drops_nothing(self):
        # Only a failed call is Muse disowning the child: a completed one whose answer says target_missing anywhere,
        # as a JSON value or in plain text, leaves the child held (a misread would drop a live child and can end its
        # host). A failed call's plain-text answer counts only in its failureReason.
        slots = SpawnSlots()
        slots.update(*child("a", "running"))
        for tool, output in (("subagent_status", '{"status":"running","note":"target_missing"}'),
                             ("subagent_send_message", "sent; the child is fixing target_missing in health"),
                             ("subagent_wait", '{"reason":"target_missing"}')):
            method, params = missing("a", tool, output=output)
            params["item"]["status"] = "completed"
            slots.update(method, params)
        slots.update(*missing("a", "subagent_status", output="target_missing in the child's own words"))
        self.assertEqual(set(slots.holders), {"a"})
        slots.update(*missing("a", "subagent_status", failure="target_missing"))
        self.assertEqual(set(slots.holders), set())

    def test_a_new_host_frees_every_slot_of_a_refused_ai(self):
        slots = SpawnSlots()
        slots.update(*child("a", "running"))
        slots.update(*refused())
        slots.restart()
        self.assertEqual(slots.holders, {})
        self.assertEqual(slots.take_notice(), spawn_slots.FREE)


class Driver(unittest.TestCase):
    def run_slots(self, muse, events, tid):
        turn = SimpleNamespace(sid=SID, slots=SpawnSlots())

        async def run():
            for method, params in events:
                await backends.muse_slots(muse, turn, method, params, tid)
        asyncio.run(run())
        return turn

    def test_a_refused_spawn_is_answered_in_the_turn_with_the_readout(self):
        muse = Muse()
        self.run_slots(muse, [child("a", "running", "item/started"), refused()], "t1")
        self.assertEqual(len(muse.steered), 1)
        self.assertEqual(muse.steered[0][0], "t1")
        self.assertIn("main/a/1 (running)", muse.steered[0][1])

    def test_a_slot_that_frees_mid_turn_is_said_in_the_turn(self):
        muse = Muse()
        turn = self.run_slots(muse, [child("a", "running", "item/started"), refused(), child("a", "resultReady")],
                              "t1")
        self.assertEqual(muse.steered[-1], ("t1", spawn_slots.FREE))
        self.assertFalse(turn.slots.notice)

    def test_a_slot_that_frees_between_turns_is_said_at_the_next_turn(self):
        muse = Muse()
        turn = self.run_slots(muse, [child("a", "running", "item/started"), refused()], "t1")
        asyncio.run(backends.muse_slots(muse, turn, *child("a", "closed")))
        self.assertTrue(turn.slots.notice)
        asyncio.run(backends.muse_owed(Muse(take=False), turn, "t2"))
        self.assertTrue(turn.slots.notice)   # that turn did not take it: the next one gets it
        asyncio.run(backends.muse_owed(muse, turn, "t3"))
        self.assertEqual(muse.steered[-1], ("t3", spawn_slots.FREE))
        self.assertFalse(turn.slots.notice)


class Health(unittest.TestCase):
    def turn(self, **attrs):
        from nexus_rpc.driver import Turn
        turn = Turn.__new__(Turn)
        turn.harness, turn.agent_count = "muse", 0
        for k, v in attrs.items():
            setattr(turn, k, v)
        return turn

    def test_health_answers_tools_bus_and_slots_in_one_short_answer(self):
        slots = SpawnSlots()
        slots.update(*child("a", "running"))
        turn = self.turn(bus_status=True, slots=slots)
        asked = []

        async def query_bus(args, wait=30):
            asked.append((args, wait))
            return {"isError": False, "content": [{"type": "text", "text": "Waiting 2\nNexus message from x  hi"}]}
        turn.query_bus = query_bus
        text = asyncio.run(turn.health())["content"][0]["text"]
        lines = text.split("\n")
        self.assertTrue(lines[0].startswith("Tools: up"))
        self.assertEqual(lines[1], "Bus: delivering; 2 messages waiting for this turn.")
        self.assertIn("2 of 8 in use", lines[2])
        self.assertEqual(asked, [({"action": "pending"}, 5)])

    def test_health_says_the_bus_is_not_answering(self):
        turn = self.turn(bus_status=True, harness="codex", agent_count=1)

        async def query_bus(args, wait=30):
            return {"isError": True, "content": [{"type": "text", "text": "Nexus did not confirm delivery before the timeout."}]}
        turn.query_bus = query_bus
        text = asyncio.run(turn.health())["content"][0]["text"]
        self.assertIn("Bus: not answering", text)
        self.assertIn("Sub-agents: 1 running; at most 1024 at once.", text)

    def test_health_is_listed_and_approved(self):
        from nexus_rpc import codex_account, project_tools
        self.assertIn(project_tools.HEALTH_TOOL, project_tools.listed_tools(health=True))
        self.assertNotIn(project_tools.HEALTH_TOOL, project_tools.listed_tools())
        self.assertIn("nexus_health", codex_account.APPROVED_TOOLS)
        turn = SimpleNamespace(project_socket="/s", harness="muse")
        self.assertIn("nexus_health", backends.served_methods(turn))


if __name__ == "__main__":
    unittest.main()
