"""The driver's tables (docs/driver-protocol.md "The driver's tables"): the driver answers each shared case
(tests/policy/fixtures/driver-tables) from the tables the server serves, refuses to start without them, and takes new
ones while it runs. No time, sockets or network."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import served_tables
from nexus_rpc import driver, tables

HERE = Path(__file__).resolve().parent


class Served(unittest.TestCase):
    def setUp(self):
        tables.load(served_tables.text())

    def tearDown(self):
        tables.load(served_tables.text())

    def test_check_cases(self):
        for case in served_tables.cases("check")["cases"]:
            with self.subTest(case=case):
                if "step" in case:
                    self.assertEqual(driver.check_fix(case["step"]), case["fix"])
                elif case["name"] == "idle_grace":
                    self.assertEqual(driver.idle_grace(), case["value"])
                else:
                    self.assertEqual(driver.check_deadline(), case["value"])

    def test_a_new_table_is_taken_and_a_broken_one_refused(self):
        tables.load(served_tables.text(check={"idle_grace": 5}))
        self.assertEqual(driver.idle_grace(), 5)
        broken = json.loads(served_tables.text())
        del broken["check"]["fixes"]["limit"]
        with self.assertRaises(ValueError):
            tables.load(broken)
        self.assertEqual(driver.idle_grace(), 5, "the tables in use stay")

    def test_read_from_the_environment_when_none_was_given(self):
        with patch.object(tables, "_tables", None), \
                patch.dict(os.environ, {tables.VARIABLE: served_tables.text(check={"deadline": 3})}):
            self.assertEqual(driver.check_deadline(), 3)
        with patch.object(tables, "_tables", None), patch.dict(os.environ, {tables.VARIABLE: ""}):
            with self.assertRaisesRegex(ValueError, "served no driver tables"):
                driver.check_deadline()


class Started(unittest.TestCase):
    def run_check(self, env, *args):
        with tempfile.TemporaryDirectory() as root:
            run = subprocess.run(
                [sys.executable, "-m", "nexus_rpc.driver", "grok", "--binary", "relative", "--account", "sample",
                 "--cwd", root, "--startup-context-fd", "5", *args, "--check"],
                cwd=HERE, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30,
                env={**os.environ, "HOME": root, **env})
        return [json.loads(line) for line in run.stdout.splitlines()], run.returncode

    def test_the_fix_of_a_step_is_the_served_one(self):
        # A relative harness path fails the arguments step, whose fix is the served table's.
        served = served_tables.text(check={"fixes": {**served_tables.read()["check"]["fixes"],
                                                     "arguments": "A fix the server serves."}})
        lines, status = self.run_check({tables.VARIABLE: served})
        self.assertEqual(status, 1)
        self.assertIn("tables", lines[0]["features"])
        self.assertEqual((lines[-1]["check"], lines[-1]["fix"]), ("arguments", "A fix the server serves."))

    def test_no_start_without_the_tables(self):
        lines, status = self.run_check({tables.VARIABLE: ""})
        self.assertEqual(status, 1)
        self.assertEqual(lines[-1]["kind"], "error")
        self.assertIn("served no driver tables", lines[-1]["cause"])
        self.assertEqual(lines[-1]["check"], "arguments")


if __name__ == "__main__":
    unittest.main()
