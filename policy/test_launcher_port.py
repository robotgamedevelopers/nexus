"""Replay db87c4c8 argument vectors and refusals with a synthetic host."""
from contextlib import ExitStack, redirect_stdout
import io
import json
import unittest
from unittest.mock import patch

import nexus_policy as policy

HARNESSES = ("claude", "codex", "muse", "grok", "antigravity")


class Launched(Exception):
    """The real exec never returns."""


def run(argv, **fields):
    harness = argv[3] if argv[1] == "ai-driver" else argv[2]
    identity = dict(harness=harness, model="selected", writable_dirs=["/work"], readable_dirs=["/docs"],
                    bus_listener="endpoint", bus_owner="nexus-server", repository="https://github.com/a/b.git",
                    github_ssh_alias="example")
    identity.update(fields)
    output = io.StringIO()
    with ExitStack() as stack:
        stack.enter_context(redirect_stdout(output))
        stack.enter_context(patch.object(policy.sys, "argv", argv))
        stack.enter_context(patch.object(policy.os, "environ", {}))
        stack.enter_context(patch.object(policy.os, "open", return_value=9))
        stack.enter_context(patch.object(policy.os, "close"))
        stack.enter_context(patch.multiple(policy, raise_open_file_limit=lambda: None,
                                          push_guard=lambda env: None, project_agents=lambda *args: "",
                                          read_profile_file=lambda *args: "{}",
                                          resolve=lambda *args: ("prompt", identity),
                                          publish_ai_info=lambda *args: None,
                                          decision=lambda *args: {"effort": "high"}))
        execute = stack.enter_context(patch.object(policy, "exec_with_context", side_effect=Launched))
        try:
            code = policy.cli()
        except Launched:
            return execute.call_args.args
        if code != 1:
            raise AssertionError(code)
        return json.loads(output.getvalue().splitlines()[-1])["cause"]


def start(harness, args, **fields):
    return run(["launcher", "ai-driver", "/profile", "test", harness, "/bin/example", *args], **fields)


class LauncherPort(unittest.TestCase):
    def test_every_harness(self):
        args = ["entry", "--limit", "cwd", "--cwd", "/work", "--project-root", "/work"]
        for h in HARNESSES:
            with self.subTest(h=h):
                extra = ["--effort", "high", "--model", "selected", "--write-dir", "/work"]
                if h in ("claude", "codex", "antigravity"):
                    extra += ["--bus-sender", "test@endpoint"]
                extra += ["--read-dir", "/docs"]
                extra += ["--git-remote", "git@example:a/b.git"] if h == "claude" else ["--git-alias", "example"]
                self.assertEqual(start(h, args), ("/bin/example", args + extra, "--startup-context-fd", "prompt"))
                admin = ["--no-sandbox", "--model", "chosen", "--effort", "low"]
                sender = ["--bus-sender", "test@endpoint"] if h in ("claude", "codex") else []
                self.assertEqual(start(h, admin)[1], admin + sender)

    def test_primary_and_last_complete_option(self):
        for h in HARNESSES:
            argv = ["launcher", "primary-driver", h, "/example"]
            self.assertEqual(run(argv)[1], ["--limit", "cwd"] if h in ("claude", "codex") else [])
            self.assertEqual(run(argv + ["--no-sandbox"])[1], ["--no-sandbox"])
        args = ["entry", "--model", "old", "--model", "", "--model"]
        self.assertEqual(start("claude", args, bus_owner="", github_ssh_alias="")[1], args + [
            "--effort", "high", "--model", "selected", "--limit", "cwd", "--write-dir", "/work",
            "--bus-listener", "test@endpoint", "--read-dir", "/docs", "--git-remote", "git@github.com:a/b.git"])

    def test_refusals(self):
        prefix = "nexus driver policy: "
        self.assertEqual(run(["launcher", "primary-driver", "muse", "relative"]),
                         prefix + "the primary driver program must have an absolute path")
        self.assertEqual(start("claude", ["--no-sandbox", "--limit", "cwd"]),
                         prefix + "--no-sandbox conflicts with the instance directory limit")
        self.assertEqual(start("grok", [], bus_owner=""), prefix + "a driver-owned bus_listener requires a Claude AI")
        self.assertEqual(start("codex", [], github_ssh_alias="a..b"), prefix + "invalid GitHub SSH grant")
        self.enterContext(patch.object(policy.os, "environ", {}))
        self.enterContext(patch.object(policy.nova_steer, "steer_environment", side_effect=AssertionError))
        self.enterContext(patch.object(policy.os, "execv", side_effect=AssertionError))
        for flag in ["--startup-context-fd", "--primary-context-fd=7"]:
            with self.assertRaisesRegex(ValueError, "^the nexus launcher supplies the startup descriptor$"):
                policy.exec_with_context("unused", [flag], "", "")

    def test_settings(self):
        for answer, why in [([], "driver_start must return a dictionary with only model and effort"),
                            ({"limit": True}, "driver_start must return a dictionary with only model and effort"),
                            ({"effort": "urgent"}, "effort must be one of low, medium, high, xhigh, max")]:
            with self.assertRaises(ValueError) as failure:
                policy.settings(answer)
            self.assertEqual(str(failure.exception), why)
        for model in [False, "", "-option", "z" * 65, "a b", "aé"]:
            with self.assertRaisesRegex(ValueError, "^model must be a model identifier of 1 to 64 characters$"):
                policy.settings({"model": model})
        answer = {"model": "a" * 64, "effort": "xhigh"}
        self.assertEqual(policy.settings(answer), answer)

    def test_guard_ownership_and_count(self):
        import stat
        from pathlib import Path
        from types import SimpleNamespace

        root = Path("/profile") / policy.PUSH_GUARD
        self.enterContext(patch.object(Path, "resolve", return_value=root))
        self.enterContext(patch.object(policy.os, "getuid", return_value=55))
        info = SimpleNamespace(st_mode=stat.S_IFDIR | 0o700, st_uid=55)
        self.enterContext(patch.object(policy.os, "stat", return_value=info))
        env = {"GIT_CONFIG_COUNT": "0001", "GIT_CONFIG_KEY_0": "old"}
        self.assertEqual(policy.push_guard(env, "/profile"), root / "git-hooks")
        self.assertEqual(env, {"GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "old",
                               "GIT_CONFIG_KEY_1": "core.hooksPath", "GIT_CONFIG_VALUE_1": str(root / "git-hooks")})
        for count in ("", "00000", "12x", "-1"):
            with self.assertRaises(ValueError) as failure:
                policy.push_guard({"GIT_CONFIG_COUNT": count}, "/profile")
            self.assertEqual(str(failure.exception), "GIT_CONFIG_COUNT is not a number: " + count)
        for info.st_uid, info.st_mode in [(54, stat.S_IFDIR | 0o700), (55, stat.S_IFDIR | 0o720),
                                          (55, stat.S_IFREG | 0o600)]:
            with self.assertRaises(ValueError) as failure:
                policy.push_guard({}, "/profile")
            self.assertEqual(str(failure.exception),
                             f"the push guard {root} must be a directory of this user's that no one else can change")
