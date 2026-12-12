"""Offline staging checks. Neither fixture contains executable code."""
import hashlib
import importlib.util
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location(
    "fleet_stage", Path(__file__).resolve().parents[2] / "tools/fleet/stage.py")
fleet = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fleet)


class FleetStageTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        self.python = root / "python"
        (self.python / "bin").mkdir(parents=True)
        (self.python / "bin/python3.13").write_bytes(b"interpreter")
        (self.python / "bin/python3").symlink_to("python3.13")
        (self.python / "lib").mkdir()
        (self.python / "lib/runtime").write_bytes(b"library")
        uv = root / "uv"
        uv.write_bytes(b"installer")
        uv.chmod(0o700)
        wheel = root / "wheel"
        wheel.write_bytes(b"collections")
        self.args = SimpleNamespace(stage=root / "release", python_root=self.python,
                                    uv=str(uv), collections=wheel, source=root,
                                    uv_sha256=hashlib.sha256(uv.read_bytes()).hexdigest(),
                                    python_sha256=fleet.python_digest(self.python))
        patch = mock.patch.object(fleet, "COLLECTIONS_SHA", hashlib.sha256(wheel.read_bytes()).hexdigest())
        patch.start()
        self.addCleanup(patch.stop)

    def rejected(self, pattern):
        with mock.patch.object(fleet.subprocess, "run") as run, \
             mock.patch.object(fleet.subprocess, "check_output") as output:
            with self.assertRaisesRegex(ValueError, pattern):
                fleet.stage(self.args)
            run.assert_not_called()
            output.assert_not_called()
        self.assertFalse((self.args.stage / "drivers/fleet").exists())

    def test_changed_uv(self):
        Path(self.args.uv).write_bytes(b"different installer")
        self.rejected("uv SHA-256")

    def test_changed_interpreter(self):
        (self.python / "bin/python3.13").write_bytes(b"different interpreter")
        self.rejected("Python SHA-256")

    def test_changed_library(self):
        (self.python / "lib/runtime").write_bytes(b"different library")
        self.rejected("Python SHA-256")

    def test_changed_link(self):
        link = self.python / "bin/python3"
        link.unlink()
        link.symlink_to("../lib/runtime")
        self.rejected("Python SHA-256")

    def test_external_link(self):
        (self.python / "bin/unexpected").symlink_to("../../uv")
        self.rejected("outside")

    def test_only_private_copies_run(self):
        class Installed(Exception):
            pass

        calls = []

        def invoke(argv, **kwargs):
            calls.append(argv)
            self.assertTrue(Path(argv[0]).is_relative_to(self.args.stage))
            if argv[1] == "--version":
                Path(self.args.uv).write_bytes(b"replaced")
                return SimpleNamespace(stdout="uv " + fleet.UV_VERSION)
            if argv[1] == "pip":
                self.assertEqual(argv[0], calls[0][0])
                self.assertEqual(Path(argv[0]).read_bytes(), b"installer")
                self.assertEqual(argv[argv.index("--python") + 1], calls[1][0])
                raise Installed
            return fleet.PYTHON_VERSION

        with mock.patch.object(fleet.subprocess, "run", side_effect=invoke), \
             mock.patch.object(fleet.subprocess, "check_output", side_effect=invoke):
            with self.assertRaises(Installed):
                fleet.stage(self.args)
        self.assertEqual(len(calls), 3)


if __name__ == "__main__":
    unittest.main()
