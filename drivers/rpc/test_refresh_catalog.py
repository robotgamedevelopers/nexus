"""refresh_catalog's command line, for every harness: the offline fake harness (fake_harness.py) answers it."""

import asyncio
import contextlib
import io
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import account_runtime, antigravity_account, backends, catalog, grok_account, refresh_catalog

HERE = Path(__file__).resolve().parent


class RefreshCatalog(unittest.TestCase):
    @contextlib.contextmanager
    def account(self, provider, *, signed_in=True):
        """A server home with one account of the provider, and the fake harness as its program."""
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            account = root / ".nexus/server/harness" / provider / "sample"
            account.mkdir(parents=True, mode=0o700)
            for parent in account.parents:
                if parent == root:
                    break
                parent.chmod(0o755)
            fake = root / provider
            fake.write_text("#!" + sys.executable + "\n" + (HERE / "fake_harness.py").read_text())
            fake.chmod(0o700)

            def command(binary, home, cwd, **kwargs):
                # The vendor's own launch line is the driver tests' (test_driver.run_fixture): the fake takes no flags.
                (home / "room").mkdir(mode=0o700, exist_ok=True)
                return [str(binary)]

            with mock.patch.dict(os.environ, {"HOME": str(root)}), \
                    mock.patch.object(grok_account, "chat_command", command), \
                    mock.patch.object(antigravity_account, "chat_command", command):
                if signed_in:
                    account_runtime.store_receipt(account, provider)
                yield root, account, fake

    def test_catalog_refresh_triggers(self):
        # The same clock and session starts as drivers/claude/test/unit/catalog-cases.test.ts.
        corpus = json.loads((HERE.parents[1] / "tests/driver/catalog_cases.json").read_text())

        async def exercise(provider, spec, root):
            observed = provider in ("grok", "antigravity")
            models = catalog.model_catalog([("original", [], True)])
            fetch = mock.AsyncMock(return_value=models)

            async def start(account, captured):
                return await catalog.session_catalog(provider, account, None if observed else fetch, directory=root,
                                                     observed=models if observed else None, captured=captured)

            with mock.patch.object(catalog.time, "time", return_value=100) as clock:
                await start("one", "")
                account = "two" if spec.get("otherAccount") else "one"
                path = catalog.account_path(provider, account, root)
                if spec.get("oldFormat"):
                    entry = json.loads(path.read_text())
                    entry.pop("format", None)
                    path.write_text(json.dumps(entry))
                clock.return_value += spec["age"]
                marker = root / "refresh-generation"
                if spec.get("update") == "before":
                    marker.write_text("next")
                captured = catalog.generation(root)
                if spec.get("update") == "during":
                    marker.write_text("next")
                if spec.get("failed"):
                    fetch.return_value = None
                    models = {}
                for _ in range(spec.get("sessions", 1)):
                    self.assertEqual(await start(account, captured), "original")
                self.assertEqual(json.loads(path.read_text())["checked"], clock.return_value if spec["refresh"] else 100)
                self.assertEqual(fetch.await_count, 0 if observed else 1 + (spec.get("failed") or spec["refresh"]))

        for provider in ("codex", "muse", "grok", "antigravity"):
            for spec in corpus["cases"]:
                with self.subTest(provider=provider, case=spec["name"]), tempfile.TemporaryDirectory() as tmp:
                    asyncio.run(exercise(provider, spec, Path(tmp)))

    def test_update_during_initialize_cannot_publish_a_catalog(self):
        class AfterCatalog(Exception):
            pass

        async def exercise(provider, root):
            async def call(method, _params, **_kwargs):
                if method == "initialize":
                    (root / "refresh-generation").write_text("next")
                    return {"agentCapabilities": {"promptCapabilities": {"embeddedContext": True},
                            "_meta": {"antigravity": {"systemPrompt": {"append": True}}}}, "authMethods": []}
                if method == "account/read":
                    return {"account": {"type": "chatgpt", "planType": "plus"}}
                if method == "session/new":
                    return {"sessionId": "session", "models": {"availableModels": [{"modelId": "stale"}]},
                            "_meta": {"antigravity": {"tier": {"name": "Google AI Pro"}}}}
                if method == "_x.ai/billing":
                    return {"subscription_tier": "SuperGrok"}
                if method == "account/rateLimits/read":
                    raise AfterCatalog()
                self.fail(f"unexpected RPC {method}")

            rpc = mock.Mock(call=call, notify=mock.AsyncMock(), _acp_default_efforts=None)
            turn = mock.Mock(harness=provider, account="one", account_home=root, model=None, resume=None,
                             project_socket=None, cwd=str(root), instructions="")
            turn.provider.subscription_tier = mock.AsyncMock(side_effect=AfterCatalog)
            startup = getattr(backends, provider, backends.acp)
            # End each start at the first step after catalog selection, before it can open a prompt.
            with mock.patch.dict(os.environ, {"NEXUS_CATALOG_DIR": str(root)}), \
                    mock.patch.object(catalog.time, "time", return_value=100), \
                    mock.patch.object(backends, "session_catalog", wraps=catalog.session_catalog) as discover, \
                    mock.patch("nexus_rpc.codex_account.personal_email", return_value=None), \
                    mock.patch.object(backends, "antigravity_quota", mock.AsyncMock()), \
                    mock.patch.object(backends, "serve_project_methods"), \
                    mock.patch.object(backends, "account_efforts", mock.AsyncMock(return_value=({}, []))), \
                    mock.patch.object(backends, "acp_select", mock.AsyncMock(side_effect=AfterCatalog)):
                with self.assertRaises(AfterCatalog):
                    await startup(rpc, turn)
                discover.assert_awaited_once()
                self.assertEqual(discover.await_args.kwargs["captured"], "")
                self.assertFalse(catalog.account_path(provider, "one", root).exists())
                self.assertFalse((root / (provider + ".json")).exists())

        for provider in ("codex", "muse", "grok", "antigravity"):
            with self.subTest(provider=provider), tempfile.TemporaryDirectory() as tmp:
                asyncio.run(exercise(provider, Path(tmp)))

    def test_format_bump_refreshes_only_the_changed_provider(self):
        async def exercise(root):
            fetch = mock.AsyncMock(return_value=catalog.model_catalog([("same", [], True)]))

            async def start(provider):
                await catalog.session_catalog(provider, "one", fetch, captured="", directory=root)

            with mock.patch.object(catalog.time, "time", return_value=100):
                await start("codex")
                await start("muse")
                with mock.patch.dict(catalog.CATALOG_FORMAT, {"muse": catalog.CATALOG_FORMAT["muse"] + 1}):
                    await start("codex")
                    self.assertEqual(fetch.await_count, 2)
                    await start("muse")
                    self.assertEqual(fetch.await_count, 3)

        with tempfile.TemporaryDirectory() as tmp:
            asyncio.run(exercise(Path(tmp)))

    def test_manual_refresh_refuses_an_update_during_initialize(self):
        # Both paths have a last good picker. Neither can count it as the requested write.
        for provider in ("grok", "codex"):
            with self.subTest(provider=provider), self.account(provider) as (root, home, fake):
                directory = root / "catalogs"
                catalog.save(provider, [("old", [], True)], directory=directory)
                path = directory / (provider + ".json")
                before = path.read_bytes()
                cache = catalog.account_path(provider, home.name, directory)
                catalog.write_json(cache, before.decode())
                args = [provider, str(fake), "--catalog-dir", str(directory)]
                if provider == "grok":
                    args.extend(["--account", home.name])

                async def call(method, _params):
                    if method == "initialize":
                        (directory / "refresh-generation").write_text("changed")
                        return {}
                    if method == "session/new":
                        return {"models": {"availableModels": [{"modelId": "stale"}]}}
                    if method == "model/list":
                        return {"data": [{"id": "stale"}]}
                    self.fail(f"unexpected RPC {method}")

                proc = mock.Mock(returncode=0, wait=mock.AsyncMock())
                rpc = mock.Mock(call=call, notify=mock.AsyncMock(), _acp_default_efforts=None)
                with mock.patch.object(catalog.time, "time", return_value=100), \
                        mock.patch.object(asyncio, "create_subprocess_exec", mock.AsyncMock(return_value=proc)), \
                        mock.patch.object(refresh_catalog, "Rpc", return_value=rpc), \
                        contextlib.redirect_stdout(io.StringIO()) as out, self.assertRaises(SystemExit) as raised:
                    refresh_catalog.main(args)
                self.assertIn("No catalog was written", str(raised.exception))
                self.assertEqual(out.getvalue(), "")
                self.assertEqual(path.read_bytes(), before)
                self.assertEqual(cache.read_bytes(), before)

    def test_model_list_is_daily_per_account_and_generation(self):
        async def exercise(provider, root):
            rows = ([{"id": "original"}] if provider == "codex" else [{"modelId": "original"}])
            page = {"data" if provider == "codex" else "models": rows}
            rpc = mock.Mock(call=mock.AsyncMock(return_value=page))
            directory = root / provider
            with mock.patch.dict(os.environ, {"NEXUS_CATALOG_DIR": str(directory)}), \
                    mock.patch.object(catalog.time, "time", return_value=100) as clock:
                def get(account="one"):
                    return backends.refresh_choices(rpc, provider, account, catalog.generation())

                self.assertEqual(await asyncio.gather(get(), get()), ["original", "original"])
                self.assertEqual(rpc.call.await_count, 1)
                await get("two")
                clock.return_value += 86399
                await get()
                self.assertEqual(rpc.call.await_count, 2)
                clock.return_value += 1
                await get()
                self.assertEqual(rpc.call.await_count, 3)
                path = catalog.account_path(provider, "one")
                self.assertEqual(json.loads((directory / (provider + ".json")).read_text())["account"], "one")
                before = path.read_bytes()
                marker = directory / "refresh-generation"
                marker.write_text("second")
                rpc.call.side_effect = ValueError("unavailable")
                self.assertEqual(await get(), "original")
                self.assertEqual(path.read_bytes(), before)

                async def changed(*args):
                    marker.write_text("third")
                    return page

                rpc.call.side_effect = changed
                await get()
                self.assertEqual(path.read_bytes(), before)
                rpc.call.side_effect = None
                self.assertEqual(await get(), "original")
                self.assertEqual(json.loads(path.read_text())["generation"], "third")
                self.assertEqual(rpc.call.await_count, 6)
                self.assertEqual(json.loads(catalog.account_path(provider, "two").read_text())["generation"], "")

        with tempfile.TemporaryDirectory() as tmp:
            for provider in ("codex", "muse"):
                with self.subTest(provider=provider):
                    asyncio.run(exercise(provider, Path(tmp)))

    def test_grok_publishes_changed_session_models_without_a_discovery_request(self):
        async def exercise(root):
            async def opened(name, captured, observed_at):
                model = {"models": {"currentModelId": name, "availableModels": [{"modelId": name}]}}
                return await catalog.session_catalog("grok", "one", None, directory=root,
                                                     observed=catalog.acp_models(model), captured=captured, observed_at=observed_at)

            self.assertEqual(await opened("old", "", 1), "old")
            self.assertEqual(await opened("changed", "", 3), "changed")
            self.assertEqual(await opened("slow-old", "", 2), "changed")
            (root / "refresh-generation").write_text("next")
            self.assertEqual(await opened("stale", "", 4), "changed")
            self.assertEqual(await opened("new", "next", 5), "new")
        with tempfile.TemporaryDirectory() as tmp:
            asyncio.run(exercise(Path(tmp)))

    def test_grok_and_antigravity_refresh_from_the_command_line(self):
        # Each lists its models to the named account's session, and the catalog the window's pickers read is written.
        expected = {
            "grok": {"gemini-4-neon": ["low", "medium", "high", "xhigh"], "gemini-4-carbon": [],
                     "gemini-pro-orchestrator": []},
            "antigravity": {"gemini-4-neon": ["low", "medium", "high", "xhigh"],
                            "gemini-4-carbon": ["low", "medium", "high"], "gemini-pro-orchestrator": []},
        }
        for provider, models in expected.items():
            with self.subTest(provider=provider), self.account(provider) as (root, account, fake):
                (account / "acp-config-options").touch()
                (account / "catalog-only").touch()
                self.assertEqual(refresh_catalog.main([provider, str(fake), "--account", "sample"]), 0)
                catalog = json.loads((root / ".nexus/server/catalogs" / f"{provider}.json").read_text())
                self.assertEqual(catalog["models"], models)
                self.assertEqual(catalog["order"], list(models))
                if provider == "antigravity":
                    self.assertEqual(catalog.get("default_efforts"),
                                     {"gemini-4-neon": "low", "gemini-4-carbon": "low"})
                # A catalog read only: the session is opened and nothing is prompted.
                methods = (account / "methods.log").read_text().split()
                self.assertIn("session/new", methods)
                self.assertNotIn("session/prompt", methods)

    def test_effort_discovery_is_daily_per_account_and_manual_refresh_bypasses_it(self):
        async def exercise(root):
            first, second = root / "one", root / "two"
            first.mkdir()
            second.mkdir()
            configs = [{"id": "model", "currentValue": "one", "options": [{"value": "one"}]},
                       {"id": "effort", "options": [{"value": "high"}]}]
            async def discover(*_args):
                await asyncio.sleep(0)
                return {m["value"]: ["high"] for m in configs[0]["options"]}, configs

            with mock.patch.object(backends, "acp_efforts", side_effect=discover) as sweep, \
                    mock.patch.object(backends.time, "time", return_value=1000) as clock:
                def get(home, force=False):
                    return backends.account_efforts(None, "session", configs, home, force=force, directory=root,
                                                    captured=catalog.generation(root))

                await asyncio.gather(get(first), get(first))
                self.assertEqual(sweep.await_count, 1)
                clock.return_value += 86399
                await get(first)
                self.assertEqual(sweep.await_count, 1)
                clock.return_value += 1
                await get(first)
                self.assertEqual(sweep.await_count, 2)
                await get(second)
                self.assertEqual(sweep.await_count, 3)
                await get(first, force=True)
                configs[0]["options"].append({"value": "new"})
                await get(first)
                self.assertEqual(sweep.await_count, 5)
                (root / "refresh-generation").write_text("updated")
                await asyncio.gather(get(first), get(first))
                self.assertEqual(sweep.await_count, 6)
                # An old-format effort sweep must not populate the new catalog after a driver change.
                path = first / "nexus-model-efforts.json"
                entry = json.loads(path.read_text())
                del entry["format"]
                path.write_text(json.dumps(entry))
                await get(first)
                self.assertEqual(sweep.await_count, 7)

        with tempfile.TemporaryDirectory() as tmp:
            asyncio.run(exercise(Path(tmp)))

    def test_manual_refresh_reports_changes_in_the_servers_picker_directory(self):
        with self.account("antigravity") as (root, home, fake):
            (home / "acp-config-options").touch()
            (home / "catalog-only").touch()
            directory = root / "other-server" / "catalogs"
            argv = ["antigravity", str(fake), "--account", "sample", "--catalog-dir", str(directory)]
            for expected in ("Model list updated.", "Model list is current."):
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    self.assertEqual(refresh_catalog.main(argv), 0)
                self.assertEqual(out.getvalue().strip(), expected)
            self.assertTrue((directory / "antigravity.json").is_file())
            self.assertFalse((root / ".nexus/server/catalogs/antigravity.json").exists())

    def test_refusals_say_why(self):
        # Grok and Antigravity need a signed-in account; the others take none. Each refusal says what to do and
        # writes no catalog.
        cases = (
            (["grok", "{fake}"], True, "name its account with --account"),
            (["antigravity", "{fake}", "--account", "sample"], False, "is not signed in"),
            (["grok", "{fake}", "--account", "../x"], True, "invalid account name"),
            (["muse", "{fake}", "--account", "sample"], True, "leave out --account"),
        )
        for argv, signed_in, said in cases:
            provider = argv[0]
            with self.subTest(argv=argv), self.account(provider, signed_in=signed_in) as (root, _, fake):
                stderr = io.StringIO()
                with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit) as raised:
                    refresh_catalog.main([a.format(fake=fake) for a in argv])
                self.assertEqual(raised.exception.code, 2)
                self.assertIn(said, stderr.getvalue())
                self.assertFalse((root / ".nexus/server/catalogs").exists())

    def test_a_session_with_no_models_is_an_error(self):
        # Grok's session lists no model: the refresh fails saying so, never a silent success with no catalog.
        with self.account("grok") as (root, _, fake):
            with self.assertRaises(SystemExit) as raised:
                refresh_catalog.main(["grok", str(fake), "--account", "sample"])
            self.assertIn("listed no models", str(raised.exception.code))
            self.assertFalse((root / ".nexus/server/catalogs/grok.json").exists())

    def test_account_lock_times_out_when_lock_is_held(self):
        import fcntl

        async def exercise(lock_path):
            with open(lock_path, "w") as held:
                fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
                try:
                    async with catalog.account_lock(lock_path, timeout=0.05):
                        self.fail("expected TimeoutError while lock held")
                finally:
                    fcntl.flock(held, fcntl.LOCK_UN)

        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(TimeoutError):
                asyncio.run(exercise(Path(tmp) / "provider.lock"))

    def test_refresh_catalog_handles_missing_catalog_after_account_catalog(self):
        with self.account("grok") as (root, _, fake):
            catalog_dir = root / "missing-catalogs"
            with mock.patch.object(refresh_catalog, "account_catalog", mock.AsyncMock(return_value="gemini-4-neon")):
                with self.assertRaises(SystemExit) as raised:
                    refresh_catalog.main(["grok", str(fake), "--account", "sample", "--catalog-dir", str(catalog_dir)])
            self.assertIn("was not written", str(raised.exception.code))



class PrivateFolders(unittest.TestCase):
    def test_the_catalogs_folders_are_owner_only_under_umask_002(self):
        # hetzner2's login umask: Path.mkdir(parents=True) left ~/.nexus and ~/.nexus/server 0775, and the driver then
        # refused every account below them (account_runtime.home_for).
        old = os.umask(0o002)
        try:
            with tempfile.TemporaryDirectory() as root, mock.patch.dict(os.environ, {"HOME": root}):
                catalog.save("codex", [("one", ["high"], True)])
                for folder in (".nexus", ".nexus/server", ".nexus/server/catalogs"):
                    self.assertEqual((Path(root) / folder).stat().st_mode & 0o777, 0o700, folder)
                account_runtime.home_for("codex", "sample", create=True)    # not refused
        finally:
            os.umask(old)


if __name__ == "__main__":
    unittest.main()
