"""The fixed prefix of each rpc harness stays inside its budget (roadmap t-fh-prefix). The table is prefix_table.py's:
tokens are ceil(UTF-8 bytes / 4), a local approximation. A growth past a budget fails; lower the number when the
prefix is cut, raise it only with the reason in the change."""
import unittest

import prefix_table

# Budgets: the measured numbers (2026-12-04, after the trim) plus about 3 percent of slack.
# Grok's startup rose 26 tokens on 2026-12-05 for its line on tools nexus does not serve (driver.GROK_TOOLS_LINE): Grok
# ends the turn of an agent whose call is refused, a sub-agent's too (Johnny's child calling open_page).
# Tools rose about 190 tokens on 2026-12-05 for nexus_ui, a new tool (configuration by talking with your AI,
# docs/ui-configuration.md), its description trimmed first.
# Tools rose ~126 tokens on 2026-12-06 for nexus_bsky (roadmap t-v1-bsky-min), ~140 tokens for nexus_mail
# (t-v1-mail-min), and ~176 tokens for nexus_discord (t-v1-discord-min); measured 7934 (codex) / 8146 (others) + ~3%.
# Tools rose ~120 tokens on 2026-12-06 for nexus_session_open and nexus_secrets set guidance.
BUDGET = {"codex": {"startup": 565, "tools": 8350}, "grok": {"startup": 820, "tools": 8570},
          "antigravity": {"startup": 740, "tools": 8570}, "muse": {"startup": 925, "tools": 8570}}


class Prefix(unittest.TestCase):
    def test_each_harness_stays_inside_its_budget(self):
        rows = prefix_table.table()
        print("\n" + prefix_table.render(rows))
        self.assertEqual(set(rows), set(BUDGET))
        for harness, row in rows.items():
            for part, limit in BUDGET[harness].items():
                self.assertLessEqual(row[part], limit, f"{harness}'s {part} prefix is {row[part]} tokens, past {limit}")

    def test_the_estimate_is_a_fourth_of_the_bytes_rounded_up(self):
        self.assertEqual([prefix_table.tokens(t) for t in ("", "a", "abcd", "abcde", "é")], [0, 1, 1, 2, 1])

    def test_every_tool_is_counted_with_its_schema(self):
        small = prefix_table.tool_tokens([{"name": "a", "description": "", "inputSchema": {}}])
        big = prefix_table.tool_tokens([{"name": "a", "description": "x" * 400, "inputSchema": {"type": "object"}}])
        self.assertGreater(big, small + 99)
        self.assertGreater(len(prefix_table.listing("grok")), len(prefix_table.listing("codex")) - 1)


if __name__ == "__main__":
    unittest.main()
