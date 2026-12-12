"""Resolve ambiguous matrix failures using the individual jobs in this attempt."""
import json
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import everywhere

NAME = "recovery-models-verdict"


def verdict(needs, jobs):
    selection = needs["changes"]
    trace = needs["trace"]["result"]
    if selection["result"] == "success":
        layers = json.loads(selection["outputs"]["layers"])
        if not isinstance(layers, list):
            raise ValueError("expected a recovery matrix")
        if not layers and trace == "skipped":
            return everywhere.judge(NAME, "2m", {"changes": selection}, None, [])
        if layers and trace == "success":
            return everywhere.judge(NAME, "2m", needs, None, [])

    # A matrix aggregate can say failure even when a runner hit its limit.
    # Require a completed failure for red. If detail is missing or contradicts
    # the aggregate, keep the check unverified instead of clearing it.
    incomplete = {"individual recovery results": {"result": None}}
    return everywhere.judge(NAME, "2m", incomplete, jobs, [])


def self_test():
    def check(layers, trace, legs, expected):
        needs = {"changes": {"result": "success", "outputs": {"layers": json.dumps(layers)}},
                 "trace": {"result": trace}}
        result = verdict(needs, legs)
        if result.state != expected or (expected == "not-verified" and not result.marker):
            raise SystemExit(result.line)

    cut = {"name": "recovery-models (broker)", "status": "completed", "conclusion": "timed_out"}
    failed = dict(cut, name="recovery-models (jobs)", conclusion="failure")
    check([], "skipped", [], "passed")
    check(["broker"], "success", [], "passed")
    check(["broker"], "skipped", [], "not-verified")
    check(["broker"], "failure", [cut], "not-verified")
    check(["broker"], "cancelled", [dict(cut, conclusion="cancelled")], "not-verified")
    check(["broker"], "failure", [dict(cut, conclusion="success")], "not-verified")
    check(["jobs"], "failure", [failed], "red")
    check(["broker"], "failure", None, "not-verified")
    check(["broker", "jobs"], "failure", [cut, failed], "red")


def main():
    needs = json.loads(os.environ["NEEDS"])
    jobs = None
    if needs["changes"]["result"] != "success" or needs["trace"]["result"] in ("failure", "cancelled"):
        try:
            jobs = everywhere.legs_from_api(NAME, set())
        except Exception as error:
            print(f"::warning::Could not read individual recovery jobs ({error})")
    result = verdict(needs, jobs)
    print(result.line)
    everywhere.write_outputs({"state": result.state, "marker": result.marker,
                              "verdict": result.line, "summary": result.markdown()})
    return int(result.state == "red")


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test()
    else:
        sys.exit(main())
