"""Offline table and wiring checks for ci.yml."""
from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import re
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_paths as ci
import everywhere


class Selection(unittest.TestCase):
    def test_examples(self):
        full = sorted(ci.ALL)
        window = "android linux-window linux-window-program macos"
        server = "linux macos macos-link"
        examples = [
            ("docs/builds.md README.md", "roadmap"),
            ("docs/roadmap.sexp", "roadmap"),
            ("src/view.cpp", window),
            ("tests/window/test_input.cpp", window),
            ("macos/Info.plist", "macos"),
            ("src/main_android.cpp", "android"),
            ("src/command.cpp", window + " linux"),
            ("src/chat_selection.cpp", window),
            ("src/overlay.cpp", window + " linux"),
            ("src/prompt_quotes.h", window + " linux"),
            ("tests/model/model_test.cpp", "runners linux macos android"),
            ("src/accounts/registry.cpp", window + " linux macos-link"),
            ("src/tailscale/shim.go", window + " linux macos-link tailscale"),
            ("tests/driver/test_fleet_stage.py", server + " python-macos server-policy-rpc "
             "tool-schemas claude-driver fleet-pin"),
            ("src/platform_linux.cpp", "linux-window linux-window-program"),
            ("src/link/bootstrap.cpp", window + " linux macos-link"),
            ("src/server/hub.cpp", server),
            ("drivers/claude/src/driver.ts", "claude-driver tool-schemas linux macos"),
            ("drivers/rpc/backends.py", "python-macos server-policy-rpc tool-schemas linux macos-link"),
            ("policy/rules/client/window.star", window + " linux macos-link python-macos "
             "server-policy server-policy-rpc claude-driver tool-schemas"),
            ("models/Journal.tla", "linux runners"),
            ("docs/roadmap.sexp src/server/hub.cpp", server + " roadmap"),
        ]
        for files, expected in examples:
            with self.subTest(files=files):
                self.assertEqual(ci.select(files.split()), sorted(expected.split()))
        for path in ("src/sync/a.cpp", "src/store/a.h", "tests/window/CMakeLists.txt",
                     "policy/native/Cargo.lock", "cmake/pins.cmake", ".github/workflows/ci.yml",
                     "src/new/unknown.cpp", "drivers/rpc/toolchain.pin", "docs/setup.md",
                     "docs/the-code-that-runs-you.md", "docs/nexus-banner.png", "docs/icon/app.svg",
                     "docs/icon/README.md", "docs/example.txt", "policy/native/Cargo.toml",
                     "drivers/claude/package.json", "drivers/claude/package-lock.json",
                     "src/tailscale/go.mod", "src/tailscale/go.sum", "src/tailscale/pins.cmake"):
            self.assertEqual(ci.select(["docs/a.md", path]), full, path)
        self.assertEqual(ci.select([]), full)

    @patch.dict(os.environ, GITHUB_EVENT_NAME="pull_request", BASE_SHA="base", HEAD_SHA="head")
    @patch("subprocess.check_output")
    def test_merge(self, git):
        git.side_effect = [b"base head", b"src/view.cpp\0docs/new name\n.md\0", b"other head"]
        self.assertEqual(set(ci.plan()), ci.WINDOW | {"roadmap"})
        self.assertIn("--no-renames", git.call_args.args[0])
        self.assertIn("-z", git.call_args.args[0])
        self.assertEqual(ci.plan(), sorted(ci.ALL))
        for event in ("push", "workflow_dispatch"):
            with patch.dict(os.environ, GITHUB_EVENT_NAME=event):
                self.assertEqual(ci.plan(), sorted(ci.ALL))

    def test_verdict(self):
        needs = {job: {"result": "skipped"} for job in ci.ALL}
        needs["paths"] = {"result": "success", "outputs": {"jobs": '["roadmap"]'}}
        for result, state in (("success", "passed"), ("skipped", "not-verified"),
                              ("cancelled", "not-verified"), ("failure", "red")):
            needs["roadmap"]["result"] = result
            with patch.dict(os.environ, NEEDS=json.dumps(needs)), \
                    patch.object(everywhere, "legs_from_api", return_value=None) as api, \
                    patch.object(everywhere, "write_outputs") as out:
                with redirect_stdout(io.StringIO()), patch.dict(os.environ, GITHUB_STEP_SUMMARY="", OPTIONAL=""):
                    ci.verdict()
                self.assertEqual(out.call_args.args[0]["state"], state)
                self.assertEqual(api.call_args.args[1], (ci.ALL - {"roadmap"}) | {"ci-gate", "roadmap-publish"})
        needs["macos"]["result"] = "failure"
        self.assertNotIn("macos", ci.prune(needs))
        del needs["roadmap"]
        with self.assertRaises(ValueError):
            ci.prune(needs)

    def test_workflow(self):
        yaml = Path(__file__).with_name("workflows").joinpath("ci.yml").read_text()
        jobs = yaml.split("\njobs:\n", 1)[1]
        self.assertEqual(set(re.findall(r"^  ([\w-]+):$", jobs, re.M)),
                         ci.ALL | {"paths", "roadmap-publish", "ci-everywhere-legs", "ci-everywhere", "ci-gate"})
        for job in ci.ALL:
            self.assertIn(f"  {job}:\n    needs: paths\n    if: contains(fromJSON(needs.paths.outputs.jobs), '{job}')\n", jobs)
        ids = jobs.split("  ci-everywhere-legs:\n")[1].split("needs: [")[1].split("]")[0]
        self.assertEqual({s.strip() for s in ids.split(",")}, ci.ALL | {"paths"})
        self.assertIn("ci-gate:\n    needs: [ci-everywhere-legs, ci-everywhere]\n    if: always()", jobs)


if __name__ == "__main__":
    unittest.main()
