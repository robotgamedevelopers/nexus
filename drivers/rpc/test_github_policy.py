"""Server-owned GitHub policy data for the RPC broker. Refresh with python3 drivers/rpc/test_github_policy.py --write."""
import ast
import hashlib
import itertools
import json
from pathlib import Path
import sys
import unittest
from unittest import mock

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


def routes(pattern):
    samples = {"*": "topic", "**": "part/file", "#": "42", "@": "issues"}
    for parts in itertools.product(*(token.split("|") for token in pattern.split("/"))):
        yield "/".join(samples.get(part, part) for part in parts)


def cases(data):
    """The reviewed broker's decisions, at the gh_argv boundary. No call is ever run."""
    for command, subs in data["GH_SUBCOMMANDS"].items():
        if command == "api":
            continue
        if subs is None:
            yield [command], True
        else:
            for sub in subs:
                yield [command, sub, "--repo", "o/r"], True
            yield [command, "not-offered"], False
    for mutation in data["GRAPHQL_MUTATIONS"]:
        yield ["api", "graphql", "-f", f"query=mutation {{ {mutation}(input: {{}}) {{ id }} }}"], True
    yield ["api", "graphql", "-f", "query=mutation { unlisted(input: {}) { id } }"], False
    for pattern in data["API_ACCOUNT_READS"]:
        for path in routes(pattern):
            if path != "graphql":
                yield ["api", path], True
    for prefix in data["API_REPO_READS"]:
        yield ["api", "repos/o/r/" + prefix], True
        yield ["api", "-X", "HEAD", "repos/o/r/" + prefix + "/one"], True
        yield ["api", "repos/o/r/" + prefix + "-extra"], False
    writes = {}
    for verbs, pattern in data["API_WRITES"]:
        for path in routes(pattern):
            writes.setdefault(path, set()).update(verbs.split())
    for path, allowed in writes.items():
        for method in ("PUT", "POST", "PATCH", "DELETE"):
            yield ["api", "-X", method, "repos/o/r/" + path], method in allowed


class GithubPolicy(unittest.TestCase):
    def test_server_tables_are_current(self):
        from nexus_rpc import broker_tools
        self.assertEqual(package(), PACKAGE.read_bytes().replace(b"\r\n", b"\n"),
                         "Refresh github_policy.json and review the data pin.")
        self.assertEqual(json.loads(package()), broker_tools._github_policy())

    def test_reviewed_broker_decisions(self):
        from nexus_rpc import broker_tools
        rows = []
        for args, allow in cases(json.loads(package())):
            with self.subTest(args=args):
                if allow:
                    decision = broker_tools.gh_argv(args, gh="dummy")
                    self.assertEqual(decision, ["dummy", *args])
                else:
                    with self.assertRaises(ValueError) as error:
                        broker_tools.gh_argv(args, gh="dummy")
                    decision = str(error.exception)
                rows.append([args, decision])
        # Snapshot produced by running these 402 inputs through the unmodified db87c4c8 gh_argv.
        # A wider table must not silently generate its own new expectations.
        self.assertEqual(hashlib.sha256(json.dumps(rows).encode()).hexdigest(),
                         "169a0656d8f7b67a4721d9d216ab717c44cc88b2ab3f8a2885ad7b5d1d9d404e")

    def test_missing_or_changed_data_refuses_calls(self):
        from nexus_rpc import broker_tools
        policy = json.loads(package())
        policy["GH_SUBCOMMANDS"]["pr"].append("unreviewed")
        self.addCleanup(broker_tools._github_policy.cache_clear)
        for read in ({"side_effect": FileNotFoundError()}, {"return_value": json.dumps(policy).encode()}):
            broker_tools._github_policy.cache_clear()
            with mock.patch.object(Path, "read_bytes", **read), self.assertRaisesRegex(ValueError, "policy data"):
                broker_tools.gh_argv(["pr", "list"], gh="dummy")


if __name__ == "__main__":
    if sys.argv[1:] == ["--write"]:
        PACKAGE.write_bytes(package())
    else:
        unittest.main()
