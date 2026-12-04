"""Unit tests of reach.py: a harness's "authentication required" told from a network that is not there. No network,
no real time: the probe is a stand-in, and log files are dated by the test."""

import asyncio
import os
import tempfile
import unittest
from pathlib import Path

from nexus_rpc import reach
from nexus_rpc.backends import Failure

async def _no_network(host, port=443, timeout=3.0):
    raise AssertionError("a unit test reached for the network")


reach.probe = _no_network   # every probe here is the test's own

LINE = ("W1203 10:23:05.569975     246 keyring.go:74] keyringAuth: token validation failed due to network error (token "
        "may still be valid): Post \"https://oauth2.googleapis.com/token\": dial tcp: lookup oauth2.googleapis.com: no "
        "such host")


def up(host):
    async def answer():
        return None
    return answer()


def down(why):
    async def probe(host):
        return why
    return probe


def refusal(ambiguous=True, code="no-credential"):
    exc = Failure("The harness refused session/new: Authentication required", code, revoked=code == "no-credential")
    exc.ambiguous = ambiguous
    return exc


class Rpc:
    def __init__(self, stderr="", started=0.0):
        self.tail = reach.Tail()
        self.tail.lines.extend(stderr.splitlines())
        self.started = started


def run(coro):
    return asyncio.run(coro)


class Signs(unittest.TestCase):
    def test_network_words_are_signs(self):
        self.assertEqual(reach.sign(LINE), "the harness says its token may still be valid")
        self.assertEqual(reach.sign("getaddrinfo ENOTFOUND auth.openai.com"), "no DNS answer")
        self.assertEqual(reach.sign("error trying to connect: dns error: failed to lookup address"), "no DNS answer")
        self.assertEqual(reach.sign("connect ECONNREFUSED 1.2.3.4:443"), "connection refused")
        self.assertEqual(reach.sign("dial tcp: connect: network is unreachable"), "the network is unreachable")

    def test_a_refusal_alone_is_no_sign(self):
        for text in ("", "Authentication required", "invalid_grant", "The harness refused session/new: Unauthorized"):
            self.assertIsNone(reach.sign(text))


class Cut(unittest.TestCase):
    def test_every_harness_has_a_provider(self):
        self.assertEqual(set(reach.PROVIDERS), {"antigravity", "codex", "grok", "muse"})

    def test_a_sign_in_the_refusal_or_stderr_or_a_silent_host(self):
        self.assertEqual(run(reach.cut("codex", said="getaddrinfo ENOTFOUND", connect=up)),
                         ("OpenAI", "auth.openai.com: no DNS answer"))
        self.assertEqual(run(reach.cut("antigravity", stderr=LINE, connect=up)),
                         ("Google", "oauth2.googleapis.com: the harness says its token may still be valid"))
        self.assertEqual(run(reach.cut("grok", connect=down("connection refused"))),
                         ("xAI", "auth.x.ai: connection refused"))

    def test_nothing_says_network_and_the_host_answers(self):
        self.assertIsNone(run(reach.cut("muse", said="Authentication required", connect=up)))
        self.assertIsNone(run(reach.cut("claude-or-unknown", said=LINE, connect=up)))

    def test_the_harness_log_since_the_start_only(self):
        with tempfile.TemporaryDirectory() as home:
            logs = Path(home, reach.LOGS["antigravity"])
            logs.mkdir(parents=True)
            old, new = logs / "agy.1.log", logs / "agy.2.log"
            old.write_text(LINE + "\n")
            os.utime(old, (1000, 1000))
            new.write_text("I1203 started\n")
            os.utime(new, (2000, 2000))
            # Written before this start: an old network error is no cause now.
            self.assertIsNone(run(reach.cut("antigravity", home=home, since=1500, connect=up)))
            new.write_text("I1203 started\n" + LINE + "\n")
            os.utime(new, (2000, 2000))
            self.assertEqual(run(reach.cut("antigravity", home=home, since=1500, connect=up))[0], "Google")


class RefusalCut(unittest.TestCase):
    def test_only_an_ambiguous_refusal_is_questioned(self):
        rpc = Rpc(stderr=LINE)
        self.assertEqual(run(reach.refusal_cut("antigravity", refusal(), rpc, None))[0], "Google")
        # A provider's own answer (no subscription, signed out) is believed; nor is any other failure questioned.
        self.assertIsNone(run(reach.refusal_cut("antigravity", refusal(ambiguous=False), rpc, None)))
        self.assertIsNone(run(reach.refusal_cut("antigravity", refusal(code="harness"), rpc, None)))

    def test_the_refusals_data_is_read(self):
        exc = refusal()
        exc.detail = '{"cause": "dial tcp: lookup auth.x.ai: no such host"}'
        self.assertEqual(run(reach.refusal_cut("grok", exc, None, None)), ("xAI", "auth.x.ai: no DNS answer"))

    def test_the_words_say_the_login_is_kept(self):
        text = reach.unreachable_text("Google", "oauth2.googleapis.com: no DNS answer")
        self.assertTrue(text.startswith("Can't reach Google (oauth2.googleapis.com: no DNS answer)"))
        self.assertIn("It is kept", text)


if __name__ == "__main__":
    unittest.main()
