"""Offline table and wiring checks for ci.yml."""
from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_paths as ci
import everywhere


class Selection(unittest.TestCase):
    def test_examples(self):
        full = sorted(ci.ALL)
        mac = {"macos", "macos-link", "python-macos", "go-functional-macos"}
        no_mac = sorted(ci.ALL - mac - {"tailscale"})
        for path in ("linux/setup.sh", "android/build.gradle",
                     "windows/build.ps1", "src/android_ime.cpp", "src/platform_linux.cpp",
                     "src/lock_win.h"):
            self.assertEqual(ci.select(["docs/builds.md", path]), no_mac, path)
        for path in ("macos/app.mm", "src/platform_mac.mm"):
            self.assertEqual(ci.select([path]), sorted(mac | {"roadmap"}), path)
        for path in ("docs/builds.md", "docs/roadmap.sexp", "README.md"):
            self.assertEqual(ci.select([path]), ["roadmap"], path)
        self.assertEqual(ci.select(["linux/a", "src/model.h"]), full)
        self.assertEqual(ci.select(["linux/a", "macos/a"]), sorted(ci.ALL - {"tailscale"}))
        for path in ("ios/App.swift", "src/platform_ios.mm", "src/android_x/a.cpp",
                     "linuxtools/a", "src/foo_linux.cmake", "src/window_app.cpp", "src/ios_lock.cpp", "tools/a.go", "watch/a.cpp",
                     "LICENSE", "src/tailscale/NOTICES.md", "docs/nova-tools.md", "AGENTS.md",
                     "docs/tailscale.md", "docs/ROADMAP.md",
                     "tests/android/sample.cpp", "tests/ios/sample.cpp", "src/a_win.cpp.in", "src/a_mac.mm.in",
                     "src/foo/command.cpp", "src/model.h", "src/style.h", "src/account_menu.h",
                     "src/server/ui_call.cpp", "src/driver/a.cpp", "tests/driver/usage_card_cases.json",
                     "src/foo/file_linux.cpp", "src/foo/file_mac.mm", "drivers/rpc/backends.py",
                     "drivers/claude/src/driver.ts", "tests/model/model_test.cpp", "src/accounts/a.cpp",
                     "src/overlay.cpp", "src/prompt_quotes.h", "src/view.cpp", "policy/rules/client/window.star",
                     "models/Journal.tla", "linux/CMakeLists.txt", "ios/toolchain.json",
                     "macos/Cargo.toml", "android/package.json", "tests/ios/pins.cmake",
                     "src/sync/a.cpp", "src/store/a.h", "tests/window/CMakeLists.txt",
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
        parents = b"base head"
        git.side_effect = [parents, b"M\0docs/new name\n.md\0", parents, b"D\0docs/house.md\0",
                           parents, b"D\0docs/a.md\0A\0docs/b.md\0", parents, b"A\0docs/new.md\0",
                           b"other head", b"base other"]
        self.assertEqual(ci.plan(), ["roadmap"])
        git.assert_called_with(["git", "diff", "--no-renames", "--name-status",
                                "-z", "HEAD^1", "HEAD", "--"])
        for case in ("deleted", "renamed", "added", "wrong base", "wrong head"):
            self.assertEqual(ci.plan(), sorted(ci.ALL), case)
        self.assertEqual(git.call_count, 10)
        for diff in (b"M\0docs/c.md\0D\0docs/a.md\0", b"M\0docs/a.md\0M\0src/x.cpp\0",
                     subprocess.CalledProcessError(1, "git diff")):
            git.side_effect = [parents, diff]
            self.assertEqual(ci.plan(), sorted(ci.ALL), diff)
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
        for result, jobs in (("failure", '["roadmap"]'), ("success", "[]"),
                             ("success", '["unknown"]')):
            with patch.dict(needs, paths={"result": result, "outputs": {"jobs": jobs}}):
                with self.assertRaises(ValueError):
                    ci.prune(needs)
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
        self.assertIn("ci-gate:\n    needs: [ci-everywhere-legs, ci-everywhere]\n    if: ${{ !cancelled() }}", jobs)


if __name__ == "__main__":
    unittest.main()
