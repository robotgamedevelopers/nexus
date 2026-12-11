"""Deterministic unit tests for tools/nexus-service-manifest (zero network, zero real clock)."""
import json
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOL_PATH = ROOT / "tools" / "nexus-service-manifest"


def quoted(s):
    return {"__ansible_unsafe": s}


def service(name, argv, **fields):
    row = dict(name=name, argv=[quoted(a) for a in argv], enabled=False, every=0,
               keepalive=True, env={}, keys=[], seat="")
    row.update(fields)
    return row


def run_manifest(inventory_text, host="node", home="/srv/fleet account", takes=("worker",), extra_args=()):
    args = [sys.executable, "-I", str(TOOL_PATH), "--host", host, "--home", home]
    for name in takes:
        args += ["--take", name]
    args.extend(extra_args)
    return subprocess.run(args, input=inventory_text, capture_output=True, text=True, timeout=5)


def make_inv(rows, nova_os="darwin"):
    return json.dumps({"_meta": {"hostvars": {"node": {"nova_services": rows, "nova_os": nova_os}}}})


class NexusServiceManifestTests(unittest.TestCase):
    def test_valid_projection_and_secret_wrapping(self):
        worker = service("sprint-worker", ["nova-sprint", "worker", "--", "${not-a-shell}"], log=quoted("~/worker log"))
        worker.update(env={"NOVA_LABEL": quoted("{{literal}}")}, seat="tools", keys=["MODEL_KEY"])
        dispatch = service("scheduled", ["nova-bus", "who"])
        dispatch.update(every=90, keepalive=False)
        external = service("external", ["/bin/false"])
        external["enabled"] = True

        inv = json.dumps({"_meta": {"hostvars": {
            "node": {"nova_services": [worker, dispatch, external], "nova_os": "darwin"},
            "remote": {"nova_services": [external]},
        }}})
        res = run_manifest(inv, takes=("scheduled", "sprint-worker"))
        self.assertEqual(res.returncode, 0, res.stderr)
        doc = json.loads(res.stdout)
        self.assertEqual(doc["version"], 1)
        jobs = doc["services"]
        self.assertEqual(len(jobs), 2)
        self.assertEqual(jobs[0]["every"], 90)
        self.assertEqual(jobs[0]["owner"], "nexus-server")
        self.assertEqual(jobs[0]["argv"], ["/srv/fleet account/.local/bin/nova-bus", "who"])
        self.assertEqual(jobs[1]["feature"], "sprint")
        self.assertEqual(jobs[1]["env"]["NOVA_LABEL"], "{{literal}}")
        self.assertEqual(jobs[1]["log"], "/srv/fleet account/worker log")
        self.assertEqual(jobs[1]["argv"], [
            "/srv/fleet account/.local/bin/nova-secrets", "exec",
            "--store", "/srv/fleet account/.local/share/nova/secrets",
            "--as", "tools",
            "--key", "/srv/fleet account/.config/nova-secrets/tools.key",
            "--sops", "/opt/homebrew/bin/sops",
            "--only", "MODEL_KEY", "--",
            "nova-sprint", "worker", "--", "${not-a-shell}",
        ])

    def test_rejects_empty_cli_flags_instead_of_fallback(self):
        row = service("worker", ["nova-bus", "who"], seat="tools", keys=["MODEL_KEY"])
        inv = make_inv([row], nova_os="linux")
        for flag in ("--bin-dir", "--path", "--store", "--key-dir", "--sops"):
            res = run_manifest(inv, takes=("worker",), extra_args=(flag, ""))
            self.assertNotEqual(res.returncode, 0, f"{flag} '' should fail closed")
            self.assertEqual(res.stdout, "")

    def test_rejects_empty_path_even_when_row_overrides_path(self):
        row = service("worker", ["nova-bus", "who"], env={"PATH": quoted("/usr/bin:/bin")})
        inv = make_inv([row], nova_os="linux")
        res = run_manifest(inv, takes=("worker",), extra_args=("--path", ""))
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(res.stdout, "")

    def test_rejects_duplicate_keys_and_oversized_synthesized_argv(self):
        dup = service("worker", ["nova-bus", "who"], seat="tools", keys=["KEY_A", "KEY_A"])
        res = run_manifest(make_inv([dup]), takes=("worker",))
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("duplicate secret key", res.stderr)

        big_keys = [f"K_{i:04d}_" + ("X" * 30) for i in range(900)]
        big = service("worker", ["nova-bus", "who"], seat="tools", keys=big_keys)
        res2 = run_manifest(make_inv([big]), takes=("worker",))
        self.assertNotEqual(res2.returncode, 0)
        self.assertIn("32768 bytes", res2.stderr)

    def test_rejects_invalid_rows_and_deep_json_without_traceback(self):
        worker = service("worker", ["nova-bus", "who"])
        cases = [
            make_inv([dict(worker, enabled=True)]),
            make_inv([dict(worker, seat="../other", keys=["MODEL_KEY"])]),
            make_inv([dict(worker, seat="tools", keys=["MODEL_KEY"], env={"MODEL_KEY": quoted("secret-val")})]),
            make_inv([dict(worker, env={"PATH": quoted(":/bin")})]),
            make_inv([dict(worker, env={"HOME": quoted("relative")})]),
            make_inv([dict(worker, every=True, keepalive=True)]),
            make_inv([dict(worker, every=4294967296, keepalive=False)]),
            make_inv([dict(worker, argv=[quoted("./relative")])]),
            make_inv([dict(worker, log=quoted("~other/x.log"))]),
            make_inv([worker, worker]),
            '{"_meta": {"hostvars": {"node": {"nova_services": [], "nova_services": []}}}}',
            ("[" * 1200) + ("]" * 1200),
        ]
        for payload in cases:
            res = run_manifest(payload, takes=("worker",))
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(res.stdout, "")
            self.assertNotIn("Traceback", res.stderr)
            self.assertNotIn("secret-val", res.stderr)

    def test_rejects_output_exceeding_1mib_utf8_bytes(self):
        # Construct 40 services each with ~28 KiB env value so projected JSON exceeds 1 MiB.
        big_val = quoted("A" * 28000)
        rows = [service(f"svc_{i}", ["/bin/true"], env={"BIG": big_val}) for i in range(40)]
        takes = tuple(f"svc_{i}" for i in range(40))
        res = run_manifest(make_inv(rows), takes=takes)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("1 MiB", res.stderr)


if __name__ == "__main__":
    unittest.main()
