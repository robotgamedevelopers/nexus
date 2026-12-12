"""An AI's configured directories at the RPC drivers' walls (project_tools.extra_dirs, Codex's profile): each one's own
real path, off every entry of the floor (policy/wall_floor.txt, read here, whatever this layer's copy says) in any case
on macOS, and strictly inside no directory an AI writes (NEXUS_AI_WRITERS, the list the launcher hands on). Real
directories and links in the test's own temporary directory; each refusal checked for its reason."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

from nexus_rpc.codex_account import chat_command
from nexus_rpc.project_tools import extra_dirs

FLOOR_FILE = Path(__file__).resolve().parent.parent.parent / "policy" / "wall_floor.txt"


def floor_file():
    out = [line.strip() for line in FLOOR_FILE.read_text().splitlines()
           if line.strip() and not line.strip().startswith("#")]
    assert len(out) >= 20, out
    return out


class ConfiguredDirsAtTheDriver(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(os.path.realpath(tmp.name))
        self.home = self.root / "home"
        for place in floor_file():
            (self.home / place / "in").mkdir(parents=True)
        self.emma = self.root / "work" / "emma"
        (self.emma / "shared").mkdir(parents=True)
        (self.root / "work" / "plain").mkdir()
        self.cwd = self.root / "work" / "review"
        self.cwd.mkdir()
        self.colon = self.root / "work" / "co:lon"
        (self.colon / "sub").mkdir(parents=True)
        env = mock.patch.dict(os.environ, {"HOME": str(self.home), "NEXUS_AI_WRITERS": json.dumps(
            [str(self.emma), str(self.cwd), str(self.colon)]), "NEXUS_AI_OTHER_WRITERS": json.dumps(
            [str(self.emma), str(self.colon)])})
        env.start()
        self.addCleanup(env.stop)

    def both(self, path, reason):
        """Refused by extra_dirs and by Codex's profile, as a write and as a read, for `reason`."""
        for key in ("write_dirs", "read_dirs"):
            with self.subTest(path=str(path), key=key):
                with self.assertRaisesRegex(ValueError, reason):
                    extra_dirs([str(path)])
                with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), self.assertRaisesRegex(ValueError, reason):
                    chat_command("/codex", self.root / "acct", str(self.cwd), limited=True, **{key: [str(path)]})

    def test_every_floor_entry_is_refused(self):
        for place in floor_file():
            for path in (self.home / place, self.home / place / "in"):
                with self.subTest(path=str(path)):
                    with self.assertRaisesRegex(ValueError, "no AI's wall reaches|protected"):
                        extra_dirs([str(path)])
                    with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                            self.assertRaisesRegex(ValueError, "no AI's wall reaches|protected"):
                        chat_command("/codex", self.root / "acct", str(self.cwd), limited=True, read_dirs=[str(path)])

    @unittest.skipUnless(sys.platform == "darwin", "macOS's file systems ignore case")
    def test_a_floor_entry_in_another_case_is_refused(self):
        for place in (".SSH", ".Aws", ".CONFIG/sops"):
            self.both(self.home / place, "not its own real path|no AI's wall reaches|protected")

    def test_a_directory_inside_a_directory_an_ai_writes_is_refused(self):
        # emma's directory as the server names it (ais.json), handed on by the launcher.
        self.both(self.emma / "shared", "inside " + str(self.emma))
        if sys.platform == "darwin":
            with mock.patch.dict(os.environ, {"NEXUS_AI_WRITERS": json.dumps([str(self.emma).upper()])}):
                self.both(self.emma / "shared", "inside")

    def test_a_directory_written_is_or_holds_no_other_ais_writer(self):
        # emma's directory, or the work root holding it: written, this AI could rename hers and leave a link. Read,
        # emma's is granted.
        for path, word in ((self.emma, "is"), (self.root / "work", "holds")):
            with self.subTest(path=str(path)):
                with self.assertRaisesRegex(ValueError, word + " .*another AI writes"):
                    extra_dirs([str(path)], for_write=True)
                with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                        self.assertRaisesRegex(ValueError, word + " .*another AI writes"):
                    chat_command("/codex", self.root / "acct", str(self.cwd), limited=True, write_dirs=[str(path)])
        self.assertEqual(extra_dirs([str(self.emma)]), [self.emma])
        # Its own directory it may write.
        with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True):
            chat_command("/codex", self.root / "acct", str(self.cwd), limited=True, write_dirs=[str(self.cwd)])

    def test_a_writer_with_a_colon_is_kept(self):
        self.both(self.colon / "sub", "inside " + str(self.colon))

    def test_without_a_list_of_writers_nothing_is_granted(self):
        for name, reason in (("NEXUS_AI_WRITERS", "no list of the directories AIs write"),
                             ("NEXUS_AI_OTHER_WRITERS", "no list of the directories other AIs write")):
            for value in (None, "", "not json", f"{self.emma}:{self.cwd}") + (("[]",) if name == "NEXUS_AI_WRITERS" else ()):
                with self.subTest(name=name, value=value):
                    env = {k: v for k, v in os.environ.items() if k != name}
                    if value is not None:
                        env[name] = value
                    with mock.patch.dict(os.environ, env, clear=True):
                        with self.assertRaisesRegex(ValueError, reason):
                            extra_dirs([str(self.root / "work" / "plain")], for_write=True)
                        if name == "NEXUS_AI_WRITERS":
                            self.both(self.root / "work" / "plain", reason)

    def test_nested_directories_written_by_two_ais_are_both_refused(self):
        # The other AI writes /x; this AI's /x/b is inside it. This AI writing /x, holding the other's /x/b, is refused.
        x = self.root / "work" / "x"
        (x / "b").mkdir(parents=True)
        with mock.patch.dict(os.environ, {"NEXUS_AI_WRITERS": json.dumps([str(x)]), "NEXUS_AI_OTHER_WRITERS": json.dumps([str(x)])}):
            self.both(x / "b", "inside " + str(x))
        with mock.patch.dict(os.environ, {"NEXUS_AI_WRITERS": json.dumps([str(x / "b")]),
                                          "NEXUS_AI_OTHER_WRITERS": json.dumps([str(x / "b")])}):
            with self.assertRaisesRegex(ValueError, "holds " + str(x / "b")):
                extra_dirs([str(x)], for_write=True)

    def test_a_directory_inside_the_ais_own_lines_write_directory_is_refused(self):
        # The launcher hands on every writer, the AI's own line's /D included, and leaves /D out of the others' (it is
        # the AI's own): /D/a, inside it, is refused; /D the AI may write.
        d = self.root / "work" / "line-d"
        (d / "a").mkdir(parents=True)
        q = self.root / "work" / "line-q"
        (q / "f").mkdir(parents=True)
        own = json.dumps([str(d), str(q / "f")])
        with mock.patch.dict(os.environ, {"NEXUS_AI_WRITERS": json.dumps([str(self.cwd), str(d) + "/", str(q / "f")]),
                                          "NEXUS_AI_OTHER_WRITERS": own, "NEXUS_AI_OWN_WRITERS": own}):
            self.both(d / "a", "inside " + str(d))
            # Its own line's /D it may write; a directory holding its own line's /Q/f, never (the other AIs on the
            # line open it by name).
            self.assertEqual(extra_dirs([str(d)], for_write=True), [d])
            with self.assertRaisesRegex(ValueError, "holds " + str(q / "f")):
                extra_dirs([str(q)], for_write=True)

    @unittest.skipUnless(sys.platform == "darwin", "a writer spelled in NFD names the NFC directory on APFS")
    def test_a_writer_in_another_unicode_normalization_is_the_same_directory(self):
        import unicodedata
        nfc = self.root / "work" / unicodedata.normalize("NFC", "caf\u00e9")
        (nfc / "in").mkdir(parents=True)
        nfd = str(self.root / "work" / unicodedata.normalize("NFD", "caf\u00e9"))
        with mock.patch.dict(os.environ, {"NEXUS_AI_WRITERS": json.dumps([nfd])}):
            self.both(nfc / "in", "inside")

    def test_the_path_checked_is_the_path_granted(self):
        # The check saw a plain directory; a link stands there when the grant is made (a swap between the two). What is
        # granted is the name checked, never a second resolution of it.
        target = self.root / "work" / "elsewhere"
        target.mkdir()
        item = self.root / "work" / "swapped"
        item.symlink_to(target)
        from nexus_rpc import wall_dirs
        was = wall_dirs.real_path
        with mock.patch.object(wall_dirs, "real_path", lambda p: str(item) if str(p) == str(item) else was(p)):
            self.assertEqual(extra_dirs([str(item)]), [item])
            with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True):
                command = chat_command("/codex", self.root / "acct", str(self.cwd), limited=True, read_dirs=[str(item)])
            profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
            self.assertIn(json.dumps(str(item)) + '="read"', profile)
            self.assertNotIn(json.dumps(str(target)) + '="read"', profile)

    def test_a_link_is_refused_and_a_plain_directory_granted(self):
        (self.root / "work" / "docs").symlink_to(self.home / "Documents" if (self.home / "Documents").is_dir()
                                                 else self.root / "work" / "plain")
        self.both(self.root / "work" / "docs", "not its own real path")
        self.assertEqual(extra_dirs([str(self.root / "work" / "plain")]), [self.root / "work" / "plain"])


if __name__ == "__main__":
    unittest.main()
