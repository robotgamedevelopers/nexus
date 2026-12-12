"""Offline replay of the reduced provider messages documented in docs/compaction.md."""

import asyncio
import json
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import AsyncMock, Mock, patch

from nexus_rpc import backends, driver


def messages(harness):
    return json.loads((Path(__file__).parent / "fixtures/compaction.json").read_text())[harness]["messages"]


START = ("compaction", {"phase": "start"})
OK = ("compaction", {"phase": "end", "ok": True})
FAILED = ("compaction", {"phase": "end", "ok": False})


class Compaction(unittest.TestCase):
    def replay(self, harness, stream):
        turn = SimpleNamespace(sid="root", agents=Mock(), harness=harness, child_agents=Mock(),
                               steered_end=AsyncMock(), delta=Mock(), block=Mock())
        out = []
        with patch.object(driver, "emit", lambda kind, **fields: out.append((kind, fields))):
            if harness == "muse":
                done = ("turn/completed", {"sessionId": "root", "turnId": "turn", "terminal": "completed"})
                rpc = SimpleNamespace(event=AsyncMock(side_effect=[*stream, done]))
                asyncio.run(backends.muse_turn(rpc, turn, "turn", steer=False))
            else:
                update = backends.acp_update(turn)
                for method, params in stream:
                    update(method, params)
        return out

    def test_root_only_once(self):
        for harness in ("grok", "muse"):
            start, end = messages(harness)
            child = []
            for method, params in (start, end):
                foreign = dict(params, sessionId="child")
                if harness == "grok":
                    foreign["_meta"] = {"eventId": "child-" + params["_meta"]["eventId"]}
                else:
                    foreign["item"] = dict(params["item"], itemId="child-item")
                child.append((method, foreign))
            with self.subTest(harness=harness):
                self.assertEqual(self.replay(harness, child), [])
                self.assertEqual(self.replay(harness, [start, child[1], end]), [START, OK])
                self.assertEqual(self.replay(harness, child + [start, start, end, end, start, end]), [START, OK])
                self.assertEqual(self.replay(harness, [end]), [])
                self.assertEqual(self.replay(harness, [start]), [START])

    def test_muse_requires_matching_item_and_turn_and_installed_summary(self):
        start, end = messages("muse")
        def change(pair, **fields):
            method, p = pair
            return method, dict(p, item=dict(p["item"], **fields))
        for fields in ({"outcome": "failed"}, {"outcome": "noop"}, {"outcome": "cancelled"},
                       {"status": "failed"}, {"outcome": "unknown"}):
            self.assertEqual(self.replay("muse", [start, change(end, **fields)]), [START, FAILED])
        self.assertEqual(self.replay("muse", [change(start, turnId="old"), end]), [])
        self.assertEqual(self.replay("muse", [start, change(end, itemId="other"), change(end, turnId="old"),
                                               end]), [START, OK])

    def test_grok_unrecorded_summary_does_not_count_as_a_compaction(self):
        start, (method, p) = messages("grok")
        for recorded in (False, None, "false"):
            unrecorded = dict(p, update=dict(p["update"], compaction_recorded=recorded))
            self.assertEqual(self.replay("grok", [start, (method, unrecorded)]), [START, FAILED])
        legacy = dict(p["update"])
        del legacy["compaction_recorded"]
        self.assertEqual(self.replay("grok", [start, (method, dict(p, update=legacy))]), [START, OK])

    def test_grok_refuses_replay_and_unrelated_updates(self):
        start, end = messages("grok")
        method, p = end
        # A duplicate orphan completion from before this start cannot close it.
        self.assertEqual(self.replay("grok", [end, start, end]), [START])
        for meta in ({}, {"eventId": ""}, {"eventId": "end", "isReplay": True}):
            self.assertEqual(self.replay("grok", [start, (method, dict(p, _meta=meta)), end]), [START, OK])
        for tokens in (-1, None, True):
            bad = dict(p, update=dict(p["update"], tokens_after=tokens))
            self.assertEqual(self.replay("grok", [start, (method, bad)]), [START])
        for why in ("failed", "cancelled"):
            failed = (method, dict(p, update={"sessionUpdate": "auto_compact_" + why}))
            self.assertEqual(self.replay("grok", [start, failed, end]), [START, FAILED])
        self.assertEqual(self.replay("grok", [("session/update", start[1]), end]), [])
        self.assertEqual(self.replay("antigravity", [start, end]), [])
        again = [(m, dict(p, _meta={"eventId": "second-" + p["_meta"]["eventId"]})) for m, p in (start, end)]
        self.assertEqual(self.replay("grok", [start, end, again[0], end, again[1]]), [START, OK, START, OK])
