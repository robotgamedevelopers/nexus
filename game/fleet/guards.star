"""Game Layer S6: Fleet Guards (commit-guard & approved target digest validation)."""

load("records.star", "err", "ok_res")

DEFAULT_RULES = """person glenn@mas-bandwidth.com
marker co-authored-by:
marker generated with
"""

def parse_guard_rules(text):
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
    if tok == "HEAD":
        return True
    if len(tok) < 7 or len(tok) > 64:
        return False
    for ch in tok.elems():
        if not (ch.isdigit() or (ch >= "a" and ch <= "f") or (ch >= "A" and ch <= "F")):
            return False
    return True

def valid_git_rev(rev):
    if not rev or rev.startswith("-"):
        return False
    if ".." in rev:
        parts = rev.split("..")
        if len(parts) != 2:
            return False
        return _is_hex_or_head(parts[0]) and _is_hex_or_head(parts[1])
    return _is_hex_or_head(rev)

def judge_commit(rules, commit):
    am = str(commit.get("author_mail", "")).lower()
    cm = str(commit.get("committer_mail", "")).lower()
    if am not in rules["people"] and cm not in rules["people"]:
        return ""
    body = str(commit.get("body", ""))
    for line in body.split("\n"):
        low = line.lower()
        for m in rules["markers"]:
            if m in low:
                return line.strip()
    return ""

def check_commits(project, rev, rules_text = DEFAULT_RULES):
    if not project or not valid_git_rev(rev):
        return err("bad_revision", "commit guard requires bound project and commit or range", "pass HEAD or <hex>..<hex>")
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
    if approved_targets == None or len(approved_targets) == 0:
        return ok_res()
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
    _assert(not valid_git_rev("--upload-pack=evil") and not valid_git_rev("main..dev"), "unsafe git flags/names refused")
    host_edges_seed_commits("nexus", [
        {"sha": "1111111", "author_mail": "emma@mas-bandwidth.com", "committer_mail": "emma@mas-bandwidth.com", "body": "Co-Authored-By: Claude"},
        {"sha": "2222222", "author_mail": "glenn@mas-bandwidth.com", "committer_mail": "glenn@mas-bandwidth.com", "body": "clean fix"},
        {"sha": "3333333", "author_mail": "glenn@mas-bandwidth.com", "committer_mail": "glenn@mas-bandwidth.com", "body": "oops Co-Authored-By: AI"},
    ])
    chk = check_commits("nexus", "HEAD")
    _assert(chk["ok"] and not chk["passed"] and chk["refused"] == ["3333333"], "guarded person AI marker flagged; non-guarded AI allowed")

    dig_ok = verify_approved_targets({"b1": "abc"}, {"b1": "abc", "m5": "def"})
    dig_bad = verify_approved_targets({"b1": "old"}, {"b1": "new"})
    _assert(dig_ok["ok"] and not dig_bad["ok"] and dig_bad["code"] == "inventory_changed", "approved digest check catches stale inventory")
    return True
