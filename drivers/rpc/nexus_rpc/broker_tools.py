"""GitHub and ssh for an AI as nexus tools: run by the driver, outside the AI's sandbox, on the person's own logins.

nexus_github runs `gh` with the person's GitHub login (pull requests, issues, checks, the API); nexus_ssh runs a command
on a fleet machine, or copies a file between the AI's home and one, with the person's ssh setup. The AI never reads the
token or a key: gh runs only the commands, subcommands and API endpoints on its allowlists (the work of pull
requests, issues, reviews, runs and releases; never a credential, a key, a hook, a secret or a setting), and reads no
local file but a release's files from the AI's home, copied first. Each call is one plain line in the server log
(git_grant.log)."""
from . import served
import asyncio
import contextlib
import ipaddress
import json
import os
import posixpath
import re
import secrets
import shlex
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import unicodedata
from pathlib import Path, PurePosixPath

if sys.platform == "darwin":
    import fcntl

from . import bus_tool, registry_tool, tool_helper
from .git_grant import log

GITHUB = "nexus_github"
SSH = "nexus_ssh"
INTERRUPTED_TEXT = ("[nexus: interrupted \u2014 the person just sent a live message; end this turn immediately "
                    "with one short line or no tool calls so their message runs now]")
TOOLS = [served.tool(GITHUB), served.tool(SSH)]
NAMES = {tool["name"] for tool in TOOLS}
SCHEMAS = {tool["name"]: tool["inputSchema"] for tool in TOOLS}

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
GH_FILE_FLAGS = {"--input", "--body-file", "--field", "--notes-file", "--recover", "--attach"}
# Short flags that read a file: -F everywhere (--body-file, --notes-file or --field), and pr create's -T (--template).
GH_FILE_SHORT = {"F"}
# Offered gh flags that take a following argument (without "="). Used so short-flag value payloads (-Ro/r, -btext) and
# flag values ("--body -w") are not misread as -w/-e flags or positional URLs.
GH_VALUE_LONG = {
    "--repo", "--jq", "--template", "--body", "--body-file", "--notes", "--notes-file", "--attach", "--input",
    "--field", "--raw-field", "--header", "--method", "--cache", "--preview", "--hostname", "--title", "--base",
    "--head", "--label", "--milestone", "--project", "--recover", "--reviewer", "--assignee", "--author",
    "--author-email", "--subject", "--match-head-commit", "--reason", "--app", "--limit", "--search", "--state",
    "--color", "--interval", "--add-assignee", "--add-label", "--add-project", "--add-reviewer", "--remove-assignee",
    "--remove-label", "--remove-project", "--remove-reviewer", "--mention", "--branch", "--commit", "--created",
    "--event", "--status", "--user", "--workflow", "--job", "--attempt", "--ref", "--discussion-category",
    "--notes-start-tag", "--target", "--tag", "--order", "--extension", "--filename", "--language", "--match", "--owner",
    "--size", "--sort", "--topic", "--updated", "--visibility", "--author-date", "--author-name", "--committer",
    "--committer-date", "--committer-email", "--committer-name", "--hash", "--parent", "--tree", "--closed",
    "--commenter", "--interactions", "--involves", "--mentions", "--reactions", "--team-mentions", "--checks",
    "--merged-at", "--review", "--review-requested", "--reviewed-by", "--followers", "--forks", "--good-first-issues",
    "--help-wanted-issues", "--include-forks", "--license", "--number-topics", "--stars", "--description", "--name",
    "--key", "--exclude", "--org",
}
GH_VALUE_SHORT_ALWAYS = set("AbBFHjklLnoOqRStTuX")
GH_VALUE_SHORT_CONTEXT = {
    "a": {("pr", "create"), ("pr", "edit"), ("pr", "list"), ("issue", "create"), ("issue", "edit"), ("issue", "list"),
          ("run", "view")},
    "c": {("pr", "close"), ("pr", "reopen"), ("issue", "close"), ("issue", "reopen"), ("run", "list"),
          ("label", "create"), ("label", "edit")},
    "d": {("label", "create"), ("label", "edit")},
    "f": {("api", None), ("workflow", "run")},
    "i": {("pr", "checks"), ("run", "watch")},
}
GH_BOOL_SHORT_EXCEPTIONS = {
    "m": {("pr", "merge")},
    "p": {("release", "create"), ("release", "delete-asset"), ("release", "edit"), ("release", "list"),
          ("release", "upload"), ("release", "verify"), ("release", "view")},
    "r": {("pr", "merge"), ("pr", "review")},
    "s": {("pr", "merge")},
}
GH_BLOCKED_FLAGS = {"--web", "--editor"}
GH_REPO_RE = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$")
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
    if "://" in endpoint or not all(re.fullmatch(r"[A-Za-z0-9_.{}@:+,-]+", p) and p not in (".", "..") for p in parts):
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


def _repository(text):
    """`text` if it names a repository strictly as OWNER/REPO (no HOST/ prefix), else None."""
    if not GH_REPO_RE.fullmatch(text):
        return None
    owner, _, name = text.partition("/")
    if owner in (".", "..") or name in (".", ".."):
        return None
    return text


def _short_takes_value(ch, cmd, sub):
    if ch in GH_VALUE_SHORT_ALWAYS:
        return True
    if ch in GH_VALUE_SHORT_CONTEXT:
        return (cmd, sub) in GH_VALUE_SHORT_CONTEXT[ch]
    if ch in GH_BOOL_SHORT_EXCEPTIONS:
        return (cmd, sub) not in GH_BOOL_SHORT_EXCEPTIONS[ch]
    return False


def _long_takes_value(flag, cmd, sub):
    if flag in GH_VALUE_LONG:
        return True
    if flag == "--json":
        return not (cmd == "workflow" and sub == "run")
    if flag == "--comment":
        return cmd in ("pr", "issue") and sub in ("close", "reopen")
    if flag == "--comments":
        return cmd == "search" and sub in ("issues", "prs")
    return False


def scan_gh_args(args, cmd, sub):
    """Validate flags, -R/--repo, file flags, -w/--web/-e/--editor, and positional URLs across gh commands."""
    short_file = GH_FILE_SHORT | ({"T"} if (cmd, sub) == ("pr", "create") else set())
    start = 1 if sub is None else 2
    repos, positionals = [], []
    i = 0
    while i < len(args):
        arg = args[i]
        if i >= start and arg == "--":
            for j in range(i + 1, len(args)):
                a = args[j]
                if not is_at_me(args, j) and (a.startswith("@") or "=@" in a):
                    raise ValueError(f"{a!r} names a local file: give the content inline instead, one short flag per "
                                     "argument and its value as the next one.")
                positionals.append(a)
            break
        if not arg.startswith("-") or arg == "-":
            if not is_at_me(args, i) and (arg.startswith("@") or "=@" in arg):
                raise ValueError(f"{arg!r} names a local file: give the content inline instead, one short flag per "
                                 "argument and its value as the next one.")
            if i >= start:
                positionals.append(arg)
            i += 1
            continue
        if arg.startswith("--"):
            flag, eq, attached = arg.partition("=")
            if flag in GH_BLOCKED_FLAGS:
                raise ValueError(f"{flag} is not offered: nexus runs gh headless without a browser or editor.")
            if flag in GH_FILE_FLAGS or (flag == "--template" and (cmd, sub) == ("pr", "create")):
                raise ValueError(f"{arg!r} names a local file: give the content inline instead, one short flag per "
                                 "argument and its value as the next one.")
            if not is_at_me(args, i) and "=@" in arg:
                raise ValueError(f"{arg!r} names a local file: give the content inline instead, one short flag per "
                                 "argument and its value as the next one.")
            val = attached if eq else None
            if not eq and _long_takes_value(flag, cmd, sub):
                if i + 1 >= len(args):
                    if flag == "--repo":
                        raise ValueError("--repo needs a repository, owner/name.")
                    break
                i += 1
                val = args[i]
                if not is_at_me(args, i) and (val.startswith("@") or "=@" in val):
                    raise ValueError(f"{val!r} names a local file: give the content inline instead, one short flag per "
                                     "argument and its value as the next one.")
            if flag == "--repo" and val is not None:
                if _repository(val) is None:
                    raise ValueError(f"Name the repository as owner/name, not {val!r}.")
                repos.append(val)
            i += 1
            continue
        # Short flag or cluster: walk flag letters only up to the first value-taking letter.
        consumed_next = False
        for j in range(1, len(arg)):
            ch = arg[j]
            if not ch.isalpha():
                break
            if ch in ("w", "e"):
                raise ValueError(f"-{ch} is not offered: nexus runs gh headless without a browser or editor.")
            if ch in short_file:
                raise ValueError(f"{arg!r} names a local file: give the content inline instead, one short flag per "
                                 "argument and its value as the next one.")
            if _short_takes_value(ch, cmd, sub):
                rest = arg[j + 1:]
                if rest:
                    val = rest
                    if not is_at_me(args, i) and (val.startswith("@") or "=@" in val):
                        raise ValueError(f"{arg!r} names a local file: give the content inline instead, one short flag per "
                                         "argument and its value as the next one.")
                elif i + 1 < len(args):
                    i += 1
                    consumed_next = True
                    val = args[i]
                    if not is_at_me(args, i) and (val.startswith("@") or "=@" in val):
                        raise ValueError(f"{val!r} names a local file: give the content inline instead, one short flag per "
                                         "argument and its value as the next one.")
                else:
                    val = None
                if ch == "R":
                    if val is None:
                        raise ValueError("-R needs a repository, owner/name.")
                    if _repository(val) is None:
                        raise ValueError(f"Name the repository as owner/name, not {val!r}.")
                    repos.append(val)
                break
        if not consumed_next and not is_at_me(args, i) and "=@" in arg:
            raise ValueError(f"{arg!r} names a local file: give the content inline instead, one short flag per "
                             "argument and its value as the next one.")
        i += 1
    for pos in positionals:
        low = pos.lower()
        if low.startswith(("http://", "https://")) or "://" in pos:
            raise ValueError(f"Name targets by number, ref or owner/name, not URL {pos!r}.")
        if (cmd, sub) == ("repo", "view") and _repository(pos) is None:
            raise ValueError("gh repo view: name the repository as owner/name.")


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
    sub = None if offered is None else args[1]
    scan_gh_args(args, args[0], sub)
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
    temporary directories (`tmp`: its own TMPDIR, the process wall's tmp), each that exists. Glenn, 2026-11-30:
    nexus AIs are confined to their work directory and tmp."""
    roots = [home_root(home)]
    for folder in tmp:
        try:
            root = home_root(folder)
        except OSError:
            continue
        if root not in roots:
            roots.append(root)
    return roots


PROTECTED_NAMES = frozenset({".git", ".claude", ".mcp.json"})


def _is_protected_part(part):
    return unicodedata.normalize("NFKC", part).casefold() in PROTECTED_NAMES


def _wall_paths(var):
    raw = os.environ.get(var, "")
    roots = []
    for item in raw.split(":"):
        if item and os.path.isabs(item):
            roots.append(Path(os.path.realpath(item)))
    return roots


def in_home(root, real):
    p = Path(real)
    return p.is_relative_to(root) and not any(_is_protected_part(part) for part in p.relative_to(root).parts)


def in_places(roots, real, *, write=False):
    resolved = Path(os.path.realpath(real))
    if any(resolved.is_relative_to(d) for d in _wall_paths("NEXUS_WALL_DENY")):
        return False
    if write and "NEXUS_WALL_WRITE" in os.environ:
        allowed_writes = _wall_paths("NEXUS_WALL_WRITE")
        if not any(resolved.is_relative_to(w) for w in allowed_writes):
            return False
    elif not write and ("NEXUS_WALL_READ" in os.environ or "NEXUS_WALL_WRITE" in os.environ):
        allowed_reads = _wall_paths("NEXUS_WALL_READ") + _wall_paths("NEXUS_WALL_WRITE")
        if not any(resolved.is_relative_to(r) for r in allowed_reads):
            return False
    return any(in_home(root, real) for root in roots)


def where(roots):
    """The places named in an error: the work directory, then each temporary directory."""
    return f"your work directory ({roots[0]})" + "".join(f" or {root}" for root in roots[1:])


def outside(roots):
    return ValueError(f"The file must be in {where(roots)}, outside any .git, .claude or .mcp.json.")


def not_yours(path, roots):
    """The one refusal for a file a copy or a login may not read: missing, a link, a folder, a hard link, in a .git,
    or outside the places; never which, so a refusal says nothing of what is outside."""
    return ValueError(f"{path!r} is not a file you can send: name a file in {where(roots)}, by a path with no link, "
                      "'.' or '..' in it, outside any .git, .claude or .mcp.json.")


def open_in_places(home, path, tmp=()):
    """An open descriptor of a file in the AI's home or one of its temporary directories, read only. Nothing is
    checked by name and then used by name: the path is walked from the place's own descriptor one part at a time with
    O_NOFOLLOW (no link, no '.' or '..', no .git, .claude or .mcp.json), and what was opened is checked where it is: a
    regular file with one link, in the places (in_places). A relative path is taken from the home; an absolute one
    must name a place as the home and tmp were given or as the kernel names them. Every refusal is not_yours."""
    roots = places(home, tmp)
    if not isinstance(path, str) or not path or "\0" in path:
        raise not_yours(path, roots)
    wanted = PurePosixPath(path)
    if wanted.is_absolute():
        spelled = [(Path(home), roots[0])] + [(Path(folder), None) for folder in tmp] + [(root, root) for root in roots]
        for base, root in spelled:
            try:
                rest = wanted.relative_to(base)
            except ValueError:
                continue
            if root is None:
                try:
                    root = home_root(base)
                except OSError:
                    continue
                if root not in roots:
                    continue
            break
        else:
            raise not_yours(path, roots)
    else:
        rest, root = wanted, roots[0]
    parts = rest.parts
    if not parts or any(part in (".", "..") or _is_protected_part(part) for part in parts) or "/./" in f"/{path}/" \
            or "/../" in f"/{path}/":
        raise not_yours(path, roots)
    folder = None
    try:
        folder = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
        for part in parts[:-1]:
            inner = os.open(part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=folder)
            os.close(folder)
            folder = inner
        fd = os.open(parts[-1], os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=folder)
    except OSError:
        raise not_yours(path, roots) from None
    finally:
        if folder is not None:
            os.close(folder)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or not in_places(roots, Path(fd_path(fd))):
            raise not_yours(path, roots)
    except BaseException:
        os.close(fd)
        raise
    return fd


def copy_out_of_home(home, path, into, tmp=()):
    """A copy, in `into` (the call's own folder: workdir, where no AI writes), of a file in the AI's home or one of
    its temporary directories, read through the descriptor open_in_places checked, so nothing is checked by name and
    then used by name."""
    fd = open_in_places(home, path, tmp)
    try:
        info = os.fstat(fd)
        folder = Path(tempfile.mkdtemp(dir=into))
        copy = folder / Path(fd_path(fd)).name
        with open(fd, "rb", closefd=False) as source, open(copy, "xb") as sink:
            shutil.copyfileobj(source, sink)
            # The source's mode, which scp gives the file it makes (Johnny, 2026-12-08: copy_to landed a file 0600):
            # never setuid, setgid or sticky.
            os.fchmod(sink.fileno(), stat.S_IMODE(info.st_mode) & 0o777)
        return copy
    finally:
        os.close(fd)


# Where a call's own folder is made (workdir): the copies scp sends and receives, a login's working directory. Never a
# place an AI writes, where a copy could be swapped for a link between being written and being read (a cold review of
# the deploy logins, 2026-12-16: the Claude driver's broker made it in the driver's TMPDIR, which the walled shell
# writes). Every production entry (the rpc driver's main, mcp-call) sets it with use_private_root to a folder of the
# server login's own, 0700, under ~/.nexus/server; unset (tests), the system's temporary directory. Either way workdir
# refuses a root inside any place the AI writes.
PRIVATE_ROOT = None


def server_home():
    """The server login's home as the kernel names it, from its uid (never HOME, which a caller can change)."""
    import pwd
    return os.path.realpath(pwd.getpwuid(os.getuid()).pw_dir)


def use_private_root(home=None):
    """Make the calls' folders under <home>/.nexus/server/broker-tmp (the server login's home by default)."""
    global PRIVATE_ROOT
    PRIVATE_ROOT = Path(home or server_home()) / ".nexus" / "server" / "broker-tmp"


@contextlib.contextmanager
def workdir(home, tmp=()):
    """A call's own folder, removed when the call ends, or ValueError: under PRIVATE_ROOT (made 0700, the login's own,
    no link), and never inside the AI's home, its tmp or a directory its wall writes."""
    root = PRIVATE_ROOT
    if root is not None:
        os.makedirs(root, mode=0o700, exist_ok=True)
        info = os.lstat(root)
        if (not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) & 0o077):
            raise ValueError(f"The broker's folder {root} is not a folder of this login's own (0700, no link).")
    real = Path(os.path.realpath(root if root is not None else tempfile.gettempdir()))
    try:
        mine = places(home, tmp) if home else [Path(os.path.realpath(folder)) for folder in tmp]
    except OSError:
        mine = []
    # A root inside a directory the AI's wall writes (NEXUS_WALL_WRITE: writable_dirs, a memory dir, ...) is refused
    # outright: such a directory that is the root or holds it is the AI's to change. A root inside one of the AI's own
    # places (its home or tmp) is refused too, with one exception: the server's own ~/.nexus/server when that place
    # is a home holding all of ~/.nexus (an AI working in HOME). The walls keep an AI out of ~/.nexus but for what they
    # name (AGENTS.md; drivers/claude "a walled AI writes nothing in ~/.nexus, even working in HOME"); what they do
    # name there, as a memory directory under ~/.nexus/server/ais, is in NEXUS_WALL_WRITE and refused above.
    server = Path(server_home()) / ".nexus" / "server"
    for folder in _wall_paths("NEXUS_WALL_WRITE"):
        if real == folder or real.is_relative_to(folder):
            raise ValueError(f"The broker's folder {real} is where the AI writes; it must be the server's own.")
    for folder in mine:
        if real == folder or real.is_relative_to(folder):
            if not (real.is_relative_to(server) and server.parent.is_relative_to(folder) and server.parent != folder):
                raise ValueError(f"The broker's folder {real} is where the AI writes; it must be the server's own.")
    with tempfile.TemporaryDirectory(prefix="nexus-broker-", dir=real) as cwd:
        yield cwd


def target_folder(home, path, remote, tmp=(), make=False):
    """An open descriptor of the folder a copy_from lands in, and the file's name in it; checked where the folder is
    open. `path` names the file (a relative one is taken from the home), or a folder to land in: one ending in '/', or
    one that exists, gets the file under the remote file's own name. Never `.`, `..` or in a .git. With `make`, the
    folders on the way that are not there are made; without, the descriptor is None when any is missing."""
    roots = places(home, tmp)
    if not isinstance(path, str) or not path:
        raise ValueError(f"Name where the file lands, in {where(roots)}.")
    whole = roots[0] / path
    into_folder = path.endswith("/") or os.path.isdir(whole)
    if into_folder:
        folder_path, name = whole, PurePosixPath(remote.rstrip("/")).name
    else:
        folder_path, name = roots[0] / PurePosixPath(path).parent, PurePosixPath(path).name
    if name in ("", ".", "..", "~") or _is_protected_part(name):
        raise ValueError("The remote path names no file: give the file's name in path." if into_folder else
                         "Name the file itself, not a folder.")
    folder, missing = _deepest_folder(folder_path, roots)
    # The folders a copy_from lands in that are not there yet are made (Aurora, 2026-12-08: a copy "refuses when the
    # destination folder doesn't exist"), each checked as the file itself is, where its parent is open, and opened
    # without following a link; only when `make`: a check before the copy runs makes nothing.
    try:
        below = Path(fd_path(folder))
        for part in missing:
            below = below / part
            if part in ("", ".", "..", "~") or _is_protected_part(part) or not in_places(roots, below, write=True):
                raise outside(roots)
            if not make:
                continue
            try:
                os.mkdir(part, dir_fd=folder)
            except FileExistsError:
                pass
            inner = os.open(part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=folder)
            os.close(folder)
            folder = inner
        where_ = Path(fd_path(folder)).joinpath(*([] if make else missing))
        if not in_places(roots, where_ / name, write=True):
            raise outside(roots)
    except OSError:
        os.close(folder)
        raise ValueError(f"The folder {folder_path} cannot be made: name a folder in {where(roots)}.") from None
    except ValueError:
        os.close(folder)
        raise
    if missing and not make:
        os.close(folder)
        return None, name
    return folder, name


def _deepest_folder(folder_path, roots):
    """An open descriptor of `folder_path`, or of the deepest folder above it that exists, and the names below it that
    do not, outermost first."""
    missing = []
    path = Path(folder_path)
    while True:
        try:
            return os.open(path, os.O_RDONLY | os.O_DIRECTORY), missing[::-1]
        except FileNotFoundError:
            if path.parent == path:
                break
            missing.append(path.name)
            path = path.parent
        except OSError:
            break
    raise ValueError(f"The folder {folder_path} cannot be made: something on its way is not a folder; name a folder in "
                     f"{where(roots)}.")


def check_target(home, path, remote, tmp=()):
    """Refuse a copy_from before it runs when its destination could not be written (write_target checks again, at the
    write)."""
    folder, name = target_folder(home, path, remote, tmp)
    if folder is None:
        return  # Its folder is made at the write, so nothing is there to be a link.
    try:
        if stat.S_ISLNK(os.lstat(name, dir_fd=folder).st_mode):
            raise ValueError(f"{Path(fd_path(folder)) / name} is a link: name the file itself.")
    except FileNotFoundError:
        pass
    finally:
        os.close(folder)


def write_target(home, path, remote, source, tmp=()):
    """Put `source` where a copy_from lands, through the folder's descriptor; never through a link."""
    folder, name = target_folder(home, path, remote, tmp, make=True)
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


def fleet_rows(registry):
    """The fleet's machines, (name, address, os), from the registry (nova-config machine list), or ValueError.
    `os` is empty when the record does not name one."""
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
        return [(str(i["fields"]["name"]), str(i["fields"].get("address") or ""),
                 str(i["fields"].get("os") or "")) for i in items]
    except (ValueError, KeyError, IndexError, TypeError):
        raise ValueError("The fleet's registry could not be read: "
                         f"{result.get('content', [{}])[0].get('text', '')[:200]}") from None


def fleet_machines(registry):
    """The fleet's machines, (name, address), from the registry (nova-config machine list), or ValueError."""
    return [(name, address) for name, address, _os in fleet_rows(registry)]


def is_fleet_machine(host, machines):
    """True if `host` names a fleet machine: its name, `<name>.<tailnet>.ts.net`, or its address (as remote.h)."""
    return fleet_endpoint(host, machines) is not None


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
    return reaches_here(host, target)


def reaches_here(host, target=None):
    """True if a connection to `target` (`host` itself by default: a deploy login runs ssh with no configuration)
    reaches this machine: a name of this machine's, or one resolving to a loopback, unspecified or link-local
    address, or to an address this machine holds (it can bind it)."""
    target = (target or host).lower().rstrip(".")
    own = socket.gethostname().lower().rstrip(".").split(".")[0]
    if {host.lower().rstrip("."), target} & {"localhost", own, own + ".local"}:
        return True
    if target.split(".")[0] in ("localhost", own) and target.endswith((".ts.net", ".local", ".localdomain")):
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


def mkdir_argv(host, remote, *, ai=None, admin=False, key_home=None, address=None):
    """ssh's argv that makes a copy_to's remote folder, or None.

    A non-admin AI uses the same post-quantum options as the copy (pq_ssh_options). `address` is the fleet record's
    HostName, when the copy's argv has one."""
    folder = remote_folder(remote)
    if folder is None:
        return None
    if admin or ai is None:
        options = SSH_OPTIONS
    else:
        options = pq_ssh_options(ai, key_home, address=address or "", for_scp=False)
    return ["/usr/bin/ssh", *options, "--", host, f"mkdir -p -- {shlex.quote(folder)}"]


def no_folder(output):
    """scp's output says the remote folder it was to write into is not there."""
    return b"No such file or directory" in output


SSH_OPTIONS = ["-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no"]

_AI_LOGIN_MOD = None


def ai_login_path(here):
    """policy/ai_login.py for the driver at `here` (this file), or None: in a source tree it is <repo>/policy (here is
    <repo>/drivers/rpc/nexus_rpc/broker_tools.py); in an installed build, where here is
    <build>/drivers/rpc/lib/python3.x/site-packages/nexus_rpc/broker_tools.py, the build's own copy of the source tree
    at <build>/drivers/source/policy (2026-12-17: build e6fcb47a looked only for the first, so every non-admin AI's
    nexus_ssh failed with "No such file or directory: .../drivers/rpc/lib/policy/ai_login.py")."""
    for root in here.parents:
        for candidate in (root / "policy" / "ai_login.py", root / "source" / "policy" / "ai_login.py"):
            if candidate.is_file():
                return candidate
    return None


def _ai_login():
    """policy/ai_login.py, loaded by path so the driver does not import starlark."""
    global _AI_LOGIN_MOD
    if _AI_LOGIN_MOD is None:
        import importlib.util
        path = ai_login_path(Path(__file__).resolve())
        spec = importlib.util.spec_from_file_location("_nexus_ai_login", path) if path else None
        if spec is None or spec.loader is None:
            raise RuntimeError("policy/ai_login.py is not in this tree.")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        _AI_LOGIN_MOD = mod
    return _AI_LOGIN_MOD


def fleet_endpoint(host, machines):
    """(name, address) of the fleet machine `host` names, or None. `address` is empty when the record has none.
    The same match as its name, `<name>.<tailnet>.ts.net`, or its address."""
    host_l = host.lower().rstrip(".")
    for name, address in machines:
        nl = name.lower().rstrip(".")
        al = address.lower().rstrip(".") if address else ""
        if host_l == nl or (al and host_l == al) or re.fullmatch(re.escape(nl) + r"\.[^.]+\.ts\.net", host_l):
            return name, address or ""
    return None


def pq_ssh_options(ai, key_home, *, address, for_scp):
    """Options that name `ai`'s post-quantum key and nothing from the person's ssh config.

    The key path is only a string: this never opens it. scp's `-l` is a bandwidth limit, so a copy sets the user
    with `-o User=`. `-F /dev/null` is required: IdentitiesOnly still offers IdentityFile lines from ssh config."""
    rules = _ai_login()
    rules.require_ai_login_name(ai)
    if address and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._:-]*", address) is None:
        raise ValueError("The fleet machine's address is not a host name.")
    home = key_home if key_home is not None else str(Path.home())
    flags = ["-F", "/dev/null", "-i", rules.pq_key_path(ai, home)]
    if not for_scp:
        flags += ["-l", ai]
    flags += [*SSH_OPTIONS, "-oIdentitiesOnly=yes", "-oIdentityAgent=none", "-oPKCS11Provider=none",
              "-oStrictHostKeyChecking=yes", "-oUpdateHostKeys=no",
              "-oUserKnownHostsFile=" + rules.fleet_known_hosts(home), "-oGlobalKnownHostsFile=/dev/null",
              "-oPort=22"]
    if for_scp:
        flags.append("-oUser=" + ai)
    if address:
        flags.append("-oHostName=" + address)
    return flags


def _pq_options_for(host, machines, *, ai, admin, key_home, os_by_name, for_scp):
    """SSH_OPTIONS for the admin (its own config), or the non-admin post-quantum options. ValueError when this AI
    has no shell login on `host`."""
    if admin or ai is None:
        return list(SSH_OPTIONS)
    found = fleet_endpoint(host, machines)
    if found is None:
        raise ValueError(f"{host} is not a fleet machine: name one from the registry (nova-config machine list).")
    name, address = found
    why = _ai_login().ai_shell_login_refusal(name, (os_by_name or {}).get(name.lower(), ""))
    if why:
        raise ValueError(why)
    return pq_ssh_options(ai, key_home, address=address, for_scp=for_scp)


def _ssh_option(argv, name):
    """The value of `-oName=` in `argv`, or ""."""
    prefix = "-o" + name + "="
    for item in argv:
        if isinstance(item, str) and item.startswith(prefix):
            return item[len(prefix):]
    return ""


# action login (docs/policy.md "Deploy logins"): one command line, sent as the AI wrote it, to a forced-command deploy
# login (a gate on the far side runs only its own verbs), on the AI's own key. Nothing of the person's ssh setup takes
# part: ssh runs with no configuration file (-F /dev/null), the one key -i names, no agent, no PKCS#11 provider, no
# proxy, no shared connection, no forwarding, no environment sent, and the host's key pinned by name in the login's
# known_hosts. The routes come only from the launcher (--ssh-login, nexus_policy ssh_login_flags), each naming its AI,
# its key and the known_hosts file, which both derive from the AI's name and the server login's home alone
# (login_files): never from configuration and never from the AI. The binding is checked at every turn of the way:
#   1. a route is used only by the AI it names (own_logins at the binding, login_route again at each call);
#   2. its key and known_hosts are exactly login_files' for that AI (parse_logins), and at the call each is a regular
#      file of this login's own, no link anywhere in its path, the key readable by this login alone (check_files);
#   3. its host is never this machine (login_plan, by `here`).
# No job script: the gate gets the line exactly, and the call waits for its answer. The line is plain words (LOGIN_WORD):
# no shell syntax, no short option, no flag with a value and no absolute path. That the AI gets no shell rests on the far
# side: the login's every key line forces its gate (command="...",restrict), and the list must name only such logins.
# root, nova and the server's own login are never a deploy login. `path`, when given, is a file in the AI's home or
# tmp, at most LOGIN_STDIN_MOST bytes; what its checked descriptor held is piped to ssh (feed_stdin), never reopened.
LOGIN_FIELDS = ("ai", "host", "host_key", "key", "known_hosts", "name", "port", "user")
LOGIN_ARGUMENTS = frozenset({"action", "host", "login", "command", "path", "timeoutSeconds"})
LOGIN_COMMAND_MOST = 1024
# A word: a bare long flag (--staging: vg-deploy-gate's grammar), or letters and digits first, then letters, digits and
# ._:/@=+,- . Never a short option, a flag with a value, an absolute path, or a word starting with @, +, =, . or /.
LOGIN_WORD = re.compile(r"--[a-z][a-z0-9-]*|[A-Za-z0-9][A-Za-z0-9._:/@=+,-]*")
# The most a login's standard input may be (vg-deploy's release archive is far smaller), and the size of each read.
LOGIN_STDIN_MOST = 512 * 1024 * 1024
LOGIN_STDIN_CHUNK = 1024 * 1024
LOGIN_NAME = re.compile(r"[a-z0-9][a-z0-9-]{0,62}")
LOGIN_HOST = re.compile(r"[a-z0-9][a-z0-9.-]{0,252}")
LOGIN_USER = re.compile(r"[a-z_][a-z0-9_-]{0,31}")
LOGIN_AI = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}")
RESERVED_LOGINS = frozenset({"root", "nova"})
# Where an AI's own key is: the per-AI key nexus already keeps for each AI (its git-mas identity).
LOGIN_KEY_DIR = (".ssh", "nexus-git-mas")
LOGIN_KNOWN_HOSTS = (".ssh", "known_hosts")
# A login runs until the gate answers: no default deadline (Glenn, 2026-12-16: "I have no time limit for a deploy. Why
# would there be one."). It stops early only when the AI gives its own timeoutSeconds.
LOGIN_SECONDS = None
LOGIN_SSH_OPTIONS = ["-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no",
                     "-oForwardX11=no", "-oStrictHostKeyChecking=yes", "-oUpdateHostKeys=no", "-oIdentitiesOnly=yes",
                     "-oIdentityAgent=none", "-oPKCS11Provider=none", "-oSecurityKeyProvider=internal",
                     "-oKnownHostsCommand=none",
                     "-oCanonicalizeHostname=no", "-oSendEnv=-*", "-oProxyCommand=none", "-oProxyJump=none",
                     "-oControlMaster=no", "-oControlPath=none", "-oPermitLocalCommand=no",
                     "-oPasswordAuthentication=no", "-oKbdInteractiveAuthentication=no",
                     "-oHostbasedAuthentication=no", "-oLogLevel=ERROR", "-oGlobalKnownHostsFile=/dev/null"]


def server_login():
    """The login this driver (and so the server) runs as: its keys are the person's, so it is never a deploy login."""
    import pwd
    try:
        return pwd.getpwuid(os.getuid()).pw_name
    except KeyError:
        return ""


def login_files(ai, home=None):
    """(key, known_hosts) of `ai`'s deploy logins: <home>/.ssh/nexus-git-mas/<ai> and <home>/.ssh/known_hosts, `home`
    the server login's (server_home). The launcher derives the same (nexus_policy.login_files)."""
    home = Path(home or server_home())
    return str(home.joinpath(*LOGIN_KEY_DIR, ai)), str(home.joinpath(*LOGIN_KNOWN_HOSTS))


def _is_name(text, pattern):
    return isinstance(text, str) and bool(pattern.fullmatch(text)) and ".." not in text


def parse_logins(texts, *, login=None, home=None):
    """The --ssh-login values the launcher gave, as a tuple of dicts, or ValueError: each exactly LOGIN_FIELDS, its key
    and known_hosts login_files' for its AI, its user never root, nova or the server's own login (`login`, this
    process's by default), and no login given twice to one AI."""
    reserved = RESERVED_LOGINS | {login if login is not None else server_login()}
    out, names = [], set()
    for text in texts or ():
        try:
            route = json.loads(text) if isinstance(text, str) else None
        except ValueError:
            route = None
        if (not isinstance(route, dict) or sorted(route) != sorted(LOGIN_FIELDS)
                or not _is_name(route["ai"], LOGIN_AI) or not _is_name(route["host"], LOGIN_HOST)
                or not _is_name(route["host_key"], LOGIN_HOST) or not _is_name(route["name"], LOGIN_NAME)
                or not _is_name(route["user"], LOGIN_USER)
                or type(route["port"]) is not int or not 1 <= route["port"] <= 65535):
            raise ValueError("An --ssh-login route does not read: a JSON object of exactly "
                             f"{', '.join(LOGIN_FIELDS)}.")
        if (route["key"], route["known_hosts"]) != login_files(route["ai"], home):
            raise ValueError(f"The --ssh-login route {route['name']}'s key is not {route['ai']}'s own.")
        if route["user"] in reserved:
            raise ValueError(f"The --ssh-login route {route['name']} names {route['user']}, which is never a deploy "
                             "login.")
        if (route["ai"], route["name"]) in names:
            raise ValueError("Two --ssh-login routes give one AI one login twice.")
        names.add((route["ai"], route["name"]))
        out.append(route)
    return tuple(out)


def own_logins(texts, ai, home=None):
    """The routes of `texts` (parse_logins) that are `ai`'s, the AI this driver serves; any other AI's is dropped, and
    the server's log says so. An AI with no name has none."""
    routes = parse_logins(texts, home=home)
    mine = tuple(route for route in routes if ai and route["ai"] == ai)
    for route in routes:
        if route not in mine:
            print(f"nexus broker: ai={ai or '-'} tool={SSH} target={route['name']} command=login result=dropped: the "
                  "route is another AI's", file=sys.stderr, flush=True)
    return mine


def login_route(arguments, logins, ai):
    """The route a login call names, or ValueError: host is the login's name (or its host), login its user, and the
    route is the calling AI's own."""
    extra = sorted(set(arguments) - LOGIN_ARGUMENTS)
    if extra:
        raise ValueError(f"action login takes host, login, command, path and timeoutSeconds; not {', '.join(extra)}.")
    host, login = arguments.get("host"), arguments.get("login")
    mine = [r for r in logins if ai and r["ai"] == ai]
    route = next((r for r in mine if host in (r["name"], r["host"]) and login == r["user"]), None)
    if route is None:
        names = ", ".join(f"login {r['user']} on host {r['name']}" for r in mine) or "none"
        raise ValueError(f"No deploy login {login}@{host} is routed for you. Yours: {names}. The server's list "
                         "(ssh_logins in the server profile's config.json) gives each AI its own.")
    return route


def login_command(command):
    """The one command line, or ValueError: words one space apart, at most LOGIN_COMMAND_MOST characters in all; each
    word a bare long flag (--staging) or a letter or digit followed by letters, digits and ._:/@=+,- (LOGIN_WORD); no
    '..' path segment. So no newline, control or non-ASCII character, quoting, shell syntax, short option, flag
    with a value, or absolute path."""
    if not isinstance(command, str) or not command:
        raise ValueError("Give command: the deploy gate's verb and its arguments, as one line (as \"sites\").")
    if len(command) > LOGIN_COMMAND_MOST:
        raise ValueError(f"The command is {len(command)} characters; a deploy command is at most {LOGIN_COMMAND_MOST}.")
    words = command.split(" ")
    if not all(LOGIN_WORD.fullmatch(word) for word in words):
        raise ValueError("The command is words one space apart, each a bare long flag (as --staging) or a letter or "
                         "digit followed by letters, digits and ._:/@=+,- : no newline, no control or non-ASCII "
                         "character, no quotes, no shell syntax, no short option, no flag with a value and no absolute "
                         "path. The gate takes only its own verbs.")
    if any(".." in word.split("/") for word in words):
        raise ValueError("The command has a '..' path segment; a deploy command names no path outside its own.")
    return command


def check_files(route):
    """None when the route's key and known_hosts are regular files of this login's own with no link anywhere in their
    paths (each is its own real path), the key readable by this login alone; else why not."""
    for what, path in (("key", route["key"]), ("known_hosts", route["known_hosts"])):
        try:
            info = os.lstat(path)
            real = os.path.realpath(path)
        except OSError:
            return f"its {what} {path} is not there"
        if real != path or not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid():
            return f"its {what} {path} is not a file of this login's own (no link)"
        if what == "key" and stat.S_IMODE(info.st_mode) & 0o077:
            return f"its key {path} is readable by others than this login"
    return None


def login_argv(route, command):
    """ssh's argv for a login call: no configuration file, the route's key alone, its known_hosts and pinned key name,
    its user, host and port, then the one command."""
    return ["/usr/bin/ssh", "-F", "/dev/null", "-T", "-i", route["key"], *LOGIN_SSH_OPTIONS,
            "-oUserKnownHostsFile=" + route["known_hosts"], "-oHostKeyAlias=" + route["host_key"],
            "-p", str(route["port"]), "--", route["user"] + "@" + route["host"], command]


def login_plan(arguments, logins, ai, home, tmp=(), *, here):
    """(argv, an open descriptor for its standard input or None, the route) of a login call, or ValueError. Off the
    event loop: it may resolve the host (`here`: whether a name reaches this machine)."""
    route = login_route(arguments, logins, ai)
    command = login_command(arguments.get("command"))
    why = check_files(route)
    if why:
        raise ValueError(f"The deploy login {route['user']}@{route['name']} is not set up for you: {why}.")
    if here(route["host"]):
        raise ValueError(f"The deploy login {route['user']}@{route['name']} is on this machine: a deploy login is "
                         "always another machine's.")
    feed = open_in_places(home, arguments.get("path"), tmp) if arguments.get("path") is not None else None
    if feed is not None and os.fstat(feed).st_size > LOGIN_STDIN_MOST:
        os.close(feed)
        raise ValueError(f"The file for standard input is over {LOGIN_STDIN_MOST // (1024 * 1024)} MiB, the most a "
                         "deploy login takes.")
    return login_argv(route, command), feed, route


def feed_stdin(fd, size, sink):
    """Write at most `size` bytes of `fd` (from its start, by offset: never the descriptor's own position) to `sink`,
    a pipe's write end, then close it. A file that grew after it was checked sends only what it had; a reader that
    went away (ssh ended) ends the copy."""
    try:
        offset = 0
        while offset < size:
            chunk = os.pread(fd, min(LOGIN_STDIN_CHUNK, size - offset), offset)
            if not chunk:
                break
            view = memoryview(chunk)
            while view:
                view = view[os.write(sink, view):]
            offset += len(chunk)
    except OSError:
        pass
    finally:
        os.close(sink)


def ssh_argv(arguments, home, cwd, *, machines=(), local=this_machine, tmp=(), ai=None, admin=False,
              key_home=None, os_by_name=None):
    """ssh's or scp's argv for an AI's call and what to do once it succeeds (or None), or ValueError. The host must be
    a fleet machine in `machines` and never this machine (`local`). A copy reads from or lands in the AI's home or one
    of its temporary directories (`tmp`), and goes through `cwd`, the call's own folder, so scp never names a path the
    AI can change.

    A non-admin AI (`ai` set, `admin` false) uses its post-quantum key, outside the sandbox, and never the person's
    ssh config (pq_ssh_options). The admin keeps the config path: no `-i`, no `-l`. The key file is not opened."""
    action, host = arguments.get("action"), arguments.get("host")
    if not isinstance(host, str) or not HOST.fullmatch(host):
        raise ValueError("Name a fleet machine by its ssh name.")
    if not is_fleet_machine(host, machines):
        raise ValueError(f"{host} is not a fleet machine: name one from the registry (nova-config machine list).")
    if local(host):
        raise ValueError(f"{host} is this machine: nexus_ssh reaches only the fleet's other machines.")
    if action in ("run", "wait"):
        verb, job, seconds, command = job_call(arguments)
        private = "secret" in arguments
        options = _pq_options_for(host, machines, ai=ai, admin=admin, key_home=key_home, os_by_name=os_by_name,
                                  for_scp=False)
        if private:
            options = [*options, "-T", "-oStrictHostKeyChecking=yes", "-oLogLevel=ERROR", "-oControlPath=none"]
        return ["/usr/bin/ssh", *options, "--", host, job_command(verb, job, seconds, command, private=private)], None
    remote = arguments.get("remote")
    if not isinstance(remote, str) or not remote or remote.startswith("-") or "\n" in remote:
        raise ValueError("Give remote, the path on the machine (and path, the file in your work directory or tmp).")
    options = _pq_options_for(host, machines, ai=ai, admin=admin, key_home=key_home, os_by_name=os_by_name,
                              for_scp=True)
    if action == "copy_to":
        return ["/usr/bin/scp", "-q", *options, "--", str(copy_out_of_home(home, arguments.get("path"), cwd, tmp)),
                f"{host}:{remote}"], None
    if action == "copy_from":
        path = arguments.get("path")
        check_target(home, path, remote, tmp)
        incoming = Path(cwd) / "incoming"
        return (["/usr/bin/scp", "-q", *options, "--", f"{host}:{remote}", str(incoming)],
                lambda: write_target(home, path, remote, incoming, tmp))
    raise ValueError("The action is run, wait, copy_to or copy_from.")

# A run on a fleet machine is a job there (models/SshJob.tla): the command runs detached from the ssh connection, under
# nohup in a session of its own (setsid, or perl's on a Mac), its output and then its exit code written into
# ~/.nexus-jobs/<job>/ on the machine. So a call that ends, whatever ends it (its own timeoutSeconds, the harness's
# deadline, a dropped connection, the driver stopping), never ends the command (Johnny, 2026-12-01: a multi-minute
# cmake build over nexus_ssh came back "The call did not finish." with the remote make gone and its link half done).
# The same script waits for the exit file up to the call's seconds and prints one line saying what it found, then the
# end of the output: `nexus-job-exit <job> <code> <bytes>`, `nexus-job-running <job> <bytes>` or `nexus-job-unknown
# <job>`. An exit once reported marks the job collected; a job collected more than a day before goes at the next run.
# It is POSIX sh, run by the login shell ssh starts (bash or zsh on the fleet); the command itself runs in that login
# shell ($SHELL -c), in the home directory, as a plain ssh command did.
# A run claims its job with a file made by the shell with O_EXCL (set -C), <job>.claim beside the job's directory, so
# one run of a job id starts it however many arrive at once (a retried call overlapping the first). It used to be
# `mkdir "$d"`, but mkdir is not atomic everywhere: on Ubuntu 26.04 it is uutils', and two concurrent calls both
# succeed. The claim goes with the directory when a collected job is removed.
# A job's out file holds at most OUT_CAP bytes (re-23a887a4, 2026-12-18: three jobs on vision that tailed every
# ~/.nexus-jobs/*/out, their own among them, fed their output back into itself, grew to 695G, 712G and 980G and filled
# the 3.6T disk). The command writes into a pipe; a capper (`nexus-job-cap`, named with the out file's path) keeps the
# first OUT_CAP bytes (64 KiB more at most: it copies a read at a time), marks the job `capped` and reads the rest away, so the command never meets a closed pipe. The
# command's exit is written when the command ends, not when the pipe closes (a daemon it left holding the pipe keeps
# no job running); a call that finds the exit waits up to DRAIN_SECONDS for the capper's out.done, its out file whole.
OUT_CAP = 1 << 30
DRAIN_SECONDS = 5
JOB_SCRIPT_TEMPLATE = r"""set -u
base=${6:-"$HOME/.nexus-jobs"}
d="$base/$2"
umask 077
case $1 in
run)
  # The remote job inherits its login shell's soft limit (often 256 on macOS and 1024 on Linux).
  # Keep its hard limit and any higher soft limit. This also applies to a named private process.
  soft=$(ulimit -Sn)
  hard=$(ulimit -Hn)
  target=262144
  if [ "$hard" != unlimited ] && [ "$hard" -lt "$target" ]; then target=$hard; fi
  if [ "$(uname -s)" = Darwin ]; then
    kernel=$(/usr/sbin/sysctl -n kern.maxfilesperproc) && [ "$kernel" -lt "$target" ] && target=$kernel
  fi
  if [ "$soft" != unlimited ] && [ "$soft" -lt "$target" ]; then ulimit -Sn "$target"; fi
  mkdir -p "$base" && ( set -C; : > "$d.claim" ) 2>/dev/null && mkdir -p "$d" \
    || { echo "nexus-job-refused $2 could not make $d"; exit 0; }
  find "$base" -mindepth 2 -maxdepth 2 -name collected -mtime +0 2>/dev/null | while IFS= read -r f; do
    rm -rf "${f%/collected}" "${f%/collected}.claim"
  done
  printf '%s\n' "$4" > "$d/command"
  : > "$d/out"
  if [ -n "${5-}" ]; then
    : > "$d/out.done"
    /usr/bin/python3 -I -c "$5" "$d" ${6:+"local"} 2>/dev/null || {
      echo 125 > "$d/exit"
      echo "nexus-job-refused $2 private process could not start"
      exit 0
    }
  else
    if command -v setsid >/dev/null 2>&1; then s=setsid
    elif command -v perl >/dev/null 2>&1; then s="perl -MPOSIX -e POSIX::setsid();exec(@ARGV)||exit(127)"
    else s=; fi
    # The capper: one read of the pipe at a time (dd, which writes each at once; head -c holds a buffer back on macOS;
    # conv=notrunc, or GNU dd truncates the file it appends to at a read of nothing),
    # appended to the out file, until it holds the cap; then the mark, and the rest read away. out.done once the pipe
    # has closed and all of it is written.
    cap='n=0; while dd bs=65536 count=1 conv=notrunc 2>/dev/null >> "$2"; do m=$(wc -c < "$2"); [ $m -eq $n ] && break; n=$m
      if [ $n -ge "$1" ]; then : > "$2.capped"; cat > /dev/null; break; fi; done; : > "$2.done"'
    set -m 2>/dev/null
    $s nohup /bin/sh -c '{ "$1" -c "$2" 2>&1 < /dev/null; echo $? > "$3/exit.tmp"; mv -f "$3/exit.tmp" "$3/exit"; } \
      | /bin/sh -c "$4" nexus-job-cap @OUT_CAP@ "$3/out"' \
      nexus-job "${SHELL:-/bin/sh}" "$4" "$d" "$cap" > /dev/null 2>&1 < /dev/null &
    echo $! > "$d/pid"
    set +m 2>/dev/null
  fi
  echo "nexus-job-started $2"
  ;;
*)
  [ -d "$d" ] || { echo "nexus-job-unknown $2"; exit 0; }
  ;;
esac
# A wait finds the job ended though no exit was written when no process names its directory (the wrapper, and a
# private process, each carry it in their arguments): killed, or ended with its session, before it wrote one. A pid
# reused by another process is no sign of life; a ps that does not run, or lists nothing, keeps it running.
gone() {
  command -v ps >/dev/null 2>&1 || return 1
  t=$(ps -A -ww -o args= 2>/dev/null) || return 1
  [ -n "$t" ] || return 1
  case "$t" in *"$d"*) return 1 ;; esac
  return 0
}
# The capper of this job's output has not yet written all of it (its out.done mark).
draining() {
  [ ! -e "$d/out.done" ]
}
# " capped" when the out file reached its cap and the output past it was dropped.
capped() {
  [ -e "$d/out.capped" ] && printf ' capped'
  return 0
}
i=0
while [ ! -e "$d/exit" ]; do
  if [ "$1" = wait ] && [ -e "$d/command" ] && gone; then
    [ -e "$d/exit" ] || echo killed > "$d/exit"
    break
  fi
  if [ "$i" -ge "$3" ]; then
    echo "nexus-job-running $2 $(wc -c < "$d/out" 2>/dev/null || echo 0)$(capped)"
    tail -c 131072 "$d/out" 2>/dev/null
    exit 0
  fi
  sleep 1
  i=$((i + 1))
done
# The exit is written when the command ends; its last output may still be in the pipe to the capper: a few seconds for
# its out.done (a daemon the command left holding the pipe keeps it from ending, so never longer).
k=0
while [ "$k" -lt @DRAIN_SECONDS@ ] && draining; do
  sleep 1
  k=$((k + 1))
done
: > "$d/collected"
echo "nexus-job-exit $2 $(cat "$d/exit") $(wc -c < "$d/out")$(capped)"
tail -c 131072 "$d/out"
"""


def job_script(cap=OUT_CAP, drain=DRAIN_SECONDS):
    """JOB_SCRIPT with its out file cap (bytes) and its drain wait (seconds)."""
    return JOB_SCRIPT_TEMPLATE.replace("@OUT_CAP@", str(int(cap))).replace("@DRAIN_SECONDS@", str(int(drain)))


JOB_SCRIPT = job_script()
# Read the complete private frame before detaching. Only the configured executable
# receives the environment value. Both output streams are closed to job capture.
PRIVATE_PROCESS = r"""import json, os, resource, subprocess, sys
from pathlib import Path
directory = Path(sys.argv[1])
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
frame = sys.stdin.buffer.read(524289)
if not frame.endswith(b"\n") or len(frame) > 524288:
    sys.exit(125)
request = json.loads(frame)
argv, name, value = request["Argv"], request["Name"], request["Value"]
pid = os.fork()
if pid:
    (directory / "pid").write_text(str(pid))
    sys.exit(0)
status = 125
try:
    os.setsid()
    with open(os.devnull, "r+b", buffering=0) as null:
        for fd in (0, 1, 2):
            os.dup2(null.fileno(), fd)
    env = dict(os.environ) if len(sys.argv) == 2 else {"HOME": str(Path.home()), "PATH": "/usr/bin:/bin"}
    code = subprocess.run(argv, cwd=Path.home(), env={**env, name: value}).returncode
    status = code if code >= 0 else 128 - code
finally:
    (directory / "exit.tmp").write_text(str(status))
    os.replace(directory / "exit.tmp", directory / "exit")
    os._exit(0)
"""

JOB = re.compile(r"[0-9a-f]{16}")
# The AI's own timeoutSeconds (roadmap t-fh-own-timeout): any length, no ceiling (Glenn, 2026-12-05); tools.json's
# timeoutArg says the default, for a run or wait, and for the commands whose call stops them (a gh command, a copy). A
# copy and gh are stopped when the time is up; a job is not, only the call's wait for it.
JOB_SECONDS = served.lever(SSH)[0]
GH_SECONDS = served.lever(GITHUB)[0]
COPY_SECONDS = 600
# How much longer than its seconds the driver lets a job call's ssh run: connecting, and the script's own last poll.
JOB_SLACK = 60


def new_job():
    return secrets.token_hex(8)


def limit_seconds(arguments, default, lowest=1):
    """The call's own timeoutSeconds, of any length, `default` when it names none (None: no deadline), or ValueError
    saying what it takes."""
    return served.seconds(arguments.get("timeoutSeconds"), default, lowest)


def timed_out_words(what, seconds):
    """The line that tells the AI a call ran out of the time it had, and how to ask for more."""
    return (f"Timed out after {seconds} s (the limit), killed: {what} was stopped when its timeoutSeconds ran out. Run "
            f"it again with a higher timeoutSeconds (any length; there is no upper limit).")


def job_call(arguments):
    """(verb, job, seconds, command) of a run or a wait, or ValueError. A run carries the job id call() gave it."""
    action, job = arguments.get("action"), arguments.get("job")
    seconds = limit_seconds(arguments, JOB_SECONDS, lowest=0)
    if not isinstance(job, str) or not JOB.fullmatch(job):
        raise ValueError("Give the job id a run returned (16 hex digits)." if action == "wait" else
                         "The run has no job id.")
    if action == "wait":
        return "wait", job, seconds, None
    command = arguments.get("command")
    if not isinstance(command, str) or not command.strip():
        raise ValueError("Give the command to run.")
    return "run", job, seconds, command


def job_command(verb, job, seconds, command=None, *, private=False, local_base=None):
    """The remote command line for a job's run or wait: JOB_SCRIPT with its arguments, for the login shell ssh starts."""
    # The script counts in sh arithmetic: a wait past FOREVER (about 68 years) is the same as none.
    words = ["sh", "-c", JOB_SCRIPT, "nexus-job", verb, job, str(served.deadline(seconds))]
    if local_base is not None:
        words.extend([command or "", PRIVATE_PROCESS if private else "", str(local_base)])
    elif verb == "run":
        words.append(command)
        if private:
            words.append(PRIVATE_PROCESS)
    return " ".join(shlex.quote(w) for w in words)


def job_reply(host, job, seconds, code, output, truncated=False):
    """What a job's run or wait tells the AI, from what the remote script printed (job_command) and ssh's exit `code`
    (None: the call's own deadline cut it). (result, log word)."""
    lines = output.split(b"\n")
    # The script's own lines come before the command's output; a shell may say something first (dash, set -m).
    started = any(line == f"nexus-job-started {job}".encode() for line in lines[:8])
    head = next((i for i, line in enumerate(lines[:8]) if line.startswith((b"nexus-job-exit ", b"nexus-job-running ",
                                                                          b"nexus-job-unknown ",
                                                                          b"nexus-job-refused "))), None)
    wait_again = (f"Wait for it with nexus_ssh action wait, host {host}, job {job} (timeoutSeconds 0 only looks; any "
                  f"length, no upper limit). Nothing was stopped.")
    if head is None:
        if code is None:
            if started:
                return {"content": [{"type": "text", "text": f"Running on {host} as job {job}: the call stopped "
                                                            f"waiting before the machine answered. {wait_again}"}],
                        "isError": False}, "running"
            return refused(f"Timed out after {seconds + JOB_SLACK} s (the limit): ssh to {host} did not answer in "
                           f"time. The command may or may not have started there: look with nexus_ssh action wait, "
                           f"host {host}, job {job}, timeoutSeconds 0."), "timeout"
        # ssh's own failure (connection, login), before the script ran: its words, as a plain command's were.
        return text(code, output, truncated), f"exit {code}"
    words = lines[head].decode(errors="replace").split()
    rest = b"\n".join(lines[head + 1:])
    if words[0] == "nexus-job-unknown":
        return refused(f"{host} has no job {job}: it never started there, or it finished and its exit code was "
                       "returned more than a day ago."), "refused"
    if words[0] == "nexus-job-refused":
        return refused(f"The job could not start on {host}: {' '.join(words[2:])}."), "refused"
    capped = words[-1] == "capped"
    if capped:
        words = words[:-1]
    total = int(words[-1]) if words[-1].isdigit() else len(rest)
    cut = (f"[earlier output cut: {total} bytes in all, the whole in ~/.nexus-jobs/{job}/out on {host}]\n"
           if total > len(rest) else "")
    if capped:
        cut += (f"[the out file reached its cap at {total} bytes; output past it was dropped, so one job never fills "
                f"its machine's disk]\n")
    body = cut + rest.decode(errors="replace")
    if words[0] == "nexus-job-running":
        return {"content": [{"type": "text", "text": f"Still running on {host} as job {job}: the call's timeoutSeconds of "
                                                    f"{seconds} s ran out (timed out; the command did not). {wait_again} "
                                                    f"Its output so far ends:\n{body}"}],
                "isError": False}, "running"
    if len(words) > 2 and words[2] == "killed":
        # The wrapper died before it wrote the command's exit code (JOB_SCRIPT gone): it ended, with none.
        return {"content": [{"type": "text", "text": f"Ended on {host} with no exit code: job {job}'s process is gone "
                                                    f"(killed, or ended with its session) without writing one.\n{body}"}],
                "isError": True}, "exit killed"
    exit_code = int(words[2]) if len(words) > 2 and words[2].lstrip("-").isdigit() else -1
    return {"content": [{"type": "text", "text": f"Exit {exit_code}\n{body}"}], "isError": exit_code != 0}, \
        f"exit {exit_code}"


async def run(argv, cwd, timeout=600, *, stdin=asyncio.subprocess.DEVNULL):
    """Run argv: (exit code, the first LIMIT bytes of its output, whether more came). On `timeout` the process group is
    ended and the exit code is None."""
    proc = await asyncio.create_subprocess_exec(*argv, cwd=cwd, stdin=stdin,
                                                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT,
                                                start_new_session=True,
                                                env={**os.environ, "GH_PROMPT_DISABLED": "1", "NO_COLOR": "1",
                                                     "GH_BROWSER": "false", "BROWSER": "/usr/bin/false",
                                                     "GH_EDITOR": "false", "EDITOR": "/usr/bin/false"})
    output, truncated, timed_out = bytearray(), False, False
    try:
        async with asyncio.timeout(served.deadline(timeout)):
            while chunk := await proc.stdout.read(32768):
                room = LIMIT * 2 - len(output)
                output.extend(chunk[:room])
                truncated |= len(chunk) > room
            await proc.wait()
    except TimeoutError:
        timed_out = True
    finally:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        await proc.wait()
    return (None if timed_out else proc.returncode), bytes(output), truncated


async def run_private(argv, cwd, timeout, registry, ai, arguments, runner):
    # The driver receives only the two endpoints. Plaintext goes directly from
    # the vault helper into SSH stdin. Neither endpoint is a log or an artifact.
    if not registry or len(registry) < 2 or Path(registry[1]).parent.name != ai:
        raise ValueError("The active vault does not belong to this AI.")
    helper, slot = registry[:2]
    reader, writer = socket.socketpair()
    with reader, writer:
        proc = await asyncio.create_subprocess_exec(
            helper, "fleet-job", slot, ai, arguments["command"], arguments["secret"],
            str(writer.fileno()), pass_fds=(writer.fileno(),), env=tool_helper.helper_env(),
            stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.DEVNULL, stderr=asyncio.subprocess.DEVNULL,
            start_new_session=True)
        writer.close()
        try:
            result = await runner(argv, cwd, timeout=timeout, stdin=reader)
            reader.close()
            if await asyncio.wait_for(proc.wait(), JOB_SLACK):
                raise ValueError("Fleet job refused: check the active vault, named job grant, fleet job and secret.")
            return result
        finally:
            if proc.returncode is None:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                await proc.wait()


async def ssh_checked(arguments, home, cwd, registry, tmp=(), *, ai=None, admin=False, key_home=None):
    """ssh_argv with the fleet read from the registry and this machine's addresses, off the event loop.

    `ai` and `admin` select the post-quantum key (ssh_argv). The key's home is the server login's (`key_home`,
    else this process's), never the AI's work directory."""
    rows = await asyncio.to_thread(fleet_rows, registry)
    machines = [(name, address) for name, address, _os in rows]
    os_by_name = {name.lower(): os_name for name, _address, os_name in rows}
    host = arguments.get("host")
    # The registered server machine can run an approved fleet process itself.
    # A general shell still uses the active session's normal local wall.
    if ("secret" in arguments or arguments.get("action") == "wait") and isinstance(host, str) and HOST.fullmatch(host):
        if is_fleet_machine(host, machines) and await asyncio.to_thread(this_machine, host):
            if not registry or len(registry) < 2:
                raise ValueError("A local fleet job needs the active vault binding.")
            slot = Path(registry[1])
            if slot.parent.parent.name != "vault":
                raise ValueError("Invalid active vault binding.")
            base = slot.parents[2] / "fleet-jobs" / slot.parent.name / slot.name
            verb, job, seconds, command = job_call(arguments)
            script = job_command(verb, job, seconds, command, private=verb == "run", local_base=base)
            return ["/bin/sh", "-c", script], None
    return await asyncio.to_thread(
        ssh_argv, arguments, home, cwd, machines=machines, local=this_machine, tmp=tmp,
        ai=ai, admin=admin, key_home=key_home, os_by_name=os_by_name)


def _clean_preview(text):
    """Collapse control chars and whitespace to one printable line."""
    if not isinstance(text, str):
        return ""
    cleaned = "".join(" " if (ord(c) < 0x20 or 0x7f <= ord(c) <= 0x9f or c in "\u2028\u2029") else c for c in text)
    return " ".join(cleaned.split())


def _cap_printable(text, limit=180):
    """Cap `text` to at most `limit` characters and `limit` UTF-8 bytes."""
    if len(text) <= limit and len(text.encode("utf-8")) <= limit:
        return text
    suffix = "..." if limit > 3 else ""
    budget = limit - len(suffix)
    kept = []
    used_bytes = 0
    for ch in text:
        if len(kept) >= budget:
            break
        ch_bytes = len(ch.encode("utf-8"))
        if used_bytes + ch_bytes > budget:
            break
        kept.append(ch)
        used_bytes += ch_bytes
    return "".join(kept) + suffix


def _ssh_job_what(host, job_id, command):
    prefix = f"nexus_ssh job {job_id} on {host}"
    preview = _clean_preview(command)
    return _cap_printable(f"{prefix}: {preview}" if preview else prefix, 180)


def _result_text(result):
    if not isinstance(result, dict):
        return ""
    return "\n".join(c.get("text", "") for c in result.get("content", ()) if isinstance(c, dict))


async def _record_ssh_ledger(ledger, ssh_jobs, command, host, job_id, raw_command, result, completed):
    """Best-effort return-brief tracking for unfinished nexus_ssh jobs (re-de245ee5): never fail nexus_ssh."""
    if ledger is None:
        return
    text = _result_text(result)
    try:
        if command == "run" and f"Wait for it with nexus_ssh action wait, host {host}, job {job_id}" in text:
            ans = await ledger(bus_tool.OWN, {
                "action": "declare",
                "what": _ssh_job_what(host, job_id, raw_command),
                "how_to_stop": f"nexus_ssh action wait, host {host}, job {job_id}",
            })
            if isinstance(ans, dict) and not ans.get("isError"):
                match = re.search(r"^Declared (own-[0-9]+):", _result_text(ans), re.M)
                if match and ssh_jobs is not None:
                    ssh_jobs[(host, job_id)] = match.group(1)
        elif command == "wait" and completed and "Wait for it with nexus_ssh action wait" not in text:
            own_id = ssh_jobs.pop((host, job_id), None) if ssh_jobs is not None else None
            if own_id is None:
                listed = await ledger(bus_tool.OWN, {"action": "list"})
                if isinstance(listed, dict) and not listed.get("isError"):
                    pattern = rf"^-\s+(own-[0-9]+):\s+nexus_ssh job {re.escape(job_id)} on {re.escape(host)}(?::|\s|$)"
                    match = re.search(pattern, _result_text(listed), re.M)
                    if match:
                        own_id = match.group(1)
            if own_id is not None:
                await ledger(bus_tool.OWN, {"action": "release", "id": own_id})
    except Exception:
        pass


# The sweep of the AI's automatic nexus_ssh declarations (docs/coming-back.md "Jobs on other machines": released when
# the job completes, whether or not the AI waits on it; models/StopGrey.tla FinishedReleased). The driver runs it at
# each turn's start and after each turn's done, and again while any stays held: SWEEP_EVERY seconds after a sweep that
# released one, twice as long after each that released none, up to SWEEP_LONGEST. Bounded: at most SWEEP_MOST jobs a sweep (the ledger holds 32 at most), a wait of no
# seconds on each, and one try a machine a sweep: a machine that does not answer keeps its jobs held, unasked, until
# the next sweep. Released: a job the machine says exited, and one it has no record of (it was collected over a day
# ago, or it ran as another login than the AI reaches the machine as now): asked again, it would be refused the same
# way for ever (Stella, 2026-12-18: 18 jobs run as nova on intel and vision, asked as stella every sweep from 02:33Z
# to 19:03Z, 2,579 refused waits). A job still running, and one on a machine not reached, stay held.
SWEEP_EVERY = 600
SWEEP_LONGEST = 4 * 3600
SWEEP_MOST = 32
SWEEP_LISTED = re.compile(
    r"^-\s+(own-[0-9]+):\s+nexus_ssh job ([0-9a-f]{16}) on ([A-Za-z0-9][A-Za-z0-9._-]*)(?::|\s|$)", re.M)


async def sweep_ssh_jobs(ledger, ended):
    """Releases each automatic nexus_ssh declaration whose job `ended(host, job)` says is done with (True: exited, or
    unknown to the machine; False: running; None: the machine was not reached). The count still held, or None when the ledger could not be read."""
    listed = await ledger(bus_tool.OWN, {"action": "list"})
    if not isinstance(listed, dict) or listed.get("isError"):
        return None
    held, unreached = 0, set()
    for own_id, job, host in SWEEP_LISTED.findall(_result_text(listed))[:SWEEP_MOST]:
        if host in unreached:
            held += 1
            continue
        try:
            state = await ended(host, job)
        except Exception:
            state = None
        if state is None:
            unreached.add(host)
        if state is not True:
            held += 1
            continue
        answer = await ledger(bus_tool.OWN, {"action": "release", "id": own_id})
        if not isinstance(answer, dict) or answer.get("isError"):
            held += 1
    return held


async def job_state(host, job, *, ai, home, registry=None, tmp=(), runner=run, ssh=ssh_checked, logins=(),
                    admin=False, key_home=None):
    """What `host` says of nexus_ssh job `job` now: ("exit", its code or "killed"), ("running", None) or ("unknown",
    None); None when the machine was not reached. A wait of no seconds, through the same path as the AI's own (a
    deploy login, `logins`, has no jobs)."""
    meta = {}
    try:
        await _call(SSH, {"action": "wait", "host": host, "job": job, "timeoutSeconds": 0}, ai=ai, home=home,
                    registry=registry, tmp=tmp, runner=runner, ssh=ssh, meta_out=meta, admin=admin,
                    key_home=key_home)
    except Exception:
        return None
    state = meta.get("job_state")
    if state == "exit":
        return "exit", meta.get("job_exit")
    return (state, None) if state in ("running", "unknown") else None


async def job_ended(host, job, **binding):
    """Whether nexus_ssh job `job` on `host` is done with: True when it exited or the machine has no record of it
    (SWEEP_EVERY: asked again, it would be refused the same way for ever); False while it runs; None when the
    machine was not reached (job_state)."""
    state = await job_state(host, job, **binding)
    return None if state is None else state[0] in ("exit", "unknown")


# The return summary's line for a declaration whose state nexus could not see (src/sync/ledger.cpp), and an automatic
# nexus_ssh declaration's line in it: own id, job, machine.
UNSEEN = "Its state now: unknown to nexus, which cannot see it; check it before starting it again"
SUMMARY_JOB = re.compile(
    r"^(-\s+(own-[0-9]+):\s+nexus_ssh job ([0-9a-f]{16}) on ([A-Za-z0-9][A-Za-z0-9._-]*)(?::|\s).*?)"
    + re.escape(UNSEEN) + r"$", re.M)


async def reconcile_summary(prompt, ledger, state_of):
    """The prompt with each automatic nexus_ssh declaration its return summary names as unknown to nexus said as its
    machine says it now (Stella, 2026-12-18: job b85014ae26cc383e on amd-1 was told "unknown" after a failed turn while
    a wait on it returned exit 0): asked once each before the turn's prompt is given (`state_of`: job_state), at most
    SWEEP_MOST jobs and one try a machine. A job that exited is released here, as the sweep releases it (StopGrey.tla
    Sweep), and the AI is told its code and that a wait still gives its output, so it never starts it again; one still
    running is told so; a machine that did not answer, or a ledger that did not take the release, leaves the line as
    the server wrote it, with why. Never fails the turn: the prompt as it came, whatever goes wrong."""
    if UNSEEN not in prompt or "nexus_ssh job " not in prompt:
        return prompt
    said, unreached, asked = {}, set(), 0
    for match in SUMMARY_JOB.finditer(prompt):
        line, own_id, job, host = match.group(1), match.group(2), match.group(3), match.group(4)
        if asked >= SWEEP_MOST:
            break
        if host in unreached:
            said[match.group(0)] = line + UNSEEN + f" ({host} did not answer when nexus asked as this turn began)"
            continue
        asked += 1
        try:
            state = await state_of(host, job)
        except Exception:
            state = None
        how = f"nexus_ssh action wait, host {host}, job {job}"
        if state is None:
            unreached.add(host)
            said[match.group(0)] = line + UNSEEN + f" ({host} did not answer when nexus asked as this turn began)"
        elif state[0] == "exit":
            code = state[1]
            ended = ("ended with no exit code (its process was killed)" if code == "killed"
                     else f"exited with status {code}" if code else "exited")
            try:
                answer = await ledger(bus_tool.OWN, {"action": "release", "id": own_id})
                released = isinstance(answer, dict) and not answer.get("isError")
            except Exception:
                released = False
            said[match.group(0)] = line + (
                f"Its state now, asked of {host} as this turn began: {ended}"
                + (f"; nexus released {own_id}" if released else "")
                + f". {how} gives its output; do not start it again")
        elif state[0] == "running":
            said[match.group(0)] = line + (
                f"Its state now, asked of {host} as this turn began: still running there. Wait for it with {how}; "
                "do not start it again")
        else:
            # As the sweep does (SWEEP_EVERY): asked again, it would be refused the same way for ever.
            try:
                answer = await ledger(bus_tool.OWN, {"action": "release", "id": own_id})
                released = isinstance(answer, dict) and not answer.get("isError")
            except Exception:
                released = False
            said[match.group(0)] = line + (
                f"Its state now, asked of {host} as this turn began: {host} has no record of it (it was collected "
                "more than a day ago, or it ran as another login than you reach the machine as now)"
                + (f"; nexus released {own_id}" if released else "") + "; check before starting it again")
    for old, new in said.items():
        prompt = prompt.replace(old, new, 1)
    return prompt


class JobSweeper:
    """The driver's sweep loop: kick() starts a sweep now, in place of any loop waiting; it sweeps again while any
    declaration stays held, SWEEP_EVERY after a sweep that released one and twice the last wait after one that released
    none, up to SWEEP_LONGEST; and stops when none is held or the ledger could not be read."""

    def __init__(self, sweep, *, sleep=asyncio.sleep, every=SWEEP_EVERY, longest=SWEEP_LONGEST):
        self.sweep, self.sleep, self.every, self.longest = sweep, sleep, every, longest
        self.task = None

    def kick(self):
        self.close()
        self.task = asyncio.get_running_loop().create_task(self._run())

    def close(self):
        if self.task is not None and not self.task.done():
            self.task.cancel()

    async def _run(self):
        before, wait = None, self.every
        while True:
            try:
                held = await self.sweep()
            except asyncio.CancelledError:
                raise
            except Exception:
                return
            if not held:
                return
            wait = self.every if before is None or held < before else min(wait * 2, self.longest)
            before = held
            await self.sleep(wait)


async def _run_preemptable(runner_coro, preempt):
    if preempt is None:
        return await runner_coro, False
    task = asyncio.create_task(runner_coro)
    waiter = preempt.wait_task()
    try:
        done, _ = await asyncio.wait([task, waiter], return_when=asyncio.FIRST_COMPLETED)
        if task in done:
            return await task, False
        task.cancel()
        await asyncio.gather(task, return_exceptions=True)
        return None, True
    finally:
        if not waiter.done():
            waiter.cancel()
            await asyncio.gather(waiter, return_exceptions=True)


async def _login(arguments, *, ai, home, tmp, runner, logins, preempt, here):
    """nexus_ssh action login (login_plan): one command on one of the AI's own deploy logins, waited for. Its
    standard input is the descriptor open_in_places checked, from its start: never a path opened again."""
    target, feed = "-", None
    try:
        with workdir(home, tmp) as cwd:
            try:
                if not home:
                    raise ValueError("This conversation has no home for nexus_ssh.")
                seconds = limit_seconds(arguments, LOGIN_SECONDS)
                argv, feed, route = await asyncio.to_thread(login_plan, arguments, logins, ai, home, tmp, here=here)
                target = f"{route['user']}@{route['name']}"
            except (ValueError, OSError) as error:
                log(ai, SSH, target, "login", "refused")
                return refused(str(error))
            if preempt is not None and preempt.pending():
                log(ai, SSH, target, "login", "interrupted")
                return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
            writer = None
            try:
                if feed is not None:
                    # ssh reads a pipe the driver fills with at most the checked size, never the file itself: what
                    # was checked is all that is sent (feed_stdin). Submitted to a thread now, not when the loop next
                    # runs, so a reader that blocks before yielding still gets its bytes.
                    reader, sink = os.pipe()
                    writer = asyncio.get_running_loop().run_in_executor(None, feed_stdin, feed, os.fstat(feed).st_size,
                                                                        sink)
                    stdin = open(reader, "rb")
                else:
                    stdin = open(os.devnull, "rb")
                with stdin:
                    outcome, preempted = await _run_preemptable(runner(argv, cwd, timeout=seconds, stdin=stdin),
                                                                preempt)
            except (OSError, TimeoutError) as error:
                log(ai, SSH, target, "login", f"failed: {type(error).__name__}")
                return refused(f"The call did not finish: {error}")
            finally:
                if writer is not None:
                    await writer
    except (ValueError, OSError) as error:
        log(ai, SSH, target, "login", "refused")
        return refused(str(error))
    finally:
        if feed is not None:
            os.close(feed)
    if preempted:
        log(ai, SSH, target, "login", "interrupted")
        return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
    code, output, truncated = outcome
    if code is None:
        log(ai, SSH, target, "login", "timeout")
        return refused(timed_out_words(f"{SSH} login", seconds))
    log(ai, SSH, target, "login", f"exit {code}")
    return text(code, output[:LIMIT], truncated or len(output) > LIMIT)


async def _call(name, arguments, *, ai, home, registry=None, tmp=(), runner=run, ssh=ssh_checked, job=new_job,
                ledger=None, ssh_jobs=None, meta_out=None, preempt=None, logins=(), here=reaches_here,
                admin=False, key_home=None):
    """One tool call: the result for the AI, and one line in the server log. `registry` is the vault binding the
    fleet's machine list is read through (registry_tool); `tmp` the AI's temporary directories, which a copy may read
    from or land in besides its home. `job` names a new run's job (tests give a fixed one). `logins` are the deploy
    logins the launcher routed for this AI (own_logins), and `here` says whether a host is this machine (tests fake it)."""
    arguments = arguments if isinstance(arguments, dict) else {}
    unknown = sorted(set(arguments) - set(SCHEMAS[name]["properties"]))
    if unknown:
        # A field the tool does not take is named with the ones it does, not left to a failure further on (Emma,
        # 2026-12-02: localPath and remotePath for path and remote got a bare refusal).
        log(ai, name, "-", "-", "refused")
        return refused(f"{name} takes {', '.join(SCHEMAS[name]['properties'])}; not {', '.join(unknown)}.")
    if name == SSH and arguments.get("action") == "login":
        return await _login(arguments, ai=ai, home=home, tmp=tmp, runner=runner, logins=logins, preempt=preempt,
                            here=here)
    if name == SSH and "login" in arguments:
        log(ai, name, "-", "-", "refused")
        return refused("login is for action login only: run, wait, copy_to and copy_from reach fleet machines.")
    private = name == SSH and ("secret" in arguments or "vaultJob" in arguments)
    if private:
        secret, record = arguments.get("secret"), arguments.get("vaultJob")
        if (arguments.get("action") != "run" or "command" in arguments or not isinstance(secret, str)
                or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{0,127}", secret) or not isinstance(record, str)
                or not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9._-]{0,63}", record)):
            log(ai, name, "-", "-", "refused")
            return refused("For a private run give the secret name and installed vaultJob, with no command.")
        arguments = {**arguments, "command": record}
    raw_command = arguments.get("command")
    if name == SSH and arguments.get("action") == "run":
        arguments = {**arguments, "job": job()}
    with contextlib.ExitStack() as stack:
        try:
            # The call's own folder, where no AI writes (workdir): a copy in it cannot be swapped under scp.
            cwd = stack.enter_context(workdir(home, tmp))
        except (ValueError, OSError) as error:
            log(ai, name, "-", "-", "refused")
            return refused(str(error))
        try:
            finish = None
            if name == GITHUB:
                argv = gh_argv(arguments.get("args"), home=home, cwd=cwd)
                target, command = "github.com", gh_operation(arguments["args"])
            else:
                if not home:
                    raise ValueError("This conversation has no home for ssh copies.")
                if ssh is ssh_checked:
                    argv, finish = await ssh(arguments, home, cwd, registry, tmp, ai=ai, admin=admin,
                                             key_home=key_home)
                else:
                    argv, finish = await ssh(arguments, home, cwd, registry, tmp)
                target, command = arguments["host"], arguments["action"]
        except (ValueError, OSError) as error:
            # The log names the operation, never an argument, a body or a command's text (they stay in the transcript).
            log(ai, name, "-", "-", "refused")
            return refused(str(error))
        try:
            if preempt is not None and preempt.pending():
                log(ai, name, target, command, "interrupted")
                return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
            if name == SSH and command in ("run", "wait"):
                _, job_id, seconds, _ = job_call(arguments)
                execution = (run_private(argv, cwd, seconds + JOB_SLACK, registry, ai, arguments, runner) if private
                             else runner(argv, cwd, timeout=seconds + JOB_SLACK))
                outcome, preempted = await _run_preemptable(execution, preempt)
                if preempted:
                    msg = f"{INTERRUPTED_TEXT}\n(remote nexus_ssh job {job_id} on {target} continues running in the background)"
                    result = {"content": [{"type": "text", "text": msg}], "isError": False}
                    log(ai, name, target, command, "interrupted")
                    await _record_ssh_ledger(ledger, ssh_jobs, command, target, job_id, raw_command, result, False)
                    return result
                code, output, truncated = outcome
                lines = output.split(b"\n")
                head_line = next((line for line in lines[:8] if line.startswith((
                    b"nexus-job-exit ", b"nexus-job-running ", b"nexus-job-unknown ", b"nexus-job-refused "))), None)
                completed = bool(head_line is not None and head_line.startswith(b"nexus-job-exit "))
                if meta_out is not None and command == "wait":
                    meta_out["job_completed"] = completed
                    # What the machine said of the job (sweep_ssh_jobs): exit, running, unknown, refused; none: no answer.
                    if head_line is not None:
                        meta_out["job_state"] = head_line.split(b" ", 1)[0].decode()[len("nexus-job-"):]
                        # nexus-job-exit <job> <code> <bytes>: the code, or "killed" (JOB_SCRIPT, job_reply).
                        said = head_line.decode(errors="replace").split()
                        if completed and len(said) > 2:
                            meta_out["job_exit"] = said[2][:16]
                result, said = job_reply(target, job_id, seconds, code, output, truncated)
                if private:
                    result["content"][0]["text"] += f"\nFleet job {job_id} on {target}."
                log(ai, name, target, command, said)
                await _record_ssh_ledger(ledger, ssh_jobs, command, target, job_id, raw_command, result, completed)
                return result
            seconds = limit_seconds(arguments, GH_SECONDS if name == GITHUB else COPY_SECONDS)
            outcome, preempted = await _run_preemptable(runner(argv, cwd, timeout=seconds), preempt)
            if preempted:
                log(ai, name, target, command, "interrupted")
                return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
            code, output, truncated = outcome
            if name == SSH and command == "copy_to":
                if ssh is ssh_checked and not admin:
                    mkdir = mkdir_argv(target, arguments["remote"], ai=ai, key_home=key_home,
                                       address=_ssh_option(argv, "HostName"))
                else:
                    mkdir = mkdir_argv(target, arguments["remote"])
            else:
                mkdir = None
            if code and mkdir and no_folder(output):
                # The remote folder is not there yet: make it, then copy once more.
                outcome2, preempted = await _run_preemptable(runner(mkdir, cwd, timeout=seconds), preempt)
                if preempted:
                    log(ai, name, target, command, "interrupted")
                    return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
                made, said, _ = outcome2
                if made:
                    log(ai, name, target, command, "refused")
                    return refused(f"The folder for {arguments['remote']} does not exist on {target} and could not be "
                                   f"made: {said.decode(errors='replace').strip() or 'mkdir -p failed'}")
                outcome3, preempted = await _run_preemptable(runner(argv, cwd, timeout=seconds), preempt)
                if preempted:
                    log(ai, name, target, command, "interrupted")
                    return {"content": [{"type": "text", "text": INTERRUPTED_TEXT}], "isError": False}
                code, output, truncated = outcome3
            if code is None:
                log(ai, name, target, command, "timeout")
                return refused(timed_out_words(f"{name} {command}", seconds))
            if code == 0 and finish:
                finish()
        except ValueError as error:
            log(ai, name, target, command, "refused")
            return refused(str(error))
        except (OSError, TimeoutError) as error:
            log(ai, name, target, command, f"failed: {type(error).__name__}")
            return refused(f"The call did not finish: {error}")
    log(ai, name, target, command, f"exit {code}")
    output, truncated = output[:LIMIT], truncated or len(output) > LIMIT
    return text(code, output, truncated)


async def call(name, arguments, *, ai, home, registry=None, tmp=(), runner=run, ssh=ssh_checked, job=new_job,
               ledger=None, ssh_jobs=None, preempt=None, logins=(), here=reaches_here, admin=False, key_home=None):
    return await _call(name, arguments, ai=ai, home=home, registry=registry, tmp=tmp, runner=runner, ssh=ssh, job=job,
                       ledger=ledger, ssh_jobs=ssh_jobs, preempt=preempt, logins=logins, here=here, admin=admin,
                       key_home=key_home)


# The Claude driver's way in (drivers/claude/src/broker.ts): one call, as a JSON object on standard input
# ({"name", "arguments", "ai", "home", "registry": [helper, store, project] or null, "logins": the --ssh-login values the
# launcher gave the driver, optional}), its result as a JSON object on standard output, and the call's one line for the
# server log on standard error, which the driver passes on.
CALL_LIMIT = 1024 * 1024


def mcp_call(stdin=None, stdout=None, *, call_tool=None):
    stdin, stdout = stdin or sys.stdin.buffer, stdout or sys.stdout
    data = stdin.read(CALL_LIMIT + 1)
    try:
        if len(data) > CALL_LIMIT:
            raise ValueError("The tool request exceeds 1 MiB.")
        request = json.loads(data)
        if not isinstance(request, dict) or request.get("name") not in NAMES:
            raise ValueError("Name nexus_github or nexus_ssh.")
        ai, home, registry, tmp = request.get("ai"), request.get("home"), request.get("registry"), request.get("tmp")
        logins = request.get("logins")
        admin = request.get("admin", False)
        if not isinstance(ai, str) or not isinstance(home, str) or not (home == "" or os.path.isabs(home)):
            raise ValueError("The call's AI and home are invalid.")
        if registry is not None and (not isinstance(registry, list) or not registry
                                     or not all(isinstance(p, str) and os.path.isabs(p) for p in registry)):
            raise ValueError("The call's registry binding is invalid.")
        if tmp is not None and (not isinstance(tmp, list)
                                or not all(isinstance(p, str) and os.path.isabs(p) for p in tmp)):
            raise ValueError("The call's tmp directories are invalid.")
        if logins is not None and (not isinstance(logins, list) or not all(isinstance(t, str) for t in logins)):
            raise ValueError("The call's deploy logins are invalid.")
        if type(admin) is not bool:
            raise ValueError("The call's admin flag is invalid.")
        logins = own_logins(logins or (), ai)
    except ValueError as error:
        result = refused(str(error))
    else:
        meta = {}
        kwargs = {"ai": ai, "home": home or None, "registry": tuple(registry) if registry else None}
        if admin:
            kwargs["admin"] = True
        if tmp is not None:
            kwargs["tmp"] = tuple(tmp)
        if logins:
            kwargs["logins"] = logins
        if call_tool is None:
            result = asyncio.run(_call(request["name"], request.get("arguments"), **kwargs, meta_out=meta))
            if "job_completed" in meta:
                result = {**result, "jobCompleted": meta["job_completed"]}
            if "job_state" in meta:     # exit, running, unknown or refused (the Claude driver's job sweep)
                result = {**result, "jobState": meta["job_state"]}
        else:
            result = asyncio.run(call_tool(request["name"], request.get("arguments"), **kwargs))
    json.dump(result, stdout)
    stdout.flush()
    return 0


if __name__ == "__main__":
    if sys.argv[1:] != ["mcp-call"]:
        print("usage: python -I -m nexus_rpc.broker_tools mcp-call < request.json", file=sys.stderr)
        sys.exit(2)
    # The Claude driver's broker: its calls' folders are the server login's own, never the driver's TMPDIR (workdir).
    use_private_root()
    sys.exit(mcp_call())
