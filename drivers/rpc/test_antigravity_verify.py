"""Antigravity's account verification (Google's 403 PERMISSION_DENIED, reason VALIDATION_REQUIRED; Emma's turns on
2026-12-09, each answered "⚠ Verification Required" and nothing else) and the TLS trust of the drivers' own HTTPS.

The recorded answer is fixtures/antigravity-validation-required.json, its one-time sign-in link redacted. The link goes
to the person's tab as the turn's text and nowhere else: never in the error's cause or fix (the server's log, `who`),
never on the driver's stderr (the server's log), never in an exception's text. No test reaches the network."""
import asyncio
import io
import json
import os
import ssl
import sys
import unittest
import urllib.error
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_driver  # noqa: E402
from nexus_rpc import antigravity_account, backends, driver, harness_fetch, tls, usage  # noqa: E402

FIXTURE = Path(__file__).resolve().parent / "fixtures" / "antigravity-validation-required.json"
RECORDED = json.loads(FIXTURE.read_text())
BODY = RECORDED["cloud_code_403"]
LINK = BODY["error"]["details"][0]["metadata"]["validation_url"]
LEARN = BODY["error"]["details"][0]["metadata"]["validation_learn_more_url"]
SESSION = "provider-session"


def scenario(chunks):
    return {"events": [{"method": "session/update", "params": {"sessionId": SESSION, "update": {
        "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}}} for chunk in chunks],
        "response": {"result": RECORDED["acp_prompt_result"]}}


class ValidationDetails(unittest.TestCase):
    def test_the_recorded_403_gives_its_link_and_words(self):
        found = antigravity_account.validation_details(json.dumps(BODY))
        self.assertEqual(found, {"url": LINK, "link_text": "Verify your account",
                                 "message": "Verify your account to continue.", "learn_more_url": LEARN,
                                 "learn_more_text": "Learn more"})
        # The parsed object, with or without its outer "error", reads the same.
        self.assertEqual(antigravity_account.validation_details(BODY["error"]), found)

    def test_the_help_links_stand_in_for_missing_metadata(self):
        body = json.loads(json.dumps(BODY))
        del body["error"]["details"][0]["metadata"]["validation_url"]
        del body["error"]["details"][0]["metadata"]["validation_learn_more_url"]
        found = antigravity_account.validation_details(body)
        self.assertEqual((found["url"], found["learn_more_url"]), (LINK, LEARN))

    def test_other_403s_are_not_verification(self):
        for body in ({"error": {"code": 403, "message": "Forbidden", "status": "PERMISSION_DENIED"}},
                     {"error": {"code": 403, "details": [{"reason": "ACCESS_TOKEN_SCOPE_INSUFFICIENT"}]}},
                     "not json", b"", None):
            self.assertIsNone(antigravity_account.validation_details(body), body)

    def test_only_https_google_links_are_kept(self):
        link = antigravity_account._google_link
        self.assertEqual(link(LINK), LINK)
        self.assertEqual(link("https://google.com/x"), "https://google.com/x")
        for bad in ("http://accounts.google.com/x", "https://accounts.google.com.evil.example/x",
                    "https://evil.example/?u=https://accounts.google.com/", "https://evilgoogle.com/x",
                    "https://accounts.google.com/x y", "https://accounts.google.com/x\n", "javascript:alert(1)",
                    "https://user@evil.example/", "https://accounts.google.com/" + "a" * 5000, None, 7):
            self.assertIsNone(link(bad), bad)
        # Brackets that would end a Markdown link are escaped, never let through.
        self.assertEqual(link("https://accounts.google.com/a(b)"), "https://accounts.google.com/a%28b%29")


class CloudCode403(unittest.TestCase):
    def refused(self, body, code=403):
        err = urllib.error.HTTPError("https://cloudcode-pa.googleapis.com/x", code, "Forbidden", {},
                                     io.BytesIO(json.dumps(body).encode()))
        seen = {}

        def urlopen(req, timeout=None, context=None):
            seen["context"] = context
            raise err
        with mock.patch.object(antigravity_account.urllib.request, "urlopen", urlopen):
            with self.assertRaises(antigravity_account.QuotaUnauthorized) as caught:
                antigravity_account._cloudcode_post("/v1internal:retrieveUserQuota", "tok", {})
        return caught.exception, seen

    def test_validation_required_is_its_own_refusal_and_its_text_names_no_link(self):
        exc, seen = self.refused(BODY)
        self.assertIsInstance(exc, antigravity_account.ValidationRequired)
        self.assertEqual(exc.details["url"], LINK)
        self.assertNotIn("google.com/", str(exc))
        self.assertNotIn("REDACTED", repr(exc.args))
        # The request was verified against the drivers' trust, never an unverified context.
        self.assertIs(seen["context"], tls.context())
        self.assertEqual(seen["context"].verify_mode, ssl.CERT_REQUIRED)

    def test_another_403_stays_a_refused_login(self):
        exc, _ = self.refused({"error": {"code": 403, "message": "nope"}})
        self.assertNotIsInstance(exc, antigravity_account.ValidationRequired)

    def test_the_usage_lookup_says_why_without_the_link(self):
        exc = antigravity_account.ValidationRequired(antigravity_account.validation_details(BODY))
        said = usage._cause(exc)
        self.assertIn("verified", said)
        self.assertNotIn("google.com/", said)


class VerificationNotice(unittest.TestCase):
    def test_agys_notice_is_the_accounts_state(self):
        for said in ("⚠ Verification Required", "⚠️  Verification required.\n",
                     "⚠ Verify your account to continue."):
            self.assertTrue(backends.verification_notice("antigravity", said), said)
        for harness, said in (("antigravity", "Verification Required"), ("grok", "⚠ Verification Required"),
                              ("antigravity", "⚠ Verification of the build passed."),
                              ("antigravity", "The ⚠ Verification Required notice"),
                              ("antigravity", "⚠ Verification Required" + "x" * 5000)):
            self.assertFalse(backends.verification_notice(harness, said), said)

    def test_split_chunks_are_held_until_whole(self):
        for partial in ("⚠ ", "⚠ Verif", "⚠ Verification Required", "⚠ Verify your acc"):
            self.assertTrue(backends._may_be_antigravity_notice(partial), partial)
        self.assertFalse(backends._may_be_antigravity_notice("⚠ Warning: foo"))

    def test_the_text_carries_the_link_and_what_to_do(self):
        details = antigravity_account.validation_details(BODY)
        said = backends.verification_text(details, "antigravity-2")
        self.assertIn(f"[Verify your account]({LINK})", said)
        self.assertIn(f"[Learn more]({LEARN})", said)
        self.assertIn("antigravity-2", said)
        self.assertIn("send your message again", said)
        without = backends.verification_text(None)
        self.assertNotIn("](", without)
        self.assertIn("send your message again", without)

    def test_the_failure_names_no_link(self):
        failure = backends.account_verification(antigravity_account.validation_details(BODY))
        self.assertEqual(failure.code, "account-verification")
        for words in (str(failure), failure.fix):
            self.assertNotIn("google.com/", words)

    def test_an_rpc_error_that_says_validation_required_is_one_too(self):
        failure = backends.Failure("The harness refused session/prompt: Verify your account to continue.")
        failure.rpc_error = {"code": -32603, "message": "Verify your account to continue.", "data": BODY}
        self.assertEqual(backends._error_wants_verification(failure)["url"], LINK)
        bare = backends.Failure("The harness refused session/prompt: PERMISSION_DENIED (code 403): VALIDATION_REQUIRED")
        self.assertEqual(backends._error_wants_verification(bare), {})
        self.assertIsNone(backends._error_wants_verification(backends.Failure("The harness refused session/prompt.")))


class TellVerification(unittest.TestCase):
    def turn(self):
        args = SimpleNamespace(model="", effort="", cwd=".", bus_status=False, native_bus=False, bus_sender=None,
                               account="antigravity-2")
        turn = driver.Turn(args, "hi", 1)
        turn.harness = "antigravity"
        turn.account_home = "/nonexistent-home"
        return turn

    def test_the_quota_read_keeps_the_link_for_the_window(self):
        turn = self.turn()

        def refused(*a, **k):
            raise antigravity_account.ValidationRequired(antigravity_account.validation_details(BODY))
        emitted = []
        with mock.patch.object(antigravity_account, "read_oauth_token", lambda home: ("tok", False)), \
                mock.patch.object(antigravity_account, "fetch_cloud_code_quota", refused), \
                mock.patch.object(driver, "emit", lambda kind, **f: emitted.append({"kind": kind, **f})):
            asyncio.run(backends.tell_verification(turn, backends.account_verification()))
        self.assertEqual(turn.verification["url"], LINK)
        said = "".join(e.get("delta", "") for e in emitted if e["kind"] == "text")
        self.assertIn(f"[Verify your account]({LINK})", said)
        self.assertEqual(emitted[-1]["kind"], "text-end")


class DriverTurn(unittest.TestCase):
    """The whole turn through the driver and a fake agy: the reply notice, then Cloud Code's recorded 403."""
    driver = test_driver.Protocol.driver
    reply = test_driver.Protocol.reply
    read = staticmethod(test_driver.Protocol.read)
    send = staticmethod(test_driver.Protocol.send)

    def run_turn(self, env):
        with mock.patch.dict(os.environ, env), self.driver("antigravity") as (p, home):
            (home / "prompt-errors.json").write_text(json.dumps(scenario(RECORDED["acp_reply_chunks"])))
            events = self.reply(p, 1)
            p.stdin.close()
            p.wait(timeout=5)
            stderr = p.stderr.read()
        return events, stderr

    def assert_verification(self, events, stderr, link):
        errors = [e for e in events if e["kind"] == "error"]
        self.assertEqual([e["code"] for e in errors], ["account-verification"], events)
        self.assertEqual(events[-1]["kind"], "done")
        self.assertEqual(events[-1]["outcome"], "error")
        said = "".join(e.get("delta", "") for e in events if e["kind"] == "text")
        # agy's bare notice is never shown as the AI's words; the explanation is.
        self.assertNotIn("Verification Required", said)
        self.assertIn("to be verified", said)
        self.assertIn("send your message again", said)
        if link:
            self.assertIn(f"[Verify your account]({LINK})", said)
        else:
            self.assertNotIn("accounts.google.com/v3", said)
        for e in errors:
            self.assertNotIn("google.com/", json.dumps(e))
        self.assertNotIn("REDACTED_ONE_TIME_TOKEN", stderr)
        self.assertNotIn("google.com/v3", stderr)

    def test_the_link_is_shown_in_the_tab_and_logged_nowhere(self):
        events, stderr = self.run_turn({"NEXUS_TEST_CLOUD_CODE_403": str(FIXTURE)})
        self.assert_verification(events, stderr, link=True)

    def test_without_a_link_the_person_is_still_told_what_to_do(self):
        events, stderr = self.run_turn({})
        self.assert_verification(events, stderr, link=False)


class Trust(unittest.TestCase):
    def test_the_context_always_verifies(self):
        ctx = tls.context()
        self.assertEqual(ctx.verify_mode, ssl.CERT_REQUIRED)
        self.assertTrue(ctx.check_hostname)
        self.assertIs(tls.context(), ctx)

    def test_pythons_own_trust_is_used_when_it_has_one(self):
        asked = []
        with mock.patch.object(tls, "_has_roots", lambda ctx: True):
            ctx = tls.make_context(certifi_bundle=lambda: asked.append("certifi"),
                                   mac_roots=lambda: asked.append("mac"))
        self.assertEqual(asked, [])
        self.assertEqual(ctx.verify_mode, ssl.CERT_REQUIRED)

    def test_without_its_own_trust_certifi_then_the_macos_roots(self):
        loaded = []

        class Recorder(ssl.SSLContext):
            def load_verify_locations(self, cafile=None, capath=None, cadata=None):
                loaded.append(("cafile", cafile) if cafile else ("cadata", cadata[:27]))

        def recorder(purpose=ssl.Purpose.SERVER_AUTH):
            ctx = Recorder(ssl.PROTOCOL_TLS_CLIENT)
            return ctx
        pem = "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n"
        with mock.patch.object(tls, "_has_roots", lambda ctx: False), \
                mock.patch.object(tls.ssl, "create_default_context", recorder):
            ctx = tls.make_context(certifi_bundle=lambda: "/certifi/cacert.pem", mac_roots=lambda: pem)
            self.assertEqual(loaded, [("cafile", "/certifi/cacert.pem")])
            loaded.clear()
            ctx = tls.make_context(platform="darwin", certifi_bundle=lambda: None, mac_roots=lambda: pem)
            self.assertEqual(loaded, [("cadata", "-----BEGIN CERTIFICATE-----")])
            loaded.clear()
            # Nothing to load anywhere: the context stays verifying, never CERT_NONE.
            ctx = tls.make_context(platform="linux", certifi_bundle=lambda: None, mac_roots=lambda: pem)
            self.assertEqual(loaded, [])
        self.assertEqual(ctx.verify_mode, ssl.CERT_REQUIRED)
        self.assertTrue(ctx.check_hostname)

    @unittest.skipUnless(sys.platform == "darwin", "the macOS system roots")
    def test_the_macos_system_roots_load(self):
        pem = tls._mac_roots()
        self.assertIsNotNone(pem)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.load_verify_locations(cadata=pem)
        self.assertGreater(ctx.cert_store_stats()["x509_ca"], 10)

    def test_the_vendor_fetch_verifies_too(self):
        seen = {}

        class Answer(io.BytesIO):
            def __enter__(self):
                return self

            def __exit__(self, *a):
                return False

        def urlopen(url, timeout=None, context=None):
            seen["context"] = context
            return Answer(b"ok")
        with mock.patch.object(harness_fetch.urllib.request, "urlopen", urlopen):
            self.assertEqual(harness_fetch.get("https://example.invalid/x"), b"ok")
        self.assertIs(seen["context"], tls.context())

    def test_no_driver_source_turns_verification_off(self):
        root = Path(__file__).resolve().parent / "nexus_rpc"
        for source in root.glob("*.py"):
            text = source.read_text()
            for bad in ("CERT_NONE", "_create_unverified_context", "check_hostname = False", "verify=False"):
                self.assertNotIn(bad, text, f"{source.name}: {bad}")


if __name__ == "__main__":
    unittest.main()
