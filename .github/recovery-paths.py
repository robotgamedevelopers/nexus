"""Read NUL-separated git diff paths and emit the recovery job matrix."""
import json
import sys

LAYERS = {"broker", "bus", "drivers", "jobs", "store", "sync"}

# Follow the standalone walk builds, including their shared headers. Jobs
# reaches common through vault. The broker lane builds both app walks.
DEPENDENTS = {
    "app/cmake/": {"broker"},
    "app/common/": {"bus", "drivers", "jobs"},
    "app/store/": {"sync", "drivers"},
    "app/vault/": {"jobs"},
    "core/": {"jobs", "broker"},
}


def select(paths):
    selected = set()
    for name in paths:
        if (name.startswith(".github/recovery-") or name in {
            ".github/workflows/recovery-models.yml", ".github/ctest.sh",
            ".github/tla2tools.sha256", ".github/actions/fleet-build/action.yml",
            ".github/source-times.sh", ".github/everywhere.py",
        }):
            return sorted(LAYERS)
        for prefix, layers in DEPENDENTS.items():
            if name.startswith(prefix):
                selected.update(layers)
        if name.startswith(("app/models/", "app/tests/", "app/runtime/")) or name == "app/CMakeLists.txt":
            selected.add("broker")
        # Engine startup recovery is registered with bus. The engine also
        # connects the jobs ledger to the broker.
        if name.startswith(("app/engine/", "app/tests/engine_", "app/application/")):
            selected.update(("bus", "jobs", "broker"))
        if name.startswith("app/migration/"):
            selected.add("store")
        parts = name.split("/", 2)
        if len(parts) == 3 and parts[0] == "app" and parts[1] in LAYERS:
            selected.add(parts[1])
    return sorted(selected)


def self_test():
    examples = [
        (["docs/roadmap.sexp"], []),
        (["app/jobs/ledger.cpp"], ["jobs"]),
        (["app/jobs-old/ledger.cpp", "core-old/tests/walk.h"], []),
        (["app/engine/engine.cpp"], ["broker", "bus", "jobs"]),
        (["app/models/BrokerCopy.tla"], ["broker"]),
        (["app/tests/runtime_walk.cpp"], ["broker"]),
        (["app/tests/broker_copy_walk.cpp"], ["broker"]),
        (["app/cmake/app_inputs.cmake"], ["broker"]),
        (["app/store/journal.cpp"], ["drivers", "store", "sync"]),
        (["app/common/structural_scan.h"], ["bus", "drivers", "jobs"]),
        (["app/vault/src/redactor.cpp"], ["jobs"]),
        (["app/store/a", "app/jobs/b", "app/store/c"], ["drivers", "jobs", "store", "sync"]),
        ([".github/workflows/recovery-models.yml"], sorted(LAYERS)),
        ([".github/source-times.sh"], sorted(LAYERS)),
    ]
    for name in ("CMakeLists.txt", "tests/walk.h", "held/held.cpp", "platform/common.cpp",
                 "interface/interface.cpp", "cmake/tlc.cmake"):
        examples.append((["core/" + name], ["broker", "jobs"]))
    for layer in LAYERS:
        expected = ["drivers", "store", "sync"] if layer == "store" else [layer]
        examples.append((["app/" + layer + "/models/CMakeLists.txt"], expected))
    for names, expected in examples:
        actual = select(names)
        if actual != expected:
            raise SystemExit(f"{names}: expected {expected}, got {actual}")


if __name__ == "__main__":
    self_test()
    paths = sys.stdin.buffer.read().decode("utf-8", "surrogateescape").split("\0")
    print(json.dumps(select(paths)))
