"""The shared push guard cases (tests/driver/push_guard_cases.json), answered by this driver for Codex, Grok,
Antigravity and Muse: with the launcher's core.hooksPath in the driver's environment, each harness's git (walled and
admin) runs the guard, and a walled one reads the guard's directory. drivers/claude/test/unit/push-guard-cases.test.ts
answers the same cases for Claude. No process, no socket, no clock."""
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import test_driver
from nexus_rpc.codex_account import chat_command
from nexus_rpc.git_grant import no_keychain_env
from nexus_rpc.project_tools import guarded, shell_command

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "push_guard_cases.json").read_text())
ANSWERED_ELSEWHERE = {"claude"}
HOOKS = "/guard/git-hooks"
LAUNCHER = {"GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "url.x.insteadOf", "GIT_CONFIG_VALUE_0": "y",
            "GIT_CONFIG_KEY_1": "core.hooksPath", "GIT_CONFIG_VALUE_1": HOOKS}


def pairs(env):
    """The (key, value) git settings of an environment, in order."""
    return [(env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]) for i in range(int(env["GIT_CONFIG_COUNT"]))]


def codex_shell_env(command):
    setting = next(c for c in command if c.startswith("shell_environment_policy.set="))
    body = setting[len("shell_environment_policy.set="):]
    # A TOML inline table of NAME="json" items: the values here hold no comma or brace.
    out = {}
    for item in body.strip("{}").split(", "):
        name, value = item.split("=", 1)
        out[name] = json.loads(value)
    return out


class PushGuardCases(unittest.TestCase):
    def test_every_harness_of_this_driver_is_in_the_corpus_with_both_modes(self):
        self.assertEqual(set(CORPUS["harnesses"]), set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)
        for harness, modes in CORPUS["harnesses"].items():
            self.assertEqual(set(modes), {"walled", "admin"}, harness)

    def test_every_harness_walled_runs_the_guard_and_reads_its_directory(self):
        for harness in sorted(set(test_driver.HARNESSES)):
            with self.subTest(harness=harness), tempfile.TemporaryDirectory() as tmp:
                if harness == "codex":
                    cwd = Path(tmp) / "work"
                    cwd.mkdir()
                    with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                            mock.patch.dict(os.environ, {"HOME": tmp, **LAUNCHER}):
                        command = chat_command("/codex", Path(tmp) / "acct", str(cwd), limited=True)
                    profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
                    self.assertIn('"/guard"="read"', profile)
                    env = codex_shell_env(command)
                else:
                    setup = guarded({"path": "/usr/bin", "reads": [], "env": {}}, LAUNCHER)
                    argv, env = shell_command("/wall", "/root", "/scratch", "git push", setup)
                    self.assertEqual(argv[argv.index("/guard") - 1], "--read")
                    for name in ("GIT_CONFIG_COUNT", "GIT_CONFIG_KEY_0", "GIT_CONFIG_VALUE_0"):
                        self.assertEqual(argv[argv.index(name) - 1], "--env")
                self.assertIn(("core.hooksPath", HOOKS), pairs(env))

    def test_every_harness_admin_runs_the_guard(self):
        for harness in sorted(set(test_driver.HARNESSES)):
            with self.subTest(harness=harness), mock.patch.dict(os.environ, LAUNCHER):
                if harness == "codex":
                    env = codex_shell_env(chat_command("/codex", Path("/h"), "/w", admin=True))
                    # Every pair of the launcher, in order, so the count names pairs that are all there; then the
                    # empty credential helper (git_grant.no_keychain_env).
                    self.assertEqual(pairs(env), [*pairs(LAUNCHER), ("credential.helper", "")])
                else:
                    _, env = shell_command(None, "/root", "/scratch", "git push",
                                           {"path": "/usr/bin", "reads": [], "env": {}})
                self.assertIn(("core.hooksPath", HOOKS), pairs(env))

    def test_with_no_guard_given_no_guard_is_added(self):
        # Only the empty credential helper and the no-prompt variables, which every AI's git gets
        # (git_grant.no_keychain_env; drivers/rpc/test_no_keychain_cases.py).
        with mock.patch.dict(os.environ, {}, clear=True):
            env = codex_shell_env(chat_command("/codex", Path("/h"), "/w", admin=True))
        self.assertEqual(env, no_keychain_env({}))
        setup = {"path": "/usr/bin", "reads": [], "env": {}}
        self.assertEqual(guarded(setup, {}), {**setup, "env": no_keychain_env({})})


if __name__ == "__main__":
    unittest.main()
