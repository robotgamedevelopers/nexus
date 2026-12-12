"""An AI's readable_dirs and writable_dirs (ai_identity.resolve): each a directory that is its own real path, off the
floor, and not strictly inside a directory an AI writes. The wall grants a directory by its name and every layer under
it resolves the name, so a link in one would grant what the link names (~/.ssh, ~/Documents, another AI's directory).
Each case with real directories and real links in the test's own temporary directory, and each refusal checked for
its reason, so none passes for another one. The list of directories an AI writes is the server's (NEXUS_AI_WRITERS,
given here) with the registry's, so where the temporary directory is does not decide a case."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unicodedata
import unittest

import ai_identity

FLOOR_FILE = Path(__file__).resolve().parent / "wall_floor.txt"


def floor_file():
    """The floor's one list, wall_floor.txt: every entry is checked here, whatever this layer's copy says."""
    out = [line.strip() for line in FLOOR_FILE.read_text().splitlines()
           if line.strip() and not line.strip().startswith("#")]
    assert len(out) >= 20, out
    return out


class ConfiguredDirectories(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(os.path.realpath(tmp.name))
        self.home = self.root / "login-home"
        for d in ("Documents", *floor_file()):
            (self.home / d).mkdir(parents=True)
        self.patch_env("HOME", str(self.home))
        self.patch_env("TMPDIR", str(self.root / "tmp"))
        (self.root / "tmp").mkdir()
        self.checkout = self.root / "work" / "review"
        self.checkout.mkdir(parents=True)
        def git(*args):
            subprocess.run(["git", "-C", str(self.checkout), *args], check=True, capture_output=True)
        git("init")
        (self.checkout / "standing.md").write_text("standing instructions")
        git("add", "standing.md")
        git("-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home")
        self.other = self.root / "work" / "other"
        (self.other / "shared").mkdir(parents=True)
        # emma's directory as ais.json names it: the server's list alone has it, her registry home is elsewhere.
        self.emma = self.root / "work" / "emma"
        (self.emma / "shared").mkdir(parents=True)
        (self.root / "work" / "plain" / "sub").mkdir(parents=True)
        # What the server names (src/server/drivers.cpp wallEnv): each AI's directory in ais.json and the temporary one.
        # The admin's directory (ais.json "admin"), which the server names among them as every AI's.
        self.admin = self.root / "work" / "rowan"
        (self.admin / "notes").mkdir(parents=True)
        # A directory with a colon in its name: the list is a JSON array, so it is not lost to a separator.
        self.colon = self.root / "work" / "co:lon"
        (self.colon / "sub").mkdir(parents=True)
        self.patch_env("NEXUS_AI_WRITERS", json.dumps([str(self.emma), str(self.checkout), str(self.root / "tmp"),
                                                       str(self.admin), str(self.colon)]))
        # What the server names as this AI's own (its directory, the checkout), no other AI naming it.
        self.patch_env("NEXUS_AI_OWN_DIRS", json.dumps([str(self.checkout)]))
        self.registry = self.root / "registry"
        self.config = {"nova_config": [str(self.registry)]}

    def patch_env(self, name, value):
        was = os.environ.get(name)
        os.environ[name] = value
        self.addCleanup(lambda: os.environ.pop(name, None) if was is None else os.environ.update({name: was}))

    def resolve(self, key, dirs, other_writes=()):
        """resolve() for review, its `key` set to dirs; a second AI, other, writes its home and other_writes; emma's
        registry home is on another volume than her directory in ais.json."""
        startup = {"home": str(self.checkout), "prefix": "open the home", "files": ["standing.md"], key: dirs}
        other = {"home": str(self.other), "prefix": "p", "files": ["x.md"], "writable_dirs": list(other_writes)}
        emma = {"home": str(self.root / "volume" / "emma" / "working"), "prefix": "p", "files": ["x.md"]}
        rows = [{"kind": "friend", "fields": {"name": "review", "harness": "codex", "enabled": True, "startup": startup}},
                {"kind": "friend", "fields": {"name": "other", "harness": "codex", "enabled": True, "startup": other}},
                {"kind": "friend", "fields": {"name": "emma", "harness": "claude", "enabled": True, "startup": emma}}]
        # nova-config: `show review` answers review's row, `list` every row.
        self.registry.write_text("#!" + sys.executable + "\nimport json,sys\nrows=" + repr(json.dumps(rows)) +
                                 "\nrows=json.loads(rows)\nif sys.argv[2]=='show': rows=rows[:1]\n"
                                 "print(json.dumps({'result':{'status':'ok'},'items':rows}))\n")
        self.registry.chmod(0o700)
        return ai_identity.resolve(self.config, "review", "codex")[1][key]

    def refused(self, key, path, reason, *other_writes):
        with self.assertRaisesRegex(ValueError, reason, msg=f"{key} {path}"):
            self.resolve(key, [str(path)], other_writes)

    def link(self, name, target):
        path = self.root / "work" / name
        path.symlink_to(target)
        return path

    def test_a_directory_that_is_a_link_is_refused_whatever_it_names(self):
        for key in ("readable_dirs", "writable_dirs"):
            with self.subTest(key=key):
                for name, target in (("to-ssh-" + key, self.home / ".ssh"), ("to-docs-" + key, self.home / "Documents"),
                                     ("to-other-" + key, self.other)):
                    self.refused(key, self.link(name, target), "not its own real path")
                # A link above it, in its path: the directory under it is not its own real path either.
                above = self.link("above-" + key, self.root / "work" / "plain")
                self.refused(key, above / "sub", "not its own real path")

    def test_every_floor_entry_is_refused_named_directly(self):
        # Each entry through directory_refusal, the check resolve() makes of each directory; one through resolve().
        for place in floor_file():
            for path in (self.home / place, self.home / place / "in"):
                path.mkdir(exist_ok=True)
                with self.subTest(place=place, path=path):
                    self.assertIn("which no AI's wall reaches", ai_identity.directory_refusal(str(path), set()))
        for key in ("readable_dirs", "writable_dirs"):
            with self.subTest(key=key, place=".aws"):
                self.refused(key, self.home / ".aws", "which no AI's wall reaches")
            with self.subTest(key=key, place="home"):
                self.refused(key, self.home, "home directory")
            with self.subTest(key=key, place=".config, holding ~/.config/nova-bus"):
                self.refused(key, self.home / ".config", "which no AI's wall reaches")

    @unittest.skipUnless(sys.platform == "darwin", "macOS's file systems ignore case")
    def test_a_floor_entry_in_another_case_is_refused(self):
        for key in ("readable_dirs", "writable_dirs"):
            for place in (".SSH", ".Aws", "library/keychains"):
                with self.subTest(key=key, place=place):
                    # Its real path is in the case on disk, so the name in another case is not it; and the floor is
                    # compared in one case besides.
                    self.refused(key, self.home / place, "not its own real path|which no AI's wall reaches")
                    self.assertIn("which no AI's wall reaches",
                                  ai_identity.directory_refusal(ai_identity.real_path(self.home / place), set()))

    def test_a_directory_inside_any_ais_writes_is_refused(self):
        for key in ("readable_dirs", "writable_dirs"):
            with self.subTest(key=key):
                # Inside emma's directory as ais.json names it, which only the server's list has (her registry home is
                # elsewhere): the two lists are one.
                self.refused(key, self.emma / "shared", re.escape(f"inside {self.emma}"))
                # Inside the other AI's registry home, its writable_dirs, this AI's own home, or a temporary one.
                self.refused(key, self.other / "shared", re.escape(f"inside {self.other}"))
                self.refused(key, self.root / "work" / "plain" / "sub", re.escape(f"inside {self.root / 'work' / 'plain'}"),
                             str(self.root / "work" / "plain"))
                (self.checkout / "sub").mkdir(exist_ok=True)
                self.refused(key, self.checkout / "sub", re.escape(f"inside {self.checkout}"))
                (self.root / "tmp" / "x").mkdir(exist_ok=True)
                self.refused(key, self.root / "tmp" / "x", re.escape(f"inside {self.root / 'tmp'}"))
        if sys.platform == "darwin":
            # A writer named in another case is the same directory.
            self.patch_env("NEXUS_AI_WRITERS", json.dumps([str(self.emma).upper()]))
            self.refused("readable_dirs", self.emma / "shared", "inside")

    def test_a_directory_written_is_or_holds_no_other_ais_writer(self):
        # Another AI's directory as ais.json names it, the work root holding it, a volume holding emma's registry home,
        # the admin's directory: written, each would let this AI rename the other's directory and leave a link.
        (self.root / "volume" / "emma" / "working").mkdir(parents=True)
        for path, word in ((self.emma, "is"), (self.root / "work", "holds"), (self.root / "volume", "holds"),
                           (self.admin, "is"), (self.other, "is")):
            with self.subTest(path=str(path)):
                self.refused("writable_dirs", path, re.escape(word + " ") + ".*a directory another AI writes")
        # Read, each is granted; written, this AI's own home is too.
        self.assertEqual(self.resolve("readable_dirs", [str(self.emma), str(self.admin)]), [str(self.emma), str(self.admin)])
        self.assertEqual(self.resolve("writable_dirs", [str(self.checkout)]), [str(self.checkout)])

    def test_a_writer_with_a_colon_is_kept_and_a_bad_list_refused(self):
        self.refused("readable_dirs", self.colon / "sub", re.escape(f"inside {self.colon}"))
        self.patch_env("NEXUS_AI_WRITERS", f"{self.emma}:{self.checkout}")
        self.refused("readable_dirs", self.root / "work" / "plain", "not a JSON array")

    def test_without_the_servers_list_no_configured_directory_is_granted(self):
        # A launcher run by hand: the server named no list, and a partial one is never taken for the whole.
        os.environ.pop("NEXUS_AI_WRITERS")
        self.refused("readable_dirs", self.root / "work" / "plain", "named no list")
        self.refused("writable_dirs", self.root / "work" / "plain", "named no list")
        self.resolve("readable_dirs", [])
        self.assertFalse(ai_identity.write_grants(self.config).complete)

    def test_nested_directories_written_by_two_ais_are_both_refused(self):
        # The other AI writes /x (its registry writable_dirs); this AI's /x/b is inside it, and this AI's /x holding
        # the other's /x/b is refused as well.
        x = self.root / "work" / "x"
        (x / "b").mkdir(parents=True)
        self.refused("writable_dirs", x / "b", re.escape(f"inside {x}"), str(x))
        self.refused("writable_dirs", x, re.escape(f"holds {x / 'b'}"), str(x / "b"))

    def test_a_directory_inside_the_ais_own_lines_write_directory_is_refused(self):
        # The drivers-file line this AI starts on gives it /D to write, as it gives every AI on that line: the server
        # names /D among the writers and as this AI's own (NEXUS_AI_OWN_WRITERS). The registry's /D/a is inside it, and
        # another AI on the line could rename it: refused. /D itself is this AI's own to write.
        d = self.root / "work" / "line-d"
        (d / "a").mkdir(parents=True)
        writers = json.loads(os.environ["NEXUS_AI_WRITERS"]) + [str(d) + "/"]
        self.patch_env("NEXUS_AI_WRITERS", json.dumps(writers))
        self.patch_env("NEXUS_AI_OWN_WRITERS", json.dumps([str(d)]))
        for key in ("writable_dirs", "readable_dirs"):
            self.refused(key, d / "a", re.escape(f"inside {d}"))
        self.assertEqual(self.resolve("writable_dirs", [str(d)]), [str(d)])
        # A directory written that holds its own line's directory is refused: the other AIs on the line open it by name.
        q = self.root / "work" / "line-q"
        (q / "f").mkdir(parents=True)
        self.patch_env("NEXUS_AI_WRITERS", json.dumps(writers + [str(q / "f")]))
        self.patch_env("NEXUS_AI_OWN_WRITERS", json.dumps([str(d), str(q / "f")]))
        self.refused("writable_dirs", q, re.escape(f"holds {q / 'f'}"))
        # Named by another line, the same /D is another's.
        self.patch_env("NEXUS_AI_OWN_WRITERS", "[]")
        self.refused("writable_dirs", d, re.escape(f"is {d}"))

    def test_its_own_directories_are_its_own_only_where_no_other_ai_names_them(self):
        # Its own directory, which another AI names too (a shared instance directory): the server does not name it
        # among its own, and a directory written that holds it is refused. Its registry home, which another AI's row
        # names as its writable_dirs, is not its own either; and its own line's directory another row names is not.
        shared = self.root / "work" / "shared-parent"
        (shared / "me").mkdir(parents=True)
        writers = json.loads(os.environ["NEXUS_AI_WRITERS"]) + [str(shared / "me")]
        self.patch_env("NEXUS_AI_WRITERS", json.dumps(writers))
        self.patch_env("NEXUS_AI_OWN_DIRS", "[]")
        self.refused("writable_dirs", shared, re.escape(f"holds {shared / 'me'}"))
        # Its own, named by no other: held, granted.
        self.patch_env("NEXUS_AI_OWN_DIRS", json.dumps([str(shared / "me")]))
        self.assertEqual(self.resolve("writable_dirs", [str(shared)]), [str(shared)])
        # What the server names as its own but another AI's registry row names too (the server cannot know registry
        # rows): not its own, and a directory written that holds it is refused.
        self.refused("writable_dirs", shared, re.escape(f"holds {shared / 'me'}"), str(shared / "me"))
        # Its registry home, the checkout, named by the other AI's row too: not its own; writing it is refused.
        self.patch_env("NEXUS_AI_OWN_DIRS", "[]")
        self.refused("writable_dirs", self.checkout, re.escape(f"is {self.checkout}"), str(self.checkout))
        # Its own line's /D, which another AI's row names as its writable_dirs: another's, not its own.
        d = self.root / "work" / "line-d2"
        d.mkdir()
        self.patch_env("NEXUS_AI_WRITERS", json.dumps(writers + [str(d)]))
        self.patch_env("NEXUS_AI_OWN_WRITERS", json.dumps([str(d)]))
        self.refused("writable_dirs", d, re.escape(f"is {d}"), str(d))

    def test_own_ness_is_granted_on_the_very_same_path_only(self):
        # Two names that differ only in Unicode normalization or case are two directories on Linux: the server's own
        # (NFC) never makes another AI's (NFD, or another case) its own too. Paths that are not there, so no file system
        # folds them here either.
        base = self.root / "nowhere"
        nfc = str(base / unicodedata.normalize("NFC", "caf\u00e9"))
        nfd = str(base / unicodedata.normalize("NFD", "caf\u00e9"))
        upper = str(base / "CAF\u00c9")
        self.resolve("readable_dirs", [])
        self.patch_env("NEXUS_AI_WRITERS", json.dumps([nfc, nfd, upper]))
        self.patch_env("NEXUS_AI_OWN_DIRS", json.dumps([nfc]))
        grants = ai_identity.write_grants(self.config, name="review")
        self.assertIn(nfd, grants.others)
        self.assertIn(upper, grants.others)
        self.assertNotIn(nfc, grants.others)

    @unittest.skipUnless(sys.platform == "darwin", "a writer spelled in NFD names the NFC directory on APFS")
    def test_a_writer_in_another_unicode_normalization_is_the_same_directory(self):
        nfc = self.root / "work" / unicodedata.normalize("NFC", "caf\u00e9")
        (nfc / "in").mkdir(parents=True)
        nfd = str(self.root / "work" / unicodedata.normalize("NFD", "caf\u00e9"))
        self.patch_env("NEXUS_AI_WRITERS", json.dumps([nfd]))
        self.refused("readable_dirs", nfc / "in", "inside")

    def test_the_admin_is_never_kept_from_starting(self):
        # The admin's driver is given no configured directory, so none is checked: not a list from the server that is
        # not JSON (colon-joined), and not a writable_dirs held by another AI's writer.
        (self.root / "volume").mkdir(exist_ok=True)
        for value in (f"{self.emma}:{self.checkout}", "not json"):
            with self.subTest(value=value):
                self.patch_env("NEXUS_AI_WRITERS", value)
                self.resolve("readable_dirs", [])
                startup_dirs = [str(self.emma / "shared")]
                rows_dir = self.resolve_admin("writable_dirs", startup_dirs)
                self.assertEqual(rows_dir, startup_dirs)

    def resolve_admin(self, key, dirs):
        """resolve() as the launcher calls it for the admin (--no-sandbox): its configured directories not checked."""
        startup = {"home": str(self.checkout), "prefix": "open the home", "files": ["standing.md"], key: dirs}
        rows = [{"kind": "friend", "fields": {"name": "review", "harness": "codex", "enabled": True, "startup": startup}}]
        self.registry.write_text("#!" + sys.executable + "\nimport json,sys\nrows=" + repr(json.dumps(rows)) +
                                 "\nrows=json.loads(rows)\n"
                                 "print(json.dumps({'result':{'status':'ok'},'items':rows}))\n")
        return ai_identity.resolve(self.config, "review", "codex", check_dirs=False)[1][key]

    def test_a_plain_directory_is_granted_and_a_missing_one_is_not(self):
        plain = str(self.root / "work" / "plain")
        self.assertEqual(self.resolve("writable_dirs", [plain]), [plain])
        self.assertEqual(self.resolve("readable_dirs", [plain, str(self.other)]), [plain, str(self.other)])
        self.refused("writable_dirs", self.root / "work" / "missing", "not an existing directory")


if __name__ == "__main__":
    unittest.main()
