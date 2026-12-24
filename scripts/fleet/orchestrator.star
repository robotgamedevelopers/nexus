"""Game Layer S6: Fleet Orchestration (retiring Go nova-fleet wrapper)."""

__exports__ = ("api_read_verb", "api_apply", "api_status", "api_cancel", "api_teardown", "api_set_guard_people")

load("records.star", "api_list", "api_show", "api_write", "err", "ok_res")
load("inventory.star", "query_inventory", "targets")
load("rented.star", "report_rented")
load("guards.star", "check_commits", "set_guard_people", "verify_approved_targets")

READ_VERBS = ["plays", "show", "check", "plan", "rented", "targets", "help"]
WRITE_VERBS = ["apply", "up", "cancel", "teardown", "commit-guard"]
PLAYBOOK_PROFILES = [
    "up", "join", "services", "tailscale", "sdk-toolchain", "github-runners",
    "windows-runners", "postgres", "redis", "push-guard", "secrets-refresh",
    "health", "audit", "ci-rules",
]

def _is_job_id(s):
    if not s or len(s) > 64 or not s[0].isalnum():
        return False
    for ch in s.elems():
        if not (ch.isalnum() or ch in ["_", "-"]):
            return False
    return True

def api_read_verb(verb, args = None):
    if args == None:
        args = {}
    if verb == "help":
        return ok_res({"read_verbs": READ_VERBS, "write_verbs": WRITE_VERBS, "plays": PLAYBOOK_PROFILES})
    if verb == "plays":
        return ok_res({"plays": PLAYBOOK_PROFILES})
    machines = api_list("machine")["items"]
    services = api_list("service")["items"]
    rented = api_list("rented")["items"]
    if verb == "show":
        if args.get("host", ""):
            return query_inventory(machines, services, host = args["host"])
        return query_inventory(machines, services, mode = "summary")
    if verb == "targets":
        return targets(machines, services)
    if verb == "check" or verb == "plan":
        inv_res = targets(machines, services)
        if not inv_res["ok"]:
            return inv_res
        guard_res = {"ok": True, "passed": True, "checked": 0, "refused": []}
        if args.get("project", ""):
            guard_res = check_commits(args["project"], args.get("rev", "HEAD"))
        return ok_res({"plan": True, "targets": inv_res["targets"], "commit_guard": guard_res})
    if verb == "rented":
        return report_rented(rented, host_clock_now(), args.get("volumes", []))
    return err("unknown_verb", "unknown fleet read verb '" + verb + "'", "use one of " + ",".join(READ_VERBS))

def _require_play_auth(actor, profile):
    if host_has_grant(actor, "fleet.run"):
        return ok_res()
    if host_has_grant(actor, "fleet." + profile + "." + profile):
        return ok_res()
    return err("forbidden", actor + " lacks capability 'fleet.run'", "grant fleet.run or admin")

def _resolve_orch_caller(req):
    if type(req) != "dict":
        return {"ok": False, "err": err("bad_request", "request must be dict", "pass dict")}
    tc = host_caller()
    if not tc or not tc.strip():
        return {"ok": False, "err": err("forbidden", "missing authenticated transport caller", "call over authenticated RPC")}
    given = req.get("actor", "")
    if type(given) != "string":
        return {"ok": False, "err": err("bad_request", "actor must be string", "omit actor or match transport caller")}
    if given != "" and given != tc:
        return {"ok": False, "err": err("forbidden", "payload actor '" + given + "' does not match transport caller '" + tc + "'", "omit actor or match transport caller")}
    return {"ok": True, "actor": tc}

def api_apply(req):
    rc = _resolve_orch_caller(req)
    if not rc["ok"]:
        return rc["err"]
    actor = rc["actor"]
    profile = req.get("profile", "")
    run_id = req.get("run_id", "")
    dry_run = bool(req.get("dry_run", False))
    approved = req.get("approved_targets", None)
    project = req.get("project", "")
    rev = req.get("rev", "HEAD")

    if not _is_job_id(actor) or not _is_job_id(run_id) or profile not in PLAYBOOK_PROFILES:
        return err("bad_apply", "supply valid actor, run_id, and play profile", "choose play from " + ",".join(PLAYBOOK_PROFILES))

    auth = _require_play_auth(actor, profile)
    if not auth["ok"]:
        return auth

    fault = host_fault_mode()
    if project and fault != "unapprovedapply":
        chk = check_commits(project, rev)
        if not chk["ok"]:
            return chk
        if not chk["passed"]:
            return err("commit_guard_failed", "commit guard refused commits: " + ",".join(chk["refused"]), "remove AI markers before fleet apply")

    machines = api_list("machine")["items"]
    services = api_list("service")["items"]
    tgt = targets(machines, services)
    if not tgt["ok"]:
        return tgt

    if fault != "unapprovedapply":
        app_res = verify_approved_targets(approved, tgt["targets"])
        if not app_res["ok"]:
            return app_res

    existing = host_edges_plays_status(run_id)
    if existing != None and fault != "duplicaterunid":
        return ok_res({"run": existing, "reused": True, "dry_run": dry_run})

    if dry_run:
        return ok_res({"dry_run": True, "reused": False, "profile": profile, "targets": tgt["targets"]})

    run = host_edges_plays_start(run_id, profile, actor)
    return ok_res({"run": run, "reused": False, "dry_run": False})

def api_set_guard_people(req):
    """{"people": [<address>, ...], "reason": <line>, "dry_run": <bool>}: the addresses the commit guard guards."""
    rc = _resolve_orch_caller(req)
    if not rc["ok"]:
        return rc["err"]
    reason = req.get("reason", "")
    if type(reason) != "string" or "\r" in reason or "\n" in reason:
        return err("bad_reason", "reason must be single-line text", "remove line breaks")
    dry_run = req.get("dry_run", False)
    if type(dry_run) != "bool":
        return err("bad_request", "dry_run must be true or false", "pass a bool")
    return set_guard_people(rc["actor"], req.get("people", None), reason, dry_run)

def api_status(run_id):
    r = host_edges_plays_status(run_id)
    if r == None:
        return err("unknown_run", "unknown fleet run '" + run_id + "'", "start run with apply first")
    return ok_res({"run": r})

def api_cancel(req):
    rc = _resolve_orch_caller(req)
    if not rc["ok"]:
        return rc["err"]
    actor = rc["actor"]
    run_id = req.get("run_id", "")
    auth = _require_play_auth(actor, "cancel")
    if not auth["ok"]:
        return auth
    r = host_edges_plays_status(run_id)
    if r == None:
        return err("unknown_run", "unknown fleet run '" + run_id + "'", "check run_id")
    if r["state"] in ["finished", "cancelled", "failed"]:
        return ok_res({"run": r})
    upd = host_edges_plays_finish(run_id, "cancelled", -1)
    return ok_res({"run": upd})

def api_finish(req):
    # Recording a play's end is as guarded as cancelling it: the caller is the transport's, with the play grant.
    rc = _resolve_orch_caller(req)
    if not rc["ok"]:
        return rc["err"]
    auth = _require_play_auth(rc["actor"], "finish")
    if not auth["ok"]:
        return auth
    run_id = req.get("run_id", "")
    code = int(req.get("exit_code", 0))
    state = "finished" if code == 0 else "failed"
    upd = host_edges_plays_finish(run_id, state, code)
    return ok_res({"run": upd})

def api_teardown(req):
    rc = _resolve_orch_caller(req)
    if not rc["ok"]:
        return rc["err"]
    actor = rc["actor"]
    name = req.get("name", "")
    reason = req.get("reason", "teardown rented machine")
    dry_run = bool(req.get("dry_run", False))
    auth = _require_play_auth(actor, "teardown")
    if not auth["ok"]:
        return auth
    cur_res = api_show("rented", name)
    if not cur_res["ok"]:
        return cur_res
    if dry_run:
        return ok_res({"dry_run": True, "name": name, "would_clear": ["provider_id", "spot_request"]})
    # Clear billing handles cleanly and remove rented record atomically in A2!
    if not host_has_grant(actor, "registry.rented.set") and not host_has_grant(actor, "admin"):
        return err("forbidden", actor + " lacks registry.rented.set for teardown", "grant registry.rented.set or admin")
    clr = api_write({"actor": actor, "kind": "rented", "op": "set", "name": name, "reason": reason,
                     "fields": {"provider_id": "", "spot_request": ""}})
    if not clr["ok"]:
        return clr
    rm = api_write({"actor": actor, "kind": "rented", "op": "remove", "name": name, "reason": reason})
    return rm

def walk_current_targets():
    machines = api_list("machine")["items"]
    services = api_list("service")["items"]
    res = targets(machines, services)
    return res["targets"] if res["ok"] else {}

def _assert(cond, msg):
    if not cond:
        fail(msg)

def test_orchestrator():
    host_store_reset()
    host_grants_set("admin", ["admin"])
    host_grants_set("worker", [])

    # Read verbs open to every AI
    _assert(api_read_verb("plays")["ok"] and "up" in api_read_verb("plays")["plays"], "plays list readable")
    host_caller_set("admin")
    _assert(api_write({"actor": "admin", "kind": "machine", "op": "add", "name": "b1", "reason": "seed", "fields": {"user": "glenn", "address": "10.0.0.1"}})["ok"], "seed b1")

    tgt = api_read_verb("targets")["targets"]
    # Non-admin refused on apply & cancel (including spoofed actor="admin")
    host_caller_set("worker")
    no_auth = api_apply({"actor": "worker", "profile": "up", "run_id": "run-1", "approved_targets": tgt})
    _assert(not no_auth["ok"] and no_auth["code"] == "forbidden", "worker apply refused")
    spoof_apply = api_apply({"actor": "admin", "profile": "up", "run_id": "run-1", "approved_targets": tgt})
    _assert(not spoof_apply["ok"] and spoof_apply["code"] == "forbidden", "worker spoofing admin refused")

    # Dry run validates without starting run
    host_caller_set("admin")
    dry = api_apply({"actor": "admin", "profile": "up", "run_id": "run-dry", "approved_targets": tgt, "dry_run": True})
    _assert(dry["ok"] and dry["dry_run"] and not api_status("run-dry")["ok"], "dry_run leaves no run state")

    # Stale approved digest refused
    stale = api_apply({"actor": "admin", "profile": "up", "run_id": "run-stale", "approved_targets": {"b1": "0" * 64}})
    _assert(not stale["ok"] and stale["code"] == "inventory_changed", "stale target digest refused")

    # Commit-guard refusal before apply. With no owner configured the guard refuses by name, even with no commits.
    host_edges_seed_commits("nexus", [])
    unconfigured = api_apply({"actor": "admin", "profile": "up", "run_id": "run-u", "approved_targets": tgt, "project": "nexus", "rev": "HEAD"})
    _assert(not unconfigured["ok"] and unconfigured["code"] == "no_guarded_person" and not api_status("run-u")["ok"], "no configured owner: apply refused, no run")
    # The record is written by the verb: refused without the capability, to a spoofed actor, and for a list that would
    # turn the guard off; a dry run writes nothing.
    host_caller_set("worker")
    _assert(api_set_guard_people({"people": ["person@example.com"]})["code"] == "forbidden", "worker may not set guarded people")
    _assert(api_set_guard_people({"actor": "admin", "people": ["person@example.com"]})["code"] == "forbidden", "spoofed actor may not set guarded people")
    host_caller_set("admin")
    _assert(api_set_guard_people({"people": []})["code"] == "no_guarded_person", "an empty list is refused")
    _assert(api_set_guard_people({"people": ["Person <person@example.com>"]})["code"] == "bad_rules", "a malformed address is refused")
    for hidden in ["person@example.com\x00", "per\u200bson@example.com"]:
        _assert(api_set_guard_people({"people": [hidden]})["code"] == "bad_rules", "an address with an invisible character is refused")
    _assert(api_set_guard_people({"people": ["person@example.com"], "dry_run": True})["ok"], "dry run answers")
    _assert(api_read_verb("plan", {"project": "nexus"})["commit_guard"]["code"] == "no_guarded_person", "refused and dry calls wrote nothing")
    _assert(api_set_guard_people({"people": ["Person@Example.com"], "reason": "init"})["people"] == ["person@example.com"], "admin sets guarded people")
    _assert(api_set_guard_people({"people": ["person@example.com"]})["changed"] == "none", "the same people again changes nothing")
    host_edges_seed_commits("nexus", [{"sha": "dead123", "author_mail": "person@example.com", "committer_mail": "person@example.com", "body": "Co-Authored-By: AI"}])
    guarded = api_apply({"actor": "admin", "profile": "up", "run_id": "run-g", "approved_targets": tgt, "project": "nexus", "rev": "HEAD"})
    _assert(not guarded["ok"] and guarded["code"] == "commit_guard_failed", "commit-guard blocks fleet apply")
    # Rules in the request are not read: a caller cannot name a guarded person of its own to slip past the guard.
    spoof_rules = api_apply({"actor": "admin", "profile": "up", "run_id": "run-r", "approved_targets": tgt, "project": "nexus", "rev": "HEAD",
                             "rules": "person nobody@example.com\nmarker co-authored-by:\n"})
    _assert(not spoof_rules["ok"] and spoof_rules["code"] == "commit_guard_failed", "request rules ignored")

    # Clean apply + idempotent retry with same runId
    host_edges_seed_commits("nexus", [])
    r1 = api_apply({"actor": "admin", "profile": "up", "run_id": "run-1", "approved_targets": tgt, "project": "nexus", "rev": "HEAD"})
    _assert(r1["ok"] and not r1["reused"] and r1["run"]["state"] == "active", "clean apply starts run")
    r1_dup = api_apply({"actor": "admin", "profile": "up", "run_id": "run-1", "approved_targets": tgt, "project": "nexus", "rev": "HEAD"})
    _assert(r1_dup["ok"] and r1_dup["reused"], "duplicate runId safely returns existing run")
    _assert(api_cancel({"actor": "admin", "run_id": "run-1"})["run"]["state"] == "cancelled", "cancel marks cancelled")

    # Finishing a run is refused without the play grant, and to a payload actor that is not the caller
    r2 = api_apply({"actor": "admin", "profile": "up", "run_id": "run-2", "approved_targets": tgt, "project": "nexus", "rev": "HEAD"})
    _assert(r2["ok"] and r2["run"]["state"] == "active", "second run starts")
    host_caller_set("worker")
    worker_finish = api_finish({"actor": "worker", "run_id": "run-2", "exit_code": 0})
    _assert(not worker_finish["ok"] and worker_finish["code"] == "forbidden", "worker finish refused")
    spoof_finish = api_finish({"actor": "admin", "run_id": "run-2", "exit_code": 0})
    _assert(not spoof_finish["ok"] and spoof_finish["code"] == "forbidden", "worker spoofing admin finish refused")
    _assert(api_status("run-2")["run"]["state"] == "active", "refused finish leaves the run active")
    host_caller_set("")
    no_caller = api_finish({"run_id": "run-2", "exit_code": 0})
    _assert(not no_caller["ok"] and no_caller["code"] == "forbidden", "finish without a transport caller refused")
    host_caller_set("admin")
    done = api_finish({"actor": "admin", "run_id": "run-2", "exit_code": 0})
    _assert(done["ok"] and done["run"]["state"] == "finished", "admin finish marks finished")

    # Rented teardown workflow clears handles and removes record cleanly
    _assert(api_write({"actor": "admin", "kind": "rented", "op": "add", "name": "box-tmp", "reason": "rent",
                       "fields": {"provider": "latitude", "provider_id": "lat-99", "price": "1.20", "price_from": "provider",
                                  "purpose": "test", "rented_by": "emma", "rented_at": "2026-12-06T00:00:00Z"}})["ok"], "add rented box")
    _assert(api_teardown({"actor": "admin", "name": "box-tmp"})["ok"], "teardown succeeds")
    _assert(not api_show("rented", "box-tmp")["ok"], "teardown removed rented row")
    return True
