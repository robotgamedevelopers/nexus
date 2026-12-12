"""The house tools (docs/house.md): nexus_source, served by the driver from the build's source folder, and
nexus_rough_edge and nexus_asked, each one `house` line to the server answered by its `bus-result`
(docs/driver-protocol.md, "The house"). The shared nexus_source cases are test_tool_cases.py's; these are this
driver's own: which tools are offered, the lines written, and the refusals made before anything is sent. Nothing
runs: the server is a fake that records what the driver would write."""
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import codex_account, house_tool, project_tools
from nexus_rpc.driver import Turn
from test_tool_cases import make_source

NAMES = {"nexus_source", "nexus_rough_edge", "nexus_asked", "nexus_ui", "nexus_version", "nexus_discord"}


def names(**bindings):
    return {t["name"] for t in project_tools.listed_tools(**bindings)}


class Offered(unittest.TestCase):
    def test_offered_only_when_the_server_line_names_them(self):
        self.assertEqual(names() & NAMES, set())
        self.assertEqual(names(native_send=True, query_bus=True) & NAMES, set())
        self.assertEqual(names(source={"source": "/s"}) & NAMES, {"nexus_source"})
        self.assertEqual(names(house=True) & NAMES, {"nexus_rough_edge", "nexus_asked"})
        # nexus_ui (docs/ui-configuration.md): when the server line names "ui".
        self.assertEqual(names(ui=True) & NAMES, {"nexus_ui"})
        self.assertEqual(names(version=True) & NAMES, {"nexus_version"})
        self.assertEqual(names(discord=True) & NAMES, {"nexus_discord"})
        self.assertEqual(names(source={"source": "/s"}, house=True, ui=True, version=True, discord=True) & NAMES, NAMES)

    def test_codex_approves_each(self):
        # Codex runs with approval_policy never and refuses a tool it was not told to approve.
        self.assertEqual(NAMES - set(codex_account.APPROVED_TOOLS), set())

    def test_served_methods_follow_the_server_line(self):
        from nexus_rpc.backends import served_methods

        class T:
            harness = "grok"
            project_enabled = False
            source = {"source": "/s"}
            house = True
            ui = True
            version = True
            discord = True
        self.assertEqual(served_methods(T()) & NAMES, NAMES)
        T.source, T.house, T.ui, T.version, T.discord = None, False, False, False, False
        self.assertEqual(served_methods(T()) & NAMES, set())


class ServerLine(unittest.TestCase):
    def test_source_fields_are_read_and_checked(self):
        self.assertEqual(house_tool.server_source({"source": "/b/source", "build": "3f2a", "version": "0.2.17"}),
                         {"source": "/b/source", "build": "3f2a", "version": "0.2.17"})
        self.assertIsNone(house_tool.server_source({}))
        self.assertEqual(house_tool.server_source({"source": "/b/source"}), {"source": "/b/source"})
        for bad in ({"source": "b/source"}, {"source": ""}, {"source": 3}, {"source": "/s", "build": 3},
                    {"source": "/s", "version": ["0"]}, {"build": "3f2a"}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                house_tool.server_source(bad)


class Lines(unittest.IsolatedAsyncioTestCase):
    async def call(self, name, args, answer=None):
        sent = []

        class Fake:
            async def mail_request(self, kind, fields, result, wait=30):
                sent.append((kind, fields))
                reply = answer or {"receipt": "re-1a2b3c4d at 2026-12-01T10:00:00Z, build 3f2a", "error": ""}
                return result(reply["error"] or reply["receipt"], bool(reply["error"]))
        return await Turn.house_request(Fake(), name, args), sent

    async def test_each_action_writes_its_house_line(self):
        cases = (
            ("nexus_rough_edge", {"did": "a", "happened": "b", "expected": "c", "how_often": "often"},
             {"action": "edge", "did": "a", "happened": "b", "expected": "c", "often": "often"}),
            ("nexus_rough_edge", {"action": "report", "did": "a", "happened": "b", "expected": "c"},
             {"action": "edge", "did": "a", "happened": "b", "expected": "c"}),
            ("nexus_rough_edge", {"action": "mine"}, {"action": "edges"}),
            ("nexus_asked", {"action": "show"}, {"action": "asked"}),
            ("nexus_asked", {"action": "answer", "round": "2026-12-01", "good": "yes", "comfortable": "mostly",
                             "love": "not yet"},
             {"action": "answer", "round": "2026-12-01", "good": "yes", "comfortable": "mostly", "love": "not yet"}),
            ("nexus_asked", {"action": "answer", "round": "2026-12-08-2", "love": "nearly"},
             {"action": "answer", "round": "2026-12-08-2", "love": "nearly"}),
            ("nexus_ui", {"action": "set", "key": "ui_colors.clock_ink", "value": "\"#ffcc00\"", "who": "sam"},
             {"action": "ui", "verb": "set", "key": "ui_colors.clock_ink", "value": "\"#ffcc00\"", "who": "sam"}),
            ("nexus_ui", {"action": "show"}, {"action": "ui", "verb": "show"}),
            ("nexus_ui", {"action": "check", "value": '{"version":1,"settings":{}}'},
             {"action": "ui", "verb": "check", "value": '{"version":1,"settings":{}}'}),
            ("nexus_ui", {"action": "apply", "value": '{"version":1,"settings":{}}', "who": "sam"},
             {"action": "ui", "verb": "apply", "value": '{"version":1,"settings":{}}', "who": "sam"}),
            ("nexus_ui", {"action": "promote", "who": "sam"}, {"action": "ui", "verb": "promote", "who": "sam"}),
            ("nexus_ui", {"action": "undo", "who": "sam"}, {"action": "ui", "verb": "undo", "who": "sam"}),
            ("nexus_version", {}, {"action": "version"}),
            ("nexus_discord", {"action": "guilds"}, {"action": "discord", "verb": "guilds"}),
            ("nexus_discord", {"action": "channels", "guild_id": "100"},
             {"action": "discord", "verb": "channels", "guild_id": "100"}),
            ("nexus_discord", {"action": "read", "channel_id": "200", "limit": 10},
             {"action": "discord", "verb": "read", "channel_id": "200", "limit": 10}),
            ("nexus_discord", {"action": "send", "channel_id": "200", "text": "hello"},
             {"action": "discord", "verb": "send", "channel_id": "200", "text": "hello"}),
            ("nexus_discord", {"action": "reply", "channel_id": "200", "message_id": "301", "text": "ack"},
             {"action": "discord", "verb": "reply", "channel_id": "200", "message_id": "301", "text": "ack"}),
            ("nexus_discord", {"action": "react", "channel_id": "200", "message_id": "301", "emoji": "👍"},
             {"action": "discord", "verb": "react", "channel_id": "200", "message_id": "301", "emoji": "👍"}),
        )
        for name, args, line in cases:
            with self.subTest(args=args):
                result, sent = await self.call(name, args)
                self.assertFalse(result["isError"], result)
                self.assertEqual(sent, [("house", line)])
                self.assertEqual(result["content"][0]["text"], "re-1a2b3c4d at 2026-12-01T10:00:00Z, build 3f2a")

    async def test_the_servers_error_is_relayed_as_an_error(self):
        result, _ = await self.call("nexus_asked", {"action": "show"}, {"receipt": "", "error": "No round is open."})
        self.assertTrue(result["isError"])
        self.assertEqual(result["content"][0]["text"], "No round is open.")

    async def test_refused_before_anything_is_sent(self):
        report = {"did": "a", "happened": "b", "expected": "c"}
        cases = (
            ("nexus_rough_edge", {**report, "did": "é" * 2049}, "did is 4098 bytes; at most 4096."),
            ("nexus_rough_edge", {**report, "expected": "x" * 4097}, "expected is 4097 bytes; at most 4096."),
            ("nexus_rough_edge", {"did": "a", "happened": "b"}, "A report needs did, happened and expected."),
            ("nexus_rough_edge", {**report, "how_often": "daily"}, "how_often is once, sometimes, often or always."),
            ("nexus_rough_edge", {"action": "fix"}, "Unknown action \"fix\": use report or mine."),
            ("nexus_rough_edge", {**report, "extra": "x"}, "Unknown field \"extra\"."),
            ("nexus_asked", {"action": "answer", "round": "2026-12-01", "love": "x" * 16385},
             "love is 16385 bytes; at most 16384."),
            ("nexus_asked", {"action": "answer", "round": "last week", "love": "x"},
             "round is the round's name, as show gives it (like 2026-12-01)."),
            ("nexus_asked", {"action": "answer", "love": "x"},
             "round is the round's name, as show gives it (like 2026-12-01)."),
            ("nexus_asked", {"action": "answer", "round": "2026-12-01"},
             "An answer needs at least one of good, comfortable and love."),
            ("nexus_asked", {}, "Unknown action \"\": use show or answer."),
            ("nexus_asked", {"action": "answer", "round": "2026-12-01", "good": 3}, "good is text."),
            ("nexus_ui", {"action": "check"}, "check needs the client config as JSON text in value."),
            ("nexus_ui", {"action": "check", "key": "x", "value": "{}"}, "check takes no key."),
            ("nexus_ui", {"action": "apply", "value": " ", "who": "sam"},
             "apply needs the client config as JSON text in value."),
            ("nexus_ui", {"action": "apply", "value": "{}"}, "apply needs who asked for the change."),
            ("nexus_ui", {"action": "apply", "value": "{}", "who": " "}, "apply needs who asked for the change."),
            ("nexus_ui", {"action": "apply", "value": "é" * 8193}, "value is 16386 bytes; at most 16384."),
            ("nexus_ui", {"action": "promote"}, "promote needs who asked for the change."),
            ("nexus_ui", {"action": "promote", "value": "{}", "who": "sam"}, "promote takes no key or value."),
            ("nexus_ui", {"action": "promote", "key": "font", "who": "sam"}, "promote takes no key or value."),
            ("nexus_ui", {"action": "edit"}, "Unknown action \"edit\": use show, set, unset, undo, history, check, apply or promote."),
            ("nexus_ui", {"action": "set", "key": "x" * 257}, "key is 257 bytes; at most 256."),
            ("nexus_ui", {"action": "set", "key": "a", "value": 3}, "value is text."),
            ("nexus_ui", {"action": "show", "ai": "other"}, "Unknown field \"ai\"."),
            ("nexus_version", {"ai": "other"}, "Unknown field \"ai\"."),
            ("nexus_discord", {"action": "guilds", "ai": "stella"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "read", "channel_id": "200", "secret": "DISCORD_STELLA_BOT"},
             house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "guilds", "account": "stella"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "guilds", "credential": "DISCORD_STELLA_BOT"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "guilds", "token": "xyz"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "guilds", "bot": "stella-bot"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "guilds", "as": "stella"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "guilds", "from": "stella"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "read", "channel_id": "DISCORD_ROWAN_BOT"}, house_tool.DISCORD_CROSS_AI_REFUSAL),
            ("nexus_discord", {"action": "bogus"},
             "Unknown action \"bogus\": use guilds, channels, read, send, reply or react."),
            ("nexus_discord", {"action": "channels", "guild_id": "abc"},
             "channels requires guild_id as a Discord snowflake (1 to 22 digits)."),
            ("nexus_discord", {"action": "read", "channel_id": "200", "limit": 51}, "limit must be 1 to 50."),
            ("nexus_discord", {"action": "send", "channel_id": "200", "text": "a" * 2001},
             "text must be valid UTF-8, 1 to 2000 characters."),
            ("nexus_discord", {"action": "react", "channel_id": "200", "message_id": "301", "emoji": "a b"},
             "emoji must be valid UTF-8, 1 to 128 bytes, without whitespace or path separators."),
        )
        for name, args, why in cases:
            with self.subTest(why=why):
                result, sent = await self.call(name, args)
                self.assertTrue(result["isError"])
                self.assertEqual(result["content"][0]["text"], why)
                self.assertEqual(sent, [])

    async def test_the_line_names_the_turn_and_a_nonce_and_waits_for_its_result(self):
        # Turn.mail_request, as bus sends use it: the session's turn, a fresh 32-hex nonce, and the bus-result.
        written = []
        turn = Turn.__new__(Turn)
        turn.number, turn.mail = 7, {}

        def emit(kind, **fields):
            written.append({"kind": kind, **fields})
            turn.mail[fields["nonce"]].set_result({"receipt": "re-1", "error": ""})
        with mock.patch("nexus_rpc.driver.emit", emit):
            result = await Turn.house_request(turn, "nexus_rough_edge", {"action": "mine"})
        self.assertEqual(result, {"isError": False, "content": [{"type": "text", "text": "re-1"}]})
        line, = written
        self.assertEqual({k: v for k, v in line.items() if k != "nonce"}, {"kind": "house", "turn": 7, "action": "edges"})
        self.assertRegex(line["nonce"], r"^[0-9a-f]{32}$")
        self.assertEqual(turn.mail, {})


class Source(unittest.TestCase):
    def test_not_offered_source_has_no_folder(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = house_tool.source_call({"source": str(Path(tmp) / "gone")}, {"action": "list"})
            self.assertTrue(result["isError"])
            self.assertIn("source folder", result["content"][0]["text"])

    def test_about_without_a_server_build_reads_the_file_alone(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = make_source(tmp)
            text = house_tool.source_call({"source": str(root)}, {"action": "about"})["content"][0]["text"]
            self.assertTrue(text.startswith("build: unknown\nversion: 0.2.17\n"), text)
            (root / "NEXUS-SOURCE").unlink()
            result = house_tool.source_call({"source": str(root)}, {"action": "about"})
            self.assertTrue(result["isError"])

    def test_a_link_to_the_folder_itself_is_inside(self):
        # The folder the server names may itself be reached through a link (macOS's /var is /private/var).
        with tempfile.TemporaryDirectory() as tmp:
            root = make_source(tmp)
            os.symlink(root, Path(tmp) / "via")
            result = house_tool.source_call({"source": str(Path(tmp) / "via")}, {"action": "list", "path": "src"})
            self.assertFalse(result["isError"], result)
            self.assertEqual(result["content"][0]["text"], "big.txt\nturn.cpp\nwide.txt")

    def test_output_is_bounded(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = make_source(tmp)
            (root / "src" / "long.txt").write_text(("y" * 1000 + "\n") * 1999)
            text = house_tool.source_call({"source": str(root)}, {"action": "read", "path": "src/long.txt",
                                                                   "limit": 2000})["content"][0]["text"]
            self.assertLessEqual(len(text.encode()), 1 << 20)
            self.assertRegex(text.splitlines()[-1], r"^\(lines 1-[0-9]+ of 1999; read on with offset [0-9]+\)$")
            many = root / "many"
            many.mkdir()
            for i in range(250):
                (many / f"f{i:03}.txt").write_text("hit\n")
            text = house_tool.source_call({"source": str(root)}, {"action": "grep", "pattern": "hit",
                                                                   "path": "many"})["content"][0]["text"]
            lines = text.splitlines()
            self.assertEqual(len(lines), 201)
            self.assertEqual(lines[-1], "(stopped at 200 matches; narrow the pattern or the path)")


if __name__ == "__main__":
    unittest.main()
