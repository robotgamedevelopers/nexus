"""Select small code-bound checks from CTest JSON. Never run an empty lane."""
import json
from pathlib import Path
import re
import sys

# Require the baseline walks as well as any new registered pairs. Selecting by
# test name alone would miss e.g. the jobs owned_restart / owned_split checks.
BASE = {
    "jobs": {"AppJobsTrace"},
    "store": {"AppStoreTrace"},
    "sync": {"AppSyncTrace", "AppSyncCursorTrace"},
    "bus": {"AppBusTrace"},
    "drivers": {"AppDriversTrace"},
    "broker": {"AppBrokerTrace", "AppRuntimeTrace"},
}


def select(layer, tests):
    names, targets = [], set()
    clean, reversed_walks = set(), set()
    for test in tests:
        args = dict(arg[2:].split("=", 1) for arg in test["command"]
                    if arg.startswith("-D") and "=" in arg)
        module = args["MODULE"]
        if args.get("WALK"):
            # Leave repeated random seeds to nightly. Retain every fault,
            # including a driver's unverified-cli scenario expected to pass.
            if args["SEED"] != "1" and not args.get("FAULTY"):
                continue
            targets.add(Path(args["WALK"]).name)
            if args["EXPECT"] == "pass" and not args.get("FAULTY"):
                clean.add(module)
            elif args["EXPECT"] in ("deadlock", "invariant") and args.get("FAULTY"):
                reversed_walks.add(module)
        elif module not in ("BusTick", "BrokerCopy"):
            # These two small recovery specs also have abstract witnesses.
            # Other exhaustive models and their witnesses run nightly.
            continue
        names.append(test["name"])

    missing = (BASE[layer] | clean | reversed_walks) - (clean & reversed_walks)
    if missing:
        raise ValueError(f"Missing seed-1 walk or reversal for {sorted(missing)}")
    pattern = "^(" + "|".join(map(re.escape, names)) + ")$"
    return [pattern, *sorted(targets)]


def self_test():
    def case(name, module, walk, extra):
        return {"name": name, "command": ["cmake", "-DMODULE=" + module,
                                         "-DWALK=/build/" + walk, *extra]}
    cases = []
    for stem, module in (("trace", "AppJobsTrace"), ("owned", "OwnedRestartTrace")):
        cases.append(case(stem, module, stem, ["-DSEED=1", "-DEXPECT=pass"]))
        cases.append(case(stem + "_split", module, stem,
                          ["-DSEED=1", "-DEXPECT=invariant", "-DFAULTY=split"]))
    more = [case("trace_2", "AppJobsTrace", "trace", ["-DSEED=2", "-DEXPECT=pass"]),
            {"name": "large", "command": ["cmake", "-DMODULE=AppJobs"]}]
    if select("jobs", cases + more) != ["^(trace|trace_split|owned|owned_split)$", "owned", "trace"]:
        raise AssertionError("wrong checks or build targets")
    for i in range(len(cases)):
        try:
            select("jobs", cases[:i] + cases[i+1:] + more)
        except ValueError:
            continue
        raise AssertionError("incomplete pair accepted")


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test()
    else:
        print(*select(sys.argv[1], json.load(sys.stdin)["tests"]), sep="\n")
