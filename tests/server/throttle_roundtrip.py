"""One real supervisor send through the RPC driver to a scripted vendor, and its wire response back."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

RPC = Path(__file__).resolve().parents[2] / "drivers" / "rpc"
sys.path.insert(0, str(RPC))
import test_driver

NATIVE = Path(sys.argv.pop(1)).resolve()


class ThrottleRoundTrip(unittest.TestCase):
    driver = test_driver.Protocol.driver
    read = staticmethod(test_driver.Protocol.read)

    def test_one_request_per_prompt(self):
        cases = json.loads((RPC / "fixtures" / "throttle.json").read_text())
        self.assertEqual({case["harness"] for case in cases}, set(test_driver.HARNESSES))
        for case in cases:
            with self.subTest(case["name"]), tempfile.TemporaryDirectory() as scratch, \
                    patch.dict(os.environ, {"NEXUS_TEST_NOW": "1796090000", "NEXUS_TEST_PROMPT_ONLY": "1"}), \
                    self.driver(case["harness"]) as (driver, home), \
                    subprocess.Popen([NATIVE, "throttle"], cwd=scratch, text=True,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE) as supervisor:
                (home / "prompt-errors.json").write_text(json.dumps(case["scenario"]))
                prompt = supervisor.stdout.readline()
                self.assertEqual(json.loads(prompt)["prompt"], "Example?")
                driver.stdin.write(prompt)
                driver.stdin.flush()
                while True:
                    event = self.read(driver)
                    if event["kind"] == "error":
                        self.assertEqual(event.get("code"), "rate-limit", event)
                    supervisor.stdin.write(json.dumps(event) + "\n")
                    if event["kind"] == "done":
                        break
                supervisor.stdin.close()
                self.assertEqual(supervisor.stdout.read(), "")
                self.assertEqual(supervisor.wait(), 0)
                requests = (home / "transcript.jsonl").read_text().splitlines()
                self.assertEqual([json.loads(row)["prompt"] for row in requests], ["Example?"])


if __name__ == "__main__":
    unittest.main()
