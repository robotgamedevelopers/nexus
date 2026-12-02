"""Nexus's server-side driver_start policy hook. Run with python -I -m nexus_policy."""
import argparse
import errno
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile

from ai_identity import HomeUnreadable, bus_grants, bus_roster, resolve
import nova_steer

import starlark


MAX_SOURCE = 64 * 1024
EFFORTS = ("low", "medium", "high", "xhigh", "max")
PRIMARY_CONTEXT = "You are chatting with the user in Nexus. Help with the requests they make in this conversation."


def exec_with_context(program, arguments, flag, instructions):
    if any(arg.partition("=")[0] in ("--primary-context-fd", "--startup-context-fd") for arg in arguments):
        raise ValueError("the Nexus launcher supplies the startup descriptor")
    # Inside Nexus the nexus MCP tools replace the nova-* commands: the table in the instructions, the stand-ins on the PATH.
    nova_steer.steer_environment(os.environ)
    instructions = instructions.rstrip("\n") + "\n\n" + nova_steer.instructions()
    with tempfile.TemporaryFile() as descriptor:
        descriptor.write(instructions.encode("utf-8"))
        descriptor.seek(0)
        os.set_inheritable(descriptor.fileno(), True)
        os.execv(program, [program, *arguments, flag, str(descriptor.fileno())])


def publish_ai_info(identity, cwd, model, effort):
    directory = Path.home() / ".nexus/server/ai-info"
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    data = {"pronouns": identity.get("pronouns", ""), "repository": identity["repository"], "directories": list(dict.fromkeys(
        path for path in [cwd, *identity["writable_dirs"]] if path)), "model": model, "effort": effort}
    with tempfile.NamedTemporaryFile(mode="w", dir=directory, delete=False) as temp:
        try:
            json.dump(data, temp)
            temp.flush()
            os.replace(temp.name, directory / (identity["ai"] + ".json"))
        finally:
            Path(temp.name).unlink(missing_ok=True)


def read_profile_file(directory, name):
    fd = os.open(name, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=directory)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError(f"{name} must be a regular file with one link")
        data = stream.read(MAX_SOURCE + 1)
    if len(data) > MAX_SOURCE:
        raise ValueError(f"{name} exceeds {MAX_SOURCE} bytes")
    # The launcher's own words, never the codec's, so both launchers say the same (docs/launcher.md).
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise ValueError(f"{name} is not UTF-8 text") from None


# Arrays and objects nested deeper than this are no JSON here, whatever this interpreter's own recursion limit
# (json.loads raises RecursionError somewhere past it, at a depth its version decides): docs/launcher.md.
MAX_NESTING = 900


def nesting(text):
    """The deepest arrays and objects go in text, strings skipped."""
    depth = deepest = 0
    in_string = escaped = False
    for c in text:
        if in_string:
            if escaped:
                escaped = False
            elif c == "\\":
                escaped = True
            elif c == '"':
                in_string = False
        elif c == '"':
            in_string = True
        elif c in "[{":
            depth += 1
            deepest = max(deepest, depth)
        elif c in "]}":
            depth -= 1
    return deepest


def read_json(text, name):
    """The JSON in text, or the launcher's own words when it is not JSON: Python's decoder words its errors by its
    version, and the native launcher (src/server/launcher.cpp) says the same as this one (docs/launcher.md)."""
    if nesting(text) > MAX_NESTING:
        raise ValueError(f"{name} is not valid JSON")
    try:
        return json.loads(text)
    except (ValueError, RecursionError):
        raise ValueError(f"{name} is not valid JSON") from None


def settings(answer):
    if not isinstance(answer, dict) or answer.keys() - {"model", "effort"}:
        raise ValueError("driver_start must return a dictionary with only model and effort")
    if "model" in answer and (not isinstance(answer["model"], str) or
                              not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9._:/-]{0,63}", answer["model"])):
        raise ValueError("model must be a model identifier of 1 to 64 characters")
    if "effort" in answer and answer["effort"] not in EFFORTS:
        raise ValueError("effort must be one of " + ", ".join(EFFORTS))
    return answer


# Before nexus called its AIs "AI" (2026-11-25), a profile's policy.star read the AI's name as context["friend"] and
# its config.json kept the AIs' settings under "friends". For one release both still work, and say so in the server's
# log (old_name_notices, on stderr, which the server's log is): the context carries the name under "ai" and "friend",
# and an old "friends" also reads as "ais" ("ais" wins when both are there). Nexus itself writes only "ai" and "ais"
# (policy/example). The words stay here only.
OLD_NAME_NOTICE = "nexus_policy: old name read for one release, rename it: "


def old_name_notices(source, config):
    notices = []
    if re.search(r"""["']friend["']""", source):
        notices.append(OLD_NAME_NOTICE + 'policy.star says "friend" (context["friend"]); it is context["ai"] now')
    if "friends" in config:
        notices.append(OLD_NAME_NOTICE + 'config.json keeps the AIs\' settings under "friends"; it is "ais" now')
    return notices


def old_profile_names(context, config):
    if "ai" in context:
        context = {**context, "friend": context["ai"]}
    if "friends" in config and "ais" not in config:
        config = {**config, "ais": config["friends"]}
    return context, config


# Where the pure-Python engine answers by CPython's own rules and starlark-rust (the native launcher's engine) by
# Unicode's and the Starlark spec's, the reference takes the latter, so both launchers give a policy the same answer
# (docs/launcher.md, "Where the engines differ"). starlark-rust's methods cannot be changed from the host; the pure-
# Python engine's can, here, in the evaluator's own process only (evaluate). Each has a corpus case.
SEPARATORS = "\x1c\x1d\x1e\x1f"  # whitespace to CPython's str.isspace, never in Unicode's White_Space


def as_text(s):
    """s with U+001C to U+001F each swapped for a code point s does not hold (none is whitespace or a line break to
    CPython), and the function that swaps them back."""
    if not any(c in s for c in SEPARATORS):
        return s, lambda t: t
    free = (chr(p) for p in range(0xF0000, 0xFFFFE) if chr(p) not in s)
    there = {c: next(free) for c in SEPARATORS}
    to, back = str.maketrans(there), str.maketrans({v: k for k, v in there.items()})
    return s.translate(to), lambda t: t.translate(back)


def align_engine():
    from starlark.eval import builtins, methods, string_methods
    from starlark.eval.values import BuiltinFunction, StarlarkList

    def text_list(parts):
        return StarlarkList(list(parts), builtins._mut())

    # split, rsplit, strip, lstrip, rstrip and isspace with no argument: Unicode's whitespace, so U+001C to U+001F are
    # text.
    def spaced(name, original):
        def method(s, *args, **kwargs):
            given = args[0] if args else kwargs.get("sep", kwargs.get("chars"))
            if given is not None:
                return original(s, *args, **kwargs)
            t, back = as_text(s)
            answer = original(t, *args, **kwargs)
            if isinstance(answer, str):
                return back(answer)
            if isinstance(answer, bool):
                return answer
            return text_list(back(part) for part in answer)
        methods.register_string_method(name, method)

    for name in ("split", "rsplit", "strip", "lstrip", "rstrip", "isspace"):
        spaced(name, getattr(string_methods, "s_" + name))

    # splitlines: lines end at \n, \r\n and \r alone, as starlark-rust's do (CPython's also at \v, \f, \x1c to \x1e,
    # \x85, U+2028 and U+2029).
    def splitlines(s, keepends=False):
        lines, at = [], 0
        for match in re.finditer(r"\r\n|\r|\n", s):
            lines.append(s[at:match.end() if keepends else match.start()])
            at = match.end()
        if at < len(s):
            lines.append(s[at:])
        return text_list(lines)
    methods.register_string_method("splitlines", splitlines)

    # capitalize: the first character upper case, the rest lower, as starlark-rust's (CPython's takes the first
    # character's title case: "ßx" is "Ssx" there, "SSx" here).
    methods.register_string_method("capitalize", lambda s: s[:1].upper() + s[1:].lower())

    # int() and float() of text: ASCII digits only, as starlark-rust's (CPython's read every script's decimal digits).
    def ascii_only(original, what):
        def convert(x, *args, **kwargs):
            if isinstance(x, str) and not x.isascii():
                raise builtins.EvalError(f"{what}() of text that is not ASCII: {x!r}")
            return original(x, *args, **kwargs)
        return convert

    # sorted(reverse = True) keeps equal keys in their order, as the spec's and starlark-rust's do (the pure-Python
    # engine sorted and then reversed the whole list).
    def stable_sorted(x, *, key=None, reverse=False):
        if not reverse:
            return builtins.b_sorted(x, key=key)
        backwards = builtins.b_sorted(text_list(reversed(builtins._drain(x))), key=key)
        return text_list(reversed(list(backwards)))

    return {"int": BuiltinFunction(name="int", impl=ascii_only(builtins.b_int, "int")),
            "float": BuiltinFunction(name="float", impl=ascii_only(builtins.b_float, "float")),
            "sorted": BuiltinFunction(name="sorted", impl=stable_sorted)}


def evaluate(profile, context):
    directory = os.open(profile, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        source = read_profile_file(directory, "policy.star")
        config = read_json(read_profile_file(directory, "config.json"), "config.json")
    finally:
        os.close(directory)
    if not isinstance(config, dict):
        raise ValueError("config.json must contain a JSON object")
    for notice in old_name_notices(source, config):
        print(notice, file=sys.stderr)
    context, config = old_profile_names(context, config)
    # The host supplies plain, frozen data. No loader or host callbacks. A script
    # cannot print a protocol line, nor read hash(), whose value for text changed at every start (CPython hashes text
    # with a seed of its own each run; docs/launcher.md). Both module initialization and the hook are metered.
    module = starlark.exec_file(
        source + "\n_nexus_answer = driver_start(_nexus_context, _nexus_config)\n",
        filename="policy.star",
        predeclared={"_nexus_context": starlark.to_value(context), "_nexus_config": starlark.to_value(config)},
        universal={"print": None, "hash": None, **align_engine()}, max_steps=50000, max_allocs=2 * 1024 * 1024)
    answer = module.get("_nexus_answer")
    if not isinstance(answer, starlark.Dict) or len(answer) > 2:
        raise ValueError("driver_start must return a dictionary with only model and effort")
    return settings(dict(answer.items()))


def decision(profile, context):
    # Bound evaluation independently of the real driver's lifetime and its process
    # limits. The worker receives only the public context on stdin.
    try:
        run = subprocess.run([sys.executable, "-I", "-m", "nexus_policy", "_evaluate", str(profile)],
                             input=json.dumps(context), capture_output=True, text=True, timeout=3,
                             cwd="/", env={})
    except subprocess.TimeoutExpired:
        # The launcher's own words (the exception's name the interpreter's path): docs/launcher.md.
        raise ValueError("policy.star did not answer within 3 seconds") from None
    if run.returncode:
        raise ValueError(run.stderr.strip()[:500] or f"policy evaluator exited {run.returncode}")
    # The evaluator's only other stderr is its old-name notices: passed on to the server's log.
    for line in run.stderr.splitlines()[:4]:
        if line.startswith(OLD_NAME_NOTICE):
            print(line[:500], file=sys.stderr)
    return settings(json.loads(run.stdout))


def unknown_command(words):
    """A command this launcher does not have: a drivers file line written for another launcher (docs/launcher.md,
    "Commands"). The AI on it fails loudly, as a start's failure does: a stand-in hello and one error line naming the
    line and this launcher; argparse then gives the usage and exit 2. The native launcher names its build instead."""
    print(json.dumps({"kind": "hello", "protocol": 1, "harness": "claude", "features": ["limit"]}))
    cause = ("Nexus driver policy: " + " ".join(
        ("the Python launcher (nexus_policy) has no launcher command " + repr(words[0]) + ", so the drivers file line "
         "that starts `" + " ".join(words) + "` cannot start its AI here: it was written for a launcher that has the "
         "command").splitlines()))[:500]
    print(json.dumps({"kind": "error", "code": "other", "cause": cause,
                      "fix": "Point the line at the launcher of the build that wrote it, or change its command to one "
                             "this launcher has (docs/launcher.md, \"Commands\")."}))
    sys.stdout.flush()


def coerce_c_locale():
    """The C locale coerced to UTF-8 in LC_CTYPE (PEP 538) as Python 3.15 does it, whatever Python runs this: with
    LC_ALL unset or empty and a C or POSIX LC_CTYPE, LC_CTYPE is set to C.UTF-8 (or C.utf8, or UTF-8, whichever the
    system has), and the driver inherits it. Python 3.12 and before coerce "C" alone, and macOS names its locale
    "POSIX", so a Mac's driver kept LC_CTYPE=POSIX under the Python setup installs (3.12). The native launcher does the
    same (src/server/launcher.cpp startAsPythonDoes)."""
    if os.environ.get("LC_ALL"):
        return
    import locale
    try:
        if locale.setlocale(locale.LC_CTYPE, "") not in ("C", "POSIX"):
            return
    except locale.Error:
        return
    for target in ("C.UTF-8", "C.utf8", "UTF-8"):
        try:
            locale.setlocale(locale.LC_CTYPE, target)
        except locale.Error:
            continue
        os.environ["LC_CTYPE"] = target
        return


def cli():
    coerce_c_locale()
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    check = commands.add_parser("check", help="show one decision without starting a driver")
    check.add_argument("profile", type=Path)
    check.add_argument("ai")
    check.add_argument("--account", default="")
    check.add_argument("--resuming", action="store_true")
    driver = commands.add_parser("driver", help="apply driver_start, then run the configured Claude driver")
    driver.add_argument("profile", type=Path)
    driver.add_argument("ai")
    driver.add_argument("node")
    driver.add_argument("entry")
    driver.add_argument("arguments", nargs=argparse.REMAINDER)
    bus = commands.add_parser("bus-grants", help="list enabled AI, harness and loopback endpoint grants for nexus-server")
    bus.add_argument("profile", type=Path)
    roster = commands.add_parser("bus-roster", help="list enabled registry AIs and their server-owned inboxes")
    roster.add_argument("profile", type=Path)
    roster.add_argument("--startup-policy", action="store_true")
    inspect = commands.add_parser("identity", help="verify the AI definition and home without starting a model")
    inspect.add_argument("profile", type=Path)
    inspect.add_argument("ai")
    inspect.add_argument("--harness")
    # "friend-driver": this command's name before the friend names became AI, which an older drivers file still
    # names (src/server/driver_table.h kOldAIDriver). The word stays here only.
    launch = commands.add_parser("ai-driver", aliases=["friend-driver"],
                                 help="start a Nexus driver with its AI's standing instructions")
    launch.add_argument("profile", type=Path)
    launch.add_argument("ai")
    launch.add_argument("harness")
    launch.add_argument("program")
    launch.add_argument("arguments", nargs=argparse.REMAINDER)
    primary = commands.add_parser("primary-driver", help="start the initial harness conversation")
    primary.add_argument("harness", choices=("claude", "codex", "antigravity", "grok", "muse"))
    primary.add_argument("program")
    primary.add_argument("arguments", nargs=argparse.REMAINDER)
    words = sys.argv[1:]
    if words and not words[0].startswith("-") and words[0] not in commands.choices:
        unknown_command(words)
    args = parser.parse_args()
    if args.command == "friend-driver":
        print(OLD_NAME_NOTICE + "the drivers file says `nexus_policy friend-driver`; it is `ai-driver` now", file=sys.stderr)
        args.command = "ai-driver"
    # A server's health check (docs/driver-protocol.md, "Checking that a driver can start"): the launcher does what a
    # start does and writes nothing, and its error says which step failed.
    checking = "--check" in getattr(args, "arguments", [])
    step = "arguments" if args.command == "primary-driver" else "definition"
    try:
        if args.command == "primary-driver":
            if not os.path.isabs(args.program):
                raise ValueError("the primary driver program must have an absolute path")
            if (args.harness in ("claude", "codex") and "--limit" not in args.arguments
                    and "--no-sandbox" not in args.arguments):
                args.arguments.extend(["--limit", "cwd"])
            exec_with_context(args.program, args.arguments, "--primary-context-fd", PRIMARY_CONTEXT)
        if args.command in ("identity", "ai-driver", "bus-grants", "bus-roster"):
            directory = os.open(args.profile, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
            try:
                config = read_json(read_profile_file(directory, "identities.json"), "identities.json")
                os.environ.pop("NEXUS_WORK_ROUTES", None)
                if args.command == "ai-driver" and args.harness in ("claude", "antigravity"):
                    try:
                        routes = read_json(read_profile_file(directory, "work-routes.json"), "work-routes.json")
                    except FileNotFoundError:
                        routes = {}
                    # `ai in routes` of whatever the file holds, as before: a list without the AI, or a string not
                    # containing its name, starts with no routes; one that holds it, or any other value, is refused.
                    if not isinstance(routes, (dict, list, str)) or (not isinstance(routes, dict) and args.ai in routes):
                        raise ValueError("work-routes.json must contain a JSON object")
                    if isinstance(routes, dict) and args.ai in routes:
                        os.environ["NEXUS_WORK_ROUTES"] = json.dumps(routes[args.ai])
            finally:
                os.close(directory)
            if args.command in ("bus-grants", "bus-roster"):
                if args.command == "bus-roster":
                    rows = bus_roster(config, args.startup_policy)
                    print("nexus-bus-roster-v1")
                else:
                    rows = bus_grants(config)
                for row in rows:
                    print("\t".join(row))
                return 0
            instructions, identity = resolve(config, args.ai, args.harness)
            if args.command == "identity":
                print(json.dumps(identity))
                return 0
            # Driver programs may have leading arguments (e.g. a Node entry point).
            def option(key):
                for pos in range(len(args.arguments) - 2, -1, -1):
                    if args.arguments[pos] == key:
                        return args.arguments[pos + 1]
                return ""
            context = {"ai": args.ai, "provider": args.harness, "account": option("--account"),
                       "resuming": bool(option("--resume")), "identity": identity}
            defaults = decision(args.profile.absolute(), context)
            if identity["model"] and identity["model"] != identity["harness"]:
                defaults.setdefault("model", identity["model"])
            extra = [item for key, value in defaults.items() if not option("--" + key)
                     for item in ("--" + key, value)]
            # No sandbox only when the server says so: ais.json's "admin" (docs/accounts.md "admin"), passed as
            # --no-sandbox. The registry's old startup.no_sandbox grants nothing any more.
            admin = "--no-sandbox" in args.arguments
            if admin and option("--limit"):
                raise ValueError("--no-sandbox conflicts with the instance directory limit")
            if not admin and args.harness == "claude" and not option("--limit"):
                extra.extend(["--limit", "cwd"])
            for path in ([] if admin else identity["writable_dirs"]):
                extra.extend(["--write-dir", path])
            # Existing registry rows keep their driver listener until the inbox owner transfers it.
            if identity["bus_listener"] and not identity["bus_owner"]:
                if args.harness != "claude":
                    raise ValueError("a driver-owned bus_listener requires a Claude AI")
                extra.extend(["--bus-listener", args.ai + "@" + identity["bus_listener"]])
            project_bus = (args.harness == "antigravity" and option("--limit") == "cwd"
                           and option("--project-root") and option("--project-root") == option("--cwd"))
            if identity["bus_owner"] == "nexus-server" and (args.harness in ("claude", "codex") or project_bus):
                extra.extend(["--bus-sender", args.ai + "@" + identity["bus_listener"]])
            if not admin and identity["readable_dirs"]:
                if args.harness != "claude":
                    raise ValueError("this harness does not implement read-only directory grants")
                for path in identity["readable_dirs"]:
                    extra.extend(["--read-dir", path])
            # Every sandboxed AI whose home is a GitHub repository gets that repository through its driver
            # (git_grant): the driver runs ssh to it outside the sandbox, so no key or token is in the AI's reach.
            # github_ssh_alias is the AI's own login when it has one (an ssh alias whose key is its own); without
            # one, the person's own GitHub login as ssh has it for github.com (Glenn, 2026-11-29: "Until I create it,
            # the github they can use is my own"; docs/security.md, "GitHub for an AI").
            repository = identity.get("repository") or ""
            if not isinstance(repository, str):
                raise ValueError("startup.repository must be a URL")
            repo = re.fullmatch(r"https://github[.]com/([A-Za-z0-9_-]+/[A-Za-z0-9_.-]+)", repository)
            if not admin and repo and (args.harness != "claude" or option("--limit") == "cwd"
                                                        or "--limit" in extra):
                alias = identity["github_ssh_alias"] or "github.com"
                if not isinstance(alias, str) or not re.fullmatch(r"[a-z0-9][a-z0-9.-]*", alias) or ".." in alias:
                    raise ValueError("invalid GitHub SSH grant")
                if args.harness == "claude":
                    extra.extend(["--git-remote", f"git@{alias}:{repo[1].removesuffix('.git')}.git"])
                elif identity["github_ssh_alias"]:
                    extra.extend(["--git-alias", alias])
            if not checking:
                publish_ai_info(identity, option("--cwd"), defaults.get("model", ""), defaults.get("effort", ""))
            step = "arguments"
            exec_with_context(args.program, [*args.arguments, *extra], "--startup-context-fd", instructions)
        if args.command == "check":
            context = {"ai": args.ai, "provider": "claude", "account": args.account, "resuming": args.resuming}
            print(json.dumps(decision(args.profile.absolute(), context), sort_keys=True))
            return 0
        # The driver takes pairs. Let its own parser validate them, unchanged.
        flags = dict(zip(args.arguments[::2], args.arguments[1::2]))
        context = {"ai": args.ai, "provider": "claude", "account": flags.get("--account", ""),
                   "resuming": "--resume" in flags}
        answer = decision(args.profile.absolute(), context)
        defaults = [item for key, value in answer.items() if "--" + key not in flags
                    for item in ("--" + key, value)]
        os.execv(args.node, [args.node, args.entry, *defaults, *args.arguments])
    # Every failure is reported so: a stand-in hello and the error line, never a traceback and no hello (the native
    # launcher reports every failure the same way).
    except Exception as error:  # noqa: BLE001
        cause = "Nexus driver policy: " + " ".join(str(error).splitlines())[:500]
        if args.command in ("driver", "ai-driver", "primary-driver"):
            harness = getattr(args, "harness", "claude")
            # A stand-in hello, so that the error after it is read: this launcher runs nothing, so it keeps to any
            # limit, and says so. A hello without "limit" had the server refuse a limited AI for the limit and
            # never read the real cause below (src/server/supervisor.cpp limitRefusal_).
            features = ["limit", "check"] if checking else ["limit"]
            print(json.dumps({"kind": "hello", "protocol": 1, "harness": harness, "features": features}))
            fix = ("Check the primary driver command in the server configuration and retry." if args.command == "primary-driver"
                   else "Check the server profile with the launcher's check command and retry.")
            fields = {}
            if checking:
                fields["check"] = step
                if isinstance(error, HomeUnreadable):
                    fields.update(check="home", path=error.path)
                    if sys.platform == "darwin" and error.errno == errno.EPERM:
                        fix = "Allow nexus-server to read this folder in macOS privacy settings."
                    else:
                        fix = "Let the server's user list the AI's home, or correct its home in the AI registry."
                elif isinstance(error, OSError) and error.filename and os.path.isabs(error.filename):
                    fields["path"] = os.fsdecode(error.filename)
                if getattr(error, "errno", None) in errno.errorcode:
                    fields["errno"] = errno.errorcode[error.errno]
            print(json.dumps({"kind": "error", "code": "other", "cause": cause, "fix": fix, **fields}))
        else:
            print(cause, file=sys.stderr)
        return 1


if __name__ == "__main__":
    if sys.argv[1:2] == ["_evaluate"] and len(sys.argv) == 3:
        import resource
        try:
            resource.setrlimit(resource.RLIMIT_CPU, (2, 2))
            if sys.platform.startswith("linux"):
                memory = 256 * 1024 * 1024
                resource.setrlimit(resource.RLIMIT_AS, (memory, memory))
            print(json.dumps(evaluate(sys.argv[2], json.load(sys.stdin))))
        except Exception as exc:
            print(" ".join(str(exc).splitlines())[:500], file=sys.stderr)
            sys.exit(1)
    else:
        sys.exit(cli())
