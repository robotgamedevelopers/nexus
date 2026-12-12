"""Round 2 v2-vs-main security sync regression tests (PR 8)."""
import inspect
import tempfile
import unittest
from pathlib import Path

from nexus_rpc import broker_tools, codex_account, project_tools


class Round2RpcSecuritySync(unittest.TestCase):
    def test_project_shell_does_not_write_shared_tmp(self):
        with tempfile.TemporaryDirectory() as root, tempfile.TemporaryDirectory() as scratch:
            argv, _ = project_tools.shell_command("/usr/bin/true", root, scratch, "echo hi")
            shared = {str(Path("/tmp")), str(Path("/tmp").resolve())}
            writes = [argv[i + 1] for i, a in enumerate(argv[:-1]) if a == "--write"]
            for w in writes:
                self.assertNotIn(w, shared, f"shared /tmp must not be writable in wall: {argv}")
            self.assertFalse(hasattr(project_tools, "MACHINE_TMP"))

    def test_project_tools_broker_does_not_pass_shared_tmp(self):
        src = inspect.getsource(project_tools.project_tools)
        self.assertNotIn('tmp=(scratch, "/tmp")', src)

    def test_broker_tools_rejects_percent_encoding_attach_web_editor(self):
        for bad_api in (
            ["repos/o/r/branches/main/%70rotection"],
            ["repos/o/r/pulls/%2e%2e/hooks"],
            ["repos/o/r/contents/%2e%2e/hooks"],
        ):
            with self.subTest(api=bad_api):
                with self.assertRaises(ValueError):
                    broker_tools.api_args(bad_api)
        for bad_gh in (
            ["pr", "comment", "1", "--attach", "/etc/passwd"],
            ["pr", "view", "1", "--web"],
            ["pr", "create", "--editor"],
            ["issue", "view", "1", "-w"],
        ):
            with self.subTest(gh=bad_gh):
                with self.assertRaises(ValueError):
                    broker_tools.gh_argv(bad_gh, gh="/usr/bin/true")

    def test_codex_protects_git_hooks_and_workspace_configs_unconditionally(self):
        with tempfile.TemporaryDirectory() as root:
            ws = Path(root) / "ws"
            ws.mkdir()
            (ws / ".git").mkdir()
            # Deliberately NO .git/hooks, .git/config, .git/commondir, .mcp.json, or .claude.
            home = Path(root) / "acct"
            home.mkdir()
            resolved_ws, profile, _ = codex_account.permission_settings(home, ws, limited=True)
            fs_line = next(s for s in profile if s.startswith("permissions.nexus-chat.filesystem="))
            for rel in (".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"):
                expected = f'"{resolved_ws / rel}"="read"'
                self.assertIn(expected, fs_line, f"missing unconditional read-only rule for {rel}")


if __name__ == "__main__":
    unittest.main()
