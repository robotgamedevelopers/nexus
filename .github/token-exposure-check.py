#!/usr/bin/env python3
"""Keeps the run's token away from code that does not need it (security audit r1, supply chain).

Every nexus job runs on the fleet's own runners, which are long-lived and shared: a pull request's job and a later job
on main run as the same login on the same machine. So the token a job holds is given only to the steps that use it:

  1. every actions/checkout sets persist-credentials: false, so no token is left in .git/config for the job's other
     steps (or for whatever an earlier job on the machine left running) to read;
  2. no workflow-level or job-level env names github.token or secrets.*: a token goes in the env of the step that calls
     GitHub with it, never in every step's;
  3. a job that can write (any `write` permission, or write-all) has no `pull_request_target` or `workflow_run` trigger
     in its workflow: those run the base repository's token beside a fork's code.

  python3 -I .github/token-exposure-check.py [ROOT]    checks ROOT/.github/workflows and ROOT/.github/actions; exit 1
  python3 -I .github/token-exposure-check.py --selftest  each rule refuses its planted case, and the good case passes
Needs PyYAML (the fleet's Linux runners have it: nova-fleet runner-packages).
"""
import glob
import os
import re
import sys

import yaml

TOKEN = re.compile(r"\$\{\{\s*(github\.token|secrets\.[A-Za-z0-9_]+)\s*\}\}")


def load(path):
    with open(path, encoding="utf-8") as stream:
        return yaml.safe_load(stream) or {}


def triggers(doc):
    on = doc.get(True, doc.get("on"))  # PyYAML reads the bare key `on` as True
    if isinstance(on, str):
        return {on}
    if isinstance(on, list):
        return set(on)
    if isinstance(on, dict):
        return set(on)
    return set()


def writes(permissions):
    if permissions in ("write-all",):
        return True
    return isinstance(permissions, dict) and any(v == "write" for v in permissions.values())


def env_tokens(env):
    if not isinstance(env, dict):
        return []
    return [k for k, v in env.items() if isinstance(v, str) and TOKEN.search(v)]


def check_steps(where, steps, problems):
    for i, step in enumerate(steps or []):
        if not isinstance(step, dict):
            continue
        uses = str(step.get("uses", ""))
        if uses.startswith("actions/checkout@"):
            persist = (step.get("with") or {}).get("persist-credentials")
            if persist is not False and str(persist).lower() != "false":
                problems.append(f"{where}, step {i + 1} ({step.get('name', uses)}): actions/checkout without "
                                "persist-credentials: false leaves the token in .git/config")


def check_doc(name, doc, problems):
    names = env_tokens(doc.get("env"))
    if names:
        problems.append(f"{name}: the workflow's env gives every step a token ({', '.join(names)})")
    dangerous = triggers(doc) & {"pull_request_target", "workflow_run"}
    top = doc.get("permissions")
    for job_id, job in (doc.get("jobs") or {}).items():
        if not isinstance(job, dict):
            continue
        where = f"{name}, job {job_id}"
        names = env_tokens(job.get("env"))
        if names:
            problems.append(f"{where}: the job's env gives every step a token ({', '.join(names)}); give it to the "
                            "steps that call GitHub")
        if dangerous and writes(job.get("permissions", top)):
            problems.append(f"{where}: a token that can write, in a workflow run by {', '.join(sorted(dangerous))}")
        check_steps(where, job.get("steps"), problems)
    runs = doc.get("runs")
    if isinstance(runs, dict):
        check_steps(name, runs.get("steps"), problems)


def check(root):
    problems = []
    files = sorted(glob.glob(os.path.join(root, ".github/workflows/*.y*ml")) +
                   glob.glob(os.path.join(root, ".github/actions/*/action.y*ml")))
    if not files:
        return [f"no workflows under {root}/.github"]
    for path in files:
        check_doc(os.path.relpath(path, root), load(path), problems)
    return problems


GOOD = """
on: {push: {branches: [main]}, pull_request: {}}
permissions: {contents: read}
jobs:
  build:
    runs-on: [self-hosted, nexus-pr, Linux, X64]
    permissions: {contents: read, statuses: write}
    steps:
      - uses: actions/checkout@0000000000000000000000000000000000000000
        with: {persist-credentials: false}
      - name: Status
        env: {GH_TOKEN: "${{ github.token }}"}
        run: true
"""
PLANTED = {
    "checkout keeps the token": GOOD.replace("with: {persist-credentials: false}", "with: {fetch-depth: 1}"),
    "checkout with no with": GOOD.replace("        with: {persist-credentials: false}\n", ""),
    "job env token": GOOD.replace("    permissions: {contents: read, statuses: write}\n",
                                  "    permissions: {contents: read, statuses: write}\n"
                                  "    env: {GH_TOKEN: \"${{ github.token }}\"}\n"),
    "workflow env secret": GOOD.replace("permissions: {contents: read}\n",
                                        "permissions: {contents: read}\nenv: {T: \"${{ secrets.ANY }}\"}\n"),
    "pull_request_target with write": GOOD.replace("pull_request: {}", "pull_request_target: {}"),
}


def selftest():
    bad = 0
    problems = []
    check_doc("good", yaml.safe_load(GOOD), problems)
    if problems:
        print("::error title=token-exposure-check self-test::the good case failed: " + "; ".join(problems))
        bad = 1
    else:
        print("token-exposure-check, good: passes, as planted")
    for case, text in PLANTED.items():
        problems = []
        check_doc(case, yaml.safe_load(text), problems)
        if problems:
            print(f"token-exposure-check, {case}: refused, as planted ({problems[0]})")
        else:
            print(f"::error title=token-exposure-check self-test::the case '{case}' passed; it should fail")
            bad = 1
    return bad


def main():
    if sys.argv[1:] == ["--selftest"]:
        sys.exit(selftest())
    root = sys.argv[1] if len(sys.argv) > 1 else "."
    problems = check(root)
    for problem in problems:
        print(f"::error title=token-exposure-check::{problem}")
    if not problems:
        print("token-exposure-check: every checkout drops its token, no job or workflow hands one to every step, and "
              "no write token runs beside a fork's code")
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
