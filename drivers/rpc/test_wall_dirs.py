"""An AI's configured directories at the RPC drivers' walls (project_tools.extra_dirs, Codex's profile): each one's own
real path, off every entry of the floor (policy/wall_floor.txt, read here, whatever this layer's copy says) in any case
on macOS, and strictly inside no directory an AI writes (NEXUS_AI_WRITERS, the list the launcher hands on). Real
directories and links in the test's own temporary directory; each refusal checked for its reason."""
import os
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest import mock

from nexus_rpc import wall_dirs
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
        env = mock.patch.dict(os.environ, {"HOME": str(self.home), "NEXUS_AI_WRITERS": f"{self.emma}:{self.cwd}"})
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

    def test_a_floor_entry_in_another_case_is_refused(self):
        if sys.platform != "darwin":
            # Here a name in another case is another directory, so the fold is checked as macOS, whose file systems
            # ignore case, takes it: wall_dirs.refusal with sys.platform darwin, each directory its own real path.
            stand_in = types.SimpleNamespace(platform="darwin")
            with mock.patch.object(wall_dirs, "sys", stand_in), mock.patch.object(wall_dirs, "real_path", os.path.realpath):
                for place in (".SSH", ".Aws", ".CONFIG/sops"):
                    with self.subTest(place=place):
                        (self.home / place).mkdir(parents=True, exist_ok=True)
                        self.assertIn("which no AI's wall reaches", wall_dirs.refusal(str(self.home / place)))
            return
        for place in (".SSH", ".Aws", ".CONFIG/sops"):
            self.both(self.home / place, "not its own real path|no AI's wall reaches|protected")

    def test_a_directory_inside_a_directory_an_ai_writes_is_refused(self):
        # emma's directory as the server names it (ais.json), handed on by the launcher.
        self.both(self.emma / "shared", "inside " + str(self.emma))
        if sys.platform == "darwin":
            with mock.patch.dict(os.environ, {"NEXUS_AI_WRITERS": str(self.emma).upper()}):
                self.both(self.emma / "shared", "inside")

    def test_a_link_is_refused_and_a_plain_directory_granted(self):
        (self.root / "work" / "docs").symlink_to(self.home / "Documents" if (self.home / "Documents").is_dir()
                                                 else self.root / "work" / "plain")
        self.both(self.root / "work" / "docs", "not its own real path")
        self.assertEqual(extra_dirs([str(self.root / "work" / "plain")]), [self.root / "work" / "plain"])


if __name__ == "__main__":
    unittest.main()
