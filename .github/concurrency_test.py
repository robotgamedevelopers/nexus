#!/usr/bin/env python3
"""Every workflow's `concurrency` block, evaluated per event with a small evaluator of the expression subset the blocks
use (contexts, string literals, == != && || and format), with GitHub's rules (null and '' are false; && and || give an
operand). No network, no time. A workflow that triggers on pull_request must cancel only a pull_request run, and a run
that is not a pull request must never share a group with another run. Run: python3 -I .github/concurrency_test.py"""
import glob
import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOKEN = re.compile(r"\s*(?:(?P<str>'(?:[^']|'')*')|(?P<op>&&|\|\||==|!=|[(),!])|(?P<name>[A-Za-z_][\w.\-]*)|(?P<num>\d+))")


def parse(expr):
    toks, pos = [], 0
    expr = expr.strip()
    while pos < len(expr):
        m = TOKEN.match(expr, pos)
        if not m:
            raise ValueError(f"cannot parse {expr!r} at {pos}")
        toks.append((m.lastgroup, m.group(m.lastgroup)))
        pos = m.end()
    return toks


def truthy(v):
    return v not in (None, "", 0, False)


def evaluate(expr, ctx):
    toks, i = parse(expr), [0]

    def peek():
        return toks[i[0]] if i[0] < len(toks) else (None, None)

    def take():
        i[0] += 1
        return toks[i[0] - 1]

    def p_or():
        v = p_and()
        while peek() == ("op", "||"):
            take()
            r = p_and()
            v = v if truthy(v) else r
        return v

    def p_and():
        v = p_eq()
        while peek() == ("op", "&&"):
            take()
            r = p_eq()
            v = r if truthy(v) else v
        return v

    def p_eq():
        v = p_atom()
        while peek() in (("op", "=="), ("op", "!=")):
            op = take()[1]
            r = p_atom()
            same = str(v if v is not None else "").lower() == str(r if r is not None else "").lower()
            v = same if op == "==" else not same
        return v

    def p_atom():
        kind, val = take()
        if kind == "str":
            return val[1:-1].replace("''", "'")
        if kind == "num":
            return int(val)
        if (kind, val) == ("op", "("):
            v = p_or()
            assert take() == ("op", ")")
            return v
        if (kind, val) == ("op", "!"):
            return not truthy(p_atom())
        if kind == "name" and peek() == ("op", "("):
            take()
            args = []
            while peek() != ("op", ")"):
                args.append(p_or())
                if peek() == ("op", ","):
                    take()
            take()
            assert val == "format", f"function {val} is not in the subset"
            return re.sub(r"\{(\d+)\}", lambda m: str(args[1 + int(m.group(1))]), args[0])
        if kind == "name":
            return {"true": True, "false": False, "null": None}.get(val, ctx.get(val))
        raise ValueError(f"unexpected {kind} {val!r}")

    v = p_or()
    assert i[0] == len(toks), f"trailing tokens in {expr!r}"
    return v


def render(text, ctx):
    def one(m):
        v = evaluate(m.group(1), ctx)
        return str(v).lower() if isinstance(v, bool) else str(v if v is not None else "")
    return re.sub(r"\$\{\{(.*?)\}\}", one, text)


def concurrency(path):
    """(group, cancel-in-progress) as written under the top-level `concurrency:`, or None."""
    with open(path) as f:
        text = f.read()
    m = re.search(r"^concurrency:\n((?:  .*\n)+)", text, re.M)
    if not m:
        return None
    g = re.search(r"^  group: (.*)$", m.group(1), re.M).group(1)
    c = re.search(r"^  cancel-in-progress: (.*)$", m.group(1), re.M).group(1)
    return g, c


def event(name, ref, pr=None, run_id=900, sha="abc123"):
    ctx = {"github.workflow": "ci", "github.event_name": name, "github.ref": ref, "github.sha": sha,
           "github.run_id": run_id}
    if pr is not None:
        ctx["github.event.pull_request.number"] = pr
    return ctx


EVENTS = {
    "pull_request": event("pull_request", "refs/pull/7/merge", pr=7),
    "push main": event("push", "refs/heads/main"),
    "push v2": event("push", "refs/heads/v2"),
    "schedule": event("schedule", "refs/heads/main"),
    "workflow_dispatch": event("workflow_dispatch", "refs/heads/main"),
}


def table(path):
    g, c = concurrency(path)
    return {n: (render(g, ctx), render(c, ctx)) for n, ctx in EVENTS.items()}


class Concurrency(unittest.TestCase):
    def test_ci_per_event(self):
        t = table(os.path.join(HERE, "workflows", "ci.yml"))
        self.assertEqual(t["pull_request"], ("ci-pr-7", "true"))
        for n in ("push main", "push v2", "schedule", "workflow_dispatch"):
            self.assertEqual(t[n][1], "false", n)
            self.assertEqual(t[n][0], "ci-900", n)

    def test_pull_request_runs_share_a_group_per_number(self):
        p = os.path.join(HERE, "workflows", "ci.yml")
        g, _ = concurrency(p)
        a = render(g, event("pull_request", "refs/pull/7/merge", pr=7, run_id=1))
        b = render(g, event("pull_request", "refs/pull/7/merge", pr=7, run_id=2))
        c = render(g, event("pull_request", "refs/pull/8/merge", pr=8, run_id=3))
        self.assertEqual(a, b)
        self.assertNotEqual(a, c)

    def test_other_runs_never_share_a_group(self):
        g, _ = concurrency(os.path.join(HERE, "workflows", "ci.yml"))
        one = render(g, event("push", "refs/heads/main", run_id=1, sha="s"))
        two = render(g, event("push", "refs/heads/main", run_id=2, sha="s"))
        self.assertNotEqual(one, two)

    def test_no_workflow_cancels_anything_but_a_pull_request(self):
        for path in sorted(glob.glob(os.path.join(HERE, "workflows", "*.yml"))):
            c = concurrency(path)
            if c is None:
                continue
            for n, ctx in EVENTS.items():
                cancel = render(c[1], ctx)
                if n != "pull_request":
                    self.assertEqual(cancel, "false", f"{os.path.basename(path)} {n}")

    def test_a_pull_request_workflow_has_a_block(self):
        for path in sorted(glob.glob(os.path.join(HERE, "workflows", "*.yml"))):
            with open(path) as f:
                on = re.search(r"^on:\n((?:  .*\n|\n)+)", f.read(), re.M).group(1)
            if re.search(r"^  pull_request:", on, re.M):
                self.assertIsNotNone(concurrency(path), os.path.basename(path))


if __name__ == "__main__":
    import sys
    if "--table" in sys.argv:
        for n, (g, c) in table(os.path.join(HERE, "workflows", "ci.yml")).items():
            print(f"{n:18} group={g:12} cancel-in-progress={c}")
    else:
        unittest.main()
