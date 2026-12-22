"""The shared no-keychain cases (tests/driver/no_keychain_cases.json), answered by this driver for Codex, Grok,
Antigravity and Muse: every environment an AI's git runs in (the harness's own process, its walled and its admin shell)
names an empty credential.helper as the last helper, after the git settings it was given, and turns every prompt off,
so no git an AI runs can reach the person's osxkeychain or put a dialog on his screen (Glenn, 2026-12-17).
drivers/claude/test/unit/no-keychain-cases.test.ts answers the same cases for Claude, policy/test_no_keychain.py for
the launcher. No process, no socket, no clock."""
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import test_driver
from nexus_rpc.account_runtime import process_env
from nexus_rpc.codex_account import chat_command
from nexus_rpc.git_grant import NO_PROMPT_ENV, no_keychain_env
from nexus_rpc.project_tools import guarded, shell_command

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "no_keychain_cases.json").read_text())
ANSWERED_ELSEWHERE = {"claude"}
HOOKS = "/guard/git-hooks"
LAUNCHER = {"GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "url.x.insteadOf", "GIT_CONFIG_VALUE_0": "y",
            "GIT_CONFIG_KEY_1": "core.hooksPath", "GIT_CONFIG_VALUE_1": HOOKS}


def pairs(env):
    """The (key, value) git settings of an environment, in order; every pair the count names must be there."""
    return [(env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]) for i in range(int(env["GIT_CONFIG_COUNT"]))]


def codex_shell_env(command):
    setting = next(c for c in command if c.startswith("shell_environment_policy.set="))
    body = setting[len("shell_environment_policy.set="):]
    out = {}
    for item in body.strip("{}").split(", "):
        name, value = item.split("=", 1)
        out[name] = json.loads(value)
    return out


class NoKeychainCases(unittest.TestCase):
    def assert_no_keychain(self, env, why):
        """The last credential.helper is the empty one, and every prompt is off."""
        helpers = [value for key, value in pairs(env) if key == "credential.helper"]
        self.assertTrue(helpers, f"{why}: no credential.helper pair")
        self.assertEqual(helpers[-1], "", why)
        for name, value in CORPUS["no_prompt"].items():
            self.assertEqual(env.get(name), value, f"{why}: {name}")

    def test_the_driver_says_what_the_corpus_says(self):
        self.assertEqual(NO_PROMPT_ENV, CORPUS["no_prompt"])

    def test_every_case(self):
        for case in CORPUS["cases"]:
            with self.subTest(case=case["name"]):
                if case.get("refused"):
                    with self.assertRaises(ValueError):
                        no_keychain_env(case["given"])
                    continue
                env = no_keychain_env(case["given"])
                self.assertEqual(pairs(env), [tuple(p) for p in case["pairs"]])
                self.assert_no_keychain(env, case["name"])
                for name, value in case.get("kept", {}).items():
                    self.assertEqual(env[name], value)
                # Applied again (the launcher, then the driver): nothing more.
                self.assertEqual(no_keychain_env(env), env)

    def test_every_harness_of_this_driver_is_in_the_corpus(self):
        self.assertEqual(set(CORPUS["harnesses"]), set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)

    def test_every_harness_process_has_no_keychain(self):
        # The harness itself and every tool it runs inherit its process environment (account_runtime.process_env),
        # which is built fresh, not from the driver's.
        for harness in sorted(set(test_driver.HARNESSES)):
            with self.subTest(harness=harness), tempfile.TemporaryDirectory() as tmp:
                self.assert_no_keychain(process_env(harness, Path(tmp)), harness)

    def test_every_harness_walled_shell_has_no_keychain_after_the_launchers_settings(self):
        for harness in sorted(set(test_driver.HARNESSES)):
            with self.subTest(harness=harness), tempfile.TemporaryDirectory() as tmp:
                if harness == "codex":
                    cwd = Path(tmp) / "work"
                    cwd.mkdir()
                    with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                            mock.patch.dict(os.environ, {"HOME": tmp, **LAUNCHER}):
                        env = codex_shell_env(chat_command("/codex", Path(tmp) / "acct", str(cwd), limited=True))
                else:
                    setup = guarded({"path": "/usr/bin", "reads": [], "env": {}}, LAUNCHER)
                    argv, env = shell_command("/wall", "/root", "/scratch", "git push", setup)
                    # The wall passes on only the variables it is told to: every one of these.
                    for name in ["GIT_CONFIG_COUNT", *(f"GIT_CONFIG_{kv}_{i}" for i in range(int(env["GIT_CONFIG_COUNT"]))
                                                       for kv in ("KEY", "VALUE")), *NO_PROMPT_ENV]:
                        self.assertEqual(argv[argv.index(name) - 1], "--env", name)
                self.assert_no_keychain(env, harness)
                self.assertIn(("core.hooksPath", HOOKS), pairs(env))

    def test_every_harness_admin_shell_has_no_keychain(self):
        # With the launcher's settings, and with none at all (a driver started by hand).
        for given in (LAUNCHER, {}):
            for harness in sorted(set(test_driver.HARNESSES)):
                with self.subTest(harness=harness, given=bool(given)):
                    clean = {k: v for k, v in os.environ.items()
                             if not k.startswith("GIT_CONFIG") and k not in NO_PROMPT_ENV}
                    with mock.patch.dict(os.environ, {**clean, **given}, clear=True):
                        if harness == "codex":
                            env = codex_shell_env(chat_command("/codex", Path("/h"), "/w", admin=True))
                        else:
                            _, env = shell_command(None, "/root", "/scratch", "git push",
                                                   {"path": "/usr/bin", "reads": [], "env": {}})
                    self.assert_no_keychain(env, harness)
                    if given:
                        self.assertEqual(pairs(env)[:2], pairs(LAUNCHER))

    def test_codex_harness_and_shell_agree_on_the_count(self):
        # Codex's shell drops the inherited GIT_CONFIG_KEY_n of its process (process_env), keeping the count: the
        # shell's own set must name a count and every pair it names, or git dies on a missing key.
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {}, clear=True):
            harness = process_env("codex", Path(tmp))
            shell = codex_shell_env(chat_command("/codex", Path("/h"), "/w", admin=True))
        dropped = {k: v for k, v in harness.items() if "KEY" not in k}
        merged = {**dropped, **shell}
        self.assertEqual(pairs(merged), [("credential.helper", "")])


if __name__ == "__main__":
    unittest.main()
