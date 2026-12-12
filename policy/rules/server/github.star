"""nexus_github's policy: which gh calls an AI may make, on which repository, and whether each writes (docs/policy.md,
"GitHub for an AI").

Ported from the rpc driver's broker (drivers/rpc/nexus_rpc/broker_tools.py, gh_argv), which ran bare `gh` on the
server login; nexus-server now runs gh itself, with GH_TOKEN injected from a nova-secrets name and an empty
GH_CONFIG_DIR (src/server/github_call.h). This file decides; the server only runs what it decides, after its own floor
(no auth, config, extension or alias command, and no --jq that names the environment, whatever this says).

Three events, each answering {"refused": "<one line>"} or an allowed call:

  github_call     context {"args": [gh's arguments, without "gh"], "home": the conversation has a home}
                  -> {"args", "operation", "access", "files"}: gh's arguments as given; the log's name for the call (the
                  command and subcommand, or gh api's method and path, never a value); each repository it reaches as
                  {"repository": "owner/name", "writes": bool} ("" for an account-wide call: the user, organisations,
                  search, GraphQL); and a release's files, each {"index", "path", "label"}: args[index] names a file
                  in the AI's home, which the server copies into the call's own folder before gh runs
  github_release  context {"repository", "version", "commit", "files": the release checkout's files that exist, as
                  paths relative to its root} -> {"argv", "operation", "access"}: the repository's own release tool,
                  run in that checkout at that commit; never a bare tag
  github_git      context {"operation": "clone" | "fetch" | "push", "repository"} -> {"operation", "access"}: what the
                  server's git-connect checks the credential grant against, on github.com. With "host" (a git host's
                  name) or "remote" (the repository's configured remote, in place of "repository"), the answer also
                  names "host", "repository" and "target" ({host, address, user, port, host_key}): where git-connect
                  reaches, from the closed list of git hosts (server/git_hosts.star); a host that is not on it is
                  refused

No time, no files, no network: pure functions of the context. The tables are this fork's to change.
"""

load("server/git_hosts.star", "git_remote", "git_target")

# gh's commands an AI may run, each with the subcommands it may run (named right after the command); None: no
# subcommand. Left out: auth, config, secret, variable, ssh-key, gpg-key, codespace, extension, alias, gist and the rest,
# which print, change or hold a credential or a setting; and the subcommands that read or write this machine's files
# or run git here (pr checkout, issue develop, run download, release download and verify-asset, repo clone, fork, sync
# and create), or change or delete a repository or a release (repo edit, rename, archive, delete, deploy-key,
# autolink, set-default; release delete). Cloning, fetching and pushing go through github_git.
GH_SUBCOMMANDS = {
    "pr": ["checks", "close", "comment", "create", "diff", "edit", "list", "lock", "merge", "ready", "reopen", "review",
           "revert", "status", "unlock", "update-branch", "view"],
    "issue": ["close", "comment", "create", "delete", "edit", "list", "lock", "pin", "reopen", "status", "transfer",
              "unlock", "unpin", "view"],
    "run": ["cancel", "delete", "list", "rerun", "view", "watch"],
    "workflow": ["disable", "enable", "list", "run", "view"],
    "repo": ["gitignore", "license", "list", "view"],
    "release": ["create", "delete-asset", "edit", "list", "upload", "verify", "view"],
    "search": ["code", "commits", "issues", "prs", "repos"],
    "label": ["clone", "create", "delete", "edit", "list"],
    "cache": ["delete", "list"],
    "status": None,
    "api": None,
}

# The subcommands that only read; every other offered subcommand writes.
GH_READS = {
    "pr": ["checks", "diff", "list", "status", "view"],
    "issue": ["list", "status", "view"],
    "run": ["list", "view", "watch"],
    "workflow": ["list", "view"],
    "repo": ["gitignore", "license", "list", "view"],
    "release": ["list", "verify", "view"],
    "search": ["code", "commits", "issues", "prs", "repos"],
    "label": ["list"],
    "cache": ["list"],
    "status": [],
}

# Calls that reach no one repository: the account's own view (gh status, repo list), GitHub's templates and search.
GH_ACCOUNT_WIDE = {"status": None, "search": None, "repo": ["gitignore", "license", "list"]}

# Flags whose value gh reads as a local file (or, for --field, may: `@path`). A file for a release goes as a positional
# argument from the AI's home (files); a body goes inline.
GH_FILE_FLAGS = ["--input", "--body-file", "--field", "--notes-file", "--recover", "--attach"]
GH_FILE_SHORT = ["F"]
GH_AT_ME_FLAGS = ["--author", "--assignee", "-A", "-a"]
GH_BLOCKED_FLAGS = ["--web", "--editor"]
GH_VALUE_LONG = [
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
]
GH_VALUE_SHORT_ALWAYS = "AbBFHjklLnoOqRStTuX"
GH_VALUE_SHORT_CONTEXT = {
    "a": [("pr", "create"), ("pr", "edit"), ("pr", "list"), ("issue", "create"), ("issue", "edit"), ("issue", "list"),
          ("run", "view")],
    "c": [("pr", "close"), ("pr", "reopen"), ("issue", "close"), ("issue", "reopen"), ("run", "list"),
          ("label", "create"), ("label", "edit")],
    "d": [("label", "create"), ("label", "edit")],
    "f": [("api", None), ("workflow", "run")],
    "i": [("pr", "checks"), ("run", "watch")],
}
GH_BOOL_SHORT_EXCEPTIONS = {
    "m": [("pr", "merge")],
    "p": [("release", "create"), ("release", "delete-asset"), ("release", "edit"), ("release", "list"),
          ("release", "upload"), ("release", "verify"), ("release", "view")],
    "r": [("pr", "merge"), ("pr", "review")],
    "s": [("pr", "merge")],
}

# release create and upload: the flags that take a value, and those that take none, so the files are known exactly.
RELEASE_VALUES = ["-t", "--title", "-n", "--notes", "--target", "--discussion-category", "--notes-start-tag", "-R",
                  "--repo"]
RELEASE_SWITCHES = ["-d", "--draft", "-p", "--prerelease", "--generate-notes", "--verify-tag", "--notes-from-tag",
                    "--fail-on-no-commits", "--latest", "--clobber"]

# gh api: the flags offered, with a value and without; --input, -F/--field and --hostname are not.
API_VALUES = ["-X", "--method", "-H", "--header", "-f", "--raw-field", "-q", "--jq", "-t", "--template", "--cache",
              "-p", "--preview"]
API_SWITCHES = ["-i", "--include", "--paginate", "--slurp", "--silent", "--verbose"]

# gh api reads under repos/OWNER/NAME: the repository itself, or one of these and anything below it. Never its keys,
# hooks, collaborators, invitations, secrets, variables or settings, and never a branch's protection.
API_REPO_READS = ["pulls", "issues", "commits", "compare", "contents", "readme", "git", "branches", "tags", "releases",
                  "actions/runs", "actions/jobs", "actions/workflows", "actions/artifacts", "actions/caches",
                  "check-runs", "check-suites", "statuses", "status", "labels", "milestones", "contributors",
                  "languages", "topics", "deployments", "stats", "events", "license", "assignees", "comments", "forks",
                  "stargazers", "subscribers", "community/profile"]

# Account reads match the whole path. The final search component is lowercase letters only.
API_ACCOUNT_READS = ["user", "rate_limit", "graphql", "users/*", "users/*/repos|orgs", "orgs/*", "orgs/*/repos", "search/@"]

# gh api writes under repos/OWNER/NAME: what pull-request, issue, review, label, release and Actions-run work needs, and
# git data a push could write anyway. Each is the methods and the path's parts: a word, words joined by |, # (a
# number), * (one part) or ** (one part or more, the rest of the path). Never a repository's settings, keys, hooks,
# collaborators or secrets, and never deleting it.
API_WRITES = [
    ("POST", "pulls"),
    ("PATCH", "pulls/#"),
    ("PUT", "pulls/#/merge|update-branch"),
    ("POST", "pulls/#/reviews|comments|requested_reviewers"),
    ("DELETE", "pulls/#/requested_reviewers"),
    ("POST", "pulls/#/comments/#/replies"),
    ("PUT", "pulls/#/reviews/#"),
    ("PUT", "pulls/#/reviews/#/dismissals"),
    ("POST", "pulls/#/reviews/#/events"),
    ("DELETE", "pulls/#/reviews/#"),
    ("PATCH DELETE", "pulls/comments/#"),
    ("POST", "pulls/comments/#/reactions"),
    ("POST", "issues"),
    ("PATCH", "issues/#"),
    ("POST", "issues/#/comments|labels|assignees|reactions"),
    ("PUT", "issues/#/labels"),
    ("DELETE", "issues/#/labels"),
    ("DELETE", "issues/#/labels/*"),
    ("DELETE", "issues/#/assignees"),
    ("PUT DELETE", "issues/#/lock"),
    ("PATCH DELETE", "issues/comments/#"),
    ("POST", "issues/comments/#/reactions"),
    ("POST", "labels"),
    ("PATCH DELETE", "labels/*"),
    ("POST", "milestones"),
    ("PATCH", "milestones/#"),
    ("POST", "releases"),
    ("POST", "releases/generate-notes"),
    ("PATCH", "releases/#"),
    ("PATCH DELETE", "releases/assets/#"),
    ("POST", "actions/runs/#/rerun|rerun-failed-jobs|cancel|force-cancel"),
    ("POST", "actions/jobs/#/rerun"),
    ("POST", "actions/workflows/*/dispatches"),
    ("POST", "git/blobs|trees|commits|tags|refs"),
    ("PATCH DELETE", "git/refs/heads/**"),
    ("PUT", "contents/**"),
]

# GraphQL mutations for the same work; any other mutation, and every subscription, is refused.
GRAPHQL_MUTATIONS = [
    "addComment", "updateIssueComment", "deleteIssueComment", "minimizeComment", "unminimizeComment", "addReaction",
    "removeReaction", "createIssue", "updateIssue", "closeIssue", "reopenIssue", "addLabelsToLabelable",
    "removeLabelsFromLabelable", "addAssigneesToAssignable", "removeAssigneesFromAssignable", "createPullRequest",
    "updatePullRequest", "closePullRequest", "reopenPullRequest", "markPullRequestReadyForReview",
    "convertPullRequestToDraft", "mergePullRequest", "enablePullRequestAutoMerge", "disablePullRequestAutoMerge",
    "enqueuePullRequest", "dequeuePullRequest", "updatePullRequestBranch", "requestReviews", "addPullRequestReview",
    "addPullRequestReviewComment", "addPullRequestReviewThread", "addPullRequestReviewThreadReply",
    "submitPullRequestReview", "updatePullRequestReview", "deletePullRequestReview", "dismissPullRequestReview",
    "updatePullRequestReviewComment", "deletePullRequestReviewComment", "resolveReviewThread", "unresolveReviewThread",
]

# A repository's own release tool, by the file that marks it, and how it is run in the release checkout. VERSION,
# COMMIT and REPOSITORY are filled in. rocketnet's tools/release.py checks every release gate for exactly that commit,
# then tags and publishes (its own docstring); a repository with none of these is refused, never tagged bare.
RELEASE_TOOLS = [
    ("tools/release.py", ["python3", "tools/release.py", "VERSION", "COMMIT", "--repo", "REPOSITORY"]),
]

LETTERS = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
DIGITS = "0123456789"
NAME_CHARS = LETTERS + DIGITS + "_"
REPO_CHARS = NAME_CHARS + ".-"
PATH_CHARS = NAME_CHARS + ".{}@:+,-"
HEX = "0123456789abcdef"
# GraphQL's punctuators and the other one-character tokens, spaced apart before the document is split into tokens.
GRAPHQL_PUNCT = ["{", "}", "(", ")", "[", "]", ":", "@", "$", "!", "=", "|", "&", ","]

def _refused(why):
    return {"refused": why}

def _only(text, chars):
    """True if `text` is not empty and every character of it is in `chars`."""
    return text != "" and text.strip(chars) == ""

def _is_name(token):
    return _only(token, NAME_CHARS) and token[0] not in DIGITS

def _is_number(text):
    return _only(text, DIGITS)

def _letters(arg):
    """The letters after a single '-' at the start of `arg` (re.match(r"-([A-Za-z]+)")), or ""."""
    if not arg.startswith("-") or arg.startswith("--"):
        return ""
    out = ""
    for i in range(1, len(arg)):
        if arg[i] not in LETTERS:
            break
        out += arg[i]
    return out

def _repository(text):
    """`text` if it names a repository as OWNER/NAME, else None."""
    owner, slash, name = text.partition("/")
    if slash != "/" or not _only(owner, REPO_CHARS) or not _only(name, REPO_CHARS):
        return None
    if owner in (".", "..") or name in (".", ".."):
        return None
    return text

def _word_char(c):
    return c in NAME_CHARS

def _jq_reads_the_environment(args):
    """True if a --jq expression asks for the environment gh runs in ($ENV or env). A character that is not ASCII
    counts as a boundary, so this refuses at least what the broker's regular expression did."""
    for i in range(len(args)):
        arg = args[i]
        value = None
        if arg in ("--jq", "-q") and i + 1 < len(args):
            value = args[i + 1]
        elif arg.startswith("--jq="):
            value = arg[5:]
        elif arg.startswith("-q") and len(arg) > 2:
            value = arg[2:]
        if value == None:
            continue
        pieces = value.split("$ENV")
        for k in range(1, len(pieces)):
            if pieces[k] == "" or not _word_char(pieces[k][0]):
                return True
        pieces = value.split("env")
        for k in range(1, len(pieces)):
            before = pieces[k - 1]
            after = pieces[k]
            if before != "" and (_word_char(before[-1]) or before[-1] in ".$"):
                continue
            if after == "" or not _word_char(after[0]):
                return True
    return False

def _strip_graphql(document):
    """The document with its strings ("..." and \"\"\"...\"\"\") and comments (# to the line's end) each made one
    space, as the broker's re.sub did."""
    out = []
    i = 0
    n = len(document)
    for _ in range(n + 1):
        if i >= n:
            break
        q = document.find("\"", i)
        h = document.find("#", i)
        if q < 0 and h < 0:
            out.append(document[i:])
            break
        if q < 0 or (h >= 0 and h < q):
            out.append(document[i:h])
            end = document.find("\n", h)
            out.append(" ")
            i = n if end < 0 else end
            continue
        out.append(document[i:q])
        if document[q:q + 3] == "\"\"\"":
            close = document.find("\"\"\"", q + 3)
            if close >= 0:
                out.append(" ")
                i = close + 3
                continue
        # A one-line string: escapes (a backslash and any character but a newline) and characters other than a quote,
        # a backslash or a newline, up to its closing quote. Without one the quote stays, as a token.
        j = q + 1
        closed = -1
        for _step in range(n + 1):
            stops = [p for p in (document.find("\"", j), document.find("\\", j), document.find("\n", j)) if p >= 0]
            if not stops:
                break
            p = min(stops)
            c = document[p]
            if c == "\"":
                closed = p
                break
            if c == "\n" or p + 1 >= n or document[p + 1] == "\n":
                break
            j = p + 2
        if closed >= 0:
            out.append(" ")
            i = closed + 1
        else:
            out.append("\"")
            i = q + 1
    return "".join(out)

def _graphql_tokens(document):
    """The tokens of a GraphQL document: "...", names, and every other character on its own."""
    text = _strip_graphql(document)
    for p in GRAPHQL_PUNCT:
        text = text.replace(p, " " + p + " ")
    tokens = []
    for chunk in text.split():
        if len(chunk) == 1 or _is_name(chunk):
            tokens.append(chunk)
            continue
        i = 0
        for _ in range(len(chunk) + 1):
            if i >= len(chunk):
                break
            if chunk[i:i + 3] == "...":
                tokens.append("...")
                i += 3
            elif chunk[i] in LETTERS or chunk[i] == "_":
                j = i + 1
                for _run in range(len(chunk)):
                    if j >= len(chunk) or chunk[j] not in NAME_CHARS:
                        break
                    j += 1
                tokens.append(chunk[i:j])
                i = j
            else:
                tokens.append(chunk[i])
                i += 1
    return tokens

def graphql_mutations(document):
    """The field names at the top of every mutation in a GraphQL document, or a string saying why none can be named (a
    fragment spread at its top, a subscription, or braces that do not balance): (fields, why)."""
    tokens = _graphql_tokens(document)
    fields = []
    kind = None
    depth = 0
    paren = 0
    for i in range(len(tokens)):
        token = tokens[i]
        if token == "(":
            paren += 1
        elif token == ")":
            paren -= 1
        elif token == "{":
            if depth == 0 and paren == 0 and kind == None:
                kind = "query"
            depth += 1
        elif token == "}":
            depth -= 1
            if depth == 0 and paren == 0:
                kind = None
        elif depth == 0 and paren == 0 and kind == None and token in ("query", "mutation", "subscription", "fragment"):
            kind = token
        elif kind == "mutation" and depth == 1 and paren == 0:
            if token == "...":
                return ([], "A GraphQL mutation names its fields itself, not through a fragment.")
            following = tokens[i + 1] if i + 1 < len(tokens) else None
            if _is_name(token) and tokens[i - 1] != "@" and following != ":":
                fields.append(token)
        if kind == "subscription":
            return ([], "GraphQL subscriptions are not offered.")
        if depth < 0 or paren < 0:
            break
    if depth != 0 or paren != 0:
        return ([], "The GraphQL document does not balance its braces.")
    return (fields, None)

def _matches(parts, pattern):
    """Match an API path. @ is a lowercase search resource, # is an integer."""
    want = pattern.split("/")
    for k in range(len(want)):
        w = want[k]
        if w == "**":
            return k < len(parts)
        if k >= len(parts):
            return False
        if w == "#":
            if not _is_number(parts[k]):
                return False
        elif w == "@":
            if not _only(parts[k], "abcdefghijklmnopqrstuvwxyz"):
                return False
        elif w != "*" and parts[k] not in w.split("|"):
            return False
    return len(parts) == len(want)

def _api_read(parts):
    """True if a GET of the path's parts is offered."""
    if parts[0] == "repos":
        if len(parts) < 3:
            return False
        if len(parts) == 3:
            return True
        rest = parts[3:]
        for read in API_REPO_READS:
            want = read.split("/")
            if rest[:len(want)] == want:
                return True
        return False
    for pattern in API_ACCOUNT_READS:
        if _matches(parts, pattern):
            return True
    return False

def _api(args):
    """gh api's arguments, checked: one endpoint, offered flags only, a read or a write on the allowlists. Returns
    {"refused"} or {"operation", "access"}."""
    endpoint = None
    method = None
    fields = []
    i = 0
    for _ in range(len(args) + 1):
        if i >= len(args):
            break
        arg = args[i]
        if arg.startswith("--"):
            name, eq, value = arg.partition("=")
            attached = value if eq == "=" else None
        else:
            name = arg[:2]
            attached = arg[2:] if arg[2:] != "" else None
        if arg == "--":
            return _refused("gh api: give the endpoint before any '--'.")
        if not arg.startswith("-") or arg == "-":
            if endpoint != None:
                return _refused("gh api takes one endpoint.")
            endpoint = arg
        elif name in API_VALUES:
            if attached == None:
                if i + 1 >= len(args):
                    return _refused("gh api " + name + " needs a value.")
                i += 1
                attached = args[i]
            if name in ("-X", "--method"):
                method = attached.upper()
            elif name in ("-f", "--raw-field"):
                fields.append(attached)
        elif arg not in API_SWITCHES:
            return _refused("gh api " + name + " is not offered: the flags are " +
                            ", ".join(sorted(API_VALUES + API_SWITCHES)) + ".")
        i += 1
    if endpoint == None:
        return _refused("gh api needs an endpoint, such as repos/OWNER/REPO/pulls.")
    path = endpoint.partition("?")[0].strip("/")
    parts = path.split("/")
    named = "://" not in endpoint
    for part in parts:
        if not _only(part, PATH_CHARS) or part in (".", ".."):
            named = False
    # Percent-encoded dots, slashes and backslashes could name another path once GitHub decodes them.
    lowered = path.lower()
    for encoded in ("%2e", "%2f", "%5c"):
        if encoded in lowered:
            named = False
    if not named:
        return _refused("gh api: name the endpoint as a path on GitHub's API, such as repos/OWNER/REPO/pulls.")
    if parts[0] == "repos" and len(parts) >= 3 and ("{" in parts[1] or "{" in parts[2]):
        return _refused("gh api: name the repository in the endpoint, as repos/OWNER/REPO/..., not {owner}/{repo}.")
    if method == None:
        method = "POST" if fields or path == "graphql" else "GET"
    repository = ""
    if parts[0] == "repos" and len(parts) >= 3:
        repository = _repository(parts[1] + "/" + parts[2])
        if repository == None:
            return _refused("gh api: name the repository in the endpoint as repos/OWNER/REPO.")
    writes = method not in ("GET", "HEAD")
    if path == "graphql":
        if method != "POST":
            return _refused("gh api graphql is a POST.")
        queries = [f.partition("=")[2] for f in fields if f.startswith("query=")]
        if len(queries) != 1:
            return _refused("gh api graphql: give the query once, as -f query=...")
        mutations, why = graphql_mutations(queries[0])
        if why != None:
            return _refused(why)
        for mutation in mutations:
            if mutation not in GRAPHQL_MUTATIONS:
                return _refused("The GraphQL mutation " + mutation + " is not offered: the mutations are those of " +
                                "pull requests, reviews, issues, comments, labels and reactions.")
        writes = len(mutations) > 0
    elif not writes:
        if not _api_read(parts) or "protection" in parts:
            return _refused("gh api: reading " + path + " is not offered. The API offered is a repository's pull " +
                            "requests, issues, code, releases, Actions runs and checks; users, organisations and search.")
    else:
        offered = False
        if parts[0] == "repos" and len(parts) > 3:
            for methods, pattern in API_WRITES:
                if method in methods.split(" ") and _matches(parts[3:], pattern):
                    offered = True
                    break
        if not offered:
            return _refused("gh api: " + method + " " + path + " is not offered. Writes offered are those of pull " +
                            "requests, reviews, issues, comments, labels, milestones, releases, Actions runs and git data.")
    return {"operation": ("api " + method + " " + path)[:164], "access": [{"repository": repository, "writes": writes}]}

def _release_files(args, home):
    """release create and upload: each file argument (after the tag), which the server copies from the AI's home; a
    file may carry gh's '#label'. Returns (files, why)."""
    positional = []
    i = 2
    for _ in range(len(args) + 1):
        if i >= len(args):
            break
        arg = args[i]
        name = arg.partition("=")[0] if arg.startswith("--") else arg[:2]
        if arg == "--":
            positional += list(range(i + 1, len(args)))
            break
        if not arg.startswith("-") or arg == "-":
            positional.append(i)
        elif name in RELEASE_VALUES:
            if arg == name:
                i += 1
        elif name not in RELEASE_SWITCHES or (arg != name and not arg.startswith("--latest=")):
            return ([], "gh release " + args[1] + ": " + name + " is not offered here.")
        i += 1
    files = []
    for index in positional[1:]:
        if not home:
            return ([], "This conversation has no home to take a release's files from.")
        arg = args[index]
        if arg.find("#") > 0:
            path, _, label = arg.partition("#")
            files.append({"index": index, "path": path, "label": label})
        else:
            files.append({"index": index, "path": arg, "label": None})
    return (files, None)

def _short_takes_value(ch, command, subcommand):
    if ch in GH_VALUE_SHORT_ALWAYS:
        return True
    if ch in GH_VALUE_SHORT_CONTEXT:
        return (command, subcommand) in GH_VALUE_SHORT_CONTEXT[ch]
    if ch in GH_BOOL_SHORT_EXCEPTIONS:
        return (command, subcommand) not in GH_BOOL_SHORT_EXCEPTIONS[ch]
    return False

def _long_takes_value(flag, command, subcommand):
    if flag in GH_VALUE_LONG:
        return True
    if flag == "--json":
        return not (command == "workflow" and subcommand == "run")
    if flag == "--comment":
        return command in ("pr", "issue") and subcommand in ("close", "reopen")
    if flag == "--comments":
        return command == "search" and subcommand in ("issues", "prs")
    return False

def _is_at_me(args, i):
    arg = args[i]
    if arg == "@me":
        return i > 0 and args[i - 1] in GH_AT_ME_FLAGS
    flag, eq, value = arg.partition("=")
    return eq == "=" and value == "@me" and flag.startswith("--") and flag in GH_AT_ME_FLAGS

def _scan_flags(args, command, subcommand):
    """Validate flags, -R/--repo, -w/--web/-e/--editor, file flags, and positional URLs across gh commands."""
    pr_create = (command, subcommand) == ("pr", "create")
    short = GH_FILE_SHORT + ["T"] if pr_create else GH_FILE_SHORT
    start = 1 if subcommand == None else 2
    repos = []
    taken = []
    positionals = []
    i = 0
    for _ in range(len(args) + 1):
        if i >= len(args):
            break
        arg = args[i]
        if i >= start and arg == "--":
            for j in range(i + 1, len(args)):
                a = args[j]
                if not _is_at_me(args, j) and (a.startswith("@") or "=@" in a):
                    return (repos, taken, positionals, repr(a) + " names a local file: give the content inline " +
                            "instead, one short flag per argument and its value as the next one.")
                positionals.append(a)
            break
        if not arg.startswith("-") or arg == "-":
            if not _is_at_me(args, i) and (arg.startswith("@") or "=@" in arg):
                return (repos, taken, positionals, repr(arg) + " names a local file: give the content inline " +
                        "instead, one short flag per argument and its value as the next one.")
            if i >= start:
                positionals.append(arg)
            i += 1
            continue
        if arg.startswith("--"):
            flag, eq, attached = arg.partition("=")
            if flag in GH_BLOCKED_FLAGS:
                return (repos, taken, positionals, flag + " is not offered: nexus runs gh headless without a browser or editor.")
            if flag in GH_FILE_FLAGS or (flag == "--template" and pr_create):
                return (repos, taken, positionals, repr(arg) + " names a local file: give the content inline " +
                        "instead, one short flag per argument and its value as the next one.")
            if not _is_at_me(args, i) and "=@" in arg:
                return (repos, taken, positionals, repr(arg) + " names a local file: give the content inline " +
                        "instead, one short flag per argument and its value as the next one.")
            val = attached if eq == "=" else None
            if eq == "":
                if _long_takes_value(flag, command, subcommand):
                    if i + 1 >= len(args):
                        if flag == "--repo":
                            return (repos, taken, positionals, "--repo needs a repository, owner/name.")
                        i += 1
                        continue
                    taken.append(i)
                    i += 1
                    taken.append(i)
                    val = args[i]
                    if not _is_at_me(args, i) and (val.startswith("@") or "=@" in val):
                        return (repos, taken, positionals, repr(val) + " names a local file: give the content inline " +
                                "instead, one short flag per argument and its value as the next one.")
            elif flag == "--repo":
                taken.append(i)
            if flag == "--repo" and val != None:
                if _repository(val) == None:
                    return (repos, taken, positionals, "Name the repository as owner/name, not " + repr(val) + ".")
                if val not in repos:
                    repos.append(val)
            i += 1
            continue
        consumed_next = False
        letters = _letters(arg)
        for j in range(len(letters)):
            ch = letters[j]
            if ch in ("w", "e"):
                return (repos, taken, positionals, "-" + ch + " is not offered: nexus runs gh headless without a browser or editor.")
            if ch in short:
                return (repos, taken, positionals, repr(arg) + " names a local file: give the content inline " +
                        "instead, one short flag per argument and its value as the next one.")
            if _short_takes_value(ch, command, subcommand):
                rest = arg[j + 2:]
                if rest != "":
                    val = rest
                    if not _is_at_me(args, i) and (val.startswith("@") or "=@" in val):
                        return (repos, taken, positionals, repr(arg) + " names a local file: give the content inline " +
                                "instead, one short flag per argument and its value as the next one.")
                    if ch == "R":
                        taken.append(i)
                elif i + 1 < len(args):
                    if ch == "R":
                        taken.append(i)
                    i += 1
                    consumed_next = True
                    if ch == "R":
                        taken.append(i)
                    val = args[i]
                    if not _is_at_me(args, i) and (val.startswith("@") or "=@" in val):
                        return (repos, taken, positionals, repr(val) + " names a local file: give the content inline " +
                                "instead, one short flag per argument and its value as the next one.")
                else:
                    val = None
                if ch == "R":
                    if val == None:
                        return (repos, taken, positionals, "-R needs a repository, owner/name.")
                    if _repository(val) == None:
                        return (repos, taken, positionals, "Name the repository as owner/name, not " + repr(val) + ".")
                    if val not in repos:
                        repos.append(val)
                break
        if not consumed_next and not _is_at_me(args, i) and "=@" in arg:
            return (repos, taken, positionals, repr(arg) + " names a local file: give the content inline " +
                    "instead, one short flag per argument and its value as the next one.")
        i += 1
    for pos in positionals:
        low = pos.lower()
        if low.startswith("http://") or low.startswith("https://") or "://" in pos:
            return (repos, taken, positionals, "Name targets by number, ref or owner/name, not URL " + repr(pos) + ".")
    return (repos, taken, positionals, None)

def github_call(context):
    args = context.get("args")
    if type(args) != "list" or not args or any([type(a) != "string" or "\x00" in a for a in args]):
        return _refused("Give gh's arguments as a list of strings.")
    command = args[0]
    if command not in GH_SUBCOMMANDS:
        return _refused("gh " + command + " is not offered: the commands are " + ", ".join(sorted(GH_SUBCOMMANDS.keys())) +
                        ".")
    offered = GH_SUBCOMMANDS[command]
    if offered != None and (len(args) < 2 or args[1] not in offered):
        return _refused("gh " + " ".join(args[:2]) + " is not offered. Name the subcommand right after '" + command +
                        "' (flags such as --repo after it); the subcommands are " + ", ".join(sorted(offered)) + ".")
    subcommand = args[1] if offered != None else None
    repos, taken, names, scan_why = _scan_flags(args, command, subcommand)
    if scan_why != None:
        return _refused(scan_why)
    if _jq_reads_the_environment(args):
        return _refused("A --jq expression may not read the environment.")
    files = []
    if command == "api":
        checked = _api(args[1:])
        if "refused" in checked:
            return checked
        return {"args": args, "operation": checked["operation"], "access": checked["access"], "files": []}
    if command == "release" and subcommand in ("create", "upload"):
        files, why = _release_files(args, context.get("home", False))
        if why != None:
            return _refused(why)
    writes = subcommand not in GH_READS[command] if subcommand != None else False
    operation = command if subcommand == None else command + " " + subcommand
    wide = command in GH_ACCOUNT_WIDE and (GH_ACCOUNT_WIDE[command] == None or subcommand in GH_ACCOUNT_WIDE[command])
    if wide:
        return {"args": args, "operation": operation, "access": [{"repository": "", "writes": False}], "files": files}
    if args[:2] == ["repo", "view"]:
        if len(names) != 1 or _repository(names[0]) == None:
            return _refused("gh repo view: name the repository as owner/name.")
        return {"args": args, "operation": operation, "access": [{"repository": names[0], "writes": False}],
                "files": files}
    if len(repos) > 1:
        return _refused("Name one repository, not " + " and ".join(repos) + ".")
    if not repos:
        return _refused("gh " + operation + ": name the repository with --repo owner/name.")
    repository = repos[0]
    access = [{"repository": repository, "writes": writes}]
    if args[:2] == ["issue", "transfer"]:
        if len(names) != 2 or _repository(names[1]) == None:
            return _refused("gh issue transfer: give the issue and the repository it goes to, owner/name.")
        if names[1] != repository:
            access.append({"repository": names[1], "writes": True})
    if args[:2] == ["label", "clone"]:
        if len(names) != 1 or _repository(names[0]) == None:
            return _refused("gh label clone: give the repository the labels come from, owner/name.")
        if names[0] != repository:
            access.append({"repository": names[0], "writes": False})
    return {"args": args, "operation": operation, "access": access, "files": files}

def _version(text):
    """True for vMAJOR.MINOR.PATCH with an optional -PRERELEASE of letters, digits, dots and dashes."""
    if not text.startswith("v"):
        return False
    core, dash, pre = text[1:].partition("-")
    numbers = core.split(".")
    if len(numbers) != 3 or not all([_is_number(x) for x in numbers]):
        return False
    return dash == "" or _only(pre, NAME_CHARS.replace("_", "") + ".-")

def github_release(context):
    repository = context.get("repository", "")
    version = context.get("version", "")
    commit = context.get("commit", "")
    files = context.get("files", [])
    if type(repository) != "string" or _repository(repository) == None:
        return _refused("Name the repository to release as owner/name.")
    if type(version) != "string" or not _version(version):
        return _refused("Name the release as vMAJOR.MINOR.PATCH, with an optional -PRERELEASE.")
    if type(commit) != "string" or len(commit) != 40 or not _only(commit, HEX):
        return _refused("Name the commit to release by its full hash, 40 lowercase hex digits.")
    for marker, argv in RELEASE_TOOLS:
        if marker in files:
            fill = {"VERSION": version, "COMMIT": commit, "REPOSITORY": repository}
            return {"argv": [fill.get(a, a) for a in argv], "operation": "release " + marker,
                    "access": [{"repository": repository, "writes": True}]}
    return _refused(repository + " has no release tool nexus runs (" + ", ".join([m for m, _ in RELEASE_TOOLS]) +
                    "): a release goes through the repository's own tooling, never a bare tag.")

def github_git(context, config = None):
    operation = context.get("operation", "")
    repository = context.get("repository", "")
    if operation not in ("clone", "fetch", "push"):
        return _refused("The git operation is clone, fetch or push.")
    # The git host. Neither "host" nor "remote": github.com, answered as it was when it was the only one. A second host
    # is gated the same way per repository: the same operations, the same access for the credential's grant.
    target = None
    if "remote" in context:
        if "repository" in context or "host" in context:
            return _refused("Name the repository by its remote, or by owner/name and its host, never both.")
        where, why = git_remote(config or {}, context["remote"])
        if why:
            return _refused(why)
        repository, target = where["repository"], where["target"]
    elif "host" in context:
        target, why = git_target(config or {}, context["host"])
        if why:
            return _refused(why)
    if type(repository) != "string" or _repository(repository) == None:
        return _refused("Name the repository as owner/name.")
    answer = {"operation": "git " + operation, "access": [{"repository": repository, "writes": operation == "push"}]}
    if target != None:
        answer["host"] = target["host"]
        answer["repository"] = repository
        answer["target"] = target
    return answer
