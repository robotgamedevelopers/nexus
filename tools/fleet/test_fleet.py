"""Unit and regression tests for tools/fleet (nexus_bootstrap.py, stage.py, nexus-bootstrap.yml)."""
import hashlib
import io
import os
from pathlib import Path
import pwd
import subprocess
import sys
import tarfile
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import nexus_bootstrap
import stage as fleet_stage


class NexusBootstrapTests(unittest.TestCase):
    def _make_release_tar(self, root: Path, server_script: str) -> tuple[Path, str]:
        tree = root / "src-release"
        (tree / "bin").mkdir(parents=True)
        srv = tree / "bin/nexus-server"
        srv.write_text(server_script)
        srv.chmod(0o755)
        archive = root / "release.tar.gz"
        with tarfile.open(archive, "w:gz") as packed:
            packed.add(tree, arcname=".")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        return archive, digest

    def test_install_unit_refuses_symlinks_dirs_and_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            unit = root / "sub/nexus-server.service"
            unit.parent.mkdir(parents=True)

            # Broken symlink must be refused.
            unit.symlink_to(root / "nonexistent")
            with self.assertRaisesRegex(ValueError, "symlink"):
                nexus_bootstrap.install_unit(unit, "unit-body\n")
            unit.unlink()

            # Valid symlink must be refused.
            real_target = root / "other"
            real_target.write_text("unit-body\n")
            unit.symlink_to(real_target)
            with self.assertRaisesRegex(ValueError, "symlink"):
                nexus_bootstrap.install_unit(unit, "unit-body\n")
            unit.unlink()

            # Non-regular file (directory) must be refused.
            unit.mkdir()
            with self.assertRaisesRegex(ValueError, "not a regular file"):
                nexus_bootstrap.install_unit(unit, "unit-body\n")
            unit.rmdir()

            # Fresh install, idempotent repeat, and mismatch refusal.
            nexus_bootstrap.install_unit(unit, "unit-body\n")
            self.assertEqual(unit.read_text(), "unit-body\n")
            nexus_bootstrap.install_unit(unit, "unit-body\n")
            with self.assertRaisesRegex(ValueError, "differs"):
                nexus_bootstrap.install_unit(unit, "changed-body\n")

    def test_install_rejects_bad_digests_and_symlinks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            home = root / "home"
            home.mkdir()
            archive, digest = self._make_release_tar(root, "#!/bin/sh\necho " + ("a" * 64) + "\n")

            for bad in ("0" * 63, "g" * 64, digest + "\n", ""):
                with self.assertRaisesRegex(ValueError, "invalid release digest"):
                    nexus_bootstrap.install(root, bad)

            # Symlinked release.tar.gz must be refused.
            t_sym = root / "t-sym"
            t_sym.mkdir()
            (t_sym / "release.tar.gz").symlink_to(archive)
            with self.assertRaisesRegex(ValueError, "symlink"):
                nexus_bootstrap.install(t_sym, digest)

            # Symlinked release.evidence must be refused after extraction.
            t_ev = root / "t-ev"
            t_ev.mkdir()
            os.link(archive, t_ev / "release.tar.gz")
            ev_target = root / "real.evidence"
            ev_target.write_text("evidence\n")
            (t_ev / "release.evidence").symlink_to(ev_target)
            with self.assertRaisesRegex(ValueError, "invalid release evidence"):
                nexus_bootstrap.install(t_ev, digest)

            # Symlinked ~/.nexus/server and fleet-enroll.lock must be refused.
            t_ok = root / "t-ok"
            t_ok.mkdir()
            os.link(archive, t_ok / "release.tar.gz")
            (t_ok / "release.evidence").write_text("ok\n")
            (home / ".nexus").mkdir()
            (home / ".nexus/server").symlink_to(root / "elsewhere")
            with patch.object(nexus_bootstrap.pwd, "getpwuid", return_value=SimpleNamespace(pw_dir=str(home))):
                with self.assertRaisesRegex(ValueError, "symlink"):
                    nexus_bootstrap.install(t_ok, digest)
            (home / ".nexus/server").unlink()
            (home / ".nexus/server").mkdir()
            (home / ".nexus/server/fleet-enroll.lock").symlink_to(root / "lock-target")
            t_ok2 = root / "t-ok2"
            t_ok2.mkdir()
            os.link(archive, t_ok2 / "release.tar.gz")
            (t_ok2 / "release.evidence").write_text("ok\n")
            with patch.object(nexus_bootstrap.pwd, "getpwuid", return_value=SimpleNamespace(pw_dir=str(home))):
                with self.assertRaisesRegex(ValueError, "symlink"):
                    nexus_bootstrap.install(t_ok2, digest)

    def test_install_single_fd_extracts_and_activates(self):
        build_hash = "b" * 64
        script = f"""#!/usr/bin/env python3
import os, sys
from pathlib import Path
args = sys.argv[1:]
if args[:2] == ["builds", "hash"]:
    print("{build_hash}")
elif args[:2] == ["builds", "place"]:
    state = Path(args[args.index("--dir") + 1])
    (state / "placed").write_text(Path(args[args.index("--evidence") + 1]).read_text())
elif args[:2] == ["builds", "current"]:
    state = Path(args[args.index("--dir") + 1])
    cur = state / "current/bin"
    cur.mkdir(parents=True, exist_ok=True)
    target = cur / "nexus-server"
    target.write_text(Path(__file__).read_text())
    target.chmod(0o755)
elif args[:1] == ["status"]:
    print("SERVING")
    print("build {build_hash}")
else:
    sys.exit(2)
"""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            home = root / "home"
            home.mkdir()
            archive, digest = self._make_release_tar(root, script)
            transfer = root / "transfer"
            transfer.mkdir()
            os.link(archive, transfer / "release.tar.gz")
            (transfer / "release.evidence").write_text("evidence-ok\n")

            activated = []
            def fake_activate(exe, user_home, state):
                activated.append((exe, user_home, state))

            with patch.object(nexus_bootstrap.pwd, "getpwuid", return_value=SimpleNamespace(pw_dir=str(home))), \
                 patch.object(nexus_bootstrap, "activate", side_effect=fake_activate):
                nexus_bootstrap.install(transfer, digest)
            self.assertEqual(len(activated), 1)
            self.assertEqual((home / ".nexus/server/placed").read_text(), "evidence-ok\n")

    def test_cli_rejects_wrong_arg_count(self):
        proc = subprocess.run([sys.executable, str(Path(__file__).with_name("nexus_bootstrap.py"))],
                              capture_output=True, text=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("usage:", proc.stderr)


class StageTests(unittest.TestCase):
    def test_validate_confined_tree(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            py = root / "python"
            (py / "bin").mkdir(parents=True)
            (py / "bin/python3.13").write_text("ok")
            (py / "bin/python3").symlink_to("python3.13")
            fleet_stage.validate_confined_tree(py)

            # Absolute symlink must fail.
            (py / "bin/abs").symlink_to("/usr/bin/python3")
            with self.assertRaisesRegex(ValueError, "absolute symlink"):
                fleet_stage.validate_confined_tree(py)
            (py / "bin/abs").unlink()

            # Escaping relative symlink must fail.
            (py / "bin/escape").symlink_to("../../outside")
            with self.assertRaisesRegex(ValueError, "escaping symlink"):
                fleet_stage.validate_confined_tree(py)

    def test_stage_replaces_existing_fleet_and_blocks_symlinks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            py_root = root / "py-src"
            (py_root / "bin").mkdir(parents=True)
            (py_root / "lib/python3.13/site-packages").mkdir(parents=True)
            py_bin = py_root / "bin/python3.13"
            py_bin.write_text("#!/bin/sh\necho 'CPython 3.13.18'\n")
            py_bin.chmod(0o755)
            (py_root / "bin/python3").symlink_to("python3.13")

            uv_bin = root / "uv"
            uv_bin.write_text("#!/bin/sh\nif [ \"$1\" = --version ]; then echo 'uv 0.13.10'; fi\n")
            uv_bin.chmod(0o755)

            wheel = root / "collections.whl"
            buf = io.BytesIO()
            with zipfile.ZipFile(buf, "w") as zf:
                zf.writestr("ansible_collections/ansible/posix/README.md", "posix\n")
                zf.writestr("ansible_collections/ansible/windows/README.md", "windows\n")
            wheel_bytes = buf.getvalue()
            wheel.write_bytes(wheel_bytes)
            wheel_sha = hashlib.sha256(wheel_bytes).hexdigest()

            repo = root / "nova-tools"
            (repo / "cmd/nova-fleet/roles/push-guard/defaults").mkdir(parents=True)
            (repo / "cmd/nova-fleet/roles/push-guard/tasks").mkdir(parents=True)
            (repo / "cmd/nova-fleet/roles/push-guard/templates").mkdir(parents=True)
            (repo / "LICENSE").write_text("MIT\n")
            (repo / "cmd/nova-fleet/postgres.yml").write_text("---\n- hosts: all\n  pre_tasks:\n    - debug:\n")
            (repo / "cmd/nova-fleet/roles/push-guard/defaults/main.yml").write_text("---\n")
            (repo / "cmd/nova-fleet/roles/push-guard/tasks/main.yml").write_text(
                'argv: ["{{ nova_bin_dir }}/nova-fleet", help, commit-guard]\n'
                '{{ nova_bin_dir }}/nova-fleet has no commit-guard\n'
                'run: nova-fleet install -- -e nova_tools_version=<a release with commit-guard> -l {{ inventory_hostname }}\n'
            )
            (repo / "cmd/nova-fleet/roles/push-guard/templates/pre-push.j2").write_text(
                '{{ (nova_bin_dir ~ \'/nova-fleet\') | quote }} commit-guard --rules {{ nova_push_guard_rules | quote }} --pre-push "$@"\n'
            )
            git_env = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.invalid",
                       "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.invalid"}
            subprocess.run(["git", "-C", str(repo), "init", "-q"], check=True)
            subprocess.run(["git", "-C", str(repo), "add", "."], check=True)
            subprocess.run(["git", "-C", str(repo), "commit", "-q", "-m", "init"], check=True, env=git_env)
            rev = subprocess.check_output(["git", "-C", str(repo), "rev-parse", "HEAD"], text=True).strip()

            out_stage = root / "stage"
            out_stage.mkdir()
            args = SimpleNamespace(stage=out_stage, source=repo, python_root=py_root, collections=wheel, uv=str(uv_bin))
            with patch.object(fleet_stage, "REV", rev), patch.object(fleet_stage, "COLLECTIONS_SHA", wheel_sha):
                fleet_stage.stage(args)
                self.assertTrue((out_stage / "drivers/fleet/plays/nexus_bootstrap.py").is_file())
                self.assertTrue((out_stage / "drivers/fleet/plays/nexus-bootstrap.yml").is_file())
                # Re-staging into existing drivers/fleet must replace cleanly.
                (out_stage / "drivers/fleet/stale.txt").write_text("old")
                fleet_stage.stage(args)
                self.assertFalse((out_stage / "drivers/fleet/stale.txt").exists())

                # Symlinked collections wheel must be refused.
                sym_wheel = root / "sym.whl"
                sym_wheel.symlink_to(wheel)
                bad_args = SimpleNamespace(stage=out_stage, source=repo, python_root=py_root, collections=sym_wheel, uv=str(uv_bin))
                with self.assertRaisesRegex(ValueError, "regular file"):
                    fleet_stage.stage(bad_args)

                # Symlinked target drivers/fleet must be refused.
                sym_stage = root / "sym-stage"
                (sym_stage / "drivers").mkdir(parents=True)
                (sym_stage / "drivers/fleet").symlink_to(out_stage / "drivers/fleet")
                bad_stage_args = SimpleNamespace(stage=sym_stage, source=repo, python_root=py_root, collections=wheel, uv=str(uv_bin))
                with self.assertRaisesRegex(ValueError, "symlink"):
                    fleet_stage.stage(bad_stage_args)

    def test_requirements_lock_all_hashed_and_playbook_argv(self):
        fleet_dir = Path(__file__).resolve().parent
        lock_text = (fleet_dir / "requirements.lock").read_text()
        self.assertIn("--hash=sha256:", lock_text)
        yml_text = (fleet_dir / "nexus-bootstrap.yml").read_text()
        self.assertIn("argv:", yml_text)
        self.assertNotIn("ansible.builtin.shell", yml_text)
        self.assertIn("become: false", yml_text)


if __name__ == "__main__":
    unittest.main()
