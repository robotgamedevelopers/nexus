"""GitHub and ssh for an AI as Nexus tools: run by the driver, outside the AI's sandbox, on the person's own logins.

nexus_github runs `gh` with the person's GitHub login (pull requests, issues, checks, the API); nexus_ssh runs a command
on a fleet machine, or copies a file between the AI's home and one, with the person's ssh setup. The AI never reads the
token or a key: gh runs only the commands, subcommands and API endpoints on its allowlists (the work of pull
requests, issues, reviews, runs and releases; never a credential, a key, a hook, a secret or a setting), and reads no
local file but a release's files from the AI's home, copied first. Each call is one plain line in the server log
(git_grant.log)."""
import asyncio
import ipaddress
import json
import os
import posixpath
import re
import shlex
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
from pathlib import Path, PurePosixPath

if sys.platform == "darwin":
    import fcntl

from . import registry_tool
from .git_grant import log

GITHUB = "nexus_github"
SSH = "nexus_ssh"
TOOLS = [
    {"name": GITHUB,
     "description": "Run the GitHub CLI (gh) on the person's GitHub login: pull requests, issues, Actions runs and "
                    "checks, repositories, releases, search and the API. Give gh's arguments without 'gh', the "
                    "subcommand right after the command, and name the repository with --repo owner/name. A "
                    "release's files are paths in your home; a body goes inline. Plain git pull and git push in your "
                    "home already work.",
     "inputSchema": {"type": "object", "required": ["args"], "additionalProperties": False, "properties": {
         "args": {"type": "array", "minItems": 1, "items": {"type": "string"}}}}},
    {"name": SSH,
     "description": "Run a command on a fleet machine by its ssh name (run), or copy a file to one (copy_to) or "
                    "from one (copy_from). The local file is in your work directory or your tmp (TMPDIR or /tmp); a "
                    "relative path is taken from your work directory. copy_to makes the remote folder if it is missing.",
     "inputSchema": {"type": "object", "required": ["action", "host"], "additionalProperties": False, "properties": {
         "action": {"type": "string", "enum": ["run", "copy_to", "copy_from"]},
         "host": {"type": "string"},
         "command": {"type": "string", "description": "For run: the shell command on the machine"},
         "path": {"type": "string", "description": "For copy_to: the file to send. For copy_from: where it lands, a file "
                                                   "or a folder (ending in / or existing) that keeps the remote name"},
         "remote": {"type": "string", "description": "For copy_to and copy_from: the path on the machine"}}}},
]
NAMES = {tool["name"] for tool in TOOLS}

# gh's commands an AI may run, each with the subcommands it may run (named right after the command). Left out: auth,
# config, secret, variable, ssh-key, gpg-key, codespace, extension, alias, gist and the rest, which print, change or hold
# a credential or a setting; and the subcommands that read or write this machine's files or run git here (pr checkout,
# issue develop, run download, release download and verify-asset, repo clone, fork, sync and create), or change or
# delete a repository or a release (repo edit, rename, archive, delete, deploy-key, autolink, set-default; release
# delete).
GH_SUBCOMMANDS = {
    "pr": {"checks", "close", "comment", "create", "diff", "edit", "list", "lock", "merge", "ready", "reopen", "review",
           "revert", "status", "unlock", "update-branch", "view"},
    "issue": {"close", "comment", "create", "delete", "edit", "list", "lock", "pin", "reopen", "status", "transfer",
              "unlock", "unpin", "view"},
    "run": {"cancel", "delete", "list", "rerun", "view", "watch"},
    "workflow": {"disable", "enable", "list", "run", "view"},
    "repo": {"gitignore", "license", "list", "view"},
    "release": {"create", "delete-asset", "edit", "list", "upload", "verify", "view"},
    "search": {"code", "commits", "issues", "prs", "repos"},
    "label": {"clone", "create", "delete", "edit", "list"},
    "cache": {"delete", "list"},
    "status": None,
    "api": None,
}
# Flags whose value gh reads as a local file (or, for --field, may: `@path`). A file for a release goes as a positional
# argument from the AI's home (release_assets); a body goes inline.
GH_FILE_FLAGS = {"--input", "--body-file", "--field", "--notes-file", "--recover"}
# Short flags that read a file: -F everywhere (--body-file, --notes-file or --field), and pr create's -T (--template).
GH_FILE_SHORT = {"F"}
# release create and upload: the flags that take a value, and those that take none, so the files are known exactly.
RELEASE_VALUES = {"-t", "--title", "-n", "--notes", "--target", "--discussion-category", "--notes-start-tag", "-R",
                  "--repo"}
RELEASE_SWITCHES = {"-d", "--draft", "-p", "--prerelease", "--generate-notes", "--verify-tag", "--notes-from-tag",
                    "--fail-on-no-commits", "--latest", "--clobber"}
# gh api: the flags offered, with a value and without; --input, -F/--field and --hostname are not.
API_VALUES = {"-X", "--method", "-H", "--header", "-f", "--raw-field", "-q", "--jq", "-t", "--template", "--cache",
              "-p", "--preview"}
API_SWITCHES = {"-i", "--include", "--paginate", "--slurp", "--silent", "--verbose"}
# gh api reads: a repository's work (pull requests, issues, code, releases, Actions runs and checks), users and
# organisations, and search. Never its keys, hooks, collaborators, invitations, secrets, variables or settings.
REPO = r"repos/[^/]+/[^/]+"
API_READS = re.compile(
    rf"{REPO}(/(pulls|issues|commits|compare|contents|readme|git|branches|tags|releases|actions/(runs|jobs|workflows|"
    r"artifacts|caches)|check-runs|check-suites|statuses|status|labels|milestones|contributors|languages|topics|"
    r"deployments|stats|events|license|assignees|comments|forks|stargazers|subscribers|community/profile)(/.*)?)?"
    r"|user|users/[^/]+(/(repos|orgs))?|orgs/[^/]+(/repos)?|search/[a-z]+|rate_limit|graphql")
# gh api writes: what pull-request, issue, review, label, release and Actions-run work needs, and git data a push could
# write anyway. Never a repository's settings, keys, hooks, collaborators or secrets, and never deleting it.
API_WRITES = [(set(methods.split()), re.compile(REPO + "/" + path)) for methods, path in (
    ("POST", r"pulls"), ("PATCH", r"pulls/\d+"), ("PUT", r"pulls/\d+/(merge|update-branch)"),
    ("POST", r"pulls/\d+/(reviews|comments|requested_reviewers)"), ("DELETE", r"pulls/\d+/requested_reviewers"),
    ("POST", r"pulls/\d+/comments/\d+/replies"), ("PUT", r"pulls/\d+/reviews/\d+(/dismissals)?"),
    ("POST", r"pulls/\d+/reviews/\d+/events"), ("DELETE", r"pulls/\d+/reviews/\d+"),
    ("PATCH DELETE", r"pulls/comments/\d+"), ("POST", r"pulls/comments/\d+/reactions"),
    ("POST", r"issues"), ("PATCH", r"issues/\d+"), ("POST", r"issues/\d+/(comments|labels|assignees|reactions)"),
    ("PUT", r"issues/\d+/labels"), ("DELETE", r"issues/\d+/labels(/[^/]+)?"), ("DELETE", r"issues/\d+/assignees"),
    ("PUT DELETE", r"issues/\d+/lock"), ("PATCH DELETE", r"issues/comments/\d+"),
    ("POST", r"issues/comments/\d+/reactions"),
    ("POST", r"labels"), ("PATCH DELETE", r"labels/[^/]+"), ("POST", r"milestones"), ("PATCH", r"milestones/\d+"),
    ("POST", r"releases(/generate-notes)?"), ("PATCH", r"releases/\d+"), ("PATCH DELETE", r"releases/assets/\d+"),
    ("POST", r"actions/runs/\d+/(rerun|rerun-failed-jobs|cancel|force-cancel)"), ("POST", r"actions/jobs/\d+/rerun"),
    ("POST", r"actions/workflows/[^/]+/dispatches"),
    ("POST", r"git/(blobs|trees|commits|tags|refs)"), ("PATCH DELETE", r"git/refs/heads/.+"), ("PUT", r"contents/.+"))]
# GraphQL mutations for the same work; any other mutation, and every subscription, is refused.
GRAPHQL_MUTATIONS = {
    "addComment", "updateIssueComment", "deleteIssueComment", "minimizeComment", "unminimizeComment", "addReaction",
    "removeReaction", "createIssue", "updateIssue", "closeIssue", "reopenIssue", "addLabelsToLabelable",
    "removeLabelsFromLabelable", "addAssigneesToAssignable", "removeAssigneesFromAssignable", "createPullRequest",
    "updatePullRequest", "closePullRequest", "reopenPullRequest", "markPullRequestReadyForReview",
    "convertPullRequestToDraft", "mergePullRequest", "enablePullRequestAutoMerge", "disablePullRequestAutoMerge",
    "enqueuePullRequest", "dequeuePullRequest", "updatePullRequestBranch", "requestReviews", "addPullRequestReview",
    "addPullRequestReviewComment", "addPullRequestReviewThread", "addPullRequestReviewThreadReply",
    "submitPullRequestReview", "updatePullRequestReview", "deletePullRequestReview", "dismissPullRequestReview",
    "updatePullRequestReviewComment", "deletePullRequestReviewComment", "resolveReviewThread", "unresolveReviewThread"}
HOST = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*")
LIMIT = 131072


def text(code, output, truncated=False):
    body = output.decode(errors="replace") + ("\n[output truncated]" if truncated else "")
    return {"content": [{"type": "text", "text": f"Exit {code}\n{body}"}], "isError": code != 0}


def refused(why):
    return {"content": [{"type": "text", "text": why}], "isError": True}


def jq_reads_the_environment(args):
    """True if a --jq expression asks for the environment gh runs in ($ENV or env)."""
    for i, arg in enumerate(args):
        if arg in ("--jq", "-q") and i + 1 < len(args):
            value = args[i + 1]
        elif arg.startswith("--jq="):
            value = arg[5:]
        elif arg.startswith("-q") and len(arg) > 2:
            value = arg[2:]
        else:
            continue
        if re.search(r"\$ENV\b|(?<![\w.$])env\b", value):
            return True
    return False


def api_args(args):
    """gh api's arguments, checked: one endpoint, offered flags only, a read or a write on the allowlists."""
    endpoint, method, fields, i = None, None, [], 0
    while i < len(args):
        arg = args[i]
        name, attached = (arg.split("=", 1) + [None])[:2] if arg.startswith("--") else (arg[:2], arg[2:] or None)
        if arg == "--":
            raise ValueError("gh api: give the endpoint before any '--'.")
        if not arg.startswith("-") or arg == "-":
            if endpoint is not None:
                raise ValueError("gh api takes one endpoint.")
            endpoint = arg
        elif name in API_VALUES:
            if attached is None:
                if i + 1 >= len(args):
                    raise ValueError(f"gh api {name} needs a value.")
                i += 1
                attached = args[i]
            if name in ("-X", "--method"):
                method = attached.upper()
            elif name in ("-f", "--raw-field"):
                fields.append(attached)
        elif arg in API_SWITCHES:
            pass
        else:
            raise ValueError(f"gh api {name} is not offered: the flags are {', '.join(sorted(API_VALUES | API_SWITCHES))}.")
        i += 1
    if endpoint is None:
        raise ValueError("gh api needs an endpoint, such as repos/OWNER/REPO/pulls.")
    path = endpoint.split("?", 1)[0].strip("/")
    parts = path.split("/")
    if "://" in endpoint or not all(re.fullmatch(r"[A-Za-z0-9_.{}@:+,%-]+", p) and p not in (".", "..") for p in parts):
        raise ValueError("gh api: name the endpoint as a path on GitHub's API, such as repos/OWNER/REPO/pulls.")
    method = method or ("POST" if fields or path == "graphql" else "GET")
    if path == "graphql":
        if method != "POST":
            raise ValueError("gh api graphql is a POST.")
        queries = [f.split("=", 1)[1] for f in fields if f.startswith("query=")]
        if len(queries) != 1:
            raise ValueError("gh api graphql: give the query once, as -f query=...")
        for mutation in graphql_mutations(queries[0]):
            if mutation not in GRAPHQL_MUTATIONS:
                raise ValueError(f"The GraphQL mutation {mutation} is not offered: the mutations are those of pull "
                                 "requests, reviews, issues, comments, labels and reactions.")
    elif method in ("GET", "HEAD"):
        if not API_READS.fullmatch(path) or "protection" in parts:
            raise ValueError(f"gh api: reading {path} is not offered. The API offered is a repository's pull requests, "
                             "issues, code, releases, Actions runs and checks; users, organisations and search.")
    elif not any(method in methods and pattern.fullmatch(path) for methods, pattern in API_WRITES):
        raise ValueError(f"gh api: {method} {path} is not offered. Writes offered are those of pull requests, reviews, "
                         "issues, comments, labels, milestones, releases, Actions runs and git data.")
    return f"{method} {path}"


def graphql_mutations(document):
    """The field names at the top of every mutation in a GraphQL document; ValueError if one cannot be named
    (a fragment spread at its top, a subscription, or braces that do not balance)."""
    text = re.sub(r'"""[\s\S]*?"""|"(?:\\.|[^"\\\n])*"|#[^\n]*', " ", document)
    tokens = re.findall(r"\.\.\.|[_A-Za-z][_0-9A-Za-z]*|\S", text)
    fields, kind, depth, paren = [], None, 0, 0
    for i, token in enumerate(tokens):
        if token == "(":
            paren += 1
        elif token == ")":
            paren -= 1
        elif token == "{":
            if depth == 0 and paren == 0 and kind is None:
                kind = "query"
            depth += 1
        elif token == "}":
            depth -= 1
            if depth == 0 and paren == 0:
                kind = None
        elif depth == 0 and paren == 0 and kind is None and token in ("query", "mutation", "subscription", "fragment"):
            kind = token
        elif kind == "mutation" and depth == 1 and paren == 0:
            if token == "...":
                raise ValueError("A GraphQL mutation names its fields itself, not through a fragment.")
            if re.fullmatch(r"[_A-Za-z]\w*", token) and tokens[i - 1] != "@" and tokens[i + 1:i + 2] != [":"]:
                fields.append(token)
        if kind == "subscription":
            raise ValueError("GraphQL subscriptions are not offered.")
        if depth < 0 or paren < 0:
            break
    if depth != 0 or paren != 0:
        raise ValueError("The GraphQL document does not balance its braces.")
    return fields


def release_assets(args, home, cwd):
    """release create and upload's arguments with each file, which must be in the AI's home, replaced by a copy in the
    call's own folder (copy_out_of_home); a file may carry gh's '#label'."""
    out, positional, i = list(args[:2]), [], 2
    while i < len(args):
        arg = args[i]
        name = arg.split("=", 1)[0] if arg.startswith("--") else arg[:2]
        if arg == "--":
            positional += [(len(out) + k, a) for k, a in enumerate(args[i + 1:])]
            out += args[i + 1:]
            break
        if not arg.startswith("-") or arg == "-":
            positional.append((len(out), arg))
        elif name in RELEASE_VALUES:
            if arg == name:
                out.append(arg)
                i += 1
                arg = args[i] if i < len(args) else ""
        elif name not in RELEASE_SWITCHES or (arg != name and not arg.startswith("--latest=")):
            raise ValueError(f"gh release {args[1]}: {name} is not offered here.")
        out.append(arg)
        i += 1
    for index, arg in positional[1:]:
        if not home:
            raise ValueError("This conversation has no home to take a release's files from.")
        path, mark, label = arg.partition("#") if arg.find("#") > 0 else (arg, "", "")
        out[index] = str(copy_out_of_home(home, path, cwd)) + mark + label
    return out


def gh_operation(args):
    """What a gh call is, for the server log: the command and subcommand, or gh api's method and endpoint path
    (no query); never a flag's value or a body. `args` are ones gh_argv accepted."""
    if args[0] == "api":
        return "api " + api_args(args[1:])[:160]
    return " ".join(args[:1] if GH_SUBCOMMANDS[args[0]] is None else args[:2])


# The flags whose value may be gh's own "@me", the caller's login: never a file, so the @file guard lets exactly it pass.
GH_AT_ME_FLAGS = {"--author", "--assignee", "-A", "-a"}


def is_at_me(args, i):
    """Whether args[i] is exactly gh's @me as the value of --author or --assignee (or -A, -a): `--author @me` or
    `--author=@me`. Anything else starting with @ is still a file gh would read."""
    arg = args[i]
    if arg == "@me":
        return i > 0 and args[i - 1] in GH_AT_ME_FLAGS
    flag, eq, value = arg.partition("=")
    return bool(eq) and value == "@me" and flag in GH_AT_ME_FLAGS and flag.startswith("--")


def gh_argv(args, gh=None, *, home=None, cwd=None):
    """gh's argv for an AI's arguments, or ValueError saying why it is refused. A release's files are copied from the
    AI's home into `cwd`, the call's own folder."""
    if not isinstance(args, list) or not args or not all(isinstance(a, str) and "\0" not in a for a in args):
        raise ValueError("Give gh's arguments as a list of strings.")
    if args[0] not in GH_SUBCOMMANDS:
        raise ValueError(f"gh {args[0]} is not offered: the commands are {', '.join(sorted(GH_SUBCOMMANDS))}.")
    offered = GH_SUBCOMMANDS[args[0]]
    if offered is not None and (len(args) < 2 or args[1] not in offered):
        raise ValueError(f"gh {' '.join(args[:2])} is not offered. Name the subcommand right after '{args[0]}' (flags "
                         f"such as --repo after it); the subcommands are {', '.join(sorted(offered))}.")
    short = GH_FILE_SHORT | ({"T"} if args[:2] == ["pr", "create"] else set())
    for i, arg in enumerate(args):
        if is_at_me(args, i):
            continue
        flag = arg.split("=", 1)[0]
        letters = re.match(r"-([A-Za-z]+)", arg)
        if (flag in GH_FILE_FLAGS or (letters and short & set(letters.group(1))) or arg.startswith("@") or "=@" in arg
                or (flag == "--template" and args[:2] == ["pr", "create"])):
            raise ValueError(f"{arg!r} names a local file: give the content inline instead, one short flag per "
                             "argument and its value as the next one.")
    if jq_reads_the_environment(args):
        raise ValueError("A --jq expression may not read the environment.")
    if args[0] == "api":
        api_args(args[1:])
    if args[0] == "release" and args[1] in ("create", "upload"):
        args = release_assets(args, home, cwd)
    return [gh or shutil.which("gh") or "/opt/homebrew/bin/gh", *args]


def fd_path(fd):
    """Where an open descriptor is, as the kernel has it: a link swapped in after the open cannot move it."""
    if sys.platform == "darwin":
        return os.fsdecode(fcntl.fcntl(fd, fcntl.F_GETPATH, bytes(1024)).split(b"\0", 1)[0])
    return os.readlink(f"/proc/self/fd/{fd}")


def home_root(home):
    """The AI's home as the kernel names it, so it compares with fd_path whatever case or links the setting has."""
    fd = os.open(home, os.O_RDONLY | os.O_DIRECTORY)
    try:
        return Path(fd_path(fd))
    finally:
        os.close(fd)


def places(home, tmp=()):
    """Where an AI's copy may read or write, each as the kernel names it: its work directory (the home, first) and its
    temporary directories (`tmp`: its TMPDIR and /tmp, the process wall's tmp), each that exists. Glenn, 2026-11-30:
    Nexus AIs are confined to their work directory and tmp."""
    roots = [home_root(home)]
    for folder in tmp:
        try:
            root = home_root(folder)
        except OSError:
            continue
        if root not in roots:
            roots.append(root)
    return roots


def in_home(root, real):
    return Path(real).is_relative_to(root) and ".git" not in Path(real).relative_to(root).parts


def in_places(roots, real):
    return any(in_home(root, real) for root in roots)


def where(roots):
    """The places named in an error: the work directory, then each temporary directory."""
    return f"your work directory ({roots[0]})" + "".join(f" or {root}" for root in roots[1:])


def outside(roots):
    return ValueError(f"The file must be in {where(roots)}, outside any .git.")


def copy_out_of_home(home, path, into, tmp=()):
    """A copy, in `into`, of a file in the AI's home or one of its temporary directories (never in a .git), checked
    where it is open: those are the AI's own to change while the copy is made, so nothing is checked by name and then
    used by name. A relative path is taken from the home."""
    roots = places(home, tmp)
    if not isinstance(path, str) or not path:
        raise ValueError(f"Name a file in {where(roots)}.")
    try:
        fd = os.open(roots[0] / path, os.O_RDONLY | os.O_NONBLOCK)
    except OSError:
        raise ValueError(f"{path} is not a file you can read: name a file in {where(roots)}.") from None
    try:
        info = os.fstat(fd)
        real = Path(fd_path(fd))
        if not stat.S_ISREG(info.st_mode):
            raise ValueError(f"{path} is not a file: name a file in {where(roots)}.")
        if info.st_nlink != 1 or not in_places(roots, real):
            raise outside(roots)
        folder = Path(tempfile.mkdtemp(dir=into))
        copy = folder / real.name
        with open(fd, "rb", closefd=False) as source, open(copy, "xb") as sink:
            shutil.copyfileobj(source, sink)
        return copy
    finally:
        os.close(fd)


def target_folder(home, path, remote, tmp=()):
    """An open descriptor of the folder a copy_from lands in, and the file's name in it; checked where the folder is
    open. `path` names the file (a relative one is taken from the home), or a folder to land in: one ending in '/', or
    one that exists, gets the file under the remote file's own name. Never `.`, `..` or in a .git."""
    roots = places(home, tmp)
    if not isinstance(path, str) or not path:
        raise ValueError(f"Name where the file lands, in {where(roots)}.")
    whole = roots[0] / path
    into_folder = path.endswith("/") or os.path.isdir(whole)
    if into_folder:
        folder_path, name = whole, PurePosixPath(remote.rstrip("/")).name
    else:
        folder_path, name = roots[0] / PurePosixPath(path).parent, PurePosixPath(path).name
    if name in ("", ".", "..", ".git", "~"):
        raise ValueError("The remote path names no file: give the file's name in path." if into_folder else
                         "Name the file itself, not a folder.")
    try:
        folder = os.open(folder_path, os.O_RDONLY | os.O_DIRECTORY)
    except OSError:
        raise ValueError(f"The folder {folder_path} does not exist: make it first, in {where(roots)}.") from None
    if not in_places(roots, Path(fd_path(folder)) / name):
        os.close(folder)
        raise outside(roots)
    return folder, name


def check_target(home, path, remote, tmp=()):
    """Refuse a copy_from before it runs when its destination could not be written (write_target checks again, at the
    write)."""
    folder, name = target_folder(home, path, remote, tmp)
    try:
        if stat.S_ISLNK(os.lstat(name, dir_fd=folder).st_mode):
            raise ValueError(f"{Path(fd_path(folder)) / name} is a link: name the file itself.")
    except FileNotFoundError:
        pass
    finally:
        os.close(folder)


def write_target(home, path, remote, source, tmp=()):
    """Put `source` where a copy_from lands, through the folder's descriptor; never through a link."""
    folder, name = target_folder(home, path, remote, tmp)
    try:
        try:
            fd = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK, 0o644, dir_fd=folder)
        except OSError:
            raise ValueError("The destination is a link or not a file: name the file itself.") from None
        with open(fd, "wb") as sink:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                raise ValueError("The destination is a link or not a file: name the file itself.")
            os.ftruncate(fd, 0)
            with open(source, "rb") as data:
                shutil.copyfileobj(data, sink)
    finally:
        os.close(folder)


def fleet_machines(registry):
    """The fleet's machines, (name, address), from the registry (nova-config machine list), or ValueError."""
    if not registry:
        raise ValueError("No fleet registry is bound to this conversation, so no machine can be named as the fleet's.")
    try:
        result = registry_tool.call(registry, {"args": ["machine", "list", "--json"]})
    except (OSError, subprocess.TimeoutExpired):
        raise ValueError("The fleet's registry could not be read.") from None
    try:
        if result.get("isError"):
            raise ValueError
        items = json.loads(result["content"][0]["text"])["items"]
        return [(str(i["fields"]["name"]), str(i["fields"].get("address") or "")) for i in items]
    except (ValueError, KeyError, IndexError, TypeError):
        raise ValueError("The fleet's registry could not be read: "
                         f"{result.get('content', [{}])[0].get('text', '')[:200]}") from None


def is_fleet_machine(host, machines):
    """True if `host` names a fleet machine: its name, `<name>.<tailnet>.ts.net`, or its address (as remote.h)."""
    host = host.lower().rstrip(".")
    for name, address in machines:
        name = name.lower().rstrip(".")
        if host in (name, address.lower().rstrip(".")) or re.fullmatch(re.escape(name) + r"\.[^.]+\.ts\.net", host):
            return True
    return False


def this_machine(host):
    """True if ssh to `host` reaches this machine: the name ssh connects to is this machine's, or resolves to a
    loopback, unspecified or link-local address, or to an address this machine holds (it can bind it)."""
    try:
        shown = subprocess.run(["/usr/bin/ssh", "-G", "--", host], capture_output=True, text=True, timeout=15,
                               stdin=subprocess.DEVNULL).stdout
    except (OSError, subprocess.TimeoutExpired):
        raise ValueError(f"ssh could not read its settings for {host}.") from None
    target = next((line.split(None, 1)[1].strip() for line in shown.splitlines() if line.startswith("hostname ")),
                  host).lower().rstrip(".")
    own = socket.gethostname().lower().rstrip(".").split(".")[0]
    if {host.lower().rstrip("."), target} & {"localhost", own, own + ".local"}:
        return True
    try:
        addresses = socket.getaddrinfo(target, 22, type=socket.SOCK_STREAM)
    except OSError:
        return False
    for family, _, _, _, address in addresses:
        ip = ipaddress.ip_address(address[0].split("%")[0])
        ip = ip.ipv4_mapped or ip if ip.version == 6 else ip
        if ip.is_loopback or ip.is_unspecified or ip.is_link_local:
            return True
        try:
            with socket.socket(family, socket.SOCK_DGRAM) as probe:
                probe.bind((address[0], 0))
            return True
        except OSError:
            pass
    return False


def remote_folder(remote):
    """The folder a copy_to's remote path puts the file in, as a path for a remote shell (a leading ~/ dropped: the
    shell starts in the home), or None when there is none to make."""
    folder = remote.rstrip("/") if remote.endswith("/") else posixpath.dirname(remote)
    folder = folder[2:] if folder.startswith("~/") else folder
    return None if folder in ("", ".", "/", "~") else folder


def mkdir_argv(host, remote):
    """ssh's argv that makes a copy_to's remote folder, or None."""
    folder = remote_folder(remote)
    return None if folder is None else ["/usr/bin/ssh", *SSH_OPTIONS, "--", host, f"mkdir -p -- {shlex.quote(folder)}"]


def no_folder(output):
    """scp's output says the remote folder it was to write into is not there."""
    return b"No such file or directory" in output


SSH_OPTIONS = ["-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no"]


def ssh_argv(arguments, home, cwd, *, machines=(), local=this_machine, tmp=()):
    """ssh's or scp's argv for an AI's call and what to do once it succeeds (or None), or ValueError. The host must be
    a fleet machine in `machines` and never this machine (`local`). A copy reads from or lands in the AI's home or one
    of its temporary directories (`tmp`), and goes through `cwd`, the call's own folder, so scp never names a path the
    AI can change."""
    action, host = arguments.get("action"), arguments.get("host")
    if not isinstance(host, str) or not HOST.fullmatch(host):
        raise ValueError("Name a fleet machine by its ssh name.")
    if not is_fleet_machine(host, machines):
        raise ValueError(f"{host} is not a fleet machine: name one from the registry (nova-config machine list).")
    if local(host):
        raise ValueError(f"{host} is this machine: nexus_ssh reaches only the fleet's other machines.")
    options = SSH_OPTIONS
    if action == "run":
        command = arguments.get("command")
        if not isinstance(command, str) or not command.strip():
            raise ValueError("Give the command to run.")
        return ["/usr/bin/ssh", *options, "--", host, command], None
    remote = arguments.get("remote")
    if not isinstance(remote, str) or not remote or remote.startswith("-") or "\n" in remote:
        raise ValueError("Give the path on the machine.")
    if action == "copy_to":
        return ["/usr/bin/scp", "-q", *options, "--", str(copy_out_of_home(home, arguments.get("path"), cwd, tmp)),
                f"{host}:{remote}"], None
    if action == "copy_from":
        path = arguments.get("path")
        check_target(home, path, remote, tmp)
        incoming = Path(cwd) / "incoming"
        return (["/usr/bin/scp", "-q", *options, "--", f"{host}:{remote}", str(incoming)],
                lambda: write_target(home, path, remote, incoming, tmp))
    raise ValueError("The action is run, copy_to or copy_from.")


async def run(argv, cwd, timeout=600):
    proc = await asyncio.create_subprocess_exec(*argv, cwd=cwd, stdin=asyncio.subprocess.DEVNULL,
                                                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT,
                                                start_new_session=True,
                                                env={**os.environ, "GH_PROMPT_DISABLED": "1", "NO_COLOR": "1"})
    output, truncated = bytearray(), False
    try:
        async with asyncio.timeout(timeout):
            while chunk := await proc.stdout.read(32768):
                room = LIMIT - len(output)
                output.extend(chunk[:room])
                truncated |= len(chunk) > room
            await proc.wait()
    finally:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        await proc.wait()
    return proc.returncode, bytes(output), truncated


async def ssh_checked(arguments, home, cwd, registry, tmp=()):
    """ssh_argv with the fleet read from the registry and this machine's addresses, off the event loop."""
    machines = await asyncio.to_thread(fleet_machines, registry)
    return await asyncio.to_thread(ssh_argv, arguments, home, cwd, machines=machines, local=this_machine, tmp=tmp)


async def call(name, arguments, *, ai, home, registry=None, tmp=(), runner=run, ssh=ssh_checked):
    """One tool call: the result for the AI, and one line in the server log. `registry` is the vault binding the
    fleet's machine list is read through (registry_tool); `tmp` the AI's temporary directories, which a copy may read
    from or land in besides its home."""
    arguments = arguments if isinstance(arguments, dict) else {}
    with tempfile.TemporaryDirectory(prefix="nexus-broker-") as cwd:
        try:
            finish = None
            if name == GITHUB:
                argv = gh_argv(arguments.get("args"), home=home, cwd=cwd)
                target, command = "github.com", gh_operation(arguments["args"])
            else:
                if not home:
                    raise ValueError("This conversation has no home for ssh copies.")
                argv, finish = await ssh(arguments, home, cwd, registry, tmp)
                target, command = arguments["host"], arguments["action"]
        except (ValueError, OSError) as error:
            # The log names the operation, never an argument, a body or a command's text (they stay in the transcript).
            log(ai, name, "-", "-", "refused")
            return refused(str(error))
        try:
            code, output, truncated = await runner(argv, cwd)
            mkdir = mkdir_argv(target, arguments["remote"]) if name == SSH and command == "copy_to" else None
            if code and mkdir and no_folder(output):
                # The remote folder is not there yet: make it, then copy once more.
                made, said, _ = await runner(mkdir, cwd)
                if made:
                    log(ai, name, target, command, "refused")
                    return refused(f"The folder for {arguments['remote']} does not exist on {target} and could not be "
                                   f"made: {said.decode(errors='replace').strip() or 'mkdir -p failed'}")
                code, output, truncated = await runner(argv, cwd)
            if code == 0 and finish:
                finish()
        except ValueError as error:
            log(ai, name, target, command, "refused")
            return refused(str(error))
        except (OSError, TimeoutError) as error:
            log(ai, name, target, command, f"failed: {type(error).__name__}")
            return refused(f"The call did not finish: {error}")
    log(ai, name, target, command, f"exit {code}")
    return text(code, output, truncated)
