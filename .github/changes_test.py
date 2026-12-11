#!/usr/bin/env python3
"""The change-detect gate (.github/changes.py) over planted changes, without the network: which layers a change
touches, which workflows then run, which tests v2-macos runs, and that a diff it cannot read runs everything.
Run: python3 -I .github/changes_test.py"""
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import changes  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def running(*paths):
    layers = changes.layers_of(paths)
    return {wf for wf in changes.WORKFLOWS if changes.runs(wf, layers)}


class Layers(unittest.TestCase):
    def test_paths(self):
        for path, layer in [(".github/workflows/core.yml", "ci"), (".github/changes.py", "ci"),
                            ("core/record/record.cpp", "core"), ("app/bus/bus.cpp", "app/bus"),
                            ("app/bus/README.md", "app/bus"), ("app/common/json.h", "app/common"),
                            ("app/ui_kit/kit.cpp", "app/ui_kit"), ("app/runtime/loader.cpp", "app"),
                            ("app/CMakeLists.txt", "app"), ("app/engine/engine.cpp", "app"),
                            ("game/sprint/walk.star", "game/sprint"), ("game/prelude/x.star", "game"),
                            ("game/CMakeLists.txt", "game"), ("CMakeLists.txt", "v2-root"),
                            ("cmake/no_test_timeouts.cmake", "v2-root"), ("tests/v2_full_stack_e2e_test.cpp", "v2-root"),
                            ("schema/gen/NexusTable.cpp", "schema"), ("drivers/rpc/x.py", "drivers"),
                            ("tools/sprint/main.go", "tools"), ("docs/ci-tiers.md", "docs"), ("README.md", "docs"),
                            ("AGENTS.md", "docs"), ("src/server/main.cpp", "v1"), ("tests/server/x.cpp", "v1")]:
            self.assertEqual(changes.layer_of(path), layer, path)

    def test_every_workflow_layer_is_a_v2_layer(self):
        for wf, layers in changes.WORKFLOWS.items():
            self.assertLessEqual(layers, changes.V2_LAYERS, wf)
        for t, layers in changes.TEST_LAYERS.items():
            self.assertLessEqual(layers, changes.V2_LAYERS, t)


class Runs(unittest.TestCase):
    def test_one_app_layer(self):
        self.assertEqual(running("app/bus/bus.cpp"),
                         {"app-bus", "app-migration", "app-cutover", "v2-unified", "v2-macos"})

    def test_app_store_reaches_its_users(self):
        self.assertEqual(running("app/store/store.cpp"),
                         {"app-store", "app-sync", "app-drivers", "app-migration", "app-window", "app-cutover",
                          "v2-unified", "v2-macos"})

    def test_core_runs_what_builds_on_it(self):
        self.assertEqual(running("core/link/link.cpp"),
                         {"core", "app", "app-cutover", "app-edges", "app-migration", "v2-unified", "v2-macos"})

    def test_ci_is_everything(self):
        self.assertEqual(running(".github/v2-build-env.sh"), set(changes.WORKFLOWS))

    def test_docs_and_v1_and_tools_run_nothing(self):
        self.assertEqual(running("docs/ci-tiers.md", "README.md"), set())
        self.assertEqual(running("src/server/main.cpp", "tools/sprint/main.go", "drivers/rpc/x.py"), set())

    def test_game_prelude_reaches_starlark_and_ui_kit(self):
        self.assertEqual(running("game/prelude/x.star"),
                         {"game", "game-fleet", "game-sprint", "game-views", "app-starlark", "app-ui-kit",
                          "app-cutover", "v2-unified", "v2-macos"})

    def test_root_cmake_is_the_unified_builds(self):
        self.assertEqual(running("CMakeLists.txt"), {"v2-unified", "v2-macos"})

    def test_unread_change_is_everything(self):
        self.assertTrue(all(changes.runs(wf, None) for wf in changes.WORKFLOWS))


class MacTests(unittest.TestCase):
    BUILD = "/tmp/build"

    def ctest(self):
        def t(name, wd):
            return {"name": name, "properties": [{"name": "WORKING_DIRECTORY", "value": f"{self.BUILD}/{wd}".rstrip("/")}]}
        return {"tests": [t("v2_vendor_provenance_check", ""), t("core_record_unit", "core/tests"),
                          t("app_bus_unit", "app/bus"), t("app_bus_walk", "app/bus/tests"),
                          t("app_store_unit", "app/store"), t("app_broker_unit", "app/tests"),
                          t("app_engine_wall_test", "app/run/app_engine_wall_test"), t("ui_kit_test", "app/ui_kit"),
                          t("game_starlark_tests", "game"), t("game_sprint_tests", "game/sprint"),
                          t("weird+name[1]", "app/window")]}

    def selected(self, *paths):
        return set(changes.select_tests(self.ctest(), self.BUILD, changes.test_layers(changes.layers_of(paths))))

    def test_one_app_layer_runs_its_tests_and_the_engine(self):
        self.assertEqual(self.selected("app/bus/bus.cpp"),
                         {"app_bus_unit", "app_bus_walk", "app_engine_wall_test", "v2_vendor_provenance_check"})

    def test_everything_runs_every_test(self):
        self.assertEqual(len(self.selected(".github/x")), len(self.ctest()["tests"]))

    def test_game_sprint(self):
        self.assertEqual(self.selected("game/sprint/walk.star"),
                         {"game_sprint_tests", "app_engine_wall_test", "v2_vendor_provenance_check"})

    def test_regex_escapes(self):
        rx = changes.tests_regex(["weird+name[1]", "a"])
        self.assertEqual(rx, r"^(a|weird\+name\[1\])$")
        self.assertEqual(changes.tests_regex([]), "")


class Gate(unittest.TestCase):
    def run_gate(self, workflow, event_name, event, get):
        d = tempfile.mkdtemp()
        ev, out = os.path.join(d, "event.json"), os.path.join(d, "out")
        with open(ev, "w") as f:
            json.dump(event, f)
        env = {"GITHUB_EVENT_NAME": event_name, "GITHUB_EVENT_PATH": ev, "GITHUB_OUTPUT": out,
               "GITHUB_REPOSITORY": "o/r", "GITHUB_API_URL": "https://api"}
        buf = io.StringIO()
        with mock.patch.dict(os.environ, env, clear=True), redirect_stdout(buf):
            code = changes.gate(workflow, get=get)
        values = dict(line.split("=", 1) for line in open(out).read().splitlines()) if os.path.exists(out) else {}
        return code, values, buf.getvalue()

    @staticmethod
    def pr_files(*paths):
        def get(url, token):
            assert "/pulls/7/files" in url, url
            return [{"filename": p} for p in paths] if "page=1" in url else []
        return get

    def test_pr_unchanged_layer_is_skipped_with_a_reason(self):
        code, v, out = self.run_gate("app-vault", "pull_request", {"pull_request": {"number": 7, "changed_files": 1}},
                                     self.pr_files("app/bus/bus.cpp"))
        self.assertEqual((code, v["run"], v["reason"]), (0, "false", "nothing of app/common app/vault changed"))
        self.assertIn("app-vault: skipped", out)

    def test_pr_touching_the_layer_runs(self):
        code, v, _ = self.run_gate("app-bus", "pull_request", {"pull_request": {"number": 7, "changed_files": 1}},
                                   self.pr_files("app/bus/bus.cpp"))
        self.assertEqual((v["run"], v["reason"], v["cutover"]), ("true", "", "true"))
        self.assertEqual(v["macos-layers"], "app/bus app/migration engine root")

    def test_v2_macos_without_the_cutover_names_its_reason(self):
        _, v, _ = self.run_gate("v2-macos", "pull_request", {"pull_request": {"number": 7, "changed_files": 1}},
                                self.pr_files("game/views/x.star"))
        self.assertEqual((v["run"], v["cutover"]), ("true", "false"))
        self.assertTrue(v["reason"].startswith("nothing of app app/bus"), v["reason"])
        self.assertEqual(v["macos-layers"], "engine game/views root")

    def test_rename_counts_both_names(self):
        def get(url, token):
            return [{"filename": "app/bus/x.cpp", "previous_filename": "app/vault/x.cpp"}] if "page=1" in url else []
        _, v, _ = self.run_gate("app-vault", "pull_request", {"pull_request": {"number": 7, "changed_files": 1}}, get)
        self.assertEqual(v["run"], "true")

    def test_api_down_runs_everything(self):
        def get(url, token):
            raise OSError("no network")
        code, v, out = self.run_gate("app-vault", "pull_request", {"pull_request": {"number": 7}}, get)
        self.assertEqual((code, v["run"], v["layers"], v["macos-layers"]), (0, "true", "everything", "all"))
        self.assertIn("could not read the change", out)

    def test_short_listing_runs_everything(self):
        _, v, _ = self.run_gate("app-vault", "pull_request", {"pull_request": {"number": 7, "changed_files": 5}},
                                self.pr_files("docs/x.md"))
        self.assertEqual(v["run"], "true")

    def test_dispatch_runs_everything(self):
        _, v, _ = self.run_gate("core", "workflow_dispatch", {}, None)
        self.assertEqual(v["run"], "true")

    def test_push(self):
        def get(url, token):
            assert url.endswith("/compare/aaaa...bbbb"), url
            return {"status": "ahead", "files": [{"filename": "docs/x.md"}]}
        _, v, _ = self.run_gate("core", "push", {"before": "aaaa", "after": "bbbb"}, get)
        self.assertEqual(v["run"], "false")
        _, v, _ = self.run_gate("core", "push", {"before": "0" * 40, "after": "bbbb"}, None)
        self.assertEqual(v["run"], "true")
        _, v, _ = self.run_gate("core", "push", {"before": "aaaa", "after": "bbbb", "forced": True}, None)
        self.assertEqual(v["run"], "true")

    def test_unknown_workflow_is_refused(self):
        code, _, out = self.run_gate("nope", "push", {}, None)
        self.assertEqual(code, 1)


class Check(unittest.TestCase):
    def test_this_repository(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            code = changes.check(ROOT)
        self.assertEqual(code, 0, buf.getvalue())


if __name__ == "__main__":
    unittest.main(verbosity=2)
