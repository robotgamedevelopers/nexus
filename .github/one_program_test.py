"""Planted exceptions and executable files for the one-program CI check."""
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from one_program import allowed, app_extras, entry_points, exceptions, git, inventory, violations, sandbox_extras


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
        self.put("tests/fixture", executable=True)
        self.put(".github/test", executable=True)
        changed = self.snapshot()
        self.assertEqual(changed - base, {"bin/new", "target nexus-ui", "Go tools/new", "drivers/new",
                                         "drivers/tests/fixture", "drivers/alias"})
        self.assertEqual(base - changed, {"bin/old"})

    def test_additions_missed_by_target_and_mode_checks(self):
        git("init", "-q")
        self.put("tests/build/one_program_check.cmake", "set(allowed nexus)")
        self.put("src/server/setup.cpp", 'kHelpers = {{"old", ""},};')
        before = self.snapshot()
        self.put("extra/__main__.py", "print(1)")
        self.put("extra/run.py", 'if __name__ == "__main__": run()')
        self.put("Cargo.toml", '[[bin]]\nname="extra"\npath="other.rs"')
        self.put("native/src/bin/other.rs", "fn main() {}")
        self.put("package.json", '{"bin":{"extra":"main.js"}}')
        self.put("tools/extra", "echo hello", executable=True)
        self.put("tools/receiver", "#!/usr/bin/env python3")
        self.put("service/tests/cmd/main.go", "package main\nfunc main() {}")
        self.put("launch.cpp", '{"node", "new.js"}; {"python3", "-I", "-m", "other"};')
        self.assertEqual(self.snapshot() - before, {
            "Python extra/__main__.py", "Python extra/run.py", "Cargo bin Cargo.toml extra other.rs",
            "Rust native/src/bin/other.rs", "npm package.json extra main.js", "tools/extra",
            "tools/receiver", "Go service/tests/cmd", "launch launch.cpp node new.js",
            "launch launch.cpp python3 -m other"})
        self.put("tests/build/one_program_check.cmake", "set(allowed nexus)\nlist(APPEND allowed extra)")
        with self.assertRaisesRegex(ValueError, "mutation"):
            self.snapshot()

    def test_quoted_launches(self):
        source = b'''spawn("node", ["fresh.js"]); exec python3 "fresh.py"; node "$root/other.mjs"'''
        self.assertEqual(set(entry_points("launcher", "100644", source)),
                         {"launch launcher node fresh.js", "launch launcher python3 fresh.py",
                          "launch launcher node $root/other.mjs"})

    def test_links_and_manifests(self):
        git("init", "-q")
        self.put("tests/build/one_program_check.cmake", "set(allowed nexus)")
        self.put("src/server/setup.cpp", 'kHelpers = {}; writeFile(bin + "/nexus-receive", data, 0755);')
        self.put("tests/script", "#!/bin/sh")
        Path("alias").symlink_to("tests/script")
        self.assertEqual(self.snapshot(), {"target nexus", "bin/nexus-receive", "alias"})
        Path("loop").symlink_to("loop")
        with self.assertRaisesRegex(ValueError, "cyclic"):
            self.snapshot()
        self.assertEqual(set(entry_points("package.json", "100644", b'{"name":"foo","bin":"bar"}')),
                         {"npm package.json foo bar"})

    def test_only_shrink(self):
        self.assertEqual(violations({"new"}, {"new"}, {"old"}), {"new"})
        self.assertEqual(violations(set(), {"old"}, {"old"}), {"stale old"})
        self.assertEqual(violations(set(), set(), {"old"}), set())

    def test_sandbox_copy(self):
        self.put("sandbox/bwrap/bwrap", executable=True)
        self.put("sandbox/socat/socat", executable=True)
        self.put("sandbox/socat/COPYING")
        names = {"bin/sandbox/bwrap/bwrap", "bin/sandbox/socat/socat"}
        self.assertEqual(sandbox_extras(Path("sandbox"), names), set())
        self.put("sandbox/socat/bonus", executable=True)
        self.assertEqual(sandbox_extras(Path("sandbox"), names), {"bin/sandbox/socat/bonus"})

    def test_unreadable_lists(self):
        with self.assertRaises(ValueError):
            exceptions("set(allowed nexus)", "kHelpers = {unknown};")
        with self.assertRaises(ValueError):
            exceptions("", "kHelpers = {};")
        with self.assertRaises(ValueError):
            exceptions("set(allowed nexus ${more})", "kHelpers = {};")

    def test_shell_launches(self):
        for path, command in [
            ("CMakeLists.txt", 'add_custom_target(extra COMMAND sh helper)'),
            ("build.cmake", 'COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/build.sh"'),
            ("stage.cmake", 'COMMAND ${CMAKE_COMMAND} -E env KEY=ok ./extra'),
            ("tools/extra", 'exec zsh script.zsh'),
            ("src/runner.cpp", '{"sh", "-c", "extra --one"}'),
            ("src/runner.cpp", '{"/usr/bin/env", "bash", "extra.sh"}'),
            ("src/runner.cpp", '{"/bin/zsh", "-lc", "./extra"}'),
        ]:
            with self.subTest(command=command):
                self.assertTrue(list(entry_points(path, "100644", command.encode())))

    def test_packaged_commands(self):
        for path, source in [
            ("pyproject.toml", '[project.scripts]\nextra="tool:main"'),
            ("pyproject.toml", '[project.gui-scripts]\nextra="tool:open"'),
            ("setup.cfg", '[options.entry_points]\nconsole_scripts =\n    extra=tool:main'),
            ("setup.cfg", '[options]\nscripts = tools/extra'),
            ("setup.py", 'setup(entry_points={"console_scripts": ["extra=tool:main"]})'),
            ("setup.py", 'setup(scripts=["tools/extra"])'),
            ("Package.swift", '.executableTarget(name: "extra")'),
            ("Extra.swift", '@main struct Extra {}'),
            ("Cargo.toml", 'bin = [{name="extra", path="src/other.rs"}]'),
            ("Cargo.toml", '[[example]]\nname = "extra"'),
            ("inner/main.go", 'package main\nfunc /* deliberately between tokens */ main/**/(){}'),
            ("extra.py", "if __name__.startswith('__main'): run()"),
            ("extra.py", "__name__ == '__main__' and main()"),
        ]:
            with self.subTest(source=source):
                self.assertTrue(list(entry_points(path, "100644", source.encode())))

    def test_watch_exceptions(self):
        git("init", "-q")
        self.put("tests/build/one_program_check.cmake", "set(allowed nexus)")
        self.put("src/server/setup.cpp", "kHelpers = {};")
        self.put("watch/tests/CMakeLists.txt", "add_executable(watch_extra EXCLUDE_FROM_ALL extra.cpp)")
        self.assertIn("watch-test watch_extra watch/tests/extra.cpp", self.snapshot())
        with self.assertRaisesRegex(ValueError, "mutation"):
            exceptions("set(allowed nexus)\nlist(APPEND watch_tests another)", "kHelpers = {};")

    def test_directory_link(self):
        git("init", "-q")
        self.put("tests/build/one_program_check.cmake", "set(allowed nexus)")
        self.put("src/server/setup.cpp", "kHelpers = {};")
        self.put("tools/script", "#!/bin/sh")
        Path("alias").symlink_to("tools")
        with self.assertRaisesRegex(ValueError, "directory"):
            self.snapshot()

    def test_inline_commands(self):
        for path, source in [
            ("src/launch.cpp", '{"python3", "-c", "print(1)"}'),
            ("src/launch.cpp", '{"node", "-e", "console.log(1)"}'),
            ("src/launch.cpp", '{"bash", "-c", "helper"}'),
            ("extra.sh", "python3 -I -c 'print(1)'"),
            ("extra.sh", 'node -e "console.log(1)"'),
            ("extra.sh", "bash -c 'helper'"),
            ("Makefile", "\t@-+$(SHELL) script"),
            ("Makefile", "\t-@bash script"),
            ("tools.mk", "\t+sh script"),
            ("package.json", '{"scripts":{"postinstall":"helper"}}'),
            ("src/launch.cpp", 'std::system("helper")'),
            ("src/launch.cpp", 'popen("helper", "r")'),
            ("launch.py", "subprocess.run('helper', check=True, shell=True)"),
        ]:
            with self.subTest(source=source):
                self.assertTrue(list(entry_points(path, "100644", source.encode())))

    def test_inline_count(self):
        one = allowed("inline command.py python3 -c 1")
        two = allowed("inline command.py python3 -c 2")
        commands = b"python3 -c 'print(1)'\npython3 -c 'print(2)'"
        self.assertEqual(set(entry_points("command.py", "100644", commands)), two)
        self.assertEqual(violations(one, one, two), set())
        self.assertEqual(violations(two, two, one), {"inline command.py python3 -c 2"})

    def test_checker_pin(self):
        import one_program
        original = (Path(one_program.__file__).resolve().parents[1] / one_program.CHECK).read_bytes()
        one_program.verify_checker(original)
        with self.assertRaisesRegex(ValueError, "checker"):
            one_program.verify_checker(original + b"\nreturn()\n")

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
