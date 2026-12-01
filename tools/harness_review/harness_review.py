#!/usr/bin/env python3
"""Harness review: a change to a harness's driver or to the tool schemas is reviewed by the AIs on that harness before
it merges (docs/harness-review.md). It informs and never blocks: no verdict within one hour and the merge proceeds.

    harness_review.py affected [--base REF] [--markdown]
    harness_review.py ask --pr N --reviewers FILE --as NAME [--send] [--repo OWNER/NAME]
    harness_review.py record --pr N --from NAME --harness H --verdict approve|concerns --text FILE [--repo OWNER/NAME]
    harness_review.py status --pr N [--repo OWNER/NAME]

Which paths name which harnesses is paths.txt beside this file. Which AI runs which harness is the server's ais.json,
never this repository: `ask` takes it from FILE, lines `<harness> <bus name>`, kept outside the repository.

Every git, gh and nova-bus call goes through one runner, so the unit tests fake them all. Exit 0, or 1 with the cause
and the fix when a call fails, or 2 on a usage error. Python 3 standard library only.
"""
import argparse
import json
import math
import os
import re
import subprocess
import sys
from datetime import datetime, timedelta, timezone

HARNESSES = ("claude", "codex", "grok", "antigravity", "muse")
GROUPS = {"all": HARNESSES, "rpc": ("codex", "grok", "antigravity", "muse")}
WAIT = timedelta(hours=1)
BODY_LIMIT = 16000          # bytes of one bus message's body; the diff in it is cut to fit
STAT_FILES = 40             # files listed in a message's stat before the rest are counted
SEPARATOR = "\n" + "=" * 72 + "\n"
NAME = re.compile(r"^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$")
MARK = re.compile(r"<!-- harness-review (ask|verdict) ([^>]*?) -->")

# A changed line that is part of a tool's advertised schema: a JSON-schema key in the Python drivers' inputSchema
# dicts, or an upper-case module constant those dicts name (sprint_tool.py's VERB, the pattern Antigravity refused on
# 2026-12-01); zod and the SDK's tool() in the Claude driver, or a regex literal a schema names.
SCHEMA_LINE = re.compile(
    r'"(?:inputSchema|properties|patternProperties|pattern|enum|type|required|additionalProperties|items|minimum|'
    r'maximum|minItems|maxItems|minLength|maxLength|description|name)"\s*:'
    r"|^\s*[A-Z][A-Z0-9_]*\s*=\s*(?:[rbuf]{0,2}[\"'(\[{]|frozenset|set\(|tuple\()"
    r"|\bz\.|\btool\(|\.regex\(|\.describe\(|=\s*/\^")


class Failure(Exception):
    """A failure with its cause and how to fix it."""


# --- rules -----------------------------------------------------------------------------------------------------------

def glob_regex(glob):
    out, i = "", 0
    while i < len(glob):
        if glob.startswith("**", i):
            out, i = out + ".*", i + 2
        elif glob[i] == "*":
            out, i = out + "[^/]*", i + 1
        elif glob[i] == "?":
            out, i = out + "[^/]", i + 1
        else:
            out, i = out + re.escape(glob[i]), i + 1
    return re.compile("^" + out + "$")


def load_rules(path):
    """paths.txt as {"paths": [(glob, regex, harnesses)], "schema": [(glob, regex)]}."""
    rules = {"paths": [], "schema": []}
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError as e:
        raise Failure(f"cannot read {path}: {e.strerror}; it is tools/harness_review/paths.txt in the repository")
    where = os.path.basename(path)
    for number, line in enumerate(lines, 1):
        fields = line.split("#", 1)[0].split()
        if not fields:
            continue
        if fields[0] == "schema" and len(fields) == 2:
            rules["schema"].append((fields[1], glob_regex(fields[1])))
        elif fields[0] == "path" and len(fields) >= 3:
            names = []
            for word in fields[2:]:
                if word in GROUPS:
                    names.extend(GROUPS[word])
                elif word in HARNESSES:
                    names.append(word)
                else:
                    raise Failure(f"{where}:{number}: '{word}' is not a harness; use one of {', '.join(HARNESSES)}, "
                                  f"rpc or all")
            rules["paths"].append((fields[1], glob_regex(fields[1]), tuple(dict.fromkeys(names))))
        else:
            raise Failure(f"{where}:{number}: expected 'path <glob> <harness>...' or 'schema <glob>', got: {line}")
    return rules


# --- diffs -----------------------------------------------------------------------------------------------------------

def parse_diff(text):
    """A unified diff as {path: [hunk text, ...]}, each hunk its @@ header and its lines."""
    files, path, hunks = {}, None, None
    for line in text.splitlines():
        if line.startswith("diff --git "):
            m = re.match(r"diff --git a/(.*) b/(.*)$", line)
            path = m.group(2) if m else None
            hunks = files.setdefault(path, []) if path else None
        elif hunks is not None and line.startswith("+++ ") and not hunks:
            if line != "+++ /dev/null":
                new = line[4:]
                new = new[2:] if new.startswith("b/") else new
                if new != path:
                    files.pop(path, None)
                    path, hunks = new, files.setdefault(new, [])
        elif hunks is not None and line.startswith("@@"):
            hunks.append(line + "\n")
        elif hunks:
            hunks[-1] += line + "\n"
    return files


def changed_lines(hunk):
    return [l for l in hunk.splitlines()[1:] if l[:1] in "+-" and not l.startswith(("+++ ", "--- "))]


def schema_hunk(hunk):
    return any(SCHEMA_LINE.search(l[1:]) for l in changed_lines(hunk))


def is_schema_file(rules, path):
    return any(rx.match(path) for _, rx in rules["schema"])


def affected(rules, paths, diff):
    """{harness: {reason, ...}}: each changed path names the harnesses of the first path rule it matches, or all five
    when it is a schema file and its diff changes a schema line."""
    hunks = parse_diff(diff)
    out = {}
    for path in paths:
        names, reason = (), path
        if is_schema_file(rules, path) and any(schema_hunk(h) for h in hunks.get(path, [])):
            names, reason = HARNESSES, f"{path} (tool schema)"
        else:
            for _, rx, harnesses in rules["paths"]:
                if rx.match(path):
                    names = harnesses
                    break
        for h in names:
            out.setdefault(h, set()).add(reason)
    return out


def stat(paths, hunks):
    lines = []
    for path in paths[:STAT_FILES]:
        if path in hunks and hunks[path]:
            changed = [l for h in hunks[path] for l in changed_lines(h)]
            lines.append(f"{path} | +{sum(l[0] == '+' for l in changed)} -{sum(l[0] == '-' for l in changed)}")
        else:
            lines.append(f"{path} | binary, renamed or mode only")
    if len(paths) > STAT_FILES:
        lines.append(f"... and {len(paths) - STAT_FILES} more files")
    return "\n".join(lines)


# --- the runner ------------------------------------------------------------------------------------------------------

def run_process(argv, input=None):
    try:
        done = subprocess.run(argv, input=input, capture_output=True, text=True)
    except FileNotFoundError:
        return 127, "", f"{argv[0]}: not found on the PATH"
    return done.returncode, done.stdout, done.stderr


FIXES = {
    "git": "run it in a clone of the repository whose history holds the base (git fetch origin main), or name a "
           "base it has with --base",
    "gh": "check `gh auth status`, that the pull request exists, and the repository (--repo OWNER/NAME, or run it "
          "inside the clone)",
    "nova-secrets": "the asker must be hooked in on the bus (nova-bus hook --as NAME) with NOVA_BUS_REDIS and "
                    "NOVA_BUS_USER set, and the AI's name one the bus knows (nexus/<name>)",
}


class Calls:
    def __init__(self, runner, repo=None):
        self.runner, self.repo = runner, repo

    def __call__(self, argv, input=None):
        code, out, err = self.runner(argv, input)
        if code != 0:
            cause = (err or out).strip() or "no output"
            raise Failure(f"{' '.join(argv[:4])} failed (exit {code}): {cause}\n  fix: {FIXES.get(argv[0], '')}")
        return out

    def gh(self, *args, input=None):
        return self(["gh", *args, *(["-R", self.repo] if self.repo else [])], input)


# --- times -----------------------------------------------------------------------------------------------------------

def iso(t):
    return t.astimezone(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def shown(t):
    return t.astimezone(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")


def parse_time(text):
    try:
        return datetime.strptime(text, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
    except ValueError:
        raise Failure(f"'{text}' is not a UTC time as 2026-12-01T12:00:00Z")


# --- affected --------------------------------------------------------------------------------------------------------

def cmd_affected(args, calls, rules, out):
    spec = f"{args.base}...HEAD"
    paths = [p for p in calls(["git", "diff", "--name-only", spec]).splitlines() if p]
    diff = calls(["git", "diff", spec]) if any(is_schema_file(rules, p) for p in paths) else ""
    found = affected(rules, paths, diff)
    if args.markdown:
        out.write("### Harness review\n\n")
        if not found:
            out.write("No harness review owed: this change touches no harness's driver and no tool schema.\n")
        for h in HARNESSES:
            if h in found:
                out.write(f"- Harness review owed: {h} (paths {', '.join(sorted(found[h]))})\n")
        if found:
            out.write("\nThe lander asks the AIs on each harness before merge and waits at most one hour "
                      "(docs/harness-review.md).\n")
        return 0
    for h in HARNESSES:
        if h in found:
            out.write(f"{h}\t{', '.join(sorted(found[h]))}\n")
    return 0


# --- ask -------------------------------------------------------------------------------------------------------------

def read_reviewers(path):
    reviewers = {}
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError as e:
        raise Failure(f"cannot read the reviewers file {path}: {e.strerror}; it holds lines '<harness> <bus name>' "
                      f"from the server's ais.json, kept outside the repository")
    for number, line in enumerate(lines, 1):
        fields = line.split("#", 1)[0].split()
        if not fields:
            continue
        name = fields[1][len("nexus/"):] if len(fields) == 2 and fields[1].startswith("nexus/") else \
            (fields[1] if len(fields) == 2 else "")
        if len(fields) != 2 or fields[0] not in HARNESSES or not NAME.match(name):
            raise Failure(f"{path}:{number}: expected '<harness> <bus name>' with a harness of "
                          f"{', '.join(HARNESSES)}, got: {line}")
        reviewers.setdefault(fields[0], [])
        if name not in reviewers[fields[0]]:
            reviewers[fields[0]].append(name)
    return reviewers


def message(pr, harness, reasons, paths, hunks, rules, asker, now):
    subject = f"harness review #{pr['number']} {harness}: please review"
    head = (
        f"You are asked to review pull request #{pr['number']} of the Nexus repository, because you run on the "
        f"{harness} harness and it changes what your harness reads: a driver it runs, or a tool schema it is given.\n"
        f"\n"
        f"Title: {pr['title']}\n"
        f"URL: {pr['url']}\n"
        f"Why {harness}:\n" + "".join(f"  {r}\n" for r in sorted(reasons)) +
        f"\n"
        f"Asked at {shown(now)}. The merge does not wait past {shown(now + WAIT)}: no verdict by then and it "
        f"proceeds without one. Look for what your harness would refuse or do differently: a schema it cannot "
        f"compile, a tool name too long for it, an argument it sends another way.\n"
        f"\n"
        f"How to answer: one message with nexus_bus_send\n"
        f"  to: {asker}\n"
        f"  subject: harness review #{pr['number']} {harness}: approve    (nothing your harness would trip on)\n"
        f"       or: harness review #{pr['number']} {harness}: concerns   (something it would)\n"
        f"  body: what you saw, in your own words; for concerns, what fails and where.\n"
        f"Your words are posted on the pull request as yours.\n"
        f"\n"
        f"Diff summary:\n{stat(paths, hunks)}\n"
        f"\n"
        f"The hunks that touch tool schemas or the {harness} driver:\n")
    mine = [p for p in paths if any(r == p or r.startswith(p + " ") for r in reasons)]
    # Schema hunks first, from every file, then the drivers' own code, then the rest: what is cut is the least telling.
    def rank(item):
        path, hunk = item
        if is_schema_file(rules, path) and schema_hunk(hunk):
            return 0
        return 1 if path.startswith(("drivers/", "src/driver/")) and "/test" not in path else 2
    picked = sorted(((p, h) for p in mine for h in hunks.get(p, [])), key=rank)
    body, cut, last = head, 0, None
    for path, hunk in picked:
        piece = (f"--- {path}\n" if path != last else "") + hunk
        if cut or len((body + piece).encode()) > BODY_LIMIT:
            cut += len(hunk.splitlines())
            continue
        body, last = body + piece, path
    if cut:
        body += f"\n(cut: {cut} more lines of diff; the whole diff is at {pr['url']}/files)\n"
    elif not picked:
        body += "(none in the text diff; read it at " + pr["url"] + "/files)\n"
    return subject, body


def ask_comment(pr, found, reviewers, sent, failed, asker, now):
    lines = []
    for h in HARNESSES:
        if h not in found:
            continue
        names = sent.get(h, [])
        if names:
            lines.append(f"<!-- harness-review ask harness={h} names={','.join(names)} at={iso(now)} -->")
    lines.append(f"**Harness review asked** at {shown(now)} by {asker}, over the message bus:")
    for h in HARNESSES:
        if h not in found:
            continue
        why = ", ".join(sorted(found[h]))
        if h not in reviewers:
            lines.append(f"- {h}: no AI on this harness in the reviewers file: not asked ({why})")
            continue
        who = ", ".join(sent.get(h, []) + [f"{n} (send failed: {failed[(h, n)]})" for n in reviewers[h]
                                           if (h, n) in failed])
        lines.append(f"- {h}: {who} ({why})")
    lines.append(f"\nThe merge does not wait past one hour ({shown(now + WAIT)}): no verdict by then and it proceeds. "
                 f"Verdicts are posted here in each AI's own words as they arrive (docs/harness-review.md).")
    return "\n".join(lines) + "\n"


def cmd_ask(args, calls, rules, out, now):
    reviewers = read_reviewers(args.reviewers)
    if not NAME.match(args.asker):
        raise Failure(f"--as '{args.asker}' is not a bus name (letters, digits, '.', '_' and '-')")
    pr = json.loads(calls.gh("pr", "view", str(args.pr), "--json", "number,title,url"))
    paths = [p for p in calls.gh("pr", "diff", str(args.pr), "--name-only").splitlines() if p]
    diff = calls.gh("pr", "diff", str(args.pr))
    found = affected(rules, paths, diff)
    if not found:
        out.write(f"#{args.pr} touches no harness's driver and no tool schema: nobody to ask.\n")
        return 0
    if args.send and not os.environ.get("NOVA_BUS_REDIS"):
        raise Failure("NOVA_BUS_REDIS is not set, so nothing can reach the bus; nothing was sent or posted.\n"
                      "  fix: run it where your own nova-bus works (NOVA_BUS_REDIS=host:port, NOVA_BUS_USER), "
                      "hooked in as --as")
    hunks = parse_diff(diff)
    sent, failed, pieces = {}, {}, []
    for h in HARNESSES:
        if h not in found:
            continue
        if h not in reviewers:
            pieces.append(f"{h}: no AI on this harness in the reviewers file: not asked "
                          f"({', '.join(sorted(found[h]))})\n")
            continue
        subject, body = message(pr, h, found[h], paths, hunks, rules, args.asker, now)
        for name in reviewers[h]:
            pieces.append(f"To: nexus/{name}\nSubject: {subject}\n\n{body}")
            if not args.send:
                continue
            argv = ["nova-secrets", "exec", "--only", "NOVA_BUS_PASSWORD", "--", "nova-bus", "send",
                    "--as", args.asker, "--to", f"nexus/{name}", "--", subject, "-"]
            try:
                calls(argv, body)
                sent.setdefault(h, []).append(name)
            except Failure as e:
                failed[(h, name)] = str(e).splitlines()[0]
    if not args.send:
        sent = {h: list(reviewers[h]) for h in found if h in reviewers}
    comment = ask_comment(pr, found, reviewers, sent, failed, args.asker, now)
    if args.send:
        calls.gh("pr", "comment", str(args.pr), "--body-file", "-", input=comment)
        pieces.append("Posted on the pull request:\n" + comment)
    else:
        pieces.append("Not sent (dry run). With --send each message goes over the bus and this is posted:\n" + comment)
    out.write(SEPARATOR.join(pieces))
    if failed:
        raise Failure("these sends failed (the pull request says so): " +
                      "; ".join(f"{h} {n}: {why}" for (h, n), why in failed.items()) +
                      f"\n  fix: {FIXES['nova-secrets']}, then ask again")
    return 0


# --- record ----------------------------------------------------------------------------------------------------------

def cmd_record(args, calls, out, now):
    name = args.sender[len("nexus/"):] if args.sender.startswith("nexus/") else args.sender
    if not NAME.match(name):
        raise Failure(f"--from '{args.sender}' is not a bus name")
    try:
        with open(args.text, encoding="utf-8") as f:
            text = f.read().strip()
    except OSError as e:
        raise Failure(f"cannot read the verdict's words {args.text}: {e.strerror}")
    if not text:
        raise Failure(f"{args.text} is empty: the verdict is posted in the AI's own words, so save the body of its "
                      f"message there")
    quoted = "\n".join("> " + l if l else ">" for l in text.splitlines())
    body = (f"<!-- harness-review verdict harness={args.harness} from={name} verdict={args.verdict} at={iso(now)} -->\n"
            f"**Harness review #{args.pr}, {args.harness}: {args.verdict}**, from {name}, in the AI's own words "
            f"(sent over the message bus at {shown(now)}):\n\n{quoted}\n")
    calls.gh("pr", "comment", str(args.pr), "--body-file", "-", input=body)
    out.write(f"Posted on #{args.pr}: {args.harness} {args.verdict} from {name}.\n")
    return 0


# --- status ----------------------------------------------------------------------------------------------------------

def marks(comments):
    for c in comments:
        for kind, fields in MARK.findall(c.get("body", "")):
            values = dict(f.split("=", 1) for f in fields.split() if "=" in f)
            if "harness" in values and "at" in values:
                values["at"] = parse_time(values["at"])
                yield kind, values


def cmd_status(args, calls, out, now):
    comments = json.loads(calls.gh("pr", "view", str(args.pr), "--json", "comments")).get("comments", [])
    asks, verdicts = {}, []
    for kind, v in marks(comments):
        if kind == "ask" and (v["harness"] not in asks or v["at"] >= asks[v["harness"]]["at"]):
            asks[v["harness"]] = v
        elif kind == "verdict":
            verdicts.append(v)
    if not asks:
        out.write(f"no harness review asked on #{args.pr}: run `harness_review.py ask --pr {args.pr} --send`, "
                  f"or `affected` to see whether one is owed.\n")
        return 0
    for h in HARNESSES:
        if h not in asks:
            continue
        ask = asks[h]
        names = [n for n in ask.get("names", "").split(",") if n]
        said = {}
        for v in sorted(verdicts, key=lambda v: v["at"]):
            if v["harness"] == h and v["at"] >= ask["at"]:
                said[v.get("from", "?")] = v.get("verdict", "?")
        deadline = ask["at"] + WAIT
        approved = [n for n, v in said.items() if v == "approve"]
        silent = [n for n in names if n not in said]
        if any(v == "concerns" for v in said.values()):
            state = "concerns raised: read them"
        elif names and not silent:
            state = "approved"
        elif now < deadline:
            state = f"waiting, {math.ceil((deadline - now).total_seconds() / 60)} min left"
        elif approved:
            state = f"approved by {', '.join(approved)}; no verdict from {', '.join(silent)} within 1 h: proceed"
        else:
            state = "no verdict within 1 h: proceed"
        out.write(f"{h}: {state}\n")
        out.write(f"  asked {shown(ask['at'])}: {', '.join(names) or 'nobody'}\n")
        out.write(f"  verdicts: {'; '.join(f'{n} {v}' for n, v in said.items()) or 'none yet'}\n")
    return 0


# --- main ------------------------------------------------------------------------------------------------------------

def main(argv=None, runner=run_process, out=sys.stdout, err=sys.stderr, rules=None, now=None):
    parser = argparse.ArgumentParser(prog="harness_review.py", description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("affected", help="the harnesses a change names, from git")
    p.add_argument("--base", default="origin/main", help="the base to diff against (BASE...HEAD); default origin/main")
    p.add_argument("--markdown", action="store_true", help="a job summary's text")
    for name in ("ask", "record", "status"):
        q = sub.add_parser(name)
        q.add_argument("--pr", type=int, required=True)
        q.add_argument("--repo", help="OWNER/NAME, when not run inside the clone")
        if name == "ask":
            q.add_argument("--reviewers", required=True, help="lines '<harness> <bus name>', outside the repository")
            q.add_argument("--as", dest="asker", required=True, help="your bus name: the AIs answer to it")
            q.add_argument("--send", action="store_true", help="send over the bus and post the comment")
        if name == "record":
            q.add_argument("--from", dest="sender", required=True, help="the AI's bus name")
            q.add_argument("--harness", required=True, choices=HARNESSES)
            q.add_argument("--verdict", required=True, choices=("approve", "concerns"))
            q.add_argument("--text", required=True, help="a file holding the AI's message body")
    args = parser.parse_args(argv)
    now = now or datetime.now(timezone.utc).replace(microsecond=0)
    try:
        rules = rules or load_rules(os.path.join(os.path.dirname(os.path.abspath(__file__)), "paths.txt"))
        calls = Calls(runner, getattr(args, "repo", None))
        if args.command == "affected":
            return cmd_affected(args, calls, rules, out)
        if args.command == "ask":
            return cmd_ask(args, calls, rules, out, now)
        if args.command == "record":
            return cmd_record(args, calls, out, now)
        return cmd_status(args, calls, out, now)
    except Failure as e:
        err.write(f"harness_review: {e}\n")
        return 1
    except (json.JSONDecodeError, KeyError) as e:
        err.write(f"harness_review: gh answered something that is not the pull request's JSON ({e}); "
                  f"fix: check `gh --version` (2.40 or newer) and `gh auth status`\n")
        return 1


if __name__ == "__main__":
    sys.exit(main())
