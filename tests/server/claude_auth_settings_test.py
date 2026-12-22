"""The renewal's OAuth settings read from the installed Claude CLI (src/server/nexus-claude-auth oauth_settings and its
`settings` operation), on small made-up CLI files of both forms: the source text Claude Code held up to 2.1.337, and
the compiled form of 2.1.339 on, whose strings sit in a pool end to end with no delimiter. Never the real CLI: no
network, no real time, no credential, nothing outside a directory made in the test's working directory.

  python3 -I claude_auth_settings_test.py <nexus-claude-auth>
"""
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest

HELPER = Path(sys.argv.pop(1)).resolve()

# The production pair, public constants of the CLI (2.1.337's file and 2.1.339's both hold these).
URL = b"https://platform.claude.com/v1/oauth/token"
CLIENT = b"9d1c250a-e61b-44d9-88ed-5944d1962f5e"


def source_form(url=URL, client=CLIENT):
    """As 2.1.337 holds it: a local object, then the production object that begins with the production API base."""
    return (b"\0var l={BASE_API_URL:\"http://localhost:3000\",TOKEN_URL:\"http://localhost:3000/v1/oauth/token\","
            b"CLIENT_ID:\"22222222-2222-4222-8222-222222222222\"};var o={BASE_API_URL:\"https://api.anthropic.com\","
            b"CONSOLE_AUTHORIZE_URL:\"https://platform.claude.com/oauth/authorize\",TOKEN_URL:\"" + url + b"\","
            b"CLIENT_ID:\"" + client + b"\",DESIGN_CLIENT_ID:\"59637612-477b-4836-a601-b0589eda7704\"};\0")


def pooled_form(url=URL, client=CLIENT, extra=b""):
    """As 2.1.339 holds it: identifiers and values as separate strings, end to end in a pool with no delimiter, the
    neighbours 2.1.339 has around each value; no `{BASE_API_URL:"https://api.anthropic.com"` anywhere."""
    return (b"\x7fELF\0\0\0prefetched_same_message_onlyBASE_API_URLbnSCOPES_CLEARED_BYaccountUuidTOKEN_URLnativeHost"
            b"urn:ietf:params:oauth:grant-type:jwt-bearertengu_sorted_waterfall" + url + b"active_configThe account"
            b"/oauth/code/success%3Fapp%3Dclaude-code00000000-0000-4000-8000-00000000c4a9" + client +
            b"https://platform.claude.com/oauth/authorize/v1/mcp/{server_id}\0\0" + extra)


class Settings(unittest.TestCase):
    def setUp(self):
        # Inside the test's working directory (the build tree), never the system's temporary directory.
        self.temp = tempfile.TemporaryDirectory(dir=os.getcwd(), prefix=".claude-auth-settings-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.g = runpy.run_path(str(HELPER))["main"].__globals__

    def cli(self, name, data):
        path = self.root / name
        path.write_bytes(data)
        path.chmod(0o700)
        return path

    def read(self, data):
        s = self.g["oauth_settings"](self.cli("claude", data))
        return s.url, s.client_id

    def refused(self, data):
        with self.assertRaises(self.g["Refusal"]) as caught:
            self.g["oauth_settings"](self.cli("claude", data))
        self.assertEqual(caught.exception.code, 17)

    def test_the_source_text_form_is_read_from_its_object(self):
        self.assertEqual(self.read(source_form()), (URL.decode(), CLIENT.decode()))
        # The source text is the authority where it is there: its values are read, whatever they are, on Claude's hosts.
        other = b"00000000-1111-4222-8333-444444444444"
        self.assertEqual(self.read(source_form(client=other)), (URL.decode(), other.decode()))

    def test_the_pooled_form_gives_the_known_pair(self):
        # Claude Code 2.1.339 (2026-12-07): the anchor is gone, and before this read nexus refused it (exit 17), every
        # renewal failed, and the verified logins ran out.
        self.assertEqual(self.read(pooled_form()), (URL.decode(), CLIENT.decode()))
        # The values at the very ends of the file are whole too.
        self.assertEqual(self.read(URL + b"\0" + CLIENT), (URL.decode(), CLIENT.decode()))

    def test_the_pooled_form_is_refused_when_a_value_is_absent(self):
        self.refused(pooled_form(url=b"tengu"))
        self.refused(pooled_form(client=b"tengu"))
        self.refused(b"")

    def test_the_pooled_form_is_refused_when_a_value_changed(self):
        self.refused(pooled_form(url=b"https://platform.claude.com/v2/oauth/token"))
        self.refused(pooled_form(url=b"https://evil.example/v1/oauth/token"))
        self.refused(pooled_form(client=b"9d1c250a-e61b-44d9-88ed-5944d1962f5f"))

    def test_the_pooled_form_is_read_whatever_string_is_beside_a_value(self):
        # Claude Code 2.1.353 (2026-12-21): the pool's string after the token URL became `/active_config`, which nexus
        # took for a longer URL and refused, so every renewal failed. A neighbour's bytes say nothing of the value.
        for after in (b"/", b"/v1/x", b"?x=1", b"#a", b"-a"):
            with self.subTest(after=after):
                self.assertEqual(self.read(pooled_form(url=URL + after)), (URL.decode(), CLIENT.decode()))
                self.assertEqual(self.read(pooled_form(client=CLIENT + after)), (URL.decode(), CLIENT.decode()))
        self.assertEqual(self.read(pooled_form(client=b"--" + CLIENT)), (URL.decode(), CLIENT.decode()))

    def test_the_pooled_form_is_refused_when_a_value_is_there_twice(self):
        self.refused(pooled_form(extra=URL))
        self.refused(pooled_form(extra=CLIENT))

    def test_source_text_whose_production_object_changed_is_refused_not_read_as_pooled(self):
        # A CLI that still holds source text but changed its production object (another base, endpoint and id), with
        # one stray copy of the old URL and the old id elsewhere: no anchor, but it is not the pooled form. Taking the
        # stale pair would pass --check on a version renewal fails on (the cold reader's case on PR 1158).
        changed = (b"var o={BASE_API_URL:\"https://api.anthropic.com/\",TOKEN_URL:\"https://platform.claude.com/v2/oauth/"
                   b"token\",CLIENT_ID:\"00000000-1111-4222-8333-444444444444\"};var stale=[\"" + URL + b"\",\"" +
                   CLIENT + b"\"];")
        self.refused(changed)

    def test_a_pooled_file_holding_a_source_text_key_is_refused(self):
        self.refused(pooled_form(extra=b"x={CLIENT_ID:\"y\"}"))
        self.refused(pooled_form(extra=b"x={TOKEN_URL:\"y\"}"))

    def test_the_source_text_form_still_refuses_what_it_refused(self):
        # Two production objects, a token endpoint off Claude's hosts, an object with no client id: refused as before,
        # never handed to the pool read, though the known pair is in the file.
        self.refused(source_form() + source_form())
        self.refused(source_form(url=b"https://evil.example/v1/oauth/token") + pooled_form())
        self.refused(b"{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"" + URL + b"\"}" + pooled_form())

    def test_a_missing_or_unreadable_cli_is_refused(self):
        with self.assertRaises(self.g["Refusal"]) as caught:
            self.g["oauth_settings"](self.root / "missing")
        self.assertEqual(caught.exception.code, 17)
        with self.assertRaises(self.g["Refusal"]) as caught:
            self.g["oauth_settings"](self.root)
        self.assertEqual(caught.exception.code, 17)

    def test_the_settings_operation(self):
        # The driver's --check runs it for a verified account (the harness updater's check before and after an
        # install): no account directory, no email, nothing printed; 0 or 17.
        for name, data, code in (("source", source_form(), 0), ("pooled", pooled_form(), 0),
                                 ("changed", pooled_form(client=b"tengu"), 17), ("twice", pooled_form(extra=URL), 17)):
            with self.subTest(name=name):
                out = subprocess.run([str(HELPER), "settings", "--claude", str(self.cli(name, data))],
                                     capture_output=True, timeout=30, cwd=self.root, env={"PATH": "/usr/bin:/bin"})
                self.assertEqual((out.returncode, out.stdout, out.stderr), (code, b"", b""))
        # The other operations still need an account directory.
        out = subprocess.run([str(HELPER), "access", "--claude", str(self.cli("source", source_form())),
                              "--email", "work@example.test"], capture_output=True, timeout=30, cwd=self.root,
                             env={"PATH": "/usr/bin:/bin"})
        self.assertEqual(out.returncode, 2)
        self.assertIn(b"--account-dir is required for access", out.stderr)


if __name__ == "__main__":
    unittest.main()
