"""Game Layer S6: Fleet Guards (commit-guard & approved target digest validation)."""

load("records.star", "err", "ok_res")

# The markers an AI's commit carries. They name no one; the people they guard come from config.
GUARD_MARKERS = ["co-authored-by:", "generated with"]

# The commit guard's config record: fleet store kind "commit_guard", name "owner", value {"people": [<email>, ...]},
# written by orchestrator.star api_set_guard_people (capability registry.commit_guard.set, or admin):
# the owner's own commit addresses. There is no built-in address: with no record, or one naming nobody, the guard
# refuses with "no_guarded_person" and nothing it guards runs.
GUARD_CONFIG_KIND = "commit_guard"
GUARD_CONFIG_NAME = "owner"

def guard_rules_text(people):
    if type(people) != "list":
        return None
    lines = []
    for p in people:
        # A bare address, folded as a commit's is: one in any other form would never match, and the guard would pass all.
        if type(p) != "string":
            return None
        addr = _normalize_email(p)
        if addr.count("@") != 1 or addr.startswith("@") or addr.endswith("@"):
            return None
        # Printable ASCII only: a NUL or an invisible character would be stored and never match.
        for ch in addr.elems():
            if ch <= " " or ch > "~" or ch in ("<", ">", ","):
                return None
        lines.append("person " + addr)
    for m in GUARD_MARKERS:
        lines.append("marker " + m)
    return "\n".join(lines) + "\n"

def configured_guard_rules():
    row = host_store_get(GUARD_CONFIG_KIND, GUARD_CONFIG_NAME)
    people = row.get("people", None) if type(row) == "dict" else None
    if type(people) != "list" or len(people) == 0:
        return None, err("no_guarded_person", "no owner address is configured for the commit guard", "set them with orchestrator.star api_set_guard_people")
    text = guard_rules_text(people)
    if text == None:
        return None, err("bad_rules", "the commit_guard owner record's people must be addresses", "set people to a list of addresses")
    return text, ok_res()

def set_guard_people(actor, people, reason, dry_run):
    """Writes the commit guard's record: who it guards. An empty or malformed list is refused. Whoever holds the
    capability decides whom the guard sees; each change is in the history, with the people it replaced."""
    if type(people) != "list" or len(people) == 0:
        return err("no_guarded_person", "people must be a list of at least one address", "pass the owner's own commit addresses")
    if guard_rules_text(people) == None:
        return err("bad_rules", "people must be bare addresses", "set people to a list of addresses")
    grant = "registry." + GUARD_CONFIG_KIND + ".set"
    if not host_has_grant(actor, grant):
        return err("forbidden", actor + " lacks capability '" + grant + "'", "grant " + grant + " or use admin")
    unique = {_normalize_email(p): True for p in people}
    after = {"people": sorted(unique.keys())}
    if host_store_get(GUARD_CONFIG_KIND, GUARD_CONFIG_NAME) == after:
        return ok_res({"changed": "none", "people": after["people"], "dry_run": dry_run})
    res = host_store_commit([{"op": "set", "kind": GUARD_CONFIG_KIND, "name": GUARD_CONFIG_NAME, "after": after}], actor, reason, dry_run)
    return ok_res({"rev": res["rev"], "people": after["people"], "dry_run": dry_run})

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

def check_commits(project, rev):
    if not valid_project_name(project) or not valid_git_rev(rev):
        return err("bad_revision", "commit guard requires safe project and commit or range", "pass HEAD or <hex>..<hex>")
    rules_text, cst = configured_guard_rules()
    if not cst["ok"]:
        return cst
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
    if type(approved_targets) != "dict" or type(live_targets) != "dict":
        return err("inventory_changed", "approved_targets and live_targets must be dicts", "re-read fleet targets")
    for host, digest in approved_targets.items():
        if host not in live_targets:
            return err("inventory_changed", "approved host '" + host + "' is no longer in inventory", "re-read fleet targets and re-approve")
        if live_targets[host] != digest:
            return err("inventory_changed", "approved inventory digest mismatch on '" + host + "'", "re-read fleet targets and re-approve")
    return ok_res()

def walk_seed_guard(project, commits):
    host_edges_seed_commits(project, commits)
    return True

def walk_seed_guard_people(people):
    host_store_commit([{"op": "set", "kind": GUARD_CONFIG_KIND, "name": GUARD_CONFIG_NAME, "after": {"people": people}}], "walk", "seed commit guard owner", False)
    return True

def _assert(cond, msg):
    if not cond:
        fail(msg)

def test_guards():
    _assert(valid_git_rev("HEAD") and valid_git_rev("abcdef1..HEAD"), "valid git revisions accepted")
    _assert(not valid_git_rev("--upload-pack=evil") and not valid_git_rev("main..dev") and not valid_git_rev("abcdef1...1234567") and not valid_git_rev(None), "unsafe git flags/names refused")
    _assert(not check_commits("--git-dir=/evil", "HEAD")["ok"] and not check_commits("../escape", "HEAD")["ok"], "unsafe project names refused")
    commits = [
        {"sha": "1111111", "author_mail": "ai@example.com", "committer_mail": "ai@example.com", "body": "Co-Authored-By: Claude"},
        {"sha": "2222222", "author_mail": "person@example.com", "committer_mail": "person@example.com", "body": "clean fix"},
        {"sha": "3333333", "author_mail": " <Person@Example.com> ", "committer_mail": "person@example.com", "body": "oops\r\nCo-Authored-By:\tAI"},
    ]

    # No owner configured: the guard refuses by name, never passes, and no built-in address stands in.
    host_store_reset()
    host_edges_seed_commits("nexus", commits)
    none = check_commits("nexus", "HEAD")
    _assert(not none["ok"] and none["code"] == "no_guarded_person", "no configured owner: commit guard refuses")
    walk_seed_guard_people([])
    empty = check_commits("nexus", "HEAD")
    _assert(not empty["ok"] and empty["code"] == "no_guarded_person", "an owner record naming nobody: commit guard refuses")
    walk_seed_guard_people(["two words"])
    bad = check_commits("nexus", "HEAD")
    _assert(not bad["ok"] and bad["code"] == "bad_rules", "an owner record with a malformed address: commit guard refuses")

    for wrong in ["Person <person@example.com>", "person", "person@example.com,x@example.com", "@example.com"]:
        walk_seed_guard_people(["person@example.com", wrong])
        refused = check_commits("nexus", "HEAD")
        _assert(not refused["ok"] and refused["code"] == "bad_rules", "a configured person that is not a bare address: commit guard refuses")
    walk_seed_guard_people([" <Person@Example.com> "])
    bracketed = check_commits("nexus", "HEAD")
    _assert(bracketed["ok"] and bracketed["refused"] == ["3333333"], "a configured address in angle brackets guards that address")

    # The configured owner is the guarded person; another configured address guards only that address.
    walk_seed_guard_people(["person@example.com"])
    chk = check_commits("nexus", "HEAD")
    _assert(chk["ok"] and not chk["passed"] and chk["refused"] == ["3333333"], "guarded person AI marker (including angle brackets & CRLF/tab) flagged; non-guarded AI allowed")
    walk_seed_guard_people(["other@example.com"])
    other = check_commits("nexus", "HEAD")
    _assert(other["ok"] and other["passed"] and other["checked"] == 3, "only the configured owner is guarded")
    host_store_reset()

    dig_ok = verify_approved_targets({"b1": "abc"}, {"b1": "abc", "m5": "def"})
    dig_bad = verify_approved_targets({"b1": "old"}, {"b1": "new"})
    _assert(dig_ok["ok"] and not dig_bad["ok"] and dig_bad["code"] == "inventory_changed", "approved digest check catches stale inventory")
    return True
