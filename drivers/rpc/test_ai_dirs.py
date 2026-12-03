"""An AI's memory and its place on Codex, Grok, Antigravity and Muse (nexus_rpc.ai_dirs; the
directory itself is nexus_rpc.memory's, tested in test_project_tools): the startup text that carries the memory's
index and names the work directory, and each sandbox opened to exactly the memory.
No real time, no sockets, no network: every file is in a temporary directory of the test's own."""

import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import ai_dirs
from nexus_rpc.ai_dirs import memory_text, place_text
from nexus_rpc.codex_account import chat_command
from nexus_rpc.project_tools import shell_command, with_memory


class Home(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve() / "me"
        self.home.mkdir(mode=0o700)
        (self.home / ".nexus/server").mkdir(parents=True, mode=0o700)
        self.own = self.home / ".nexus/server/ais/stella/memory"


class StartupText(Home):
    def setUp(self):
        super().setUp()
        self.own.mkdir(parents=True)

    def test_no_index_yet_says_so_and_how_to_keep_one(self):
        text = memory_text(self.own, True)
        self.assertIn(f"Your memory is the directory {self.own}.", text)
        self.assertIn("It has no MEMORY.md yet.", text)
        self.assertIn("Read and write it by its full path", text)

    def test_the_index_is_carried_whole_when_it_fits(self):
        (self.own / "MEMORY.md").write_text("- [one](one.md) the first\n- [two](two.md) the second\n")
        text = memory_text(self.own, True)
        self.assertTrue(text.endswith("as it stood when this conversation began:\n\n"
                                      "- [one](one.md) the first\n- [two](two.md) the second"), text)
        self.assertNotIn("cut", text)

    def test_a_long_index_is_cut_at_a_line_end_and_says_where_the_rest_is(self):
        lines = [f"- note {n:04d} " + "x" * 40 + "\n" for n in range(1000)]
        (self.own / "MEMORY.md").write_text("".join(lines))
        size = (self.own / "MEMORY.md").stat().st_size
        text = memory_text(self.own, True, cap=ai_dirs.INDEX_CAP)
        shown = text.split("began:\n\n", 1)[1].split("\n\n[MEMORY.md was cut", 1)[0]
        self.assertLessEqual(len(shown.encode()) + 1, ai_dirs.INDEX_CAP)
        self.assertTrue(("".join(lines)).startswith(shown + "\n"))
        self.assertIn(f"of its {size} bytes; read the rest in {self.own}/MEMORY.md.]", text)

    def test_a_link_or_a_binary_index_is_not_read(self):
        secret = self.home / "secret"
        secret.write_text("never shown\n")
        (self.own / "MEMORY.md").symlink_to(secret)
        self.assertNotIn("never shown", memory_text(self.own, True))
        (self.own / "MEMORY.md").unlink()
        (self.own / "MEMORY.md").write_bytes(b"a\0b\n")
        self.assertIn("is not text, so it is not shown", memory_text(self.own, True))

    def test_with_no_tool_that_reaches_it_the_index_is_all_the_ai_has(self):
        text = memory_text(self.own, False)
        self.assertIn("No tool of yours reaches it in this conversation", text)
        self.assertNotIn("Read and write it", text)


class SubAgentPlace(unittest.TestCase):
    def test_the_work_directory_resolved_is_the_one_place_and_the_room_only_the_harness_folder(self):
        with tempfile.TemporaryDirectory() as tmp:
            real = Path(tmp).resolve() / "nexus/stella"
            real.mkdir(parents=True)
            link = Path(tmp) / "work"
            link.symlink_to(real)
            room = Path(tmp) / "acct/room/project-abc"
            text = place_text(str(link), str(room))
            self.assertIn(f"\n{real} is your one working place", text)
            self.assertIn("so does every sub-agent's", text)
            self.assertIn(f"The folder your harness itself starts in, {room}, is only its private chat folder", text)
            # A harness that starts in the work directory itself (Codex) is told nothing of a room.
            self.assertNotIn("private chat folder", place_text(str(link), str(real)))


class Sandboxes(Home):
    def setUp(self):
        super().setUp()
        self.own.mkdir(parents=True)
        self.cwd = self.home / "nexus/stella"
        self.cwd.mkdir(parents=True)
        env = mock.patch.dict(os.environ, {"HOME": str(self.home)})
        env.start()
        self.addCleanup(env.stop)

    def profile(self, **kwargs):
        with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True):
            command = chat_command("/codex", self.home / ".nexus/server/harness/codex/one", str(self.cwd), **kwargs)
        return next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))

    def test_codex_writes_its_memory_and_nothing_around_it(self):
        (self.home / ".nexus/server/harness/codex/one").mkdir(parents=True)
        for limited in (False, True):
            with self.subTest(limited=limited):
                profile = self.profile(limited=limited, memory_dir=self.own)
                self.assertIn(json.dumps(str(self.own)) + '="write"', profile)
                # ~/.nexus stays none; the memory, more specific, is the one place in it the AI reaches.
                self.assertIn(json.dumps(str(self.home / ".nexus")) + '="none"', profile)
                for around in (self.own.parent, self.own.parent.parent, self.home):
                    self.assertNotIn(json.dumps(str(around)) + '="', profile)
        without = self.profile(limited=True)
        self.assertNotIn(json.dumps(str(self.own)), without)

    def test_codex_memory_off_turns_its_own_memories_off_limited_admin_or_not(self):
        from nexus_rpc.codex_account import MEMORY_OFF
        (self.home / ".nexus/server/harness/codex/one").mkdir(parents=True)
        for kwargs in ({"limited": True}, {"limited": False}, {"admin": True}):
            with self.subTest(**kwargs), mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True):
                off = chat_command("/codex", self.home / ".nexus/server/harness/codex/one", str(self.cwd),
                                   memory_off=True, **kwargs)
                on = chat_command("/codex", self.home / ".nexus/server/harness/codex/one", str(self.cwd), **kwargs)
                for setting in MEMORY_OFF:
                    self.assertIn(setting, off)
                    self.assertNotIn(setting, on)
        self.assertEqual(MEMORY_OFF, ("features.memories=false", "memories.generate_memories=false",
                                      "memories.use_memories=false"))

    def test_the_project_shell_writes_the_memory_and_nothing_around_it(self):
        setup = {"path": "/usr/bin", "reads": [Path("/sdk")], "env": {}, "writes": [Path("/private/var/tmp/g")]}
        argv, _ = shell_command("/wall", "/root", "/scratch", "true", with_memory(setup, self.own))
        pairs = list(zip(argv, argv[1:]))
        self.assertIn(("--write", str(self.own)), pairs)
        self.assertIn(("--write", "/private/var/tmp/g"), pairs)
        for around in (self.own.parent, self.home / ".nexus", self.home):
            self.assertFalse(any(v == str(around) for _, v in pairs), around)
        self.assertIs(with_memory(setup, None), setup)


if __name__ == "__main__":
    unittest.main()
