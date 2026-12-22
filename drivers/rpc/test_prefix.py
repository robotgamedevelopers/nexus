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
# Budgets include the secret-setting guidance and exclude the retired session-opening tool.
# Grok tools rose 244 tokens on 2026-12-14 for nexus_child_batch (roadmap t-fn-grok-child-batches; Grok only).
# Tools rose ~59 tokens on 2026-12-15 for nexus_ssh action login (a deploy login routed for the AI, docs/policy.md
# "Deploy logins"), its words trimmed first: measured 8297 (codex), 8766 (grok), 8509 (antigravity, muse).
# Tools rose ~34 tokens on 2026-12-18 for nexus_bus_status restart and its stalled state and notify kind (rough edge
# re-f0f12c10: an admin AI restarting a wedged AI), the start sentence merged with it to share words: measured 8331
# (codex), 8800 (grok), 8543 (antigravity, muse).
# Startup rose on 2026-12-18 for the child-choice line (the owner: children on any of the AI's models, at any effort,
# medium by default; nexus_rpc/child-choice.txt, worker_types) and how each harness does it: codex 60 (spawn_agent),
# grok 80 (its worker types by effort), muse 107 (its types by model and effort, the 2026-12-18 catalog of six
# models); measured 608 (codex), 882 (grok), 1029 (muse). Grok's tools rose 11 for nexus_child_batch's effort (8811).
# Tools rose 33 tokens on 2026-12-19 for nexus_fleet's secrets (rough edge re-eaa90967: a play that needs a secret,
# such as security-check's push key, could not be run inside nexus), its words cut to one short line: measured 8364
# (codex), 8844 (grok), 8576 (antigravity, muse).
BUDGET = {"codex": {"startup": 630, "tools": 8380}, "grok": {"startup": 910, "tools": 8860},
          "antigravity": {"startup": 740, "tools": 8590}, "muse": {"startup": 1060, "tools": 8590}}


class Prefix(unittest.TestCase):
    def test_each_harness_stays_inside_its_budget(self):
        rows = prefix_table.table()
        print("\n" + prefix_table.render(rows))
        self.assertEqual(set(rows), set(BUDGET))
        for harness, row in rows.items():
            for part, limit in BUDGET[harness].items():
                self.assertLessEqual(row[part], limit, f"{harness}'s {part} prefix is {row[part]} tokens, past {limit}")

    def test_session_creation_is_absent_with_all_bindings_enabled(self):
        for harness in prefix_table.HARNESSES:
            with self.subTest(harness=harness):
                self.assertNotIn("nexus_session_open", [tool["name"] for tool in prefix_table.listing(harness)])

    def test_the_estimate_is_a_fourth_of_the_bytes_rounded_up(self):
        self.assertEqual([prefix_table.tokens(t) for t in ("", "a", "abcd", "abcde", "é")], [0, 1, 1, 2, 1])

    def test_every_tool_is_counted_with_its_schema(self):
        small = prefix_table.tool_tokens([{"name": "a", "description": "", "inputSchema": {}}])
        big = prefix_table.tool_tokens([{"name": "a", "description": "x" * 400, "inputSchema": {"type": "object"}}])
        self.assertGreater(big, small + 99)
        self.assertGreater(len(prefix_table.listing("grok")), len(prefix_table.listing("codex")) - 1)


if __name__ == "__main__":
    unittest.main()
