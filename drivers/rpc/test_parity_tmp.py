"""Harness parity: every harness's wall writes the AI's own tmp and no shared temporary directory.

Owner's security sweep, 2026-11-30: tmp in every wall is a per-AI tmp, never /tmp, /private/tmp or the whole TMPDIR
parent (a stale scratchpad there held the person's keys, readable by every AI). Each harness the driver serves is
named below with the check of how its wall does it; a harness added to backends.BACKENDS with no check here fails
test_every_harness_has_a_check, so no harness is left out. The Claude driver's own half is
drivers/claude/test/unit/parity-tmp.test.ts.
"""

import json
import re
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import antigravity_account, grok_account, muse_account
from nexus_rpc.backends import BACKENDS
from nexus_rpc.codex_account import chat_command as codex_command
from nexus_rpc.driver import PROJECT_HARNESSES
from nexus_rpc.project_tools import shell_command

SHARED = ("/tmp", "/private/tmp", "/var/tmp", "/private/var/tmp", "/var/folders", "/private/var/folders")


def shared(path):
    return any(str(path) == s or str(path).startswith(s + "/") for s in SHARED)


def project_shell_writes_only_its_scratch(case):
    # Grok, Antigravity and Muse reach the shell through nexus's project_shell (PROJECT_HARNESSES).
    argv, env = shell_command("/wall", "/root", "/scratch/own", "touch /tmp/x")
    writes = [argv[i + 1] for i, a in enumerate(argv) if a == "--write"]
    case.assertEqual(writes, ["/root", "/scratch/own"])
    case.assertEqual(env["TMPDIR"], "/scratch/own")
    case.assertFalse([w for w in writes if shared(w)], writes)
    case.assertNotIn("--deny-sockets", argv)


def sandbox_profile_writes_only_the_accounts_own(profile):
    def check(case):
        # The vendor's process runs under its own sandbox-exec profile: writes name parameters (the account's data
        # and tmp), never a literal path, so no shared directory is writable.
        for line in re.findall(r"\(allow[^\n]*(?:\n    [^\n]*)*", profile):
            if "file-write" in line:
                case.assertNotRegex(line, r'\((?:literal|subpath) "/(?!dev/tty)|\(regex #"\^/(?!dev/ttys)')
    return check


def codex(case):
    with tempfile.TemporaryDirectory() as tmp, mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
            mock.patch.dict("os.environ", {"HOME": tmp}):
        home = Path(tmp).resolve()
        cwd = home / "work"
        own = cwd / ".git" / "nexus-codex-tmp"
        own.mkdir(parents=True)
        command = codex_command("/codex", home / "acct", str(cwd), limited=True, tmp_dir=str(own))
        profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
        written = re.findall(r'"([^"]+)"="write"', profile)
        case.assertIn(str(own), written)
        # The tree itself may be under /tmp (Linux): only a shared root as such is the failure.
        case.assertFalse([w for w in written if w in SHARED or Path(w).resolve().as_posix() in SHARED], written)
        for root in ("/tmp", "/private/tmp"):
            case.assertTrue(re.search(re.escape(json.dumps(str(Path(root).resolve()))) + r'="none"|"/private/tm\[p\]"="none"',
                                      profile), (root, profile))


def muse(case):
    sandbox_profile_writes_only_the_accounts_own(muse_account._SANDBOX)(case)
    command = muse_account._serve_command("/muse", Path(tempfile.mkdtemp()), "/work")
    case.assertIn("--disable-shell", command)
    case.assertIn("--disable-write", command)
    project_shell_writes_only_its_scratch(case)


def grok(case):
    sandbox_profile_writes_only_the_accounts_own(grok_account._SANDBOX)(case)
    project_shell_writes_only_its_scratch(case)


def antigravity(case):
    sandbox_profile_writes_only_the_accounts_own(antigravity_account._PROFILE)(case)
    project_shell_writes_only_its_scratch(case)


CHECKS = {"codex": codex, "muse": muse, "grok": grok, "antigravity": antigravity}


class ParityTmp(unittest.TestCase):
    def test_every_harness_has_a_check(self):
        self.assertEqual(set(CHECKS), set(BACKENDS), "a harness with no per-AI tmp check: add it to CHECKS")
        self.assertEqual(PROJECT_HARNESSES, {"antigravity", "grok", "muse"} & set(BACKENDS))

    def test_each_harness_writes_its_own_tmp_and_no_shared_one(self):
        for name in sorted(BACKENDS):
            with self.subTest(harness=name):
                CHECKS[name](self)

    def test_the_check_fails_for_a_shell_that_writes_a_shared_tmp(self):
        # The witness: the shell as it was before (a --write of /tmp) fails the check.
        real = shell_command

        def before(*args, **kw):
            argv, env = real(*args, **kw)
            at = argv.index("--")
            return [*argv[:at], "--write", "/tmp", *argv[at:]], env

        with mock.patch(__name__ + ".shell_command", before), self.assertRaises(AssertionError):
            project_shell_writes_only_its_scratch(self)


if __name__ == "__main__":
    unittest.main()
