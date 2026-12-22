"""An AI's configured directories at the RPC drivers' walls (project_tools.extra_dirs, Codex's profile): each one's own
real path, off every entry of the floor (policy/wall_floor.txt, read here, whatever this layer's copy says) in any case
on macOS, and strictly inside no directory an AI writes (NEXUS_AI_WRITERS, the list the launcher hands on). Real
directories and links in the test's own temporary directory; each refusal checked for its reason."""
import os
from pathlib import Path
import re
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

    def test_a_link_in_the_path_that_differs_only_in_case_is_not_the_directory_itself(self):
        # On macOS the case of a name is compared folded; a volume that tells case apart can hold a link x to X, which
        # the fold alone would take for X. Each component that differs is looked at: a link there is refused.
        (self.root / "Case" / "own").mkdir(parents=True)
        if (self.root / "case").exists():
            self.skipTest("this volume ignores case: no link can stand at the other spelling")
        (self.root / "case").symlink_to(self.root / "Case")
        real, why = wall_dirs.grant_root(str(self.root / "case" / "own"), platform="darwin")
        self.assertEqual((real, why), (None, f"is not its own real path (it is {self.root}/Case/own: a link stands in its path)"))
        self.assertEqual(wall_dirs.grant_root(str(self.root / "Case" / "own"), platform="darwin"),
                         (str(self.root / "Case" / "own"), ""))
        self.assertIsNone(wall_dirs.case_link_in(str(self.root / "Case" / "own"), str(self.root / "Case" / "own")))
        # A link in a component of the same case leading into a directory spelled in another case: p is a directory,
        # p/q a link to P/q, so p/q/r is not its own real path either.
        (self.root / "P" / "q" / "r").mkdir(parents=True)
        (self.root / "p").mkdir()
        (self.root / "p" / "q").symlink_to(self.root / "P" / "q")
        self.assertEqual(wall_dirs.grant_root(str(self.root / "p" / "q" / "r"), platform="darwin"),
                         (None, f"is not its own real path (it is {self.root}/P/q/r: a link stands in its path)"))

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


class GrantedAsChecked(unittest.TestCase):
    """Each grant root is resolved once per start, by its check, and the wall grants that checked path: never the name
    resolved a second time, which a name changed between the check and the grant (another process of the same AI
    moving the directory and leaving a link) would make another directory. Shown with a fake resolution, no real race:
    for each k, the k-th resolution of the directory's name alone finds another directory (`elsewhere`), and whichever
    one that is, the start is refused or grants the directory itself. A layer that checked one resolution and granted
    another would grant `elsewhere` for some k."""

    def setUp(self):
        GrantRootsAtTheDriver.setUp(self)
        self.elsewhere = self.root / "elsewhere"
        self.elsewhere.mkdir()

    def flipped(self, armed, run):
        """What `run()` gives (or the exception it raises) with each resolution of `armed` counted, and the k-th found
        at `elsewhere`; for k = 0 (none flipped) and every k up to the resolutions an unflipped run makes. Returns the
        unflipped run's count and [(k, outcome)]."""
        armed = os.path.normpath(str(armed))
        real = os.path.realpath

        def runs(k):
            seen = [0]

            def fake(path, *args, **kwargs):
                if os.path.normpath(os.fspath(path)) == armed:
                    seen[0] += 1
                    if seen[0] == k:
                        return real(str(self.elsewhere), *args, **kwargs)
                return real(path, *args, **kwargs)
            with mock.patch("os.path.realpath", fake):
                try:
                    outcome = run()
                except (ValueError, OSError) as e:
                    outcome = e
            return seen[0], outcome

        count, outcome = runs(0)
        self.assertGreaterEqual(count, 1, "the name was resolved at least once, by its check")
        self.assertNotIsInstance(outcome, Exception, outcome)
        return count, [(k, runs(k)[1]) for k in range(1, count + 1)]

    def assertOnlyItself(self, armed, run, granted, refused=None):
        """For every k, refused (an exception, or the outcome `refused`) or granting `armed` itself (`granted(outcome)`:
        the paths the outcome grants)."""
        count, outcomes = self.flipped(armed, run)
        for k, outcome in outcomes:
            with self.subTest(k=k, of=count):
                if isinstance(outcome, Exception) or (refused is not None and outcome == refused):
                    continue
                paths = [os.path.normpath(str(p)) for p in granted(outcome)]
                away = [p for p in paths if p == str(self.elsewhere) or p.startswith(str(self.elsewhere) + "/")]
                self.assertFalse(away,
                                 f"resolution {k} of {count} found another directory, and it was granted: {paths}")
                self.assertIn(os.path.normpath(wall_dirs.real_path(str(armed))), paths)

    def test_the_memory_directory_is_given_as_its_check_found_it(self):
        from nexus_rpc.memory import open_memory_dir
        self.assertOnlyItself(self.memory, lambda: open_memory_dir(str(self.memory), str(self.home)), lambda r: [r])

    def test_the_project_shells_workspace_and_memory_are_granted_as_their_check_found_them(self):
        from nexus_rpc.project_tools import with_memory, workspace_root
        self.assertOnlyItself(self.emma, lambda: workspace_root(str(self.emma), []), lambda r: [r])
        setup = {"path": "/usr/bin", "reads": [], "env": {}}
        self.assertOnlyItself(self.memory, lambda: with_memory(setup, self.memory), lambda r: r["writes"])

    def test_a_configured_directory_is_granted_as_its_check_found_it(self):
        shared = self.root / "work" / "shared"
        shared.mkdir()
        for for_write in (True, False):
            with self.subTest(for_write=for_write):
                self.assertOnlyItself(shared, lambda: extra_dirs([str(shared)], for_write=for_write), lambda r: r)

    def codex(self, **more):
        from nexus_rpc.codex_account import permission_settings
        return permission_settings(self.root / "acct", str(self.emma), limited=True, **more)

    def granted(self, settings):
        """What Codex's profile grants: its workspace, each path it names written or read (not "none"), its TMPDIR."""
        import re
        workspace, profile, env = settings
        text = next(c for c in profile if c.startswith("permissions.nexus-chat.filesystem="))
        named = [p for p, mode in re.findall(r'"([^"]+)"="([a-z]+)"', text) if mode in ("write", "read")]
        return [workspace, *named, *([env["TMPDIR"]] if "TMPDIR" in env else [])]

    def test_codexs_profile_names_each_directory_as_its_check_found_it(self):
        tmp = self.root / "work" / "tmp"
        shared = self.root / "work" / "shared"
        docs = self.root / "work" / "docs"
        for d in (tmp, shared, docs):
            d.mkdir()
        for armed in (self.emma, tmp, self.memory, shared, docs):
            with self.subTest(armed=armed.name):
                self.assertOnlyItself(armed, lambda: self.codex(tmp_dir=str(tmp), memory_dir=str(self.memory),
                                                                write_dirs=[str(shared)], read_dirs=[str(docs)]),
                                      self.granted)

    def test_codexs_wall_reads_are_read_as_found_and_never_onto_the_floor(self):
        # The server's read list (NEXUS_WALL_READ), each name looked at once: one that is, or comes to be, a link onto
        # the floor (~/.gnupg, ~/.config/gcloud, ~/.codex) is not read, whatever its name.
        floor = [self.home / ".gnupg", self.home / ".config" / "gcloud", self.home / ".codex"]
        for d in floor:
            d.mkdir(parents=True)
        docs = self.root / "work" / "docs"
        docs.mkdir()
        links = []
        for i, d in enumerate(floor):
            links.append(self.root / "work" / f"read-{i}")
            links[-1].symlink_to(d)
        reads = ":".join(str(p) for p in (self.emma, docs, *links))

        def profile():
            from nexus_rpc.codex_account import permission_settings
            with mock.patch.dict(os.environ, {"NEXUS_WALL_READ": reads}):
                return permission_settings(self.root / "acct", str(self.emma), limited=False)

        def on_floor(paths):
            return [p for p in paths for f in floor if p == str(f) or p.startswith(str(f) + "/")]
        plain = [os.path.normpath(str(p)) for p in self.granted(profile())]
        self.assertIn(str(docs), plain)
        self.assertEqual(on_floor(plain), [])
        self.elsewhere = floor[0]
        count, outcomes = self.flipped(docs, profile)
        for k, outcome in outcomes:
            with self.subTest(k=k, of=count):
                if not isinstance(outcome, Exception):
                    self.assertEqual(on_floor([os.path.normpath(str(p)) for p in self.granted(outcome)]), [])

    def test_codexs_temporary_directory_is_made_in_the_servers_own_one_for_the_ai(self):
        from nexus_rpc.codex_account import temp_parent, work_temp_parent
        own = self.root / "server-tmp" / "nexus-ai-emma-0123abcd"
        own.mkdir(parents=True, mode=0o700)
        # The test's own tree may itself be in /tmp (a Linux runner): the shared roots here are ones it is not in.
        with mock.patch("nexus_rpc.codex_account.SHARED_TMP_ROOTS", (str(self.root / "shared-tmp"),)):
            self.assertEqual(temp_parent(str(self.emma), {"TMPDIR": str(own)}), wall_dirs.real_path(str(own)))
            # One that is not itself refuses the start: the work dir never stands in for it.
            self.assertOnlyItself(own, lambda: temp_parent(str(self.emma), {"TMPDIR": str(own)}), lambda r: [r])
        # Not the server's own one for an AI (none, or by hand the login's whole one), a link, or in a shared root
        # (Codex's :minimal writes those): the work dir, as before.
        for named in ({}, {"TMPDIR": str(self.root / "server-tmp")}):
            self.assertEqual(temp_parent(str(self.emma), named), work_temp_parent(str(self.emma)), named)
        with mock.patch("nexus_rpc.codex_account.SHARED_TMP_ROOTS", (str(self.root / "server-tmp"),)):
            self.assertEqual(temp_parent(str(self.emma), {"TMPDIR": str(own)}), work_temp_parent(str(self.emma)))
        link = self.root / "server-tmp" / "nexus-ai-link-0123abcd"
        link.symlink_to(self.person)
        with self.assertRaisesRegex(ValueError, re.escape(f"The AI's own temporary directory {link} is a symbolic link")):
            temp_parent(str(self.emma), {"TMPDIR": str(link)})


if __name__ == "__main__":
    unittest.main()
