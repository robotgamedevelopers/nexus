#!/usr/bin/env python3
"""Regression tests for .github/prax-upstream-report.py and .github/cancel-stale.py."""

import email.message
import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
import urllib.error
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
GITHUB_DIR = REPO_ROOT / ".github"


def load_module(filename, name, env=None):
    path = GITHUB_DIR / filename
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    with mock.patch.dict(os.environ, env or {}, clear=False):
        spec.loader.exec_module(module)
    return module


def write_fake_codemodel(build: Path, *, include_nexus_target: bool = True, ninja_cmd: str = "/bin/true"):
    reply = build / ".cmake" / "api" / "v1" / "reply"
    reply.mkdir(parents=True, exist_ok=True)
    targets = [
        {"name": "fetched_dep", "directoryIndex": 1, "jsonFile": "t-dep.json"},
        {"name": "util_only", "directoryIndex": 0, "jsonFile": "t-util.json"},
    ]
    files = {
        "index-2026-12-10T00-00-00-0000.json": {
            "objects": [{"kind": "codemodel", "jsonFile": "codemodel.json"}]
        },
        "codemodel.json": {
            "configurations": [
                {
                    "directories": [
                        {"source": "."},
                        {"source": str(build / "_deps" / "prax-src")},
                    ],
                    "targets": targets,
                }
            ]
        },
        "t-dep.json": {"name": "fetched_dep", "type": "STATIC_LIBRARY", "artifacts": [{"path": "libdep.a"}]},
        "t-util.json": {"name": "util_only", "type": "UTILITY"},
    }
    if include_nexus_target:
        targets.append({"name": "nexus", "directoryIndex": 0, "jsonFile": "t-nexus.json"})
        files["t-nexus.json"] = {"name": "nexus", "type": "EXECUTABLE", "artifacts": [{"path": "nexus"}]}
    for fname, body in files.items():
        (reply / fname).write_text(json.dumps(body), encoding="utf-8")
    (build / "CMakeCache.txt").write_text(f"CMAKE_MAKE_PROGRAM:FILEPATH={ninja_cmd}\n", encoding="utf-8")
    (build / "build.ninja").write_text("# dummy manifest\n", encoding="utf-8")


class FakeResponse:
    def __init__(self, payload):
        self._data = b"" if payload is None else json.dumps(payload).encode("utf-8")

    def read(self):
        return self._data

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        return False


def http_error(url, code, reason):
    return urllib.error.HTTPError(url, code, reason, email.message.Message(), io.BytesIO(b""))


class PraxUpstreamReportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mod = load_module("prax-upstream-report.py", "prax_upstream_report")

    def test_empty_targets_report_exits_nonzero(self):
        with tempfile.TemporaryDirectory() as td:
            build = Path(td) / "build"
            write_fake_codemodel(build, include_nexus_target=False)
            log = Path(td) / "build.log"
            log.write_text("", encoding="utf-8")
            out = io.StringIO()
            with redirect_stdout(out):
                rc = self.mod.report(str(build), str(log), "linux-gcc")
            self.assertNotEqual(rc, 0, "empty target list must never exit 0 (false-green)")
            self.assertIn("0 of 0 nexus targets build", out.getvalue())

    def test_empty_targets_cli_exits_nonzero(self):
        with tempfile.TemporaryDirectory() as td:
            build = Path(td) / "build"
            write_fake_codemodel(build, include_nexus_target=False)
            err = io.StringIO()
            with redirect_stderr(err):
                rc = self.mod.main(["prax-upstream-report.py", "targets", str(build)])
            self.assertNotEqual(rc, 0)

    def test_ninja_manifest_cleaned_up_and_symlink_not_followed(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            build = root / "build"
            build.mkdir()
            fake_ninja = root / "fake-ninja.sh"
            fake_ninja.write_text("#!/bin/sh\necho 'ninja: no work to do.'\n", encoding="utf-8")
            fake_ninja.chmod(0o755)
            write_fake_codemodel(build, include_nexus_target=True, ninja_cmd=str(fake_ninja))

            sentinel = root / "outside-sentinel"
            sentinel.write_text("KEEP_ME", encoding="utf-8")
            (build / ".prax-upstream-check.ninja").symlink_to(sentinel)

            log = root / "build.log"
            log.write_text("", encoding="utf-8")
            out = io.StringIO()
            with redirect_stdout(out):
                rc = self.mod.report(str(build), str(log), "linux-gcc")
            self.assertEqual(rc, 0)
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "KEEP_ME")
            leftovers = [p.name for p in build.iterdir() if p.name.startswith(".prax-upstream-check")]
            # Pre-existing symlink stays untouched, and no temporary manifest created by report() leaks.
            self.assertEqual(leftovers, [".prax-upstream-check.ninja"])

    def test_failures_splits_after_escaped_dollar(self):
        log = "FAILED: [code=1] CMakeFiles/app.dir/foo$$ bar.o extra.o"
        objects, others = self.mod.failures(log)
        self.assertEqual(objects, {})
        self.assertEqual(others, {"CMakeFiles/app.dir/foo$", "bar.o", "extra.o"})


class CancelStaleTests(unittest.TestCase):
    def test_import_without_github_env_succeeds(self):
        clean_env = {k: v for k, v in os.environ.items() if k not in ("GITHUB_REPOSITORY", "GITHUB_TOKEN")}
        with mock.patch.dict(os.environ, clean_env, clear=True):
            mod = load_module("cancel-stale.py", "cancel_stale_noenv")
        self.assertTrue(callable(mod.push))

    def test_push_handles_404_and_422_and_continues_cancelling(self):
        mod = load_module(
            "cancel-stale.py",
            "cancel_stale_push",
            env={"GITHUB_REPOSITORY": "org/repo", "GITHUB_TOKEN": "tok", "GITHUB_RUN_ID": "999"},
        )
        cancelled = []

        def fake_urlopen(req, timeout=20):
            url = req.full_url
            if "/actions/runs?" in url:
                if "status=queued" in url and "page=1" in url:
                    return FakeResponse({
                        "workflow_runs": [
                            {"id": 101, "name": "ci", "head_sha": "deadbeef404"},
                            {"id": 102, "name": "ci", "head_sha": "deadbeef422"},
                            {"id": 103, "name": "ci", "head_sha": "goodoldsha"},
                        ]
                    })
                return FakeResponse({"workflow_runs": []})
            if "/compare/deadbeef404..." in url:
                raise http_error(url, 404, "Not Found")
            if "/compare/deadbeef422..." in url:
                raise http_error(url, 422, "Unprocessable Entity")
            if "/compare/goodoldsha..." in url:
                return FakeResponse({"status": "ahead"})
            if url.endswith("/actions/runs/103/cancel"):
                cancelled.append(103)
                return FakeResponse(None)
            raise AssertionError(f"unexpected request: {req.method} {url}")

        out = io.StringIO()
        with mock.patch.dict(os.environ, {"GITHUB_REPOSITORY": "org/repo", "GITHUB_TOKEN": "tok", "GITHUB_RUN_ID": "999"}), mock.patch.object(mod.urllib.request, "urlopen", side_effect=fake_urlopen), redirect_stdout(out):
            mod.push("newheadsha123456")
        self.assertEqual(cancelled, [103])

    def test_cancel_404_does_not_abort_sweep(self):
        mod = load_module(
            "cancel-stale.py",
            "cancel_stale_404",
            env={"GITHUB_REPOSITORY": "org/repo", "GITHUB_TOKEN": "tok", "GITHUB_RUN_ID": "999"},
        )
        calls = []

        def fake_urlopen(req, timeout=20):
            url = req.full_url
            calls.append((req.get_method(), url))
            if "/actions/runs?" in url:
                if "status=queued" in url and "page=1" in url:
                    return FakeResponse({
                        "workflow_runs": [
                            {"id": 201, "name": "ci", "head_sha": "abc", "head_repository": {"full_name": "fork/r"}},
                            {"id": 202, "name": "ci", "head_sha": "abc", "head_repository": {"full_name": "fork/r"}},
                        ]
                    })
                return FakeResponse({"workflow_runs": []})
            if url.endswith("/actions/runs/201/cancel"):
                raise http_error(url, 404, "Not Found")
            if url.endswith("/actions/runs/202/cancel"):
                return FakeResponse(None)
            raise AssertionError(f"unexpected request: {url}")

        out = io.StringIO()
        with mock.patch.dict(os.environ, {"GITHUB_REPOSITORY": "org/repo", "GITHUB_TOKEN": "tok", "GITHUB_RUN_ID": "999"}), mock.patch.object(mod.urllib.request, "urlopen", side_effect=fake_urlopen), redirect_stdout(out):
            mod.closed("feat", "fork/r")
        cancel_urls = [u for m, u in calls if m == "POST"]
        self.assertTrue(any(u.endswith("/202/cancel") for u in cancel_urls))

    def test_closed_empty_args_skip_api(self):
        mod = load_module(
            "cancel-stale.py",
            "cancel_stale_empty",
            env={"GITHUB_REPOSITORY": "org/repo", "GITHUB_TOKEN": "tok", "GITHUB_RUN_ID": "999"},
        )
        with mock.patch.object(mod.urllib.request, "urlopen", side_effect=AssertionError("must not call API")):
            mod.closed("feat", "")
            mod.closed("", "fork/r")

    def test_push_url_quotes_sha_segments(self):
        mod = load_module(
            "cancel-stale.py",
            "cancel_stale_quote",
            env={"GITHUB_REPOSITORY": "org/repo", "GITHUB_TOKEN": "tok", "GITHUB_RUN_ID": "999"},
        )
        seen_urls = []

        def fake_urlopen(req, timeout=20):
            seen_urls.append(req.full_url)
            if "/actions/runs?" in req.full_url:
                if "status=queued" in req.full_url:
                    return FakeResponse({"workflow_runs": [{"id": 301, "name": "ci", "head_sha": "a/b?c#d"}]})
                return FakeResponse({"workflow_runs": []})
            if "/compare/" in req.full_url:
                return FakeResponse({"status": "diverged"})
            raise AssertionError(f"unexpected request: {req.full_url}")

        with mock.patch.dict(os.environ, {"GITHUB_REPOSITORY": "org/repo", "GITHUB_TOKEN": "tok", "GITHUB_RUN_ID": "999"}), mock.patch.object(mod.urllib.request, "urlopen", side_effect=fake_urlopen):
            mod.push("head/1?x=1")
        compare_urls = [u for u in seen_urls if "/compare/" in u]
        self.assertEqual(len(compare_urls), 1)
        self.assertIn("/compare/a%2Fb%3Fc%23d...head%2F1%3Fx%3D1", compare_urls[0])


if __name__ == "__main__":
    unittest.main(verbosity=2)
