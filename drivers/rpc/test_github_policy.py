"""Server-owned GitHub policy data for the RPC broker. Refresh with python3 drivers/rpc/test_github_policy.py --write."""
import ast
import json
from pathlib import Path
import sys
import unittest

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[1] / "policy/rules/server/github.star"
PACKAGE = HERE / "nexus_rpc/github_policy.json"


def package():
    # Copy only literal tables. Never run Starlark or read an applied bundle while building the driver.
    tables = {}
    for node in ast.parse(SOURCE.read_text(encoding="utf-8")).body:
        if not isinstance(node, ast.Assign):
            continue
        name = node.targets[0].id
        if name.startswith(("GH_", "API_")) or name in ("GRAPHQL_MUTATIONS", "RELEASE_VALUES", "RELEASE_SWITCHES"):
            tables[name] = ast.literal_eval(node.value)
    rows = (f'  "{k}": {json.dumps(v, sort_keys=True)}' for k, v in sorted(tables.items()))
    return ("{\n" + ",\n".join(rows) + "\n}\n").encode()


class GithubPolicy(unittest.TestCase):
    def test_server_tables_are_current(self):
        self.assertEqual(package(), PACKAGE.read_bytes(), "Refresh github_policy.json and review the data pin.")


if __name__ == "__main__":
    if sys.argv[1:] == ["--write"]:
        PACKAGE.write_bytes(package())
    else:
        unittest.main()
