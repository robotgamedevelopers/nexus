"""Game Layer S6: Fleet Guards (commit-guard & approved target digest validation)."""

load("records.star", "err", "ok_res")

DEFAULT_RULES = """person glenn@mas-bandwidth.com
marker co-authored-by:
marker generated with
"""

def parse_guard_rules(text):
    if type(text) != "string":
        return None, err("bad_rules", "guard rules must be a string", "pass rules text")
    people = {}
    markers = []
    for idx, raw in enumerate(text.split("\n")):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if " " not in line:
            return None, err("bad_rules", "line " + str(idx + 1) + ": missing value", "use 'person <email>' or 'marker <text>'")
        kind, value = line.split(" ", 1)
        val = value.strip().lower()
        if not val:
            return None, err("bad_rules", "line " + str(idx + 1) + ": empty value", "supply value")
        if kind == "person":
            people[val] = True
        elif kind == "marker":
            markers.append(val)
        else:
            return None, err("bad_rules", "line " + str(idx + 1) + ": unknown rule kind '" + kind + "'", "use person or marker")
    if len(people) == 0 or len(markers) == 0:
        return None, err("bad_rules", "guard rules require at least one person and one marker", "add both person and marker lines")
    return {"people": people, "markers": markers}, ok_res()

def _is_hex_or_head(tok):
    if type(tok) != "string":
        return False
    if tok == "HEAD":
        return True
    if len(tok) < 7 or len(tok) > 64:
        return False
    for ch in tok.elems():
        if not (ch.isdigit() or (ch >= "a" and ch <= "f") or (ch >= "A" and ch <= "F")):
            return False
    return True

def valid_git_rev(rev):
    if type(rev) != "string" or not rev or rev.startswith("-") or "\x00" in rev or "..." in rev:
        return False
    if ".." in rev:
        parts = rev.split("..")
        if len(parts) != 2:
            return False
        return _is_hex_or_head(parts[0]) and _is_hex_or_head(parts[1])
    return _is_hex_or_head(rev)

def valid_project_name(project):
    if type(project) != "string" or len(project) == 0 or len(project) > 128:
        return False
    if project.startswith("-") or project.startswith(".") or ".." in project or "/" in project or "\x00" in project:
        return False
    for ch in project.elems():
        if not (ch.isalnum() or ch in ["_", "-", "."]):
            return False
    return True

def _normalize_email(raw):
    s = str(raw if raw != None else "").strip().lower()
    if s.startswith("<") and s.endswith(">") and len(s) > 2:
        s = s[1:-1].strip()
    return s

def judge_commit(rules, commit):
    if type(commit) != "dict":
        return "malformed_commit"
    am = _normalize_email(commit.get("author_mail", ""))
    cm = _normalize_email(commit.get("committer_mail", ""))
    if am not in rules["people"] and cm not in rules["people"]:
        return ""
    body = str(commit.get("body", "")).replace("\r\n", "\n").replace("\r", "\n").replace("\t", " ")
    for line in body.split("\n"):
        low = line.lower()
        for m in rules["markers"]:
            if m in low:
                return line.strip()
    return ""

def check_commits(project, rev, rules_text = DEFAULT_RULES):
    if not valid_project_name(project) or not valid_git_rev(rev):
        return err("bad_revision", "commit guard requires safe project and commit or range", "pass HEAD or <hex>..<hex>")
    rules, rst = parse_guard_rules(rules_text)
    if not rst["ok"]:
        return rst
    commits = host_edges_git_log(project, rev)
    refused = []
    for c in commits:
        hit = judge_commit(rules, c)
        if hit:
            refused.append(c.get("sha", ""))
    return ok_res({"passed": len(refused) == 0, "checked": len(commits), "refused": refused})

def verify_approved_targets(approved_targets, live_targets):
    if type(live_targets) != "dict":
        return err("inventory_changed", "live_targets must be a dict", "re-read fleet targets")
    if approved_targets == None or type(approved_targets) != "dict":
        return err("inventory_changed", "approved_targets dict is required before fleet apply", "re-read fleet targets and approve digests")
    if len(approved_targets) == 0:
        if len(live_targets) == 0:
            return ok_res()
        return err("inventory_changed", "empty approved_targets cannot approve non-empty fleet inventory", "re-read fleet targets and approve digests")
    for host, digest in approved_targets.items():
        if host not in live_targets:
            return err("inventory_changed", "approved host '" + host + "' is no longer in inventory", "re-read fleet targets and re-approve")
        if live_targets[host] != digest:
            return err("inventory_changed", "approved inventory digest mismatch on '" + host + "'", "re-read fleet targets and re-approve")
    return ok_res()

def walk_seed_guard(project, commits):
    host_edges_seed_commits(project, commits)
    return True

def _assert(cond, msg):
    if not cond:
        fail(msg)

def test_guards():
    _assert(valid_git_rev("HEAD") and valid_git_rev("abcdef1..HEAD"), "valid git revisions accepted")
    _assert(not valid_git_rev("--upload-pack=evil") and not valid_git_rev("main..dev") and not valid_git_rev("abcdef1...1234567") and not valid_git_rev(None), "unsafe git flags/names refused")
    _assert(not check_commits("--git-dir=/evil", "HEAD")["ok"] and not check_commits("../escape", "HEAD")["ok"], "unsafe project names refused")
    host_edges_seed_commits("nexus", [
        {"sha": "1111111", "author_mail": "emma@mas-bandwidth.com", "committer_mail": "emma@mas-bandwidth.com", "body": "Co-Authored-By: Claude"},
        {"sha": "2222222", "author_mail": "glenn@mas-bandwidth.com", "committer_mail": "glenn@mas-bandwidth.com", "body": "clean fix"},
        {"sha": "3333333", "author_mail": " <Glenn@MAS-Bandwidth.com> ", "committer_mail": "glenn@mas-bandwidth.com", "body": "oops\r\nCo-Authored-By:\tAI"},
    ])
    chk = check_commits("nexus", "HEAD")
    _assert(chk["ok"] and not chk["passed"] and chk["refused"] == ["3333333"], "guarded person AI marker (including angle brackets & CRLF/tab) flagged; non-guarded AI allowed")

    dig_ok = verify_approved_targets({"b1": "abc"}, {"b1": "abc", "m5": "def"})
    dig_bad = verify_approved_targets({"b1": "old"}, {"b1": "new"})
    _assert(dig_ok["ok"] and not dig_bad["ok"] and dig_bad["code"] == "inventory_changed", "approved digest check catches stale inventory")
    dig_none = verify_approved_targets(None, {"b1": "abc"})
    dig_empty = verify_approved_targets({}, {"b1": "abc"})
    _assert(not dig_none["ok"] and dig_none["code"] == "inventory_changed", "None approved_targets must fail closed")
    _assert(not dig_empty["ok"] and dig_empty["code"] == "inventory_changed", "empty approved_targets must fail closed on non-empty inventory")
    return True
