"""The live git route's trace walk (models/GitRoutesTrace.tla): a seeded random walk of the person's edits to the server
profile's git_hosts (each AI's own alias for each host, each AI's extra repositories there, and a field elsewhere in
the list that does not read) and of the connections an AI's git names on its grant's socket. At each connection the
walk writes the list as config.json holds it, asks the launcher for the AI's --git-host values exactly as it gives them
(policy/nexus_policy.py git_host_flags), hands them to both drivers' grants, and asks each to decide the line the AI's
git sends ("@<host>/<owner>/<name>"): the rpc driver's (drivers/rpc/nexus_rpc/git_grant.py parse_routes,
split_request) in this process, and the Claude driver's (drivers/claude/src/git-grant.ts gitRoutes, gitRouteRequest)
in one Node process beside it, from its build (drivers/claude/dist). Each step is a record: the step and, for a
connection, what each driver decided. It writes them as a TLA+ module.

  python3 git_routes_walk.py SEED STEPS OUT.tla [--faulty-<fault>]

A fault is planted in the walk's use of the code, and the trace then has a step the model cannot take:
  any-repo     the rpc grant's routes take every repository (GitRoute.takes always true)
  any-owner    an "owner/*" takes any owner (git_grant.repo_matches)
  other-alias  an AI with a list and no alias of its own for a host is routed on another AI's alias there
  fallback     a list that does not read is read without its bad field, as if it fell back to the rest
  any-host     a connection naming a host the driver has no route for is taken by its first route, on trust

The model's names map to the code's: hosts h1 and h2 are git-one.example and git-two.example, h3 git-three.example on
no list; AIs a and b are ann and bob (ann's home is git-one.example:own/alpha, bob's on github.com); owners o1 and o2
are own and own-x (one starts with the other); names n1 and n2 alpha and beta; aliases x1 and x2 are the host's name
with -x1 or -x2. No network, no time, no files but OUT: the launcher's and the drivers' functions are pure.

The launcher's module imports starlark for its rules, which the git hosts' functions never use: when the interpreter
has none (the model job's python3), a stand-in module is put in its place before the import.
"""
import json
import os
import random
import shutil
import subprocess
import sys
import types
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "policy"))
sys.path.insert(0, str(ROOT / "drivers" / "rpc"))
try:
    import starlark  # noqa: F401
except ModuleNotFoundError:
    sys.modules["starlark"] = types.ModuleType("starlark")
import nexus_policy  # noqa: E402
from nexus_rpc import git_grant  # noqa: E402

AIS = {"a": "ann", "b": "bob"}
HOSTS = {"h1": "git-one.example", "h2": "git-two.example"}
OTHER = ("h3", "git-three.example")
OWNERS = {"o1": "own", "o2": "own-x"}
NAMES = {"n1": "alpha", "n2": "beta"}
ALIASES = ("x1", "x2")
STAR = "*"
HOME = {"a": f"git@{HOSTS['h1']}:own/alpha.git", "b": "https://github.com/own/beta"}
PATTERNS = [(o, n) for o in OWNERS for n in (*NAMES, STAR)]
REPOS = [(o, n) for o in OWNERS for n in NAMES]
FAULTS = ("any-repo", "any-owner", "other-alias", "fallback", "any-host")

# The Claude driver's decision, one JSON line in and one out: {routes, asked} -> {ran: {host, alias, repository}} or
# {refused: why}.
NODE_SCRIPT = r"""
const {gitRoutes, gitRouteRequest} = await import(process.argv[1]);
const rl = (await import('node:readline')).createInterface({input: process.stdin});
for await (const line of rl) {
    const {routes, asked} = JSON.parse(line);
    let answer;
    try {
        const {route, repository} = gitRouteRequest(asked, gitRoutes(routes));
        answer = {ran: {host: route.host, alias: route.alias, repository}};
    } catch (error) {
        answer = {refused: String(error.message)};
    }
    process.stdout.write(JSON.stringify(answer) + '\n');
}
"""


class Claude:
    """The Claude driver's decision in one Node process, from its build."""

    def __init__(self):
        node = os.environ.get("NEXUS_NODE") or shutil.which("node")
        grant = ROOT / "drivers" / "claude" / "dist" / "src" / "git-grant.js"
        if not node:
            sys.exit("git_routes_walk: no node on PATH: the walk asks the Claude driver too (Node 20.19 or newer)")
        if not grant.exists():
            sys.exit(f"git_routes_walk: {grant} does not exist: build the Claude driver first, with `npm ci && npm run "
                     "build` in drivers/claude")
        self.proc = subprocess.Popen([node, "--input-type=module", "-e", NODE_SCRIPT, grant.as_uri()],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def decide(self, routes, asked):
        self.proc.stdin.write(json.dumps({"routes": routes, "asked": asked}) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            sys.exit("git_routes_walk: the Claude driver's decision ended")
        return json.loads(line)

    def close(self):
        self.proc.stdin.close()
        self.proc.wait(10)


def concrete_alias(h, x):
    return f"{HOSTS[h]}-{x}".replace(".", "-")


def abstract_alias(text):
    for h in HOSTS:
        for x in ALIASES:
            if concrete_alias(h, x) == text:
                return x
    raise AssertionError(f"an alias the walk never gave: {text}")


def pattern_text(p):
    return OWNERS[p[0]] + "/" + (STAR if p[1] == STAR else NAMES[p[1]])


class World:
    def __init__(self, seed, faulty):
        self.rng = random.Random(seed)
        self.faulty = faulty
        self.alias = {h: {a: None for a in AIS} for h in HOSTS}
        self.repos = {h: {a: frozenset() for a in AIS} for h in HOSTS}
        self.bad = False

    def config(self, with_bad=True):
        hosts = {}
        for h, host in HOSTS.items():
            entry = {"user": "git", "port": 22, "host_key": host,
                     "aliases": {AIS[a]: concrete_alias(h, x) for a, x in self.alias[h].items() if x is not None}}
            repos = {AIS[a]: sorted(pattern_text(p) for p in s) for a, s in self.repos[h].items() if s}
            if self.bad and with_bad and h == "h1":
                repos["zz"] = ["*/*"]       # a field that does not read: the whole list is refused
            if repos:
                entry["repos"] = repos
            hosts[host] = entry
        return {"git_hosts": hosts}

    def flags(self, a):
        """The launcher's --git-host values for AI a, with the walk's planted faults."""
        config = self.config(with_bad=self.faulty != "fallback")
        values, _ = nexus_policy.git_host_flags(config, AIS[a], HOME[a])
        if self.faulty == "other-alias":
            listed = config["git_hosts"]
            for h, host in HOSTS.items():
                aliases = listed[host]["aliases"]
                mine = listed[host].get("repos", {}).get(AIS[a])
                others = sorted(v for k, v in aliases.items() if k != AIS[a])
                if mine and AIS[a] not in aliases and others and nexus_policy.git_hosts(config)[1] is None:
                    values.append(json.dumps({"host": host, "user": "git", "port": 22, "host_key": host,
                                              "alias": others[0], "repositories": mine},
                                             sort_keys=True, separators=(",", ":")))
        return values

    def rpc(self, values, asked):
        try:
            routes = git_grant.parse_routes(values)
            host, _, rest = asked[1:].partition("/")
            if self.faulty == "any-host" and routes and host not in {route.host for route in routes}:
                asked = f"@{routes[0].host}/{rest}"
            route, repository = git_grant.split_request(asked, routes)
        except ValueError as error:
            return {"refused": str(error)}
        return {"ran": {"host": route.host, "alias": route.alias, "repository": repository}}


def abstract_outcome(answer):
    if "refused" in answer:
        return {"outcome": "refused", "alias": "none"}
    return {"outcome": "ran", "alias": abstract_alias(answer["ran"]["alias"])}


def walk(seed, steps, faulty):
    world = World(seed, faulty)
    claude = Claude()
    rows = []
    patches = []
    if faulty == "any-repo":
        patches.append((git_grant.GitRoute, "takes", git_grant.GitRoute.takes))
        git_grant.GitRoute.takes = lambda self, repository: True
    if faulty == "any-owner":
        patches.append((git_grant, "repo_matches", git_grant.repo_matches))
        git_grant.repo_matches = lambda pattern, repository: pattern.endswith("/*") or pattern == repository
    rng = world.rng
    try:
        for _ in range(steps):
            roll = rng.random()
            if roll < 0.2:
                h, a = rng.choice(sorted(HOSTS)), rng.choice(sorted(AIS))
                v = rng.choice([None, *ALIASES, *ALIASES])
                world.alias[h][a] = v
                rows.append({"op": "edit-alias", "host": h, "ai": a, "val": v or "none"})
            elif roll < 0.4:
                h, a = rng.choice(sorted(HOSTS)), rng.choice(sorted(AIS))
                s = frozenset(p for p in PATTERNS if rng.random() < 0.3)
                world.repos[h][a] = s
                rows.append({"op": "edit-repos", "host": h, "ai": a, "val": s})
            elif roll < 0.45:
                world.bad = rng.random() < 0.25
                rows.append({"op": "edit-bad", "val": world.bad})
            else:
                a = rng.choice(sorted(AIS))
                h = rng.choice([*sorted(HOSTS), *sorted(HOSTS), OTHER[0]])
                host = HOSTS.get(h, OTHER[1])
                # Half the time a repository the AI's list or home there names, so runs are common; else any.
                named = sorted({(o, n) for (o, n) in REPOS for p in world.repos.get(h, {}).get(a, ())
                                if p[0] == o and p[1] in (n, STAR)} | ({("o1", "n1")} if (a, h) == ("a", "h1") else set()))
                o, n = rng.choice(named) if named and rng.random() < 0.5 else rng.choice(REPOS)
                asked = f"@{host}/{OWNERS[o]}/{NAMES[n]}" + rng.choice(["", ".git"])
                values = world.flags(a)
                mine = world.rpc(values, asked)
                theirs = claude.decide(values, asked)
                if "ran" in mine and mine["ran"]["repository"] != f"{OWNERS[o]}/{NAMES[n]}":
                    raise AssertionError(f"the rpc grant asks for another repository than the one named: {mine}")
                if "ran" in mine and mine["ran"]["host"] != host and faulty != "any-host":
                    raise AssertionError(f"the rpc grant reaches another host than the one named: {mine}")
                rows.append({"op": "ask", "ai": a, "host": h, "repo": (o, n),
                             "rpc": abstract_outcome(mine), "claude": abstract_outcome(theirs)})
    finally:
        for owner, name, value in patches:
            setattr(owner, name, value)
        claude.close()
    return rows


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, str):
        return '"' + value + '"'
    if isinstance(value, tuple):
        return "<<" + ", ".join(tla(v) for v in value) + ">>"
    if isinstance(value, frozenset):
        return "{" + ", ".join(tla(v) for v in sorted(value)) + "}"
    if isinstance(value, dict):
        return "[" + ", ".join(f"{k} |-> {tla(v)}" for k, v in value.items()) + "]"
    raise TypeError(value)


def write(rows, out):
    body = [tla(r) for r in rows]
    Path(out).write_text(
        "------------------------- MODULE GitRoutesTraceData -------------------------\n"
        "\\* Written by tests/policy/git_routes_walk.py: the trace GitRoutesTrace.tla checks.\n"
        "Trace == <<\n    " + ",\n    ".join(body) + "\n>>\n"
        "=============================================================================\n")


def main(argv):
    faulty = None
    rest = []
    for arg in argv:
        if arg.startswith("--faulty-"):
            faulty = arg[len("--faulty-"):]
            if faulty not in FAULTS:
                sys.exit(f"git_routes_walk: unknown fault {faulty} (one of {', '.join(FAULTS)})")
        else:
            rest.append(arg)
    if len(rest) != 3:
        sys.exit(__doc__)
    seed, steps, out = int(rest[0]), int(rest[1]), rest[2]
    rows = walk(seed, steps, faulty)
    write(rows, out)
    asks = [r for r in rows if r["op"] == "ask"]
    ran = sum(r["rpc"]["outcome"] == "ran" for r in asks)
    print(f"git_routes_walk: seed {seed}, {len(rows)} steps, {len(asks)} connections, {ran} ran, "
          f"{len(asks) - ran} refused" + (f", fault {faulty}" if faulty else ""))
    if not faulty and (ran == 0 or ran == len(asks)):
        sys.exit("git_routes_walk: the walk reached only one outcome: it checks nothing")


if __name__ == "__main__":
    main(sys.argv[1:])
