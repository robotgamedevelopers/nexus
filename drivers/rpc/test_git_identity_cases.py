"""The shared git identity cases (tests/driver/git_identity_cases.json), answered by this driver for Codex, Grok,
Antigravity and Muse: with the launcher's GIT_AUTHOR_* and GIT_COMMITTER_* in the driver's environment, each harness's
git (walled and admin) commits under the AI's own identity, never the login's. drivers/claude/test/unit/
git-identity-cases.test.ts answers the same cases for Claude. No process, no socket, no clock."""
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import test_driver
from nexus_rpc.account_runtime import process_env
from nexus_rpc.codex_account import chat_command
from nexus_rpc.git_grant import GIT_IDENTITY_VARIABLES, git_identity_env, no_keychain_env
from nexus_rpc.project_tools import guarded, shell_command

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "git_identity_cases.json").read_text())
ANSWERED_ELSEWHERE = {"claude"}
IDENTITY = {"GIT_AUTHOR_NAME": "Review", "GIT_AUTHOR_EMAIL": "review@robotgamedevelopers.ai",
            "GIT_COMMITTER_NAME": "Review", "GIT_COMMITTER_EMAIL": "review@robotgamedevelopers.ai"}
HOOKS = "/guard/git-hooks"
GUARD = {"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "core.hooksPath", "GIT_CONFIG_VALUE_0": HOOKS}


def codex_shell_env(command):
    setting = next(c for c in command if c.startswith("shell_environment_policy.set="))
    body = setting[len("shell_environment_policy.set="):]
    # A TOML inline table of NAME="json" items: the values here hold no comma or brace.
    out = {}
    for item in body.strip("{}").split(", "):
        name, value = item.split("=", 1)
        out[name] = json.loads(value)
    return out


def identity_of(env):
    return {name: env[name] for name in GIT_IDENTITY_VARIABLES if name in env}


class GitIdentityCases(unittest.TestCase):
    def test_every_harness_of_this_driver_is_in_the_corpus_with_both_modes(self):
        self.assertEqual(set(CORPUS["harnesses"]), set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)
        for harness, modes in CORPUS["harnesses"].items():
            self.assertEqual(set(modes), {"walled", "admin"}, harness)

    def test_every_harness_walled_commits_as_its_ai(self):
        for harness in sorted(set(test_driver.HARNESSES)):
            with self.subTest(harness=harness), tempfile.TemporaryDirectory() as tmp:
                if harness == "codex":
                    cwd = Path(tmp) / "work"
                    cwd.mkdir()
                    with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                            mock.patch.dict(os.environ, {"HOME": tmp, **IDENTITY}):
                        env = codex_shell_env(chat_command("/codex", Path(tmp) / "acct", str(cwd), limited=True))
                else:
                    setup = guarded({"path": "/usr/bin", "reads": [], "env": {}}, IDENTITY)
                    argv, env = shell_command("/wall", "/root", "/scratch", "git commit", setup)
                    # The wall passes on only the variables it is told to.
                    for name in GIT_IDENTITY_VARIABLES:
                        self.assertEqual(argv[argv.index(name) - 1], "--env")
                    with mock.patch.dict(os.environ, IDENTITY):
                        self.assertEqual(identity_of(process_env(harness, Path(tmp))), IDENTITY)
                self.assertEqual(identity_of(env), IDENTITY)

    def test_every_harness_walled_keeps_the_guard_beside_the_identity(self):
        launcher = {**GUARD, **IDENTITY}
        setup = guarded({"path": "/usr/bin", "reads": [], "env": {}}, launcher)
        self.assertEqual(identity_of(setup["env"]), IDENTITY)
        self.assertEqual(setup["env"]["GIT_CONFIG_VALUE_0"], HOOKS)
        with mock.patch.dict(os.environ, launcher):
            env = codex_shell_env(chat_command("/codex", Path("/h"), "/w", admin=True))
        self.assertEqual(identity_of(env), IDENTITY)
        self.assertEqual((env["GIT_CONFIG_KEY_0"], env["GIT_CONFIG_VALUE_0"]), ("core.hooksPath", HOOKS))

    def test_every_harness_admin_commits_as_its_ai(self):
        for harness in sorted(set(test_driver.HARNESSES)):
            with self.subTest(harness=harness), mock.patch.dict(os.environ, IDENTITY):
                if harness == "codex":
                    env = codex_shell_env(chat_command("/codex", Path("/h"), "/w", admin=True))
                else:
                    _, env = shell_command(None, "/root", "/scratch", "git commit",
                                           {"path": "/usr/bin", "reads": [], "env": {}})
                self.assertEqual(identity_of(env), IDENTITY)

    def test_with_no_identity_given_nothing_is_added_and_half_of_one_is_none(self):
        clean = {k: v for k, v in os.environ.items() if not k.startswith(("GIT_CONFIG", "GIT_AUTHOR", "GIT_COMMITTER"))}
        with mock.patch.dict(os.environ, clean, clear=True):
            command = chat_command("/codex", Path("/h"), "/w", admin=True)
        # No identity: only what every AI's git gets, no credential helper and no prompt (git_grant.no_keychain_env).
        setting = next(c for c in command if c.startswith("shell_environment_policy"))
        self.assertNotIn("GIT_AUTHOR", setting)
        setup = {"path": "/usr/bin", "reads": [], "env": {}}
        self.assertEqual(guarded(setup, {}), {**setup, "env": no_keychain_env({})})
        self.assertEqual(git_identity_env({**IDENTITY, "GIT_COMMITTER_EMAIL": ""}), {})
        self.assertEqual(git_identity_env({k: v for k, v in IDENTITY.items() if k != "GIT_AUTHOR_NAME"}), {})


if __name__ == "__main__":
    unittest.main()
