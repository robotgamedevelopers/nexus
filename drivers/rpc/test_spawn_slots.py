import asyncio
import json
import unittest
import unittest.mock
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


def conflict(where="failureReason", status="failed", tool="subagent_spawn", **extra):
    """A tool call that failed with Muse's admission conflict. Constructed, not recorded: the tool call item of
    fixtures/muse-1.4.25-subagent-wait.json with the failure Aurora's subagent_spawn returned on 2026-12-21."""
    text = "background task failed: " + spawn_slots.CONFLICT
    item = {"kind": "toolCall", "itemId": "spawn-x", "tool": tool, "callId": "call_9", "status": status,
            "args": json.dumps({"command_id": "spawn-x", "role": "worker", "task_name": "x", "objective": "work"})}
    item[where] = text if where == "failureReason" else "tool failed: " + text
    item.update(extra)
    return "item/completed", {"sessionId": SID, "item": item}


class Stuck(unittest.TestCase):
    """A session whose spawns fail with Muse's admission conflict (Aurora, 2026-12-21 and 12-22: Muse resumed it from
    an older checkpoint, its sub-agent ids collided with owners it still held, and each failed spawn kept one of its
    64 slots for good) is said plainly to the AI: stop spawning, ask for a fresh session. One trigger, a spawn that
    failed with those words on this host; once a host; owed to the next turn on the same host when it cannot be said
    at once; lost when the host ends first (models/SpawnSlots.tla Conflict, Start, Restart)."""

    def turn(self, limit=64):
        return SimpleNamespace(sid=SID, slots=SpawnSlots(limit))

    def say(self, muse, turn, event, tid=None):
        asyncio.run(backends.muse_slots(muse, turn, *event, tid))

    def test_only_a_failed_spawn_carries_the_conflict(self):
        def conflicted(method, params):
            return spawn_slots.conflicted(method, params["item"])
        self.assertTrue(conflicted(*conflict()))
        self.assertTrue(conflicted(*conflict("visibleOutput")))
        # Another of Muse's sub-agent tools is no spawn: the one trigger is a spawn that failed.
        self.assertFalse(conflicted(*conflict(tool="subagent_send_message")))
        # A child's answer that quotes the words is no failure of this session's.
        self.assertFalse(conflicted(*conflict("visibleOutput", status="completed")))
        # The failure's reason is Muse's own word: an output that quotes the words beside another reason is not it.
        self.assertFalse(conflicted(*conflict("visibleOutput", failureReason="background task failed: timeout")))
        # Another tool's failure is the AI's own work: a shell command that greps a log holding the words.
        self.assertFalse(conflicted(*conflict("visibleOutput", tool="project_shell")))
        self.assertFalse(conflicted(*conflict(tool="project_shell")))
        self.assertFalse(conflicted("item/updated", conflict()[1]))
        self.assertFalse(conflicted(*child("a", "accepted")))
        # Fields that are no text raise nothing.
        self.assertFalse(conflicted(*conflict(tool=["subagent_spawn"])))
        self.assertFalse(conflicted(*conflict(failureReason={"words": spawn_slots.CONFLICT}, visibleOutput=7)))
        self.assertFalse(spawn_slots.conflicted("item/completed", None))

    def test_the_line_says_what_was_seen_and_what_to_do(self):
        line = spawn_slots.stuck_line(64)
        self.assertIn('"' + spawn_slots.CONFLICT + '"', line)      # what was seen: the error, quoted
        self.assertIn("Muse does not release the slot", line)
        self.assertIn("one fewer of its 64", line)
        self.assertIn("Stop spawning sub-agents", line)
        self.assertIn("ask the person for a fresh session", line)
        # No instruction to retry, and no cause the driver did not see.
        for word in ("again", "retry", "checkpoint", "resumed", "may"):
            self.assertNotIn(word, line)

    def test_a_failed_spawn_with_the_conflict_is_said_in_the_turn_once_a_host(self):
        muse, turn = Muse(), self.turn()
        with self.assertLogs(level="WARNING") as logged:
            self.say(muse, turn, conflict(), "t1")
        self.assertEqual(muse.steered, [("t1", spawn_slots.stuck_line(64))])
        self.assertEqual(turn.slots.stuck, "said")
        self.assertIn(spawn_slots.CONFLICT, logged.output[0])
        self.assertIn("The AI is told to stop spawning and ask for a fresh session now", logged.output[0])
        with self.assertNoLogs(level="WARNING"):
            self.say(muse, turn, conflict(), "t1")
            self.say(muse, turn, conflict("visibleOutput"), "t2")
            asyncio.run(backends.muse_owed(muse, turn, "t3"))
        self.assertEqual(len(muse.steered), 1)

    def test_a_new_host_says_it_again_only_when_a_spawn_fails_on_it(self):
        # What a host saw of a stuck session is that host's. In production a new host's slots are a new object (the
        # driver builds a new Turn for a send with no host kept); a host started on the same Turn calls restart().
        # Either way nothing is said at the new host's start, and its first failed spawn says the line.
        muse, turn = Muse(), self.turn()
        self.say(muse, turn, conflict(), "t1")
        for fresh in (turn, self.turn()):
            fresh.slots.restart()
            self.assertEqual(fresh.slots.stuck, "no")
            asyncio.run(backends.muse_owed(muse, fresh, "t2"))
            self.assertEqual(len(muse.steered), 1)
            self.say(muse, fresh, conflict(), "t2")
            self.assertEqual(muse.steered.pop(), ("t2", spawn_slots.stuck_line(64)))

    def test_with_no_turn_open_it_is_owed_to_the_next_turn_on_the_host(self):
        muse, turn = Muse(), self.turn()
        with self.assertLogs(level="WARNING") as logged:
            self.say(muse, turn, conflict())
        self.assertEqual((muse.steered, turn.slots.stuck), ([], "owed"))
        self.assertIn("at its next turn on this host; if the host ends first it is not told, and the next such "
                      "failure says it", logged.output[0])
        self.say(muse, turn, conflict(), "t1")      # a later failure says nothing: the line is the next turn start's
        self.assertEqual(muse.steered, [])
        refusing = Muse(take=False)
        asyncio.run(backends.muse_owed(refusing, turn, "t2"))
        self.assertEqual(len(refusing.steered), 1)
        self.assertEqual(turn.slots.stuck, "owed")  # that turn did not take it: the next one on this host gets it
        asyncio.run(backends.muse_owed(muse, turn, "t3"))
        self.assertEqual((muse.steered, turn.slots.stuck), ([("t3", spawn_slots.stuck_line(64))], "said"))
        asyncio.run(backends.muse_owed(muse, turn, "t4"))
        self.assertEqual(len(muse.steered), 1)

    def test_a_turn_that_refuses_the_line_leaves_it_owed(self):
        refusing, turn = Muse(take=False), self.turn()
        self.say(refusing, turn, conflict(), "t1")
        self.assertEqual((len(refusing.steered), turn.slots.stuck), (1, "owed"))
        muse = Muse()
        asyncio.run(backends.muse_owed(muse, turn, "t2"))
        self.assertEqual(muse.steered, [("t2", spawn_slots.stuck_line(64))])

    def test_a_line_still_owed_is_lost_when_its_host_ends(self):
        # Accepted: the next spawn that fails on the next host says it. Nothing carries it across.
        muse, turn = Muse(), self.turn()
        self.say(muse, turn, conflict())
        self.assertEqual(turn.slots.stuck, "owed")
        turn.slots.restart()
        self.assertEqual(turn.slots.stuck, "no")
        self.assertIsNone(turn.slots.take_stuck())
        asyncio.run(backends.muse_owed(muse, turn, "t1"))
        self.assertEqual(muse.steered, [])

    def test_a_failed_shell_command_that_prints_the_words_does_nothing(self):
        # A grep of a log holding the words, exiting non-zero: a healthy session must not be told to stop spawning.
        muse, turn = Muse(), self.turn()
        with self.assertNoLogs(level="WARNING"):
            self.say(muse, turn, conflict("visibleOutput", tool="project_shell"), "t1")
            self.say(muse, turn, conflict(tool="subagent_send_message"), "t1")
        self.assertEqual((muse.steered, turn.slots.stuck), ([], "no"))

    def test_a_refusal_says_only_its_readout(self):
        # Muse refusing as full, however few children the driver sees running, has causes other than a stuck
        # session: the AI gets the readout, and nothing says it is stuck.
        muse, turn = Muse(), self.turn()
        self.say(muse, turn, child("a", "running"), "t1")
        self.say(muse, turn, refused(occupied=64, limit=64), "t1")
        self.say(muse, turn, refused(occupied=64, limit=64), "t1")
        self.assertEqual(len(muse.steered), 2)
        for _, text in muse.steered:
            self.assertTrue(text.startswith("Muse refused your sub-agent spawn: root_capacity_exhausted."))
            self.assertIn("Muse counted 64 at its last refusal", text)
            self.assertIn("nexus tells you when a slot frees", text)
        self.assertEqual(turn.slots.stuck, "no")

    def test_once_stuck_no_free_slot_line_on_that_host(self):
        # On a host that saw the conflict each spawn keeps another slot: "you can spawn again" is not said, now or
        # owed, and the refusal's readout promises no word of a slot that frees.
        muse, turn = Muse(), self.turn(limit=8)
        self.say(muse, turn, child("a", "running"), "t1")
        self.say(muse, turn, refused(), "t1")
        self.say(muse, turn, conflict(), "t1")
        self.assertEqual(muse.steered[-1], ("t1", spawn_slots.stuck_line(8)))
        self.assertIsNone(turn.slots.update(*child("a", "resultReady")))       # no "freed": nothing is owed
        self.assertEqual((turn.slots.refused, turn.slots.notice), (False, False))
        asyncio.run(backends.muse_owed(muse, turn, "t2"))
        self.say(muse, turn, child("b", "running"), "t2")
        self.say(muse, turn, refused(), "t2")
        self.assertNotIn("nexus tells you when a slot frees", muse.steered[-1][1])
        self.assertIn("root_capacity_exhausted", muse.steered[-1][1])
        self.say(muse, turn, child("b", "closed"))  # with no turn open either
        asyncio.run(backends.muse_owed(muse, turn, "t3"))
        self.assertNotIn(spawn_slots.FREE, [text for _, text in muse.steered])
        self.assertEqual((turn.slots.refused, turn.slots.notice), (False, False))
        # Owed from a refusal before the conflict was seen: dropped, and the next turn gets the stuck line alone.
        muse, turn = Muse(), self.turn(limit=8)
        self.say(muse, turn, child("a", "running"))
        self.say(muse, turn, refused())
        self.say(muse, turn, child("a", "resultReady"))
        self.assertTrue(turn.slots.notice)
        self.say(muse, turn, conflict())
        self.assertFalse(turn.slots.notice)
        asyncio.run(backends.muse_owed(muse, turn, "t2"))
        self.assertEqual(muse.steered, [("t2", spawn_slots.stuck_line(8))])
        # A new host that sees no conflict says the free-slot line as before.
        turn.slots.restart()
        self.say(muse, turn, child("b", "running"), "t3")
        self.say(muse, turn, refused(), "t3")
        self.say(muse, turn, child("b", "resultReady"), "t3")
        self.assertEqual(muse.steered[-1], ("t3", spawn_slots.FREE))

    def test_json_too_deep_to_parse_raises_nothing(self):
        # How deep the parser goes before it raises RecursionError is the build's: the parse is made to raise it.
        slots = SpawnSlots()
        gone, full = missing("a", output='{"reason": "target_missing"}'), refused()
        with unittest.mock.patch.object(spawn_slots.json, "loads", side_effect=RecursionError):
            self.assertEqual(spawn_slots._numbers("[" * 4 + "]" * 4, {}), {})
            self.assertFalse(spawn_slots._says_missing("{" * 4))
            self.assertIsNone(spawn_slots.disowned(gone[0], gone[1]["item"]))
            self.assertIsNone(slots.update(*gone))
            self.assertEqual(slots.update(*full), "refused")     # its numbers unread, the refusal still is
        with unittest.mock.patch.object(spawn_slots.json, "dumps", side_effect=RecursionError):
            self.assertIsNone(slots.update(*full))

    def test_a_control_status_that_is_no_text_raises_nothing(self):
        slots = SpawnSlots()
        self.assertIsNone(slots.update(*child("a", ["running"])))
        self.assertIsNone(slots.update(*child("a", {"status": "closed"})))
        self.assertEqual(set(slots.holders), {"a"})     # no status this driver knows: it holds its slot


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
