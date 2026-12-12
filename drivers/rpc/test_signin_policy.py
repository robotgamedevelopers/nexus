"""The sign-in table must preserve each enrollment and catalog route without launching a vendor."""

import json
import tomllib
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from nexus_rpc import enroll, refresh_catalog, signin


class SignInPolicy(unittest.TestCase):
    def test_package_includes_the_table(self):
        config = tomllib.loads(Path(__file__).with_name("pyproject.toml").read_text())
        self.assertIn("signin.json", config["tool"]["setuptools"]["package-data"]["nexus_rpc"])

    def test_enrollment_handoffs(self):
        self.assertEqual(set(enroll.PROVIDERS), {"codex", "grok", "muse", "antigravity"})
        self.assertEqual(enroll.DEVICE_PAGE, {"grok", "muse"})
        self.assertEqual(enroll.PASTE_CODE, {"antigravity"})
        for provider, label, url, device, opens in (
            ("codex", "Codex", "https://auth.openai.com/oauth/authorize", False, True),
            ("codex", "Codex", "https://auth.openai.com/codex/device", True, False),
            ("grok", "Grok", "https://accounts.x.ai/device", False, False),
            ("muse", "Muse", "https://auth.meta.com/oauth/device/", False, False),
            ("antigravity", "Antigravity", "https://accounts.google.com/o/oauth2/auth", False, False),
        ):
            with self.subTest(provider=provider, device=device):
                self.assertEqual(enroll.link_from(url, provider, device), url)
                for other in set(enroll.PROVIDERS) - {provider}:
                    self.assertEqual(enroll.link_from(url, other), "")
                # Render the helper's browser page in memory. A pasted code has no local page.
                if provider in enroll.PASTE_CODE:
                    continue
                request = Mock(path="/test")
                request.server.configure_mock(route="/test", session="claimed", csrf="test", csp_nonce="test")
                request.server.login.configure_mock(provider=provider, account="sample", device=device)
                enroll.Handler.do_GET(request)
                page = request.reply.call_args.args[1].decode()
                self.assertIn(f"<h1>Sign in to {label}</h1>", page)
                self.assertIn(f"if ({json.dumps(opens)} && !s.code && !offeredLink)", page)

    def test_catalog_modes(self):
        self.assertEqual(set(refresh_catalog.SIGNED_IN), {"grok", "antigravity"})
        self.assertEqual({name for name, row in signin.SIGN_IN.items() if row.device_path}, {"codex"})
        for provider in enroll.PROVIDERS:
            with self.subTest(provider=provider), patch.object(refresh_catalog, "account_catalog", Mock()) as call, \
                    patch.object(refresh_catalog.asyncio, "run") as run:
                refresh_catalog.after_login(provider, "binary", "home")
                if provider == "codex":
                    call.assert_not_called()
                    run.assert_not_called()
                else:
                    call.assert_called_once_with(provider, "binary", "home")
                    run.assert_called_once_with(call.return_value)

    def test_catalog_argv_before_any_process_is_started(self):
        class Stop(Exception):
            pass

        for name, args in (
            ("codex", ["app-server"]),
            ("claude", ["--print", "--verbose", "--input-format", "stream-json", "--output-format", "stream-json"]),
            ("muse", ["serve", "--provider", "meta"]),
        ):
            with self.subTest(name=name), patch.object(refresh_catalog.tempfile, "TemporaryDirectory"), \
                    patch.object(refresh_catalog.asyncio, "create_subprocess_exec", side_effect=Stop) as launch:
                # No event loop. The asynchronous stub raises on the first await.
                with self.assertRaises(Stop):
                    refresh_catalog.refresh(name, "binary").send(None)
                self.assertEqual(launch.await_args.args, ("binary", *args))

    def test_a_broken_table_never_selects_a_fallback(self):
        for name, change in (
            ("codex", {"device_path": ""}),
            ("grok", {"flow": "external"}),
            ("antigravity", {"label": "<html>"}),
            ("claude", {"flow": "browser"}),
            ("muse", {"catalog": "unknown"}),
            ("muse", {"after_login": "false"}),
        ):
            with self.subTest(name=name, change=change), self.assertRaises(ValueError):
                rows = json.loads(Path(signin.__file__).with_name("signin.json").read_text())
                rows[name].update(change)
                signin._read(rows)
