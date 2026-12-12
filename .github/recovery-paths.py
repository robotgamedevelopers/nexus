"""Read NUL-separated git diff paths and emit the recovery job matrix."""
import json
import sys

LAYERS = {"broker", "bus", "drivers", "jobs", "store", "sync"}


def select(paths):
    selected = set()
    for name in paths:
        if (name.startswith(".github/recovery-") or name in {
            ".github/workflows/recovery-models.yml", ".github/ctest.sh",
            ".github/tla2tools.sha256", ".github/actions/fleet-build/action.yml",
        }):
            return sorted(LAYERS)
        if name == "core/cmake/tlc.cmake":
            selected.update(("jobs", "broker"))
        if name.startswith(("app/models/", "app/tests/broker", "app/tests/fuzz_broker",
                            "app/runtime/", "app/tests/runtime_")) or name in {
            "app/CMakeLists.txt", "app/tests/CMakeLists.txt",
        }:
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
        (["app/jobs-old/ledger.cpp"], []),
        (["app/engine/engine.cpp"], ["broker", "bus", "jobs"]),
        (["app/models/BrokerCopy.tla"], ["broker"]),
        (["app/tests/runtime_walk.cpp"], ["broker"]),
        (["app/tests/broker_copy_walk.cpp"], ["broker"]),
        (["app/store/a", "app/jobs/b", "app/store/c"], ["jobs", "store"]),
        ([".github/workflows/recovery-models.yml"], sorted(LAYERS)),
    ]
    for layer in LAYERS:
        examples.append((["app/" + layer + "/models/CMakeLists.txt"], [layer]))
    for names, expected in examples:
        actual = select(names)
        if actual != expected:
            raise SystemExit(f"{names}: expected {expected}, got {actual}")


if __name__ == "__main__":
    self_test()
    paths = sys.stdin.buffer.read().decode("utf-8", "surrogateescape").split("\0")
    print(json.dumps(select(paths)))
