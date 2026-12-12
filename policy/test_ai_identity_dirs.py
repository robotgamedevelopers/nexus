"""An AI's readable_dirs and writable_dirs (ai_identity.resolve): each a directory that is its own real path, off the
floor, and not strictly inside a directory another AI writes. The wall grants a directory by its name and every layer
under it resolves the name, so a link in one would grant what the link names (~/.ssh, ~/Documents, another AI's
directory). Each case with real directories and real links in the test's own temporary directory."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import ai_identity


class ConfiguredDirectories(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(os.path.realpath(tmp.name))
        self.home = self.root / "login-home"
        for d in (".ssh", "Documents", ".config/nova-bus", ".config/gh", ".nexus/server", "Library/Keychains"):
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
        (self.root / "work" / "plain" / "sub").mkdir(parents=True)
        self.registry = self.root / "registry"
        self.config = {"nova_config": [str(self.registry)]}

    def patch_env(self, name, value):
        was = os.environ.get(name)
        os.environ[name] = value
        self.addCleanup(lambda: os.environ.pop(name) if was is None else os.environ.update({name: was}))

    def resolve(self, key, dirs, other_writes=()):
        """resolve() for review, its `key` set to dirs; a second AI, other, writes its home and other_writes."""
        startup = {"home": str(self.checkout), "prefix": "open the home", "files": ["standing.md"], key: dirs}
        other = {"home": str(self.other), "prefix": "p", "files": ["x.md"], "writable_dirs": list(other_writes)}
        rows = [{"kind": "friend", "fields": {"name": "review", "harness": "codex", "enabled": True, "startup": startup}},
                {"kind": "friend", "fields": {"name": "other", "harness": "codex", "enabled": True, "startup": other}}]
        # nova-config: `show review` answers review's row, `list` every row.
        self.registry.write_text("#!" + sys.executable + "\nimport json,sys\nrows=" + repr(json.dumps(rows)) +
                                 "\nrows=json.loads(rows)\nif sys.argv[2]=='show': rows=rows[:1]\n"
                                 "print(json.dumps({'result':{'status':'ok'},'items':rows}))\n")
        self.registry.chmod(0o700)
        return ai_identity.resolve(self.config, "review", "codex")[1][key]

    def refused(self, key, path, *other_writes):
        with self.assertRaises(ValueError, msg=f"{key} {path}"):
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
                    self.refused(key, self.link(name, target))
                # A link above it, in its path: the directory under it is not its own real path either.
                above = self.link("above-" + key, self.root / "work" / "plain")
                self.refused(key, above / "sub")

    def test_the_floor_is_refused_named_directly(self):
        for key in ("readable_dirs", "writable_dirs"):
            for place in (".ssh", ".config/nova-bus", ".config", ".config/gh", ".nexus/server", "Library/Keychains", "",
                          "Documents/../.ssh"):
                with self.subTest(key=key, place=place):
                    self.refused(key, os.path.normpath(self.home / place) if place else self.home)

    def test_a_directory_inside_another_ais_writes_is_refused(self):
        for key in ("readable_dirs", "writable_dirs"):
            with self.subTest(key=key):
                # Inside the other AI's home (its work directory), its writable_dirs, this AI's own, or a temporary one.
                self.refused(key, self.other / "shared")
                self.refused(key, self.root / "work" / "plain" / "sub", str(self.root / "work" / "plain"))
                self.refused(key, self.checkout / ".git")
                (self.root / "tmp" / "x").mkdir(exist_ok=True)
                self.refused(key, self.root / "tmp" / "x")

    def test_a_plain_directory_is_granted_and_a_missing_one_is_not(self):
        plain = str(self.root / "work" / "plain")
        self.assertEqual(self.resolve("writable_dirs", [plain]), [plain])
        self.assertEqual(self.resolve("readable_dirs", [plain, str(self.other)]), [plain, str(self.other)])
        self.refused("writable_dirs", self.root / "work" / "missing")


if __name__ == "__main__":
    unittest.main()
