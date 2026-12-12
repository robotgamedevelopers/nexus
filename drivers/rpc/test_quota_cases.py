"""The shared out-of-credits cases (tests/driver/quota_cases.json), answered by this driver for Codex, Antigravity, Grok
and Muse; drivers/claude/test/unit/quota-cases.test.ts answers the same cases for Claude. Every case ends its turn as
Claude's does (Glenn, 2026-12-02: "Claude is already perfect. don't break it. that's the template"): one usage-limit
error with the reset time the harness named, done outcome error, and no text of the refusal (Glenn, 2026-12-02: "they
shouldn't tell me they are out of credits in the text"), so the window draws its one "Out of credits" bubble from the
server's state and the server holds the account until the reset. The harness is a fake and the time now is the
corpus's: no real time, no network."""
import json
import os
import unittest
from pathlib import Path
from unittest import mock

import test_driver
from nexus_rpc import backends

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "quota_cases.json").read_text())
NOW = CORPUS["now"]
# The harnesses the Claude driver answers (quota-cases.test.ts); every other harness of a case is this driver's.
ANSWERED_ELSEWHERE = {"claude"}
SESSION = "provider-session"


def scenario(harness, case):
    """The fake harness's answer to the turn's prompt: the refusal as reply text, or as the prompt's failure."""
    if case["form"] == "error":
        return {"response": {"error": case["error"]}}
    if harness == "codex":
        # The message, then the turn's end: a driver that passed the message on as text ends the turn well, and fails.
        return {"events": [{"method": "item/completed", "params": {
            "threadId": SESSION, "turnId": "t", "item": {"type": "agentMessage", "text": case["said"]}}},
            {"method": "turn/completed", "params": {"threadId": SESSION, "turn": {"id": "t", "status": "completed"}}}],
            "response": {"result": {"turn": {"id": "t"}}}}
    return {"events": [{"method": "session/update", "params": {"sessionId": SESSION, "update": {
        "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": case["said"]}}}}],
        "response": {"result": {"stopReason": "end_turn"}}}


class QuotaCases(unittest.TestCase):
    driver = test_driver.Protocol.driver
    reply = test_driver.Protocol.reply
    read = staticmethod(test_driver.Protocol.read)
    send = staticmethod(test_driver.Protocol.send)

    def test_every_harness_has_a_case_and_every_case_a_driver(self):
        harnesses = {case["harness"] for case in CORPUS["cases"]}
        self.assertEqual(harnesses, set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)
        for case in CORPUS["cases"]:
            self.assertIn(case["form"], ("reply", "error"), case["name"])
            if case["harness"] not in ANSWERED_ELSEWHERE and case["form"] == "reply":
                # A refusal said as reply text is one only from a harness that says it so (backends.QUOTA_NOTICES).
                self.assertIn(case["harness"], backends.QUOTA_NOTICES, case["name"])

    def test_each_refusal_is_one_usage_limit_with_its_reset_and_no_text(self):
        for case in CORPUS["cases"]:
            harness = case["harness"]
            if harness in ANSWERED_ELSEWHERE:
                continue
            with self.subTest(case["name"]), mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), \
                    self.driver(harness) as (p, home):
                (home / "prompt-errors.json").write_text(json.dumps(scenario(harness, case)))
                events = self.reply(p, 1)
                errors = [e for e in events if e["kind"] == "error"]
                self.assertEqual(len(errors), 1, events)
                self.assertEqual(errors[0]["code"], "usage-limit", events)
                self.assertEqual(errors[0].get("resets_at"), case["resets_at"], events)
                self.assertEqual(events[-1]["kind"], "done", events)
                self.assertEqual(events[-1]["outcome"], "error", events)
                said = "".join(e.get("delta", "") for e in events if e["kind"] == "text")
                self.assertEqual(said, "", events)

    def test_an_ai_that_only_mentions_the_words_is_said_as_text(self):
        for case in CORPUS["not_limits"]:
            harness = case["harness"]
            with self.subTest(case["said"]), mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), \
                    self.driver(harness) as (p, home):
                (home / "prompt-errors.json").write_text(json.dumps(scenario(harness, {"form": "reply", **case})))
                events = self.reply(p, 1)
                self.assertEqual([e for e in events if e["kind"] == "error"], [], events)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                said = "".join(e.get("delta", "") for e in events if e["kind"] == "text")
                self.assertIn(case["said"], said, events)
                self.assertTrue((home / test_driver.account_runtime.RECEIPT).exists())

    def test_antigravity_split_chunk_quota_notice_never_emits_text_while_normal_warning_flushes(self):
        chunks = [
            "\u26a0 ",
            "Individual quota reached. Please upgrade your subscription to increase your limits.",
            " Resets in 1h29m53s.",
        ]
        split_limit = {
            "events": [
                {"method": "session/update", "params": {"sessionId": SESSION, "update": {
                    "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}}}
                for chunk in chunks
            ],
            "response": {"result": {"stopReason": "end_turn"}},
        }
        with mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), self.driver("antigravity") as (p, home):
            (home / "prompt-errors.json").write_text(json.dumps(split_limit))
            events = self.reply(p, 1)
            errors = [e for e in events if e["kind"] == "error"]
            self.assertEqual(len(errors), 1, events)
            self.assertEqual(errors[0]["code"], "usage-limit", events)
            self.assertEqual(errors[0].get("resets_at"), NOW + 5393, events)
            self.assertEqual([e for e in events if e["kind"] == "text"], [], events)
            self.assertEqual(events[-1]["outcome"], "error", events)

        # The balance notice can arrive after real work in the same ACP step.
        for chunks in (["⚠ Your AI credits balance is too low to continue."],
                       ["Work finished.", "⚠ ", "Your AI credits balance ", "is too low to continue."]):
            split_limit["events"] = [
                {"method": "session/update", "params": {"sessionId": SESSION, "update": {
                    "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}}}
                for chunk in chunks
            ]
            with self.driver("antigravity") as (p, home):
                (home / "prompt-errors.json").write_text(json.dumps(split_limit))
                events = self.reply(p, 1)
                self.assertEqual([e["code"] for e in events if e["kind"] == "error"], ["usage-limit"])
                self.assertEqual("".join(e["delta"] for e in events if e["kind"] == "text"),
                                 "Work finished." if len(chunks) > 1 else "")

        normal_warning = {
            "events": [
                {"method": "session/update", "params": {"sessionId": SESSION, "update": {
                    "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}}}
                for chunk in ("\u26a0 ", "Warning: foo")
            ],
            "response": {"result": {"stopReason": "end_turn"}},
        }
        with mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), self.driver("antigravity") as (p, home):
            (home / "prompt-errors.json").write_text(json.dumps(normal_warning))
            events = self.reply(p, 1)
            self.assertEqual([e for e in events if e["kind"] == "error"], [], events)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            said = "".join(e.get("delta", "") for e in events if e["kind"] == "text")
            self.assertEqual(said, "\u26a0 Warning: foo", events)

    def test_antigravity_notice_for_each_prompt_written_in_is_one_limit_and_no_text(self):
        # Emma, 2026-12-12 (agy acp-server log 10:50:46-10:50:55, 28 session/prompts answered RESOURCE_EXHAUSTED): agy
        # said "⚠ Your AI credits balance is too low to continue." once for every prompt written into its turn, with no
        # step between them, so the held reply was two notices, which no whole-notice match took: the window showed
        # them as the AI's text, ten lines, and the text counted as the credits being back (blue). One limit, no text.
        notice = "\u26a0 Your AI credits balance is too low to continue."
        for gap in ("", "\n", "\n\n", " "):
            for count in (2, 3, 10):
                chunks = []
                for i in range(count):
                    chunks += [gap + notice] if i else [notice]
                with self.subTest(gap=repr(gap), count=count), \
                        mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), \
                        self.driver("antigravity") as (p, home):
                    (home / "prompt-errors.json").write_text(json.dumps({
                        "events": [{"method": "session/update", "params": {"sessionId": SESSION, "update": {
                            "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}}}
                            for chunk in chunks],
                        "response": {"result": {"stopReason": "end_turn"}}}))
                    events = self.reply(p, 1)
                    self.assertEqual([e["code"] for e in events if e["kind"] == "error"], ["usage-limit"], events)
                    self.assertEqual([e for e in events if e["kind"] == "text"], [], events)
                    self.assertEqual(events[-1]["outcome"], "error", events)

    def test_antigravity_second_notice_ends_the_turn_though_agy_holds_its_prompt_open(self):
        # agy keeps its turn's prompt unanswered while prompts written into it are still to run ("IDLE while 1 of the
        # turn's 28 user inputs are still to arrive"): the turn must end at the second notice, not wait for an answer.
        notice = "\u26a0 Your AI credits balance is too low to continue."
        with mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), self.driver("antigravity") as (p, home):
            (home / "prompt-errors.json").write_text(json.dumps({"events": [
                {"method": "session/update", "params": {"sessionId": SESSION, "update": {
                    "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}}}
                for chunk in (notice, notice)]}))
            events = self.reply(p, 1)
            self.assertEqual([e["code"] for e in events if e["kind"] == "error"], ["usage-limit"], events)
            self.assertEqual([e for e in events if e["kind"] == "text"], [], events)

    def test_a_warning_line_is_said_once_a_turn(self):
        # The guard: one warning line the harness says again and again (not a notice nexus knows) is shown once.
        warning = "\u26a0 Something went wrong, retrying."
        steps = []
        for _ in range(5):
            steps += [{"method": "session/update", "params": {"sessionId": SESSION, "update": {
                "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": warning}}}},
                {"method": "session/update", "params": {"sessionId": SESSION, "update": {
                    "sessionUpdate": "agent_thought_chunk", "content": {"type": "text", "text": "."}}}}]
        with mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), self.driver("antigravity") as (p, home):
            (home / "prompt-errors.json").write_text(json.dumps({
                "events": steps, "response": {"result": {"stopReason": "end_turn"}}}))
            events = self.reply(p, 1)
            said = "".join(e.get("delta", "") for e in events if e["kind"] == "text")
            self.assertEqual(said, warning, events)
            self.assertEqual(events[-1]["outcome"], "ok", events)


class ResetIn(unittest.TestCase):
    """backends.reset_in and quota_notice: the time now is an argument."""

    def test_a_wait_is_read_against_the_time_given(self):
        for said, resets in (("Resets in 1h29m53s.", NOW + 5393), ("resets in 2h 5m", NOW + 7500),
                             ("Resets in 45s", NOW + 45), ("Resets in 1d", NOW + 86400),
                             ("Resets in 40d", None), ("Resets in 0s", None), ("Resets soon", None),
                             ("Resets in 5 minutes", None), (None, None)):
            with self.subTest(said):
                self.assertEqual(backends.reset_in(said, NOW), resets)

    def test_only_a_whole_notice_in_the_harness_words_is_a_limit(self):
        notice = ("\u26a0 Individual quota reached. Please upgrade your subscription to increase your limits. "
                  "Resets in 1h.")
        limit = backends.quota_notice("antigravity", notice, NOW)
        self.assertEqual((limit.code, limit.resets_at), ("usage-limit", NOW + 3600))
        repeated = "\u26a0 Your AI credits balance is too low to continue.\n\n" * 3
        self.assertEqual(backends.quota_notice("antigravity", repeated, NOW).code, "usage-limit")
        self.assertEqual(backends.notice_then_more("antigravity", repeated[:70], NOW).code, "usage-limit")
        self.assertIsNone(backends.notice_then_more("antigravity", "Done. \u26a0 Your AI credits", NOW))
        self.assertIsNone(backends.quota_notice("antigravity", repeated + "Done.", NOW))
        for harness, said in (("antigravity", "Individual"), ("antigravity", "Individual quota reached."),
                              ("antigravity", "So: " + notice), ("antigravity", notice + " More."),
                              ("antigravity", "Out of credits."), ("grok", "Usage limit reached."),
                              ("codex", "You've hit your usage limit."), ("claude", notice)):
            with self.subTest(harness=harness, said=said[:40]):
                self.assertIsNone(backends.quota_notice(harness, said, NOW))


if __name__ == "__main__":
    unittest.main()
