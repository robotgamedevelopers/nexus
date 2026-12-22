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


class GrantRootsAtTheDriver(unittest.TestCase):
    """Each directory a wall grants an AI to write (its own directory, its memory directory, its temporary directory, a
    configured write directory, the project shell's workspace) is the directory itself at every start: a link at its
    name, a link in its path, something that is no directory, or another user's directory is refused, with the
    directory and the reason, and never resolved and granted as what it names. Real directories and links in the
    test's own temporary directory."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(wall_dirs.real_path(tmp.name))
        self.home = self.root / "home"
        self.emma = self.root / "work" / "emma"
        self.memory = self.home / ".nexus/server/ais/emma/memory"
        self.person = self.root / "person"
        self.held = self.root / "held"
        for d in (self.emma, self.memory, self.person / "emma", self.held):
            d.mkdir(parents=True)
        env = mock.patch.dict(os.environ, {"HOME": str(self.home), "NEXUS_AI_WRITERS": str(self.emma)})
        env.start()
        self.addCleanup(env.stop)

    def swap(self, directory):
        """`directory` moved away and a link to the person's files left at its name."""
        directory.rename(self.held / ("moved-" + directory.name))
        directory.symlink_to(self.person)
        return f"is a symbolic link \\(to {self.person}\\)"

    def test_a_path_is_its_own_real_path_on_macos_through_the_systems_own_links_and_in_any_case(self):
        self.assertTrue(wall_dirs.is_own_real_path("/w/emma", "/w/emma", "linux"))
        self.assertFalse(wall_dirs.is_own_real_path("/w/emma", "/w/other", "linux"))
        self.assertFalse(wall_dirs.is_own_real_path("/w/emma", "/w/other", "darwin"))
        for named, real in (("/tmp/x", "/private/tmp/x"), ("/var/folders/a/T/x", "/private/var/folders/a/T/x"),
                            ("/etc/x", "/private/etc/x"), ("/tmp", "/private/tmp"), ("/Users/u/work", "/Users/u/Work")):
            self.assertTrue(wall_dirs.is_own_real_path(named, real, "darwin"), named)
            self.assertFalse(wall_dirs.is_own_real_path(named, real, "linux"), named)
        for named, real in (("/tmpx/a", "/private/tmpx/a"), ("/Users/u/tmp", "/private/Users/u/tmp"),
                            ("/tmp/x", "/private/tmp/y")):
            self.assertFalse(wall_dirs.is_own_real_path(named, real, "darwin"), named)

    def test_a_grant_root_is_the_directory_itself(self):
        self.assertEqual(wall_dirs.root_refusal(str(self.emma)), "")
        self.assertEqual(wall_dirs.root_refusal(str(self.emma) + "/"), "")
        (self.root / "link").symlink_to(self.person)
        (self.root / "dangling").symlink_to(self.root / "nowhere")
        (self.root / "file").write_text("x")
        self.assertEqual(wall_dirs.root_refusal(str(self.root / "link")), f"is a symbolic link (to {self.person})")
        self.assertEqual(wall_dirs.root_refusal(str(self.root / "dangling")), "is a symbolic link (to nothing that is there)")
        self.assertEqual(wall_dirs.root_refusal(str(self.root / "link" / "emma")),
                         f"is not its own real path (it is {self.person}/emma: a link stands in its path)")
        self.assertEqual(wall_dirs.root_refusal(str(self.root / "file")), "is not a directory")
        self.assertEqual(wall_dirs.root_refusal(str(self.root / "gone")), "is not there")
        self.assertEqual(wall_dirs.root_refusal("relative"), "is not an absolute path")
        self.assertEqual(wall_dirs.root_refusal(str(self.emma), uid=os.getuid() + 1),
                         f"belongs to another user (uid {os.getuid()}), not the person nexus runs as")
        # Moved into another directory the AI writes, and a link left at its name.
        self.swap(self.emma)
        self.assertEqual(wall_dirs.root_refusal(str(self.emma)), f"is a symbolic link (to {self.person})")

    def test_the_project_shells_workspace_is_the_directory_itself(self):
        from nexus_rpc.project_tools import with_memory, workspace_root
        self.assertEqual(workspace_root(str(self.emma), []), self.emma)
        (self.root / "above").symlink_to(self.root / "work")
        with self.assertRaisesRegex(ValueError, "The workspace .*/above/emma is not its own real path .*: the wall grants a directory only as itself"):
            workspace_root(str(self.root / "above" / "emma"), [])
        setup = {"path": "/usr/bin", "reads": [], "env": {}}
        self.assertEqual(with_memory(setup, self.memory)["writes"], [self.memory])
        why = self.swap(self.memory)
        with self.assertRaisesRegex(ValueError, f"The AI's memory directory {self.memory} {why}: the wall grants"):
            with_memory(setup, self.memory)
        why = self.swap(self.emma)
        with self.assertRaisesRegex(ValueError, f"The workspace {self.emma} {why}: the wall grants a directory only as itself"):
            workspace_root(str(self.emma), [])

    def test_a_configured_write_directory_is_the_persons_own(self):
        shared = self.root / "work" / "shared"
        shared.mkdir()
        self.assertEqual(extra_dirs([str(shared)], for_write=True), [shared])
        with mock.patch.object(wall_dirs.os, "getuid", lambda: os.stat(shared).st_uid + 1):
            with self.assertRaisesRegex(ValueError, "belongs to another user"):
                extra_dirs([str(shared)], for_write=True)
            self.assertEqual(extra_dirs([str(shared)]), [shared], "read, another user's directory is as before")

    def test_the_memory_directory_is_the_directory_itself_and_nothing_is_made_through_a_link(self):
        from nexus_rpc.memory import MemoryRefused, open_memory_dir
        self.assertEqual(open_memory_dir(str(self.memory), str(self.home)), self.memory)
        with self.assertRaisesRegex(MemoryRefused, "belongs to another user"):
            open_memory_dir(str(self.memory), str(self.home), uid=os.getuid() + 1)
        (self.root / "above").symlink_to(self.home / ".nexus/server/ais/emma")
        with self.assertRaisesRegex(MemoryRefused, "is not its own real path"):
            open_memory_dir(str(self.root / "above" / "memory"), str(self.home))
        why = self.swap(self.memory)
        with self.assertRaisesRegex(MemoryRefused, f"the AI's memory directory {self.memory} {why}: the wall grants a "
                                    "directory only as itself, owned by the person nexus runs as, and never what a link names"):
            open_memory_dir(str(self.memory), str(self.home))
        # nexus's own place for a fresh AI, with a link to nothing at its name: refused, and nothing made through it.
        fresh = self.home / ".nexus/server/ais/fresh/memory"
        fresh.parent.mkdir()
        fresh.symlink_to(self.person / "not-made")
        with self.assertRaisesRegex(MemoryRefused, "is a symbolic link \\(to nothing that is there\\)"):
            open_memory_dir(str(fresh), str(self.home))
        self.assertFalse((self.person / "not-made").exists())

    def test_codexs_profile_is_built_only_on_directories_that_are_themselves(self):
        tmp = self.emma / "tmp"
        tmp.mkdir()
        start = lambda **more: chat_command("/codex", self.root / "acct", str(self.emma), limited=True, **more)
        with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True):
            start(tmp_dir=str(tmp), memory_dir=str(self.memory))
            why = self.swap(self.memory)
            with self.assertRaisesRegex(ValueError, f"Choose another memory directory: {self.memory} {why}: the wall grants"):
                start(tmp_dir=str(tmp), memory_dir=str(self.memory))
            tmp.rmdir()
            tmp.symlink_to(self.person)
            with self.assertRaisesRegex(ValueError, f"Choose another temporary directory: {tmp} is a symbolic link"):
                start(tmp_dir=str(tmp))
            tmp.unlink()
            why = self.swap(self.emma)
            with self.assertRaisesRegex(ValueError, f"Choose another working directory: {self.emma} {why}: the wall grants"):
                start()


if __name__ == "__main__":
    unittest.main()
