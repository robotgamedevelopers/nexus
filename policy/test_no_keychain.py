"""The launcher's half of no keychain for an AI's git (nexus_policy.no_keychain; tests/driver/no_keychain_cases.json):
every driver it starts gets an empty credential.helper after the git settings it carries, and git's and ssh's prompts
off, so no AI's git reaches the person's osxkeychain (Glenn, 2026-12-17). The same cases the rpc and Claude drivers
answer. That every driver command applies it is test_policy.py's test_every_ai_driver_gets_the_push_guard. No network,
no clock."""
import json
from pathlib import Path
import unittest

from nexus_policy import NO_PROMPT_ENV, no_keychain

CORPUS = json.loads((Path(__file__).resolve().parents[1] / "tests" / "driver" / "no_keychain_cases.json").read_text())


def pairs(env):
    return [[env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]] for i in range(int(env["GIT_CONFIG_COUNT"]))]


class NoKeychain(unittest.TestCase):
    def test_the_launcher_says_what_the_corpus_says(self):
        self.assertEqual(NO_PROMPT_ENV, CORPUS["no_prompt"])

    def test_every_case(self):
        for case in CORPUS["cases"]:
            with self.subTest(case=case["name"]):
                env = dict(case["given"])
                if case.get("refused"):
                    with self.assertRaisesRegex(ValueError, "GIT_CONFIG_COUNT is not a number"):
                        no_keychain(env)
                    continue
                no_keychain(env)
                self.assertEqual(pairs(env), case["pairs"])
                for name, value in {**CORPUS["no_prompt"], **case.get("kept", {})}.items():
                    self.assertEqual(env[name], value)
                again = dict(env)
                no_keychain(again)
                self.assertEqual(again, env)


if __name__ == "__main__":
    unittest.main()
