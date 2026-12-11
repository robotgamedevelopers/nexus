"""Deterministic unit tests for tools/nexus-update-client (zero network, zero real clock, cross-platform)."""
import importlib.machinery
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
TOOL_PATH = ROOT / "tools" / "nexus-update-client"


def load_module():
    loader = importlib.machinery.SourceFileLoader("nexus_update_client_mod", str(TOOL_PATH))
    spec = importlib.util.spec_from_loader("nexus_update_client_mod", loader)
    assert spec is not None
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod


def make_bundle(path: Path, marker: str) -> Path:
    (path / "Contents" / "MacOS").mkdir(parents=True, exist_ok=True)
    (path / "Contents" / "MacOS" / "Nexus").write_text(marker, encoding="utf-8")
    return path


class NexusUpdateClientTests(unittest.TestCase):
    def setUp(self):
        self.mod = load_module()
        self.tmp = tempfile.TemporaryDirectory(prefix="nexus-upd-unit-")
        self.root = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_rejects_symlinks_same_path_bad_suffix_and_non_dir(self):
        src = make_bundle(self.root / "build" / "Nexus.app", "v1")
        link_src = self.root / "LinkSrc.app"
        link_src.symlink_to(src)
        dst = self.root / "apps" / "Nexus.app"
        dst.parent.mkdir()

        with self.assertRaisesRegex(ValueError, "separate non-symlink"):
            self.mod.install(link_src, dst)

        link_dst = self.root / "apps" / "LinkDst.app"
        link_dst.symlink_to(self.root / "nonexistent")
        with self.assertRaisesRegex(ValueError, "separate non-symlink"):
            self.mod.install(src, link_dst)

        with self.assertRaisesRegex(ValueError, "separate non-symlink"):
            self.mod.install(src, src)

        bad_src = self.root / "build" / "NexusDir"
        bad_src.mkdir()
        with self.assertRaisesRegex(ValueError, r"expected a built \.app"):
            self.mod.install(bad_src, dst)

        bad_dst = self.root / "apps" / "NexusDir"
        with self.assertRaisesRegex(ValueError, r"expected a built \.app"):
            self.mod.install(src, bad_dst)

        missing_parent_dst = self.root / "missing-parent" / "Nexus.app"
        with self.assertRaisesRegex(ValueError, "parent directory does not exist"):
            self.mod.install(src, missing_parent_dst)

        reg_dst = self.root / "apps" / "File.app"
        reg_dst.write_text("not a bundle", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "not a directory"):
            self.mod.install(src, reg_dst)

    def test_fresh_install_uses_rename_excl_and_verifies_staged(self):
        src = make_bundle(self.root / "build" / "Nexus.app", "v1")
        dst = self.root / "apps" / "Nexus.app"
        dst.parent.mkdir()

        calls = []

        def fake_checked(*args):
            calls.append(args)
            if args[0] == "/usr/bin/ditto":
                shutil.copytree(args[1], args[2])
            return subprocess.CompletedProcess(args, 0, "", "")

        rename_calls = []

        def fake_rename(staged, target, flags):
            rename_calls.append((Path(staged), Path(target), flags))
            self.assertEqual(flags, self.mod.RENAME_EXCL)
            os.rename(staged, target)

        with mock.patch.object(self.mod, "checked", side_effect=fake_checked), \
             mock.patch.object(self.mod, "_renamex_np", side_effect=fake_rename):
            self.mod.install(src, dst)

        self.assertEqual((dst / "Contents" / "MacOS" / "Nexus").read_text(encoding="utf-8"), "v1")
        self.assertEqual(len(rename_calls), 1)
        self.assertEqual(calls[0][0], "/usr/bin/ditto")
        self.assertEqual(calls[1][:4], ("/usr/bin/codesign", "--verify", "--deep", "--strict"))
        self.assertEqual(calls[2][:3], ("/usr/bin/codesign", "--verify", "-R"))
        self.assertEqual(list(dst.parent.glob(".nexus-install-*")), [])

    def test_upgrade_checks_same_signer_and_swaps_atomically(self):
        src = make_bundle(self.root / "build" / "Nexus.app", "v2")
        dst = make_bundle(self.root / "apps" / "Nexus.app", "v1")

        verify_reqs = []

        def fake_checked(*args):
            if args[0] == "/usr/bin/ditto":
                shutil.copytree(args[1], args[2])
                return subprocess.CompletedProcess(args, 0, "", "")
            if args[:2] == ("/usr/bin/codesign", "-dv"):
                return subprocess.CompletedProcess(args, 0, "", "Executable=Nexus\nTeamIdentifier=TEAM123\n")
            if args[:3] == ("/usr/bin/codesign", "-d", "-r-"):
                return subprocess.CompletedProcess(
                    args, 0, 'designated => identifier "com.robotgamedevelopers.nexus" and anchor apple generic\n', ""
                )
            if args[:3] == ("/usr/bin/codesign", "--verify", "-R"):
                verify_reqs.append(args[3])
            return subprocess.CompletedProcess(args, 0, "", "")

        def fake_swap(staged, target, flags):
            self.assertEqual(flags, self.mod.RENAME_SWAP)
            tmp_swap = self.root / "apps" / ".swap-tmp"
            os.rename(target, tmp_swap)
            os.rename(staged, target)
            os.rename(tmp_swap, staged)

        with mock.patch.object(self.mod, "checked", side_effect=fake_checked), \
             mock.patch.object(self.mod, "_renamex_np", side_effect=fake_swap):
            self.mod.install(src, dst)

        self.assertEqual((dst / "Contents" / "MacOS" / "Nexus").read_text(encoding="utf-8"), "v2")
        self.assertIn('=identifier "com.robotgamedevelopers.nexus" and anchor apple generic', verify_reqs)
        self.assertEqual(list(dst.parent.glob(".nexus-install-*")), [])

    def test_failed_signer_or_verify_leaves_destination_untouched(self):
        src = make_bundle(self.root / "build" / "Nexus.app", "bad")
        dst = make_bundle(self.root / "apps" / "Nexus.app", "good")

        def fail_signer(*args):
            if args[0] == "/usr/bin/ditto":
                shutil.copytree(args[1], args[2])
                return subprocess.CompletedProcess(args, 0, "", "")
            if args[:2] == ("/usr/bin/codesign", "-dv"):
                return subprocess.CompletedProcess(args, 0, "", "Signature=signed\n")
            if args[:3] == ("/usr/bin/codesign", "-d", "-r-"):
                return subprocess.CompletedProcess(args, 0, 'designated => identifier "com.robotgamedevelopers.nexus"\n', "")
            if args[:4] == ("/usr/bin/codesign", "--verify", "-R", '=identifier "com.robotgamedevelopers.nexus"') and Path(args[4]) != dst and "apps" not in str(args[4]):
                return subprocess.CompletedProcess(args, 0, "", "")
            return subprocess.CompletedProcess(args, 0, "", "")

        # Missing designated => requirement fails closed.
        def missing_req(*args):
            if args[0] == "/usr/bin/ditto":
                shutil.copytree(args[1], args[2])
                return subprocess.CompletedProcess(args, 0, "", "")
            if args[:2] == ("/usr/bin/codesign", "-dv"):
                return subprocess.CompletedProcess(args, 0, "", "TeamIdentifier=TEAM123\n")
            if args[:3] == ("/usr/bin/codesign", "-d", "-r-"):
                return subprocess.CompletedProcess(args, 0, "", "no designated requirement\n")
            return subprocess.CompletedProcess(args, 0, "", "")

        with mock.patch.object(self.mod, "checked", side_effect=missing_req):
            with self.assertRaisesRegex(ValueError, "signing requirement"):
                self.mod.install(src, dst)
        self.assertEqual((dst / "Contents" / "MacOS" / "Nexus").read_text(encoding="utf-8"), "good")
        self.assertEqual(list(dst.parent.glob(".nexus-install-*")), [])

        # Ad-hoc destination allows upgrade without designated => requirement.
        def adhoc_dst(*args):
            if args[0] == "/usr/bin/ditto":
                shutil.copytree(args[1], args[2])
                return subprocess.CompletedProcess(args, 0, "", "")
            if args[:2] == ("/usr/bin/codesign", "-dv"):
                return subprocess.CompletedProcess(args, 0, "", "Signature=adhoc\n")
            if args[:3] == ("/usr/bin/codesign", "-d", "-r-"):
                raise AssertionError("codesign -d -r- should not run for adhoc")
            return subprocess.CompletedProcess(args, 0, "", "")

        def fake_swap(staged, target, flags):
            self.assertEqual(flags, self.mod.RENAME_SWAP)
            tmp_swap = self.root / "apps" / ".swap-tmp"
            os.rename(target, tmp_swap)
            os.rename(staged, target)
            os.rename(tmp_swap, staged)

        with mock.patch.object(self.mod, "checked", side_effect=adhoc_dst), \
             mock.patch.object(self.mod, "_renamex_np", side_effect=fake_swap):
            self.mod.install(src, dst)
        self.assertEqual((dst / "Contents" / "MacOS" / "Nexus").read_text(encoding="utf-8"), "bad")

    def test_post_swap_cleanup_ignores_old_bundle_unlink_error(self):
        src = make_bundle(self.root / "build" / "Nexus.app", "v2")
        dst = make_bundle(self.root / "apps" / "Nexus.app", "v1")

        def fake_checked(*args):
            if args[0] == "/usr/bin/ditto":
                shutil.copytree(args[1], args[2])
            elif args[:2] == ("/usr/bin/codesign", "-dv"):
                return subprocess.CompletedProcess(args, 0, "", "Signature=adhoc\n")
            return subprocess.CompletedProcess(args, 0, "", "")

        def fake_swap(staged, target, flags):
            tmp_swap = self.root / "apps" / ".swap-tmp"
            os.rename(target, tmp_swap)
            os.rename(staged, target)
            os.rename(tmp_swap, staged)

        seen_ignore_errors = []
        real_rmtree = self.mod.shutil.rmtree

        def guarded_rmtree(path, ignore_errors=False):
            seen_ignore_errors.append(ignore_errors)
            if not ignore_errors:
                raise PermissionError("busy")
            real_rmtree(path, ignore_errors=True)

        with mock.patch.object(self.mod, "checked", side_effect=fake_checked), \
             mock.patch.object(self.mod, "_renamex_np", side_effect=fake_swap), \
             mock.patch.object(self.mod.shutil, "rmtree", side_effect=guarded_rmtree):
            self.mod.install(src, dst)

        self.assertEqual((dst / "Contents" / "MacOS" / "Nexus").read_text(encoding="utf-8"), "v2")
        self.assertEqual(seen_ignore_errors, [True])


if __name__ == "__main__":
    unittest.main()
