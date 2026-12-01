import os
import tempfile
import unittest
from pathlib import Path

from nexus_rpc.account_runtime import sweep_ssh_views


class SweepSshViews(unittest.TestCase):
    def test_removes_only_left_ssh_views(self):
        with tempfile.TemporaryDirectory() as root:
            home = Path(root)
            for name in ("ssh-4rm4880s", "ssh-dr_a8ncx"):
                view = home / name
                (view / "bin").mkdir(parents=True)
                (view / "rowan.pub").write_text("ssh-ed25519 synthetic\n")
                (view / "known_hosts").write_text("host synthetic\n")
            kept = ["ssh-short", "ssh-TOOLONGNAME", "room", ".codex", "ssh-file1234"]
            for name in kept[:-1]:
                (home / name).mkdir()
            (home / "ssh-file1234").write_text("a file of that shape is not a view\n")
            outside = home / "outside"
            outside.mkdir()
            (outside / "keep").write_text("kept\n")
            os.symlink(outside, home / "ssh-link0000")
            self.assertEqual(sweep_ssh_views(home), ["ssh-4rm4880s", "ssh-dr_a8ncx"])
            self.assertEqual(sorted(p.name for p in home.iterdir()), sorted([*kept, "outside", "ssh-link0000"]))
            self.assertTrue((outside / "keep").is_file())

    def test_nothing_to_remove(self):
        with tempfile.TemporaryDirectory() as root:
            self.assertEqual(sweep_ssh_views(Path(root)), [])


if __name__ == "__main__":
    unittest.main()
