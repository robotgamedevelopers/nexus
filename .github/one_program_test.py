"""Planted exceptions and executable files for the one-program CI check."""
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from one_program import app_extras, exceptions, git, inventory


class OneProgram(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(temporary.name)

    def put(self, name, data="", executable=False):
        path = Path(name)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data)
        if executable:
            path.chmod(0o755)
        return path

    def snapshot(self):
        git("add", "-A")
        return inventory(git("write-tree").strip())

    def test_inventory(self):
        git("init", "-q")
        self.put("tests/build/one_program_check.cmake", "set(allowed nexus # the app\n)")
        self.put("src/server/setup.cpp", 'kHelpers = {{"old", ""},};')
        self.put("tools/old/main.go", "package main\nfunc main() {}")
        base = self.snapshot()
        self.assertEqual(base, {"bin/old", "target nexus", "Go tools/old"})
        self.put("tests/build/one_program_check.cmake", "set(allowed nexus nexus-ui)")
        self.put("src/server/setup.cpp", 'kHelpers = {{"new", "license"}};')
        self.put("tools/new/main.go", "package main\nfunc main() {}")
        self.put("drivers/new", "#!/bin/sh", executable=True)
        self.put("drivers/tests/fixture", executable=True)
        self.put("drivers/config.json", "{}")
        Path("drivers/alias").symlink_to("new")
        changed = self.snapshot()
        self.assertEqual(changed - base, {"bin/new", "target nexus-ui", "Go tools/new", "drivers/new"})
        self.assertEqual(base - changed, {"bin/old"})

    def test_unreadable_lists(self):
        with self.assertRaises(ValueError):
            exceptions("set(allowed nexus)", "kHelpers = {unknown};")
        with self.assertRaises(ValueError):
            exceptions("", "kHelpers = {};")

    def test_app(self):
        app = Path("Nexus.app")
        with self.assertRaises(ValueError):
            app_extras(app)
        self.put(app / "Contents/MacOS/Nexus", executable=True)
        revision = "a" * 64
        self.put(app / "Contents/Resources/client-module.txt", "abi\n" + revision + "\n")
        self.put(app / f"Contents/PlugIns/nexus-client-{revision}.bundle", executable=True)
        self.assertEqual(app_extras(app), set())
        self.put(app / "Contents/Resources/extra", executable=True)
        self.put(app / "Contents/PlugIns/extra.bundle", executable=True)
        self.assertEqual(app_extras(app), {"Contents/Resources/extra", "Contents/PlugIns/extra.bundle"})


if __name__ == "__main__":
    unittest.main()
