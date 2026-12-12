"""nexus's server-side driver_start policy hook. Run with python -I -m nexus_policy."""
import argparse
import errno
import io
import json
import os
from pathlib import Path
import re
import resource
import select
import signal
import stat
import subprocess
import sys
import tempfile
import time

from ai_identity import HomeUnreadable, bus_grants, bus_roster, resolve
import nova_steer

import starlark
from launcher import call


MAX_SOURCE = 64 * 1024
# The project's AGENTS.md, appended to every AI's startup context by the launcher (project_agents), between these two
# lines. Every harness takes the startup context once per conversation, so the block reaches each AI once.
PROJECT_AGENTS_BEGIN = "<<< nexus: the project's AGENTS.md >>>"
PROJECT_AGENTS_END = "<<< nexus: end of the project's AGENTS.md >>>"
# The most of AGENTS.md given whole, and the room a startup context keeps for what the launcher and driver add after it.
MAX_PROJECT_AGENTS = 128 * 1024
MAX_STARTUP_CONTEXT = 256 * 1024
STARTUP_MARGIN = 8 * 1024


def raise_open_file_limit():
    """Set the descriptor budget inherited by the driver and its tools, within the existing host limits."""
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    target = 256 * 1024
    if soft == resource.RLIM_INFINITY or soft >= target:
        return
    if hard != resource.RLIM_INFINITY:
        target = min(target, hard)
    if sys.platform == "darwin":
        # An unlimited hard rlimit on macOS still obeys kern.maxfilesperproc.
        ceiling = subprocess.check_output(["/usr/sbin/sysctl", "-n", "kern.maxfilesperproc"], text=True)
        target = min(target, int(ceiling))
    if soft < target:
        resource.setrlimit(resource.RLIMIT_NOFILE, (target, hard))


def exec_with_context(program, arguments, flag, instructions):
    call("nexus_policy", "check_descriptor", arguments)
    for var in ("SSH_AUTH_SOCK", "SSH_AGENT_PID"):
        os.environ.pop(var, None)
    # Inside Nexus the nexus MCP tools replace the nova-* commands: the table in the instructions, the stand-ins on the PATH.
    nova_steer.steer_environment(os.environ)
    instructions = instructions.rstrip("\n") + "\n\n" + nova_steer.instructions()
    with tempfile.TemporaryFile() as descriptor:
        descriptor.write(instructions.encode("utf-8"))
        descriptor.seek(0)
        os.set_inheritable(descriptor.fileno(), True)
        os.execv(program, [program, *arguments, flag, str(descriptor.fileno())])


def project_agents(project, room):
    """The block that gives the AI the AGENTS.md of its project directory, or "" when there is none. The directory is
    the AI's own, so the file is opened where it is, never through a link, and must be a regular file with one link;
    one that cannot be given whole (past MAX_PROJECT_AGENTS or the `room` left in the context) is named, never cut."""
    if not project:
        return ""
    path = os.path.join(project, "AGENTS.md")
    try:
        directory = os.open(project, os.O_RDONLY | os.O_DIRECTORY)
    except OSError:
        return ""
    try:
        try:
            fd = os.open("AGENTS.md", os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=directory)
        except FileNotFoundError:
            return ""
        except OSError as error:
            why = os.strerror(error.errno) if error.errno else str(error)
            note = f"{path} was not read ({why}): it must be a regular file, not a link."
            return f"\n\n{PROJECT_AGENTS_BEGIN}\n{note}\n{PROJECT_AGENTS_END}\n"
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            os.close(fd)
            note = f"{path} was not read: it must be a regular file with one link."
        else:
            with open(fd, "rb") as stream:
                data = stream.read(MAX_PROJECT_AGENTS + 1)
            try:
                text = data.decode("utf-8")
            except UnicodeDecodeError:
                text = None
            block = (f"\n\n{PROJECT_AGENTS_BEGIN}\nThe project's rules, from {path}:\n\n{text}\n"
                     f"{PROJECT_AGENTS_END}\n") if text is not None else ""
            if text is None:
                note = f"{path} was not read: it is not UTF-8 text."
            elif len(data) > MAX_PROJECT_AGENTS or len(block.encode()) > room:
                note = (f"{path} is too large to give here whole ({info.st_size} bytes): read it there, with your "
                        "file tools, before working in the project.")
            else:
                return block
    finally:
        os.close(directory)
    return f"\n\n{PROJECT_AGENTS_BEGIN}\n{note}\n{PROJECT_AGENTS_END}\n"

# The push guard (docs/security.md, "The push guard"): git hooks that refuse a push sending a commit an AI made under a
# guarded person's address. Installed in one well-known place, a directory or a link to one holding git-hooks/, and given
# to every AI's driver by this launcher, whatever its harness, so no AI is left without it.
PUSH_GUARD = ".nexus/server/push-guard"


# ---------------------------------------------------------------------------------------------------------------------
# The git hosts an AI's git reaches through its driver's grant: a closed list (docs/policy.md, "Git hosts").
#
# github.com is always on it, as it was when it was the only one (the github_ssh_alias grant in main, unchanged). Every
# other host is one the person names in this profile's config.json:
#
#   "git_hosts": {"git.example.net": {"user": "git", "port": 22, "host_key": "git.example.net",
#                                     "aliases": {"<ai>": "<that AI's own ssh alias for this host>"},
#                                     "repos": {"<ai>": ["<owner>/<name>", "<owner>/*"]}}}
#
# The launcher reads the host from the AI's own registry row (startup.repository, the remote the server holds for its
# home), never from anything the walled side says, and gives the driver one route: the host's address, user, port and
# the name its key is pinned under, the AI's own ssh alias for it, and the repository. An AI with no alias of its own
# for the host gets no grant: nothing falls back to the person's login or to another AI's alias, and no two AIs share
# one. `repos` gives an AI extra routes beside its home (git_extra_routes): on each host where it has an alias of its own
# and a list of repositories, one more route that reaches exactly the repositories listed, an "<owner>/*" every
# repository of that owner and no other; a `repos` that does not read refuses the whole list, as any other field does.
# The same list, in the same form, is read by the server rules (policy/rules/server/git_hosts.star); the cases
# both answer are tests/policy/git_host_cases.json. Pure functions: no files, no time, no network. A refusal is a
# value, (None, why), never an exception: it costs the AI its git grant and is logged, and never stops its driver.


def is_git_repo_pattern(text):
    return call("git_policy", "is_git_repo_pattern", text)


def git_repo_matches(pattern, repository):
    return call("git_policy", "git_repo_matches", pattern, repository)


def is_git_host(text):
    return call("git_policy", "is_git_host", text)


def _is_git_user(text):
    return call("git_policy", "is_git_user", text)


def git_hosts(config):
    return call("git_policy", "git_hosts", config)


def _git_repository(path):
    return call("git_policy", "git_repository", path)


def split_git_remote(remote):
    return call("git_policy", "split_git_remote", remote)


def git_remote(config, remote):
    return call("git_policy", "git_remote", config, remote)


def git_route(config, ai, remote):
    return call("git_policy", "git_route", config, ai, remote)


def git_extra_routes(config, ai):
    return call("git_policy", "git_extra_routes", config, ai)


def git_host_flags(config, ai, remote):
    """Encode the ordered routes as the driver's compact --git-host arguments."""
    routes, said = call("git_policy", "git_host_flags", config, ai, remote)
    return [json.dumps(route, sort_keys=True, separators=(",", ":")) for route in routes], said


def push_guard(environ, home=None):
    """Add core.hooksPath = the push guard's git-hooks to `environ`, after the git settings it already carries
    (GIT_CONFIG_COUNT and its pairs), as with-push-guard did for Claude alone. Returns the hooks directory, or None,
    when no guard is installed: the server says so once, in its own log (src/server/home.h pushGuardNotice), and this
    runs at every AI start. A guard another user owns or could change is refused."""
    place = Path(home or Path.home()) / PUSH_GUARD
    try:
        root = place.resolve(strict=True)
    except FileNotFoundError:
        return None
    hooks = root / "git-hooks"
    for path in (root, hooks):
        info = os.stat(path)
        call("nexus_policy", "guard", str(path), stat.S_ISDIR(info.st_mode), info.st_uid == os.getuid(),
             bool(info.st_mode & 0o022))
    environ.update(call("nexus_policy", "guard_settings", environ.get("GIT_CONFIG_COUNT", "0"), str(hooks)))
    return hooks


def private_dirs(path):
    """`path` and each folder above it that is missing, made owner only (0700) whatever the login's umask. Path.mkdir's
    mode applies to the last folder alone: under umask 002 (Ubuntu's default with a group per user) the parents it makes
    are 0775, and the RPC driver refuses an account under a group-writable ~/.nexus or ~/.nexus/server
    (account_runtime.home_for), so every AI on that host would stop."""
    missing = []
    while not path.exists():
        missing.append(path)
        path = path.parent
    for folder in reversed(missing):
        try:
            folder.mkdir(mode=0o700)
        except FileExistsError:
            pass


def publish_ai_info(identity, cwd, model, effort):
    directory = Path.home() / ".nexus/server/ai-info"
    private_dirs(directory)
    data = call("nexus_policy", "ai_info", identity, cwd, model, effort)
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
    return data.decode("utf-8")


def settings(answer):
    return call("nexus_policy", "settings", answer)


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


def evaluate(profile, context):
    directory = os.open(profile, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        source = read_profile_file(directory, "policy.star")
        config = json.loads(read_profile_file(directory, "config.json"))
    finally:
        os.close(directory)
    if not isinstance(config, dict):
        raise ValueError("config.json must contain a JSON object")
    for notice in old_name_notices(source, config):
        print(notice, file=sys.stderr)
    context, config = old_profile_names(context, config)
    # The host supplies plain, frozen data. No loader or host callbacks. A script
    # cannot print a protocol line. Both module initialization and the hook are metered.
    module = starlark.exec_file(
        source + "\n_nexus_answer = driver_start(_nexus_context, _nexus_config)\n",
        filename="policy.star",
        predeclared={"_nexus_context": starlark.to_value(context), "_nexus_config": starlark.to_value(config)},
        universal={"print": None}, max_steps=50000, max_allocs=2 * 1024 * 1024)
    answer = module.get("_nexus_answer")
    if not isinstance(answer, starlark.Dict) or len(answer) > 2:
        raise ValueError("driver_start must return a dictionary with only model and effort")
    return settings(dict(answer.items()))


# driver_start's limits: 3 s of wall time for the whole evaluation, 2 s of CPU and (on Linux) 256 MiB of address space
# for the process that runs it. Never raised to make a slow machine pass (decision).
EVALUATION_SECONDS = 3
EVALUATION_CPU_SECONDS = 2
EVALUATION_MEMORY = 256 * 1024 * 1024
MAX_EVALUATION_REPLY = 64 * 1024


def evaluate_in_child(profile, context, reply):
    """The forked child's whole life: its limits, then driver_start, its answer or its error on `reply` as one JSON
    object. Returns the exit status; the caller leaves with os._exit, so nothing of the launcher's runs twice."""
    import resource
    notices = io.StringIO()
    try:
        # As the old fresh evaluator had them: no environment, the root as its directory. Its CPU time began at 0 at
        # the fork, so the limit counts the evaluation alone.
        os.environ.clear()
        os.chdir("/")
        resource.setrlimit(resource.RLIMIT_CPU, (EVALUATION_CPU_SECONDS, EVALUATION_CPU_SECONDS))
        if sys.platform.startswith("linux"):
            resource.setrlimit(resource.RLIMIT_AS, (EVALUATION_MEMORY, EVALUATION_MEMORY))
        sys.stderr = notices
        answer = {"answer": evaluate(profile, context)}
        status = 0
    except Exception as exc:
        answer = {"error": " ".join(str(exc).splitlines())[:500]}
        status = 1
    answer["notices"] = [line[:500] for line in notices.getvalue().splitlines()[:4] if line.startswith(OLD_NAME_NOTICE)]
    data = json.dumps(answer).encode()
    while data:
        data = data[os.write(reply, data):]
    return status


def decision(profile, context, seconds=EVALUATION_SECONDS, clock=time.monotonic):
    """driver_start's answer, bounded independently of the real driver's lifetime and its process limits.

    It runs in a child forked from this launcher, which has already started Python and imported Starlark: before
    2026-12-03 each decision started a second interpreter (`python -I -m nexus_policy _evaluate`) that imported it all
    again, 30-150 ms of the limits before driver_start's first step, and on a loaded machine that start alone ran
    past them (the wall limit on an overloaded Studio; SIGKILL from the CPU limit on a CI runner at load 104). The
    child's limits are the same; only the evaluation is inside them now. `clock` is time.monotonic but for a test,
    which passes its own to reach the deadline without waiting."""
    sys.stdout.flush()
    sys.stderr.flush()
    reply, write = os.pipe()
    pid = os.fork()
    if pid == 0:
        status = 1
        try:
            os.close(reply)
            status = evaluate_in_child(profile, context, write)
        finally:
            os._exit(status)
    os.close(write)
    data, finished = b"", False
    try:
        deadline = clock() + seconds
        while True:
            left = deadline - clock()
            if left <= 0:
                raise ValueError(f"driver_start did not finish within {seconds} seconds (the policy evaluator was "
                                 "stopped)")
            ready, _, _ = select.select([reply], [], [], left)
            if not ready:
                continue
            chunk = os.read(reply, 65536)
            if not chunk:
                finished = True
                break
            data += chunk
            if len(data) > MAX_EVALUATION_REPLY:
                raise ValueError("the policy evaluator's answer is too long")
    finally:
        os.close(reply)
        if not finished:
            os.kill(pid, signal.SIGKILL)
        _, status = os.waitpid(pid, 0)
    if os.WIFSIGNALED(status):
        # SIGKILL or SIGXCPU: past its CPU limit (or stopped by the system); the cause is said, never swallowed.
        raise ValueError(f"policy evaluator exited -{os.WTERMSIG(status)}"
                         + (f" (stopped at its {EVALUATION_CPU_SECONDS} s CPU limit, or by the system)"
                            if os.WTERMSIG(status) in (signal.SIGKILL, signal.SIGXCPU) else ""))
    try:
        answer = json.loads(data)
    except ValueError:
        answer = None
    if not isinstance(answer, dict):
        raise ValueError(f"policy evaluator exited {os.waitstatus_to_exitcode(status)} without an answer")
    # The evaluator's only other output is its old-name notices: passed on to the server's log.
    for line in answer.get("notices", [])[:4]:
        print(str(line)[:500], file=sys.stderr)
    if "error" in answer or os.waitstatus_to_exitcode(status):
        raise ValueError(str(answer.get("error") or "")[:500] or
                         f"policy evaluator exited {os.waitstatus_to_exitcode(status)}")
    return settings(answer.get("answer"))


def cli():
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
                                 help="start a nexus driver with its AI's standing instructions")
    launch.add_argument("profile", type=Path)
    launch.add_argument("ai")
    launch.add_argument("harness")
    launch.add_argument("program")
    launch.add_argument("arguments", nargs=argparse.REMAINDER)
    primary = commands.add_parser("primary-driver", help="start the initial harness conversation")
    primary.add_argument("harness", choices=("claude", "codex", "antigravity", "grok", "muse"))
    primary.add_argument("program")
    primary.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.command == "friend-driver":
        print(OLD_NAME_NOTICE + "the drivers file says `nexus_policy friend-driver`; it is `ai-driver` now", file=sys.stderr)
        args.command = "ai-driver"
    if args.command in ("driver", "ai-driver", "primary-driver"):
        try:
            raise_open_file_limit()
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            print(f"nexus driver policy: could not raise the open-file limit: {exc}", file=sys.stderr)
        os.environ.pop("SSH_AUTH_SOCK", None)
        os.environ.pop("SSH_AGENT_PID", None)
    # A server's health check (docs/driver-protocol.md, "Checking that a driver can start"): the launcher does what a
    # start does and writes nothing, and its error says which step failed.
    checking = "--check" in getattr(args, "arguments", [])
    step = "arguments" if args.command == "primary-driver" else "definition"
    try:
        if args.command == "primary-driver":
            arguments, instructions = call("nexus_policy", "primary", os.path.isabs(args.program),
                                           args.harness, args.arguments)
            push_guard(os.environ)
            exec_with_context(args.program, arguments, "--primary-context-fd", instructions)
        if args.command in ("identity", "ai-driver", "bus-grants", "bus-roster"):
            directory = os.open(args.profile, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
            try:
                config = json.loads(read_profile_file(directory, "identities.json"))
                os.environ.pop("NEXUS_WORK_ROUTES", None)
                if args.command == "ai-driver" and args.harness in ("claude", "antigravity"):
                    try:
                        routes = json.loads(read_profile_file(directory, "work-routes.json"))
                    except FileNotFoundError:
                        routes = {}
                    if args.ai in routes:
                        os.environ["NEXUS_WORK_ROUTES"] = json.dumps(routes[args.ai])
                # The closed list of git hosts beyond github.com (git_hosts.py): the profile's config.json, when it
                # names any. Read here, outside every wall; a profile with no config.json names none.
                git_config = {}
                if args.command == "ai-driver":
                    try:
                        git_config = json.loads(read_profile_file(directory, "config.json"))
                    except FileNotFoundError:
                        git_config = {}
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
            flags = call("nexus_policy", "options", args.arguments)
            context = {"ai": args.ai, "provider": args.harness, "account": flags.get("--account", ""),
                       "resuming": bool(flags.get("--resume")), "identity": identity}
            answer = decision(args.profile.absolute(), context)
            extra, defaults, walled = call("nexus_policy", "launch", args.harness, args.ai,
                                           args.arguments, flags, identity, answer)
            if walled:
                # A home on a second git host (docs/policy.md "Git hosts"): the host is read here from the AI's own
                # registry row and must be on the closed list; the driver is given the list's address, user, port and
                # pinned key name and the AI's own ssh alias for that host. With no alias of its own the AI gets no
                # grant, and the server's log says why: nothing falls back to the person's login or another AI's alias.
                # A remote on github.com is never taken here: its grant is the one above. Then the extra routes,
                # wherever the home is: one more --git-host per listed host where the AI has its own alias and a list
                # of repositories, each reaching exactly the repositories listed; the home's route is unchanged by
                # them (git_host_flags).
                values, said = git_host_flags(git_config, args.ai, identity.get("repository") or "")
                for line in said:
                    print(f"nexus_policy: {line}", file=sys.stderr)
                for value in values:
                    extra.extend(["--git-host", value])
            # Every AI's git gets the push guard, whatever its harness (push_guard).
            push_guard(os.environ)
            if not checking:
                publish_ai_info(identity, flags.get("--cwd", ""), defaults.get("model", ""), defaults.get("effort", ""))
            # The project's AGENTS.md for every harness, once per session: it rides the startup context, which each
            # driver gives its harness once (docs/policy.md, "The project's AGENTS.md").
            room = (MAX_STARTUP_CONTEXT - STARTUP_MARGIN - len(instructions.encode())
                    - len(nova_steer.instructions().encode()))
            instructions = instructions.rstrip("\n") + project_agents(flags.get("--project-root") or flags.get("--cwd", ""), room)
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
        defaults = call("nexus_policy", "legacy", answer, flags)
        os.execv(args.node, [args.node, args.entry, *defaults, *args.arguments])
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
        cause = "nexus driver policy: " + " ".join(str(error).splitlines())[:500]
        if args.command in ("driver", "ai-driver", "primary-driver"):
            harness = getattr(args, "harness", "claude")
            # A stand-in hello, so that the error after it is read: this launcher runs nothing, so it keeps to any
            # limit, and says so. A hello without "limit" had the server refuse a limited AI for the limit and
            # never read the real cause below (src/server/supervisor.cpp limitRefusal_).
            features = ["limit", "check"] if checking else ["limit"]
            print(json.dumps({"kind": "hello", "protocol": 1, "harness": harness, "features": features}))
            fix = ("Check the primary driver command in the server configuration and retry." if args.command == "primary-driver"
                   else "Check the server profile with nexus_policy check and retry.")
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
    sys.exit(cli())
