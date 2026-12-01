"""The driver tables as the server serves them, for the driver's tests and walks (docs/driver-protocol.md "The driver's
tables"): DRIVER_TABLES as policy/rules/server/accounts.star holds it, read here as data (a literal of strings,
numbers, booleans, lists and dicts, strings joined by +), so that a walk run under a bare python3 needs nothing
installed. The policy's own test (policy/native driver_tables) holds the rules' answer to the same literal.

Importing this module serves them: they are put in NEXUS_DRIVER_TABLES, as the server puts them in a driver's
environment, so that every driver a test starts gets them too."""

import ast
import copy
import json
import os
from pathlib import Path

RULES = Path(__file__).resolve().parents[2] / "policy/rules/server/accounts.star"
CASES = Path(__file__).resolve().parents[2] / "tests/policy/fixtures/driver-tables"


def _value(node):
    if isinstance(node, ast.Constant) and (node.value is None or type(node.value) in (str, int, float, bool)):
        return node.value
    if isinstance(node, ast.Dict) and None not in node.keys:
        return {_value(k): _value(v) for k, v in zip(node.keys, node.values)}
    if isinstance(node, ast.List):
        return [_value(item) for item in node.elts]
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        left, right = _value(node.left), _value(node.right)
        if isinstance(left, str) and isinstance(right, str):
            return left + right
    raise ValueError(f"{RULES}:{getattr(node, 'lineno', '?')}: DRIVER_TABLES holds something that is not data")


def read():
    """DRIVER_TABLES from the server's rules, as a fresh object."""
    for node in ast.parse(RULES.read_text(encoding="utf-8"), str(RULES)).body:
        if isinstance(node, ast.Assign) and [getattr(t, "id", None) for t in node.targets] == ["DRIVER_TABLES"]:
            return _value(node.value)
    raise ValueError(f"{RULES} assigns no DRIVER_TABLES")


def text(**sections):
    """The tables as the server serves them, as JSON, with each named section's keys replaced by the given ones."""
    tables = read()
    for name, values in sections.items():
        tables[name] = {**tables[name], **copy.deepcopy(values)}
    return json.dumps(tables)


def cases(name):
    """A shared case table (tests/policy/fixtures/driver-tables/<name>.json): the Rust policy test answers it from the
    rules, the driver's tests from the driver."""
    return json.loads((CASES / f"{name}.json").read_text(encoding="utf-8"))


os.environ["NEXUS_DRIVER_TABLES"] = text()
