"""nexus_mail in the RPC drivers (t-v1-mail-min): offering, Codex approval, wire lines, validation, and cross-AI refusals."""
import unittest

from nexus_rpc import codex_account, mail_tool, project_tools
from nexus_rpc.backends import served_methods
from nexus_rpc.driver import Turn


def names(**bindings):
    return {t["name"] for t in project_tools.listed_tools(**bindings)}


class Offered(unittest.TestCase):
    def test_offered_only_when_server_names_mail(self):
        self.assertNotIn("nexus_mail", names())
        self.assertNotIn("nexus_mail", names(native_send=True, query_bus=True))
        self.assertIn("nexus_mail", names(mail=True))

    def test_codex_approves_mail(self):
        self.assertIn("nexus_mail", codex_account.APPROVED_TOOLS)

    def test_served_methods_follow_server_line(self):
        class T:
            harness = "grok"
            project_enabled = False
            mox_mail = True

        self.assertIn("nexus_mail", served_methods(T()))
        T.mox_mail = False
        self.assertNotIn("nexus_mail", served_methods(T()))


class CrossAiRefusalAndValidation(unittest.TestCase):
    def test_cross_ai_credential_selectors_are_refused(self):
        for key in ("ai", "account", "credential", "secret", "mailbox", "from", "password", "user", "as"):
            with self.subTest(key=key), self.assertRaises(mail_tool.Refused) as ctx:
                mail_tool.mail_fields({"action": "list", key: "emma"})
            self.assertEqual(str(ctx.exception), mail_tool.CROSS_AI_REFUSAL)

    def test_mox_credential_references_in_values_are_refused(self):
        for args in (
            {"action": "list", "folder": "MOX_EMMA_PASSWORD"},
            {"action": "send", "to": ["alice@example.com"], "subject": "Check MOX_ROWAN_PASSWORD", "body": "hi"},
            {"action": "send", "to": ["MOX_ADA_PASSWORD@example.com"], "subject": "hi", "body": "hi"},
        ):
            with self.subTest(args=args), self.assertRaises(mail_tool.Refused) as ctx:
                mail_tool.mail_fields(args)
            self.assertEqual(str(ctx.exception), mail_tool.CROSS_AI_REFUSAL)

    def test_valid_actions_normalize(self):
        self.assertEqual(mail_tool.mail_fields({"action": "list"}), {"action": "list"})
        self.assertEqual(mail_tool.mail_fields({"action": "list", "folder": "Sent", "limit": 5}),
                         {"action": "list", "folder": "Sent", "limit": 5})
        self.assertEqual(mail_tool.mail_fields({"action": "read", "uid": "42"}),
                         {"action": "read", "uid": "42"})
        self.assertEqual(mail_tool.mail_fields({"action": "send", "to": ["a@example.com"], "subject": "Hi", "body": "Body"}),
                         {"action": "send", "to": ["a@example.com"], "subject": "Hi", "body": "Body"})
        self.assertEqual(mail_tool.mail_fields({"action": "reply", "uid": "9", "body": "Thanks"}),
                         {"action": "reply", "uid": "9", "body": "Thanks"})

    def test_invalid_inputs_refused(self):
        for bad in (
            {"action": "delete"},
            {"action": "list", "limit": 0},
            {"action": "list", "limit": 51},
            {"action": "read", "uid": "abc"},
            {"action": "send", "to": ["bad <a@example.com>"], "subject": "Hi", "body": "Body"},
            {"action": "send", "to": ["a@example.com"], "subject": "Hi\r\nBcc: b@example.com", "body": "Body"},
            {"action": "send", "to": ["a@example.com"], "subject": "Hi", "body": ""},
            {"action": "list", "extra": "x"},
        ):
            with self.subTest(bad=bad), self.assertRaises(mail_tool.Refused):
                mail_tool.mail_fields(bad)


class Lines(unittest.IsolatedAsyncioTestCase):
    async def test_mox_mail_request_writes_mail_line_and_handles_refusal(self):
        sent = []

        class Fake:
            async def mail_request(self, kind, fields, result, wait=30):
                sent.append((kind, fields, wait))
                return result("Listed 1 message.", False)

        ok = await Turn.mox_mail_request(Fake(), {"action": "list", "limit": 10})
        self.assertEqual(sent, [("mail", {"action": "list", "limit": 10}, 35)])
        self.assertFalse(ok["isError"])

        sent.clear()
        refused = await Turn.mox_mail_request(Fake(), {"action": "list", "ai": "emma"})
        self.assertEqual(sent, [])
        self.assertTrue(refused["isError"])
        self.assertEqual(refused["content"][0]["text"], mail_tool.CROSS_AI_REFUSAL)


if __name__ == "__main__":
    unittest.main()
