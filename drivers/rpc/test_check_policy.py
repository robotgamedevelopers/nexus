"""Offline contract for the RPC startup checks. No process, clock or provider is needed."""

import importlib.util
import json
import subprocess
import tomllib
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from nexus_rpc import driver


class CheckPolicy(unittest.TestCase):
    def test_packaged_defaults(self):
        project = tomllib.loads(Path(__file__).with_name("pyproject.toml").read_text(encoding="utf-8"))
        self.assertIn("check.json", project["tool"]["setuptools"]["package-data"]["nexus_rpc"])
        self.assertEqual((driver.CHECK_DEADLINE, driver.SESSION_CHECK_DEADLINE), (10, 20))
        self.assertEqual(driver.CHECK_FIXES["arguments"], "Correct this AI's line in the server's drivers file.")
        self.assertEqual(driver.sign_in_fix("sample"), "Complete the sign-in prompt in nexus. To open it for this "
                         "account, run nexus-server config sign-in sample.")
        self.assertEqual(driver.CHECK_FIXES["session"].format(name="Muse"),
                         "Read Muse's reason above; when it names its sign-in, sign the account in again from the "
                         "AI's tab, else install the drivers of this nexus-server's build (~/.nexus/server/current/drivers).")

    def test_driver_uses_changed_data_for_the_wait_and_its_report(self):
        # Load a private copy of the module against different data. In particular, the session
        # deadline must not silently track twice the command deadline.
        path = Path(driver.__file__).with_name("check.json")
        data = json.loads(path.read_text(encoding="utf-8"))
        data["deadlineSeconds"] = {"command": 7, "session": 19}
        data["fixes"].update(harness="Try {name} at {binary}.", session="Restart {name}.",
                             commit="Check the checkout.", sandboxTimeout="Check the runtime.")
        original = Path.read_text

        def read(file, *args, **kwargs):
            return json.dumps(data) if file == path else original(file, *args, **kwargs)

        checked = importlib.util.module_from_spec(driver.__spec__)
        with patch.object(Path, "read_text", read):
            driver.__spec__.loader.exec_module(checked)
        args = SimpleNamespace(harness="muse", account_home=Path("/fixture"), binary="/fixture/harness",
                               cwd="/fixture/work", no_sandbox=False, keep_out=[], limit=False, write_dir=[], read_dir=[])
        provider = SimpleNamespace(NEEDS_SANDBOX=True, LINUX_WALL=True, session_probe=object(),
                                   commit_probe_command=lambda *a, **kw: ["fixture"])
        with patch.object(checked, "process_env", return_value={}), patch.object(subprocess, "Popen") as popen:
            proc = popen.return_value
            proc.communicate.side_effect = subprocess.TimeoutExpired("fixture", 7)
            with patch.object(checked.os, "killpg"), self.assertRaises(checked.CheckFailure) as error:
                checked.check_harness(args, provider, False)
            proc.communicate.assert_called_once_with(timeout=7)
            self.assertIn("within 7 seconds", str(error.exception))
            self.assertEqual(error.exception.fix, "Try Muse at /fixture/harness.")

        with patch.object(checked, "process_env", return_value={}), patch.object(checked, "linux_wall",
                return_value="/fixture/wall"), patch.object(subprocess, "run",
                side_effect=subprocess.TimeoutExpired("fixture", 7)) as run:
            with self.assertRaises(checked.CheckFailure) as error:
                checked.check_sandbox(args, provider, False, platform="linux", env={})
            self.assertEqual(run.call_args.kwargs["timeout"], 7)
            self.assertEqual(error.exception.fix, "Check the runtime.")
            with self.assertRaises(checked.CheckFailure) as error:
                checked.check_commit(args, provider)
            self.assertEqual(run.call_args.kwargs["timeout"], 7)
            self.assertEqual(error.exception.fix, "Check the checkout.")

        def expire(probe, timeout):
            probe.close()
            self.assertEqual(timeout, 19)
            raise TimeoutError

        with patch.object(checked.asyncio, "wait_for", expire), self.assertRaises(checked.CheckFailure) as error:
            checked.check_session(args, provider)
        self.assertIn("within 19 seconds", str(error.exception))
        self.assertEqual(error.exception.fix, "Restart Muse.")
