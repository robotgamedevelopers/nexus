"""Offline macOS functional coverage for RPC providers' Seatbelt launches.

The probe queries Seatbelt policy without opening any directories.
"""

import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from nexus_rpc import antigravity_account, codex_account, grok_account, muse_account
from nexus_rpc.account_runtime import process_env

CODEX = os.environ.get("NEXUS_TEST_CODEX") or shutil.which("codex")
HERE = Path(__file__).resolve().parent
EXPECTED = ["room: allowed", "users: denied", "volumes: denied", "library: denied",
            "data-users: denied", "home: denied", "peer: denied"]


def compile_probe(probe):
    subprocess.run(
        ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
         str(HERE / "fixtures/process_wall_probe.c"), "-o", str(probe)],
        check=True,
        timeout=60,
    )


@unittest.skipUnless(sys.platform == "darwin", "requires macOS Seatbelt")
class ProviderProcessWall(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        directory = tempfile.TemporaryDirectory(prefix=".provider-wall-", dir=Path.cwd())
        cls.addClassCleanup(directory.cleanup)
        cls.root = Path(directory.name).resolve()
        cls.probe = cls.root / "probe"
        compile_probe(cls.probe)

    def stand_in(self, label):
        operator = self.root / label / "operator"
        account = operator / "account"
        room = account / "room"
        peer = operator / "peer"
        room.mkdir(parents=True, mode=0o700)
        account.chmod(0o700)
        peer.mkdir(mode=0o700)
        (room / "owned").touch()
        (peer / "outside").touch()
        return operator, account, room, peer

    def test_rpc_provider_processes_deny_directory_reads(self):
        providers = (("antigravity", antigravity_account), ("grok", grok_account), ("muse", muse_account))
        for name, provider in providers:
            for tools in (False, True):
                with self.subTest(provider=name, tools=tools):
                    operator, account, room, peer = self.stand_in(f"{name}-{tools}")
                    socket = account / "tools.sock" if tools else None
                    env = muse_account.chat_env(account) if name == "muse" else process_env(name, account)
                    env.update(NEXUS_TEST_ROOM=str(room), NEXUS_TEST_OPERATOR_HOME=str(operator),
                               NEXUS_TEST_PEER_HOME=str(peer))
                    cmd = provider.chat_command(str(self.probe), account, str(room), project_socket=socket)
                    result = subprocess.run(cmd, env=env, cwd=room, stdin=subprocess.DEVNULL,
                                            capture_output=True, text=True, timeout=15)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertEqual(result.stdout.splitlines(), EXPECTED)

    @unittest.skipUnless(CODEX, "set NEXUS_TEST_CODEX to an installed Codex binary")
    def test_codex_native_command_sandbox_denies_directory_reads(self):
        operator, account, _, peer = self.stand_in("codex")
        room = operator / "workspace"
        room.mkdir(mode=0o700)
        (room / ".git").mkdir()
        (room / ".git/HEAD").write_text("ref: refs/heads/main\n")
        probe = room / self.probe.name
        probe.write_bytes(self.probe.read_bytes())
        probe.chmod(0o700)
        # Use Codex's production commit-check launcher and permission profile.
        # Substitute the policy query for the commit command.
        env = process_env("codex", account)
        env["HOME"] = str(operator)
        invocation = (f"NEXUS_TEST_ROOM={shlex.quote(str(room))} "
                      f"NEXUS_TEST_OPERATOR_HOME={shlex.quote(str(operator))} "
                      f"NEXUS_TEST_PEER_HOME={shlex.quote(str(peer))} {shlex.quote(str(probe))}")
        binary = str(Path(CODEX).resolve(strict=True))
        with patch.dict(os.environ, env, clear=True), patch.object(codex_account, "COMMIT_PROBE", invocation):
            cmd = codex_account.commit_probe_command(binary, account, room, limited=True)
        result = subprocess.run(cmd, env=env, cwd=room, stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.splitlines(), EXPECTED)


if __name__ == "__main__":
    unittest.main()
