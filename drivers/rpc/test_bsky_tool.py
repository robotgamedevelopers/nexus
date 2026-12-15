"""Tests for nexus_bsky in the RPC driver (drivers/rpc/nexus_rpc/bsky_tool.py, roadmap t-v1-bsky-min)."""
import unittest

from nexus_rpc import backends, bsky_tool, codex_account, project_tools
from nexus_rpc.driver import Turn


def names(**bindings):
    return {t["name"] for t in project_tools.listed_tools(**bindings)}


class Offered(unittest.TestCase):
    def test_offered_only_when_server_names_bsky(self):
        self.assertNotIn("nexus_bsky", names())
        self.assertNotIn("nexus_bsky", names(house=True, ui=True))
        self.assertIn("nexus_bsky", names(bsky=True))
        self.assertIn("nexus_bsky", codex_account.APPROVED_TOOLS)

        class T:
            harness = "grok"
            project_enabled = False
            bsky = True

        self.assertIn("nexus_bsky", backends.served_methods(T()))
        T.bsky = False
        self.assertNotIn("nexus_bsky", backends.served_methods(T()))


class ValidationAndCrossAiRefusal(unittest.IsolatedAsyncioTestCase):
    async def call(self, args, answer=None):
        sent = []

        class Fake:
            async def mail_request(self, kind, fields, result, wait=30):
                sent.append((kind, fields, wait))
                reply = answer or {"receipt": "ok", "error": ""}
                return result(reply["error"] or reply["receipt"], bool(reply["error"]))

        return await Turn.bsky_request(Fake(), args), sent

    async def test_all_five_verbs_write_bsky_lines(self):
        cases = (
            ({"action": "timeline"}, {"action": "timeline"}),
            ({"action": "notifications", "limit": 15}, {"action": "notifications", "limit": 15}),
            ({"action": "post", "text": "hello bluesky"}, {"action": "post", "text": "hello bluesky"}),
            ({"action": "reply", "text": "reply!", "uri": "at://did:plc:abc/app.bsky.feed.post/1"},
             {"action": "reply", "text": "reply!", "uri": "at://did:plc:abc/app.bsky.feed.post/1"}),
            ({"action": "follow", "actor": "alice.bsky.social"}, {"action": "follow", "actor": "alice.bsky.social"}),
        )
        for args, expected in cases:
            with self.subTest(args=args):
                res, sent = await self.call(args)
                self.assertFalse(res["isError"], res)
                self.assertEqual(sent, [("bsky", expected, 35)])

    async def test_naming_another_ai_or_credential_is_refused(self):
        for key in ("ai", "account", "credential", "secret", "handle", "password", "as", "from"):
            res, sent = await self.call({"action": "timeline", key: "stella"})
            self.assertTrue(res["isError"])
            self.assertEqual(res["content"][0]["text"], bsky_tool.CROSS_AI_REFUSAL)
            self.assertEqual(sent, [])
        res, sent = await self.call({"action": "follow", "actor": "BSKY_STELLA_APP_PASSWORD"})
        self.assertTrue(res["isError"])
        self.assertEqual(res["content"][0]["text"], bsky_tool.CROSS_AI_REFUSAL)
        self.assertEqual(sent, [])

    async def test_invalid_inputs_are_refused_before_sending(self):
        bad_cases = (
            {"action": "dm"},
            {"action": "timeline", "limit": 0},
            {"action": "timeline", "limit": 51},
            {"action": "timeline", "limit": True},
            {"action": "post", "text": ""},
            {"action": "post", "text": "x" * 301},
            {"action": "post", "text": "é" * 1501},
            {"action": "reply", "text": "hi", "uri": "https://bsky.app/profile/x"},
            {"action": "follow", "actor": "not_a_handle"},
            {"action": "timeline", "extra": "x"},
        )
        for args in bad_cases:
            with self.subTest(args=args):
                res, sent = await self.call(args)
                self.assertTrue(res["isError"], args)
                self.assertEqual(sent, [])


if __name__ == "__main__":
    unittest.main()
