"""What a Muse AI is told to give each sub-agent about its tools (muse_account.CHILD_TOOLS_NOTE,
subagent_instructions). Muse's own prompt for a child says its shell and writes are disabled, and a child sees none of
the parent's Nexus instructions: Aurora's children took themselves for read-only on 2026-11-30 though each had the
parent's project_shell, nexus_ssh and nexus_reserve. Unit tests: no clock, no socket, no process."""

import inspect
import unittest

from nexus_rpc import driver
from nexus_rpc.muse_account import CHILD_TOOLS_NOTE, subagent_instructions


class ChildToolsNote(unittest.TestCase):
    def test_the_note_names_the_shell_the_fleet_and_the_bench_tools(self):
        for tool in ("mcp__nexus__project_shell", "mcp__nexus__nexus_ssh", "mcp__nexus__nexus_reserve"):
            self.assertIn(tool, CHILD_TOOLS_NOTE)

    def test_the_note_says_muses_disabled_line_does_not_apply(self):
        self.assertIn("disabled is about Muse's own tools only and does not apply", CHILD_TOOLS_NOTE)

    def test_the_parent_puts_the_note_at_the_start_of_every_spawn_objective(self):
        said = subagent_instructions()
        self.assertIn("default general-purpose or spark: muse-spark-1.3, medium effort", said)
        self.assertIn("wonder: muse-wonder-1.0, medium", said)
        self.assertIn("begin every subagent_spawn objective with this note, word for word", said)
        self.assertTrue(said.endswith("\n" + CHILD_TOOLS_NOTE))

    def test_the_driver_gives_a_muse_ai_these_instructions(self):
        # Turn's set-up appends them for every Muse AI (driver.Turn, beside the project shell's line).
        source = inspect.getsource(driver)
        self.assertIn("from .muse_account import subagent_instructions", source)
        # With the account's catalog, for its types by model and effort (worker_types.account_catalog).
        self.assertIn("self.instructions += subagent_instructions(worker_models)", source)


if __name__ == "__main__":
    unittest.main()
