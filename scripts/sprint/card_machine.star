"""Scripting Layer S7: Multi-record ACID CAS Sprint Card Machine."""

load(
    "scripts/sprint/schema.star",
    "ACTIVE_CARD_STATES",
    "KEY_CARD",
    "KEY_CONSUMER",
    "KEY_JUDGE",
    "KEY_META",
    "KEY_ROW",
    "KEY_STREAM",
    "TERMINAL_CARD_STATES",
    "all_paths_in_scope",
    "extract_report_fields",
    "is_full_sha",
    "new_card",
    "new_consumer",
    "new_judgement",
    "new_meta",
    "new_row",
    "new_stream",
    "validate_commit_identity",
    "validate_slug",
)
load("scripts/sprint/default.star", "DEFAULT_POLICY")

def _fail(code, why):
    return {"ok": False, "code": code, "why": why}

def _tx_cas(build_fn, max_tries = 5):
    for _ in range(max_tries):
        res = build_fn()
        if not res["ok"]:
            return res
        cas = store_cas_tx(res["expected"], res["writes"])
        if cas["ok"]:
            return {"ok": True, "value": res.get("result", {}), "versions": cas["versions"]}
    return _fail("cas_conflict", "concurrent write conflict after " + str(max_tries) + " tries")

def _get_meta_or_init():
    rec = store_get(KEY_META)
    if rec["exists"]:
        return rec["version"], dict(rec["value"])
    return 0, new_meta()

def _all_records(prefix):
    return store_prefix(prefix)

def stream_active_count(stream_name):
    n = 0
    for item in _all_records(KEY_CARD):
        c = item["value"]
        if c["stream"] == stream_name and c["state"] in ACTIVE_CARD_STATES:
            n += 1
    return n

def stream_failed_count(stream_name):
    n = 0
    for item in _all_records(KEY_CARD):
        c = item["value"]
        if c["stream"] == stream_name and c["state"] == "failed":
            n += 1
    return n

def _bound_caller(given = ""):
    tc = host_caller()
    if not tc or not tc.strip():
        return {"ok": False, "err": _fail("refused", "missing authenticated transport caller")}
    if given != "" and given != tc:
        return {"ok": False, "err": _fail("refused", "caller '" + str(given) + "' does not match transport caller '" + tc + "'")}
    return {"ok": True, "caller": tc}

def _require_coord_grant(actor):
    if not host_has_grant(actor, "sprint.coordinate"):
        return _fail("forbidden", actor + " lacks capability 'sprint.coordinate'")
    return {"ok": True}

def _require_coordinator(actor):
    gchk = _require_coord_grant(actor)
    if not gchk["ok"]:
        return gchk
    row = store_get(KEY_ROW + actor)
    if not row["exists"] or row["value"]["role"] != "coordinator" or row["value"]["session"] == "":
        return _fail("not_coordinator", actor + " is not an active coordinator")
    return {"ok": True, "version": row["version"], "row": dict(row["value"])}

def set_identity(name, email, reason = "set sprint identity"):
    bc = _bound_caller()
    if not bc["ok"]:
        return bc["err"]
    gchk = _require_coord_grant(bc["caller"])
    if not gchk["ok"]:
        return gchk
    if not reason.strip():
        return _fail("missing_reason", "--reason is required")
    chk = validate_commit_identity(name, email)
    if not chk["ok"]:
        return _fail("invalid_identity", chk["why"])
    def _build():
        ver, meta = _get_meta_or_init()
        meta["identity"] = {"name": chk["name"], "email": chk["email"]}
        return {"ok": True, "expected": {KEY_META: ver}, "writes": {KEY_META: meta}, "result": meta["identity"]}
    return _tx_cas(_build)

def add_stream(stream_name, repo, base = "main", base_sha = "", mode = "auto", forge = "github", land = "main", gates = []):
    bc = _bound_caller()
    if not bc["ok"]:
        return bc["err"]
    gchk = _require_coord_grant(bc["caller"])
    if not gchk["ok"]:
        return gchk
    if not validate_slug(stream_name):
        return _fail("bad_stream", "invalid stream name: " + str(stream_name))
    if not repo.strip():
        return _fail("bad_repo", "repo is required")
    if mode not in ["auto", "group", "hand"]:
        return _fail("bad_mode", "mode must be auto|group|hand")
    if forge not in ["github", "none"]:
        return _fail("bad_forge", "forge must be github|none")
    if land not in ["main", "base"]:
        return _fail("bad_land", "land must be main|base")
    for g in gates:
        if type(g) != "string" or not g.strip():
            return _fail("bad_gate", "every --gate must be a non-empty single command")
    eff_sha = base_sha if base_sha else edges_base_sha(stream_name)
    if not is_full_sha(eff_sha):
        return _fail("missing_base_sha", "stream base branch SHA must be 40 lowercase hex chars")

    def _build():
        rec = store_get(KEY_STREAM + stream_name)
        if rec["exists"]:
            return _fail("stream_exists", "stream '" + stream_name + "' already exists")
        st = new_stream(stream_name, repo, base, eff_sha, mode, forge, land, gates)
        return {"ok": True, "expected": {KEY_STREAM + stream_name: 0}, "writes": {KEY_STREAM + stream_name: st}, "result": st}
    return _tx_cas(_build)

def add_card(stream_name, card_id, paths, done_when, needs = [], tier = "pro", priority = 50, kind = "producer", reviews_required = 1):
    bc = _bound_caller()
    if not bc["ok"]:
        return bc["err"]
    gchk = _require_coord_grant(bc["caller"])
    if not gchk["ok"]:
        return gchk
    if not validate_slug(card_id):
        return _fail("bad_card_id", "invalid card id")
    if kind not in ["producer", "sentinel"]:
        return _fail("bad_kind", "kind must be producer|sentinel")
    if kind == "producer":
        if len(paths) == 0:
            return _fail("missing_paths", "CARD-CONTRACT requires non-empty PATHS:")
        for p in paths:
            if ".." in p or not p.strip():
                return _fail("bad_path", "invalid PATHS entry: " + str(p))
        if len(done_when) == 0:
            return _fail("missing_done_when", "CARD-CONTRACT requires non-empty DONE-WHEN")
        for dw in done_when:
            if type(dw) != "string" or not dw.strip():
                return _fail("bad_done_when", "DONE-WHEN command must be non-empty")

    def _build():
        st_rec = store_get(KEY_STREAM + stream_name)
        if not st_rec["exists"]:
            return _fail("unknown_stream", "unknown stream '" + stream_name + "'")
        existing = store_get(KEY_CARD + card_id)
        if existing["exists"]:
            return _fail("card_exists", "card '" + card_id + "' already exists")

        all_cards = {}
        for item in _all_records(KEY_CARD):
            all_cards[item["value"]["id"]] = item["value"]

        if card_id in needs:
            return _fail("self_need", "card cannot depend on itself")
        all_needs_landed = True
        for nid in needs:
            if nid not in all_cards:
                return _fail("unknown_need", "unknown dependency card '" + nid + "'")
            if all_cards[nid]["state"] != "landed":
                all_needs_landed = False

        # Iterative cycle check (bounded, zero recursion).
        frontier = list(needs)
        visited = {}
        for _ in range(len(all_cards) + 2):
            if not frontier:
                break
            cur = frontier.pop(0)
            if cur == card_id:
                return _fail("dependency_cycle", "cycle detected via " + cur)
            if cur in visited:
                continue
            visited[cur] = True
            dep = all_cards.get(cur)
            if dep:
                for nxt in dep.get("needs", []):
                    frontier.append(nxt)

        base_sha = st_rec["value"]["base_sha"]
        card = new_card(card_id, stream_name, paths, done_when, needs, tier, priority, kind, base_sha, reviews_required)
        if kind == "sentinel" and all_needs_landed:
            card["state"] = "landed"
            card["read_ok"] = True
            card["gate_ok"] = True
            card["paths_ok"] = True
        elif all_needs_landed:
            card["state"] = "queued"
        else:
            card["state"] = "waiting"

        return {"ok": True, "expected": {KEY_CARD + card_id: 0}, "writes": {KEY_CARD + card_id: card}, "result": card}
    return _tx_cas(_build)

def hook_seat(seat, role, session_id = "", kind = "ai", tiers = ["pro"], take_over = False):
    # held is server-owned: hook never takes held from the request; an existing row keeps its hold.
    bc = _bound_caller(seat)
    if not bc["ok"]:
        return bc["err"]
    seat = bc["caller"]
    if not validate_slug(seat):
        return _fail("bad_seat", "invalid seat name")
    if role not in ["worker", "reader", "coordinator"]:
        return _fail("bad_role", "role must be worker|reader|coordinator")
    if type(kind) != "string" or kind not in ["ai", "human", "bench"]:
        return _fail("bad_kind", "kind must be ai|human|bench")
    is_coord = host_has_grant(seat, "sprint.coordinate")
    if kind != "ai" and not is_coord:
        return _fail("refused", "non-ai seat kind requires sprint.coordinate")
    if type(tiers) != "list" or len(tiers) == 0:
        return _fail("bad_tiers", "tiers must be a non-empty list of tier names")
    for t in tiers:
        if not validate_slug(t):
            return _fail("bad_tiers", "invalid tier name")
    if role == "coordinator":
        gchk = _require_coord_grant(seat)
        if not gchk["ok"]:
            return gchk
    live_sess = session_id if session_id else bus_who(seat)
    if not live_sess:
        return _fail("not_on_bus", "not on the bus: start bus hook for " + seat + " first")

    def _build():
        meta_ver, meta = _get_meta_or_init()
        if role in ["worker", "reader"] and not meta["identity"]["email"]:
            return _fail("missing_identity", "coordinator must run identity first")
        rec = store_get(KEY_ROW + seat)
        expected = {KEY_META: meta_ver}
        writes = {}
        if rec["exists"]:
            row = dict(rec["value"])
            if not is_coord:
                if kind != row.get("kind", "ai"):
                    return _fail("refused", "changing seat kind requires sprint.coordinate")
                if list(tiers) != list(row.get("tiers", ["pro"])):
                    return _fail("refused", "changing seat tiers requires sprint.coordinate")
            expected[KEY_ROW + seat] = rec["version"]
            if row["role"] != "none" and row["role"] != role and row["session"] != "":
                return _fail("role_conflict", "already hooked as " + row["role"] + "; unhook first")
            if row["role"] == role and row["session"] == live_sess:
                return _fail("already_hooked", seat + " is already hooked in role " + role + " on current session")
        else:
            if not is_coord and list(tiers) != ["pro"]:
                return _fail("refused", "custom seat tiers require sprint.coordinate")
            row = new_row(seat, role, kind, tiers, live_sess, False)
            expected[KEY_ROW + seat] = 0

        if role == "coordinator":
            for item in _all_records(KEY_ROW):
                other = item["value"]
                if other["name"] != seat and other["role"] == "coordinator" and other["session"] != "":
                    if not take_over:
                        return _fail("second_coordinator", "coordinator seat already held by " + other["name"])
                    o_copy = dict(other)
                    o_copy["role"] = "none"
                    o_copy["session"] = ""
                    expected[item["key"]] = item["version"]
                    writes[item["key"]] = o_copy
            meta["coordinator"] = seat
            writes[KEY_META] = meta

        row["role"] = role
        row["kind"] = kind
        row["tiers"] = list(tiers)
        row["session"] = live_sess
        row["online"] = True
        if role == "coordinator" and not rec["exists"]:
            row["held"] = DEFAULT_POLICY["coordinator_default_held"]
        writes[KEY_ROW + seat] = row
        return {"ok": True, "expected": expected, "writes": writes, "result": row}
    return _tx_cas(_build)

def rehook_seat(seat, new_session_id, now_ms = 0):
    bc = _bound_caller(seat)
    if not bc["ok"]:
        return bc["err"]
    seat = bc["caller"]
    if not new_session_id:
        return _fail("missing_session", "new_session_id required")
    def _build():
        rec = store_get(KEY_ROW + seat)
        if not rec["exists"]:
            return _fail("rehook_none", "REHOOK NONE " + seat + ": no sprint row")
        row = dict(rec["value"])
        if row["role"] not in ["worker", "reader", "coordinator"]:
            return _fail("rehook_none", "REHOOK NONE " + seat + ": not hooked in to the sprint")
        if row["session"] == "":
            return _fail("rehook_unhooked", "REHOOK NONE " + seat + ": unhooked (role " + row["role"] + " kept, no session)")
        if row["session"] == new_session_id:
            return _fail("rehook_current", "REHOOK REFUSED " + seat + ": already current on bus hook")
        row["session"] = new_session_id
        row["online"] = True
        row["last_seen_ms"] = now_ms
        # Preserves role, held, and hand across server/bus hook restart!
        return {"ok": True, "expected": {KEY_ROW + seat: rec["version"]}, "writes": {KEY_ROW + seat: row}, "result": row}
    return _tx_cas(_build)

def _return_hand_into(row, expected, writes):
    returned_ids = []
    for cid in list(row["hand"]):
        c_rec = store_get(KEY_CONSUMER + cid)
        if not c_rec["exists"]:
            continue
        cons = dict(c_rec["value"])
        if cons["state"] not in ["dealt", "taken"]:
            continue
        expected[KEY_CONSUMER + cid] = c_rec["version"]
        cons["state"] = "returned"
        writes[KEY_CONSUMER + cid] = cons

        p_rec = store_get(KEY_CARD + cons["card_id"])
        if p_rec["exists"]:
            p = dict(p_rec["value"])
            if p["id"] not in [x["id"] for x in returned_ids]:
                returned_ids.append({"id": cons["card_id"], "consumer": cid})
            if cons["kind"] == "work" and p["state"] == "working" and p["owner_seat"] == row["name"]:
                p["state"] = "queued"
                p["owner_seat"] = ""
                expected[KEY_CARD + p["id"]] = p_rec["version"]
                writes[KEY_CARD + p["id"]] = p
            elif cons["kind"] == "read" and p["state"] == "reading":
                expected[KEY_CARD + p["id"]] = p_rec["version"]
                writes[KEY_CARD + p["id"]] = p
    row["hand"] = []
    return returned_ids

def unhook_seat(actor, target_seat = ""):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    target = target_seat if target_seat else actor
    def _build():
        if target != actor:
            chk = _require_coordinator(actor)
            if not chk["ok"]:
                return chk
        rec = store_get(KEY_ROW + target)
        if not rec["exists"] or rec["value"]["role"] == "none" or rec["value"]["session"] == "":
            return _fail("not_hooked", target + " is not hooked")
        row = dict(rec["value"])
        expected = {KEY_ROW + target: rec["version"]}
        writes = {}
        returned = _return_hand_into(row, expected, writes)
        row["session"] = ""
        writes[KEY_ROW + target] = row
        return {"ok": True, "expected": expected, "writes": writes, "result": {"seat": target, "returned": returned}}
    return _tx_cas(_build)

def hold_target(actor, kind, target_id, reason):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    if not reason.strip():
        return _fail("missing_reason", "--reason is required")
    def _build():
        chk = _require_coordinator(actor)
        if not chk["ok"]:
            return chk
        if kind == "row":
            rec = store_get(KEY_ROW + target_id)
            if not rec["exists"]:
                return _fail("unknown_row", "unknown row " + target_id)
            row = dict(rec["value"])
            expected = {KEY_ROW + target_id: rec["version"]}
            writes = {}
            returned = _return_hand_into(row, expected, writes)
            row["held"] = True
            row["hold_reason"] = reason
            writes[KEY_ROW + target_id] = row
            return {"ok": True, "expected": expected, "writes": writes, "result": {"kind": "row", "target": target_id, "returned": returned}}
        if kind == "stream":
            rec = store_get(KEY_STREAM + target_id)
            if not rec["exists"]:
                return _fail("unknown_stream", "unknown stream " + target_id)
            st = dict(rec["value"])
            st["parked"] = True
            st["held"] = True
            return {"ok": True, "expected": {KEY_STREAM + target_id: rec["version"]}, "writes": {KEY_STREAM + target_id: st}, "result": st}
        if kind == "card":
            rec = store_get(KEY_CARD + target_id)
            if not rec["exists"]:
                return _fail("unknown_card", "unknown card " + target_id)
            card = dict(rec["value"])
            if card["state"] in TERMINAL_CARD_STATES:
                return _fail("final_card", "cannot hold terminal card " + target_id)
            expected = {KEY_CARD + target_id: rec["version"]}
            writes = {}
            # Withdraw active consumers on this card cleanly
            for item in _all_records(KEY_CONSUMER):
                cons = item["value"]
                if cons["card_id"] == target_id and cons["state"] in ["dealt", "taken"]:
                    c_copy = dict(cons)
                    c_copy["state"] = "returned"
                    expected[item["key"]] = item["version"]
                    writes[item["key"]] = c_copy
                    r_rec = store_get(KEY_ROW + cons["seat"])
                    if r_rec["exists"]:
                        rc = dict(r_rec["value"])
                        rc["hand"] = [x for x in rc["hand"] if x != cons["id"]]
                        expected[KEY_ROW + cons["seat"]] = r_rec["version"]
                        writes[KEY_ROW + cons["seat"]] = rc
            card["state"] = "held"
            card["owner_seat"] = ""
            card["hold_reason"] = reason
            writes[KEY_CARD + target_id] = card
            return {"ok": True, "expected": expected, "writes": writes, "result": card}
        return _fail("bad_kind", "hold kind must be row|stream|card")
    return _tx_cas(_build)

def unhold_target(actor, kind, target_id, reason):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    if not reason.strip():
        return _fail("missing_reason", "--reason is required")
    def _build():
        chk = _require_coordinator(actor)
        if not chk["ok"]:
            return chk
        if kind == "row":
            rec = store_get(KEY_ROW + target_id)
            if not rec["exists"]:
                return _fail("unknown_row", "unknown row " + target_id)
            row = dict(rec["value"])
            row["held"] = False
            row["hold_reason"] = ""
            return {"ok": True, "expected": {KEY_ROW + target_id: rec["version"]}, "writes": {KEY_ROW + target_id: row}, "result": row}
        if kind == "stream":
            rec = store_get(KEY_STREAM + target_id)
            if not rec["exists"]:
                return _fail("unknown_stream", "unknown stream " + target_id)
            st = dict(rec["value"])
            st["parked"] = False
            st["held"] = False
            return {"ok": True, "expected": {KEY_STREAM + target_id: rec["version"]}, "writes": {KEY_STREAM + target_id: st}, "result": st}
        if kind == "card":
            rec = store_get(KEY_CARD + target_id)
            if not rec["exists"]:
                return _fail("unknown_card", "unknown card " + target_id)
            card = dict(rec["value"])
            if card["state"] != "held":
                return _fail("not_held", "card " + target_id + " is not held")
            needs_ok = True
            for nid in card["needs"]:
                nr = store_get(KEY_CARD + nid)
                if not nr["exists"] or nr["value"]["state"] != "landed":
                    needs_ok = False
                    break
            card["state"] = "queued" if needs_ok else "waiting"
            card["hold_reason"] = ""
            return {"ok": True, "expected": {KEY_CARD + target_id: rec["version"]}, "writes": {KEY_CARD + target_id: card}, "result": card}
        return _fail("bad_kind", "unhold kind must be row|stream|card")
    return _tx_cas(_build)

def deal_card(card_id, seat_name, consumer_kind, now_ms, lease_ms = 600000):
    bc = _bound_caller()
    if not bc["ok"]:
        return bc["err"]
    gchk = _require_coord_grant(bc["caller"])
    if not gchk["ok"]:
        return gchk
    if consumer_kind not in ["work", "read"]:
        return _fail("bad_kind", "consumer_kind must be work|read")
    def _build():
        c_rec = store_get(KEY_CARD + card_id)
        if not c_rec["exists"]:
            return _fail("unknown_card", "unknown card " + card_id)
        r_rec = store_get(KEY_ROW + seat_name)
        if not r_rec["exists"]:
            return _fail("unknown_row", "unknown row " + seat_name)
        card = dict(c_rec["value"])
        row = dict(r_rec["value"])
        st_rec = store_get(KEY_STREAM + card["stream"])
        if st_rec["exists"] and st_rec["value"]["parked"]:
            return _fail("stream_parked", "stream " + card["stream"] + " is parked")
        if row["held"]:
            return _fail("seat_held", "cannot deal to held seat " + seat_name)
        if row["retired"] or not row["online"]:
            return _fail("seat_offline", "seat " + seat_name + " is offline or retired")
        if row["role"] == "coordinator":
            return _fail("coordinator_no_deal", "coordinator seat is never dealt worker or reader cards")
        if consumer_kind == "work" and row["role"] != "worker":
            return _fail("wrong_role", "seat " + seat_name + " must have worker role for work cards")
        if consumer_kind == "read" and row["role"] not in ["worker", "reader"]:
            return _fail("wrong_role", "seat " + seat_name + " cannot review")
        if row["session"] == "":
            return _fail("not_hooked", "seat " + seat_name + " has no active bus session")
        live_sess = bus_who(seat_name)
        if live_sess != "" and row["session"] != live_sess:
            return _fail("stale_hook", "bus session changed for " + seat_name + "; rehook first")

        expected = {KEY_CARD + card_id: c_rec["version"], KEY_ROW + seat_name: r_rec["version"]}
        writes = {}

        if consumer_kind == "work":
            if card["state"] != "queued" or card["owner_seat"] != "":
                return _fail("not_queued", "card " + card_id + " already claimed or not queued (" + card["state"] + ")")
            card["gen"] = card["gen"] + 1
            cid = card_id + ".w" + str(card["attempt"])
            cons = new_consumer(cid, card_id, "work", card["attempt"], card["gen"], seat_name, now_ms, lease_ms)
            card["state"] = "working"
            card["owner_seat"] = seat_name
            row["hand"] = list(row["hand"]) + [cid]
            existing_c = store_get(KEY_CONSUMER + cid)
            expected[KEY_CONSUMER + cid] = existing_c["version"]
            writes[KEY_CARD + card_id] = card
            writes[KEY_ROW + seat_name] = row
            writes[KEY_CONSUMER + cid] = cons
            return {"ok": True, "expected": expected, "writes": writes, "result": cons}

        # consumer_kind == "read"
        if card["state"] != "reading":
            return _fail("not_reading", "card " + card_id + " is not in reading state")
        if seat_name in card["author_seats"]:
            return _fail("self_review_forbidden", seat_name + " authored " + card_id + " and cannot review it")
        slot = 1
        for item in _all_records(KEY_CONSUMER):
            oc = item["value"]
            if oc["card_id"] == card_id and oc["kind"] == "read" and oc["attempt"] == card["attempt"]:
                if oc["seat"] == seat_name and oc["state"] in ["dealt", "taken", "done"]:
                    return _fail("duplicate_reviewer", seat_name + " already assigned review of " + card_id)
                if oc["state"] in ["dealt", "taken"]:
                    slot += 1
        card["gen"] = card["gen"] + 1
        cid = card_id + ".r" + str(slot) + "." + str(card["attempt"])
        cons = new_consumer(cid, card_id, "read", card["attempt"], card["gen"], seat_name, now_ms, lease_ms, slot)
        row["hand"] = list(row["hand"]) + [cid]
        existing_c = store_get(KEY_CONSUMER + cid)
        expected[KEY_CONSUMER + cid] = existing_c["version"]
        writes[KEY_CARD + card_id] = card
        writes[KEY_ROW + seat_name] = row
        writes[KEY_CONSUMER + cid] = cons
        return {"ok": True, "expected": expected, "writes": writes, "result": cons}
    return _tx_cas(_build)

def take_consumer(consumer_id, gen, seat_name, now_ms):
    bc = _bound_caller(seat_name)
    if not bc["ok"]:
        return bc["err"]
    seat_name = bc["caller"]
    def _build():
        r_rec = store_get(KEY_ROW + seat_name)
        if not r_rec["exists"] or r_rec["value"]["role"] == "none" or r_rec["value"]["session"] == "":
            return _fail("hook_in_first", "hook in first: nexus_sprint hook --as " + seat_name)
        c_rec = store_get(KEY_CONSUMER + consumer_id)
        if not c_rec["exists"]:
            return _fail("unknown_consumer", "not dealt: " + consumer_id)
        cons = dict(c_rec["value"])
        if cons["seat"] != seat_name or cons["gen"] != gen:
            return _fail("not_dealt_to_seat", consumer_id + "@" + str(gen) + " not dealt to " + seat_name)
        if cons["state"] not in ["dealt", "taken"]:
            return _fail("already_closed", consumer_id + " was " + cons["state"])
        p_rec = store_get(KEY_CARD + cons["card_id"])
        if not p_rec["exists"]:
            return _fail("unknown_card", "missing parent card")
        card = p_rec["value"]
        if cons["state"] == "taken":
            return {"ok": True, "expected": {KEY_CONSUMER + consumer_id: c_rec["version"]}, "writes": {KEY_CONSUMER + consumer_id: cons}, "result": {"consumer": cons, "card": card}}
        cons["state"] = "taken"
        cons["heartbeat_ms"] = now_ms
        return {"ok": True, "expected": {KEY_CONSUMER + consumer_id: c_rec["version"]}, "writes": {KEY_CONSUMER + consumer_id: cons}, "result": {"consumer": cons, "card": card}}
    return _tx_cas(_build)

def finish_work(consumer_id, gen, seat_name, head_sha = "", report_text = "", usage = "", cost_usd = 0.0, failed = False, reason = "", now_ms = 0):
    bc = _bound_caller(seat_name)
    if not bc["ok"]:
        return bc["err"]
    seat_name = bc["caller"]
    def _build():
        c_rec = store_get(KEY_CONSUMER + consumer_id)
        if not c_rec["exists"]:
            return _fail("unknown_consumer", "unknown consumer " + consumer_id)
        cons = dict(c_rec["value"])
        if cons["kind"] != "work" or cons["seat"] != seat_name or cons["gen"] != gen:
            return _fail("not_holder", seat_name + " is not the holder of " + consumer_id + "@" + str(gen))
        if cons["state"] not in ["dealt", "taken"]:
            return _fail("consumer_closed", "consumer already " + cons["state"])
        p_rec = store_get(KEY_CARD + cons["card_id"])
        r_rec = store_get(KEY_ROW + seat_name)
        st_rec = store_get(KEY_STREAM + p_rec["value"]["stream"]) if p_rec["exists"] else {"exists": False}
        if not p_rec["exists"] or not r_rec["exists"] or not st_rec["exists"]:
            return _fail("missing_state", "missing card, row, or stream")
        card = dict(p_rec["value"])
        row = dict(r_rec["value"])
        if card["state"] != "working" or card["owner_seat"] != seat_name:
            return _fail("not_working", "card is not actively worked by " + seat_name)

        expected = {KEY_CONSUMER + consumer_id: c_rec["version"], KEY_CARD + card["id"]: p_rec["version"], KEY_ROW + seat_name: r_rec["version"]}
        writes = {}
        cons["state"] = "done"
        cons["usage"] = usage
        cons["cost_usd"] = cost_usd
        row["hand"] = [x for x in row["hand"] if x != consumer_id]

        if failed:
            why = reason.strip()
            if not why:
                return _fail("missing_reason", "finish --failed requires --reason")
            low = why.lower()
            cons["verdict"] = "FAIL"
            parsed = extract_report_fields(report_text)
            if parsed["the_one_thing_left"]:
                card["the_one_thing_left"] = parsed["the_one_thing_left"]
            if parsed["paths_proposed"]:
                card["paths_proposed"] = parsed["paths_proposed"]
            card["owner_seat"] = ""
            if low.startswith("refuted:") or low.startswith("brief-defect:"):
                jkind = "refuted" if low.startswith("refuted:") else "brief-defect"
                jid = "j-" + card["id"] + "-" + jkind + "-" + str(card["attempt"])
                j = new_judgement(jid, card["id"], card["stream"], jkind, ["hold", "drop", "replace"], why, now_ms)
                card["state"] = "held"
                card["hold_reason"] = why
                expected[KEY_JUDGE + jid] = store_get(KEY_JUDGE + jid)["version"]
                writes[KEY_JUDGE + jid] = j
            else:
                card["reworks"] = card["reworks"] + 1
                card["attempt"] = card["attempt"] + 1
                card["state"] = "queued"
            writes[KEY_CONSUMER + consumer_id] = cons
            writes[KEY_CARD + card["id"]] = card
            writes[KEY_ROW + seat_name] = row
            return {"ok": True, "expected": expected, "writes": writes, "result": card}

        if not is_full_sha(head_sha):
            return _fail("bad_sha", "Head SHA must be 40 lowercase hex chars: " + str(head_sha))
        if head_sha == card["base_sha"]:
            return _fail("head_equals_base", "head is still at base SHA; do the work")
        if not edges_head_on_branch(card["stream"], card["branch"], head_sha):
            return _fail("not_on_branch", head_sha + " is not pushed to " + card["branch"])

        _mver, meta = _get_meta_or_init()
        ident = meta["identity"]
        if ident["name"] and ident["email"]:
            if not edges_check_authors(card["stream"], card["base_sha"], head_sha, ident["name"], ident["email"]):
                return _fail("wrong_commit_identity", "commits since base must match sprint identity")

        touched = edges_diff_paths(card["stream"], card["base_sha"], head_sha)
        scope = all_paths_in_scope(touched, card["paths"])
        if not scope["ok"]:
            return _fail("paths_violation", "touched files outside PATHS: " + ", ".join(scope["outside"]))

        parsed = extract_report_fields(report_text)
        if parsed["verdict"] not in ["LAND", "HOLD", "FAIL"]:
            return _fail("bad_report", "report missing Verdict: LAND | HOLD | FAIL")
        if parsed["head"] and parsed["head"] != head_sha:
            return _fail("report_head_mismatch", "report Head: differs from --head")
        if parsed["the_one_thing_left"]:
            card["the_one_thing_left"] = parsed["the_one_thing_left"]
        if parsed["paths_proposed"]:
            card["paths_proposed"] = parsed["paths_proposed"]

        cons["head_sha"] = head_sha
        cons["verdict"] = parsed["verdict"]
        card["owner_seat"] = ""
        if seat_name not in card["author_seats"]:
            card["author_seats"] = list(card["author_seats"]) + [seat_name]

        if parsed["verdict"] == "HOLD":
            card["state"] = "held"
            card["hold_reason"] = card["the_one_thing_left"] if card["the_one_thing_left"] else "worker requested HOLD"
        elif parsed["verdict"] == "FAIL":
            card["reworks"] = card["reworks"] + 1
            card["attempt"] = card["attempt"] + 1
            card["state"] = "queued"
        else:
            card["head_sha"] = head_sha
            card["paths_ok"] = True
            card["read_ok"] = False
            card["read_ok_count"] = 0
            card["gate_ok"] = False
            card["ci_ok"] = False
            card["state"] = "reading" if card["reviews_required"] > 0 else "judging"

        writes[KEY_CONSUMER + consumer_id] = cons
        writes[KEY_CARD + card["id"]] = card
        writes[KEY_ROW + seat_name] = row
        return {"ok": True, "expected": expected, "writes": writes, "result": card}
    return _tx_cas(_build)

def submit_read(consumer_id, gen, seat_name, answer, finding = "", usage = "", cost_usd = 0.0, now_ms = 0):
    bc = _bound_caller(seat_name)
    if not bc["ok"]:
        return bc["err"]
    seat_name = bc["caller"]
    if answer not in ["yes", "fix"]:
        return _fail("bad_answer", "read answer must be yes|fix")
    if answer == "fix" and not finding.strip():
        return _fail("missing_finding", "fix requires --finding \"<path>:<line>: <defect>\"")
    def _build():
        c_rec = store_get(KEY_CONSUMER + consumer_id)
        if not c_rec["exists"]:
            return _fail("unknown_consumer", "unknown review consumer " + consumer_id)
        cons = dict(c_rec["value"])
        if cons["kind"] != "read" or cons["seat"] != seat_name or cons["gen"] != gen:
            return _fail("not_holder", seat_name + " is not assigned " + consumer_id)
        if cons["state"] not in ["dealt", "taken"]:
            return _fail("consumer_closed", "review already " + cons["state"])
        p_rec = store_get(KEY_CARD + cons["card_id"])
        r_rec = store_get(KEY_ROW + seat_name)
        if not p_rec["exists"] or not r_rec["exists"]:
            return _fail("missing_state", "missing card or row")
        card = dict(p_rec["value"])
        row = dict(r_rec["value"])
        if seat_name in card["author_seats"]:
            return _fail("self_review_forbidden", "you wrote the head; cannot submit read")

        expected = {KEY_CONSUMER + consumer_id: c_rec["version"], KEY_CARD + card["id"]: p_rec["version"], KEY_ROW + seat_name: r_rec["version"]}
        writes = {}
        cons["state"] = "done"
        cons["verdict"] = answer
        cons["finding"] = finding
        cons["usage"] = usage
        cons["cost_usd"] = cost_usd
        row["hand"] = [x for x in row["hand"] if x != consumer_id]

        if answer == "fix":
            card["read_ok"] = False
            card["read_ok_count"] = 0
            card["the_one_thing_left"] = finding
            card["reworks"] = card["reworks"] + 1
            card["attempt"] = card["attempt"] + 1
            card["state"] = "queued"
            # Withdraw any other concurrent open reviews for this attempt cleanly
            for item in _all_records(KEY_CONSUMER):
                oc = item["value"]
                if oc["id"] != consumer_id and oc["card_id"] == card["id"] and oc["kind"] == "read" and oc["state"] in ["dealt", "taken"]:
                    occ = dict(oc)
                    occ["state"] = "returned"
                    expected[item["key"]] = item["version"]
                    writes[item["key"]] = occ
        else:
            card["read_ok_count"] = card["read_ok_count"] + 1
            if card["read_ok_count"] >= card["reviews_required"]:
                card["read_ok"] = True
                if card["state"] == "reading":
                    card["state"] = "judging"

        writes[KEY_CONSUMER + consumer_id] = cons
        writes[KEY_CARD + card["id"]] = card
        writes[KEY_ROW + seat_name] = row
        return {"ok": True, "expected": expected, "writes": writes, "result": card}
    return _tx_cas(_build)

def judge_gates(card_id, now_ms = 0):
    bc = _bound_caller()
    if not bc["ok"]:
        return bc["err"]
    gchk = _require_coord_grant(bc["caller"])
    if not gchk["ok"]:
        return gchk
    c_rec = store_get(KEY_CARD + card_id)
    if not c_rec["exists"]:
        return _fail("unknown_card", "unknown card " + card_id)
    card_snap = c_rec["value"]
    st_rec = store_get(KEY_STREAM + card_snap["stream"])
    if not st_rec["exists"]:
        return _fail("unknown_stream", "unknown stream")
    if card_snap["state"] != "judging":
        return _fail("not_judging", "card " + card_id + " is " + card_snap["state"])
    if not is_full_sha(card_snap["head_sha"]):
        return _fail("missing_head", "card has no valid 40-hex head SHA")

    cmds = list(card_snap["done_when"]) + list(st_rec["value"]["gates"])
    failed_cmd = ""
    failed_out = ""
    base_also_red = False
    for cmd in cmds:
        r_head = edges_run_gate(card_snap["stream"], card_snap["head_sha"], cmd)
        if not r_head["ok"]:
            failed_cmd = cmd
            failed_out = r_head["output"]
            r_base = edges_run_gate(card_snap["stream"], card_snap["base_sha"], cmd)
            base_also_red = not r_base["ok"]
            break

    def _build():
        rec = store_get(KEY_CARD + card_id)
        if not rec["exists"] or rec["value"]["state"] != "judging":
            return _fail("state_changed", "card left judging")
        card = dict(rec["value"])
        expected = {KEY_CARD + card_id: rec["version"]}
        writes = {}
        if not failed_cmd:
            card["gate_ok"] = True
            card["ci_ok"] = True
            card["state"] = "ready_to_land"
        elif base_also_red:
            jid = "j-" + card_id + "-gate-red-" + str(card["attempt"])
            j = new_judgement(jid, card_id, card["stream"], "gate-red", ["retry", "hold", "drop"], "base and head red on " + failed_cmd + ": " + failed_out, now_ms)
            card["gate_ok"] = False
            card["state"] = "held"
            card["hold_reason"] = "gate-red at base: " + failed_cmd
            expected[KEY_JUDGE + jid] = store_get(KEY_JUDGE + jid)["version"]
            writes[KEY_JUDGE + jid] = j
        else:
            card["gate_ok"] = False
            card["the_one_thing_left"] = "DONE-WHEN failed (" + failed_cmd + "): " + failed_out
            card["reworks"] = card["reworks"] + 1
            card["attempt"] = card["attempt"] + 1
            card["state"] = "queued"
        writes[KEY_CARD + card_id] = card
        return {"ok": True, "expected": expected, "writes": writes, "result": card}
    return _tx_cas(_build)

def land_card(card_id, actor = "", is_manual = False, expected_head_sha = "", reason = "", now_ms = 0):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    gchk = _require_coord_grant(actor)
    if not gchk["ok"]:
        return gchk
    if is_manual:
        if not reason.strip():
            return _fail("missing_reason", "manual land requires --reason")
        chk = _require_coordinator(actor)
        if not chk["ok"]:
            return chk

    def _claim_landing():
        c_rec = store_get(KEY_CARD + card_id)
        if not c_rec["exists"]:
            return _fail("unknown_card", "unknown card " + card_id)
        c0 = dict(c_rec["value"])
        if c0["state"] != "ready_to_land":
            return _fail("not_ready_to_land", "card " + card_id + " state is " + c0["state"])
        if expected_head_sha and c0["head_sha"] != expected_head_sha:
            return _fail("head_mismatch", "expected head differs from card finished head")
        if not c0["read_ok"] and c0["reviews_required"] > 0:
            return _fail("unreviewed", "cannot land card without required read-ok")
        if not c0["gate_ok"] or not c0["paths_ok"] or not is_full_sha(c0["head_sha"]):
            return _fail("gates_or_paths_not_ok", "cannot land without green DONE-WHEN and PATHS check at Head SHA")
        touched = edges_diff_paths(c0["stream"], c0["base_sha"], c0["head_sha"])
        if not all_paths_in_scope(touched, c0["paths"])["ok"]:
            return _fail("paths_violation", "PATHS check failed at land")
        c0["state"] = "landing"
        return {
            "ok": True,
            "expected": {KEY_CARD + card_id: c_rec["version"]},
            "writes": {KEY_CARD + card_id: c0},
            "result": c0,
        }

    claim = _tx_cas(_claim_landing)
    if not claim["ok"]:
        return claim
    card = claim["value"]

    mres = edges_fetch_and_merge(card["stream"], card["base_sha"], card["head_sha"])

    def _build():
        rec = store_get(KEY_CARD + card_id)
        st_rec = store_get(KEY_STREAM + card["stream"])
        if not rec["exists"] or not st_rec["exists"]:
            return _fail("missing_state", "missing card or stream")
        c = dict(rec["value"])
        if c["state"] != "landing":
            return _fail("not_landing", "card " + card_id + " no longer in landing state (" + c["state"] + ")")
        st = dict(st_rec["value"])
        expected = {KEY_CARD + card_id: rec["version"], KEY_STREAM + card["stream"]: st_rec["version"]}
        writes = {}

        if not mres["ok"] and mres["base_moved"]:
            c["base_sha"] = mres["new_base_sha"]
            st["base_sha"] = mres["new_base_sha"]
            c["gate_ok"] = False
            c["ci_ok"] = False
            c["state"] = "judging"
            writes[KEY_CARD + card_id] = c
            writes[KEY_STREAM + card["stream"]] = st
            return {"ok": True, "expected": expected, "writes": writes, "result": {"status": "retest", "card": c}}

        if not mres["ok"]:
            jid = "j-" + card_id + "-conflict-" + str(c["attempt"])
            j = new_judgement(jid, card_id, c["stream"], "merge-conflict", ["rework", "hold", "drop"], mres["why"], now_ms)
            c["state"] = "held"
            c["hold_reason"] = mres["why"]
            expected[KEY_JUDGE + jid] = store_get(KEY_JUDGE + jid)["version"]
            writes[KEY_JUDGE + jid] = j
            writes[KEY_CARD + card_id] = c
            return {"ok": True, "expected": expected, "writes": writes, "result": {"status": "conflict", "card": c}}

        c["state"] = "landed"
        c["merge_sha"] = mres["merge_sha"]
        st["base_sha"] = mres["merge_sha"]
        writes[KEY_CARD + card_id] = c
        writes[KEY_STREAM + card["stream"]] = st

        # Promote waiting dependants whose needs are now all landed (including chained sentinels!)
        all_cards = {}
        versions = {}
        for item in _all_records(KEY_CARD):
            all_cards[item["value"]["id"]] = dict(item["value"])
            versions[item["value"]["id"]] = item["version"]
        all_cards[card_id] = c

        for _ in range(len(all_cards) + 1):
            changed = False
            for wid, wc in all_cards.items():
                if wc["state"] != "waiting":
                    continue
                ready = True
                for nid in wc["needs"]:
                    if nid not in all_cards or all_cards[nid]["state"] != "landed":
                        ready = False
                        break
                if ready:
                    if wc["kind"] == "sentinel":
                        wc["state"] = "landed"
                        wc["read_ok"] = True
                        wc["gate_ok"] = True
                        wc["paths_ok"] = True
                    else:
                        wc["state"] = "queued"
                        wc["base_sha"] = mres["merge_sha"]
                    expected[KEY_CARD + wid] = versions[wid]
                    writes[KEY_CARD + wid] = wc
                    changed = True
            if not changed:
                break

        return {"ok": True, "expected": expected, "writes": writes, "result": {"status": "landed", "card": c}}
    return _tx_cas(_build)

def release_consumer(actor, consumer_id, gen, reason, expected_head_sha = ""):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    if not reason.strip():
        return _fail("missing_reason", "--reason is required")
    def _build():
        c_rec = store_get(KEY_CONSUMER + consumer_id)
        if not c_rec["exists"]:
            return _fail("unknown_consumer", "unknown consumer " + consumer_id)
        cons = dict(c_rec["value"])
        if cons["gen"] != gen:
            return _fail("gen_mismatch", "consumer generation changed")
        if cons["state"] not in ["dealt", "taken"]:
            return _fail("consumer_closed", "consumer already " + cons["state"])
        if cons["seat"] != actor:
            if not host_has_grant(actor, "sprint.coordinate"):
                return _fail("not_coordinator", "releasing another seat's card requires coordinator")
        p_rec = store_get(KEY_CARD + cons["card_id"])
        r_rec = store_get(KEY_ROW + cons["seat"])
        if not p_rec["exists"] or not r_rec["exists"]:
            return _fail("missing_state", "missing card or row")
        card = dict(p_rec["value"])
        row = dict(r_rec["value"])
        if expected_head_sha and card["head_sha"] != expected_head_sha:
            return _fail("head_mismatch", "head changed")

        cons["state"] = "returned"
        row["hand"] = [x for x in row["hand"] if x != consumer_id]
        if cons["kind"] == "work" and card["state"] == "working":
            card["state"] = "queued"
            card["owner_seat"] = ""
        expected = {KEY_CONSUMER + consumer_id: c_rec["version"], KEY_CARD + card["id"]: p_rec["version"], KEY_ROW + cons["seat"]: r_rec["version"]}
        writes = {KEY_CONSUMER + consumer_id: cons, KEY_CARD + card["id"]: card, KEY_ROW + cons["seat"]: row}
        return {"ok": True, "expected": expected, "writes": writes, "result": {"card": card, "released": consumer_id}}
    return _tx_cas(_build)

def replace_card(actor, old_id, new_id, reason, waived = [], relinked = {}):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    if not reason.strip():
        return _fail("missing_reason", "--reason is required")
    def _build():
        chk = _require_coordinator(actor)
        if not chk["ok"]:
            return chk
        old_rec = store_get(KEY_CARD + old_id)
        new_rec = store_get(KEY_CARD + new_id)
        if not old_rec["exists"]:
            return _fail("unknown_old", "unknown card " + old_id)
        if not new_rec["exists"]:
            return _fail("unknown_new", "unknown replacement card " + new_id)
        old_c = dict(old_rec["value"])
        new_c = dict(new_rec["value"])
        if old_c["state"] in TERMINAL_CARD_STATES:
            return _fail("old_terminal", "cannot replace terminal card " + old_id)
        if new_c["state"] in ["landed", "failed", "dropped"]:
            return _fail("bad_replacement", "--by card " + new_id + " is already " + new_c["state"])

        expected = {KEY_CARD + old_id: old_rec["version"]}
        writes = {}
        old_c["state"] = "dropped"
        old_c["owner_seat"] = ""
        old_c["hold_reason"] = reason
        writes[KEY_CARD + old_id] = old_c

        # Withdraw active consumers of old card
        for item in _all_records(KEY_CONSUMER):
            cons = item["value"]
            if cons["card_id"] == old_id and cons["state"] in ["dealt", "taken"]:
                cc = dict(cons)
                cc["state"] = "returned"
                expected[item["key"]] = item["version"]
                writes[item["key"]] = cc
                rr = store_get(KEY_ROW + cons["seat"])
                if rr["exists"]:
                    rc = dict(rr["value"])
                    rc["hand"] = [x for x in rc["hand"] if x != cons["id"]]
                    expected[KEY_ROW + cons["seat"]] = rr["version"]
                    writes[KEY_ROW + cons["seat"]] = rc

        # Relink or waive dependants cleanly
        all_cards = {}
        vers = {}
        for item in _all_records(KEY_CARD):
            all_cards[item["value"]["id"]] = dict(item["value"])
            vers[item["value"]["id"]] = item["version"]

        for did, dc in all_cards.items():
            if old_id not in dc["needs"]:
                continue
            target = relinked.get(did, new_id)
            if did in waived:
                dc["needs"] = [n for n in dc["needs"] if n != old_id]
            else:
                dc["needs"] = [target if n == old_id else n for n in dc["needs"]]
            if dc["state"] == "waiting":
                ready = True
                for n in dc["needs"]:
                    nc = all_cards.get(n)
                    if not nc or nc["state"] != "landed":
                        ready = False
                        break
                if ready:
                    dc["state"] = "queued"
            expected[KEY_CARD + did] = vers[did]
            writes[KEY_CARD + did] = dc

        return {"ok": True, "expected": expected, "writes": writes, "result": {"replaced": old_id, "by": new_id}}
    return _tx_cas(_build)

def judge_decision(actor, judge_id, choice, reason):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    if not reason.strip():
        return _fail("missing_reason", "--reason is required")
    def _build():
        chk = _require_coordinator(actor)
        if not chk["ok"]:
            return chk
        rec = store_get(KEY_JUDGE + judge_id)
        if not rec["exists"]:
            return _fail("unknown_judgement", "unknown judgement " + judge_id)
        j = dict(rec["value"])
        if j["state"] != "open":
            return _fail("already_closed", "judgement closed by " + j["closed_by"])
        if choice not in j["choices"]:
            return _fail("bad_choice", "invalid choice '" + choice + "', offered: " + ", ".join(j["choices"]))
        if j["kind"] == "land-rate" and choice == "retry" and stream_active_count(j["stream"]) == 0:
            return _fail("post_done_land_rate_retry_blocked", "stream active=0; cannot retry land-rate judgement")
        j["state"] = "closed"
        j["chosen"] = choice
        j["reason"] = reason
        j["closed_by"] = actor
        return {"ok": True, "expected": {KEY_JUDGE + judge_id: rec["version"]}, "writes": {KEY_JUDGE + judge_id: j}, "result": j}
    return _tx_cas(_build)

def retry_judgement(actor, judge_id, reason = "retry"):
    bc = _bound_caller(actor)
    if not bc["ok"]:
        return bc["err"]
    actor = bc["caller"]
    def _build():
        chk = _require_coordinator(actor)
        if not chk["ok"]:
            return chk
        rec = store_get(KEY_JUDGE + judge_id)
        if not rec["exists"]:
            return _fail("unknown_judgement", "unknown judgement " + judge_id)
        j = dict(rec["value"])
        if j["kind"] == "land-rate" and stream_active_count(j["stream"]) == 0:
            return _fail("post_done_land_rate_retry_blocked", "stream active=0; will not loop land-rate retries")
        j["retries"] = j["retries"] + 1
        j["reason"] = reason
        return {"ok": True, "expected": {KEY_JUDGE + judge_id: rec["version"]}, "writes": {KEY_JUDGE + judge_id: j}, "result": j}
    return _tx_cas(_build)

# ---- S7 Unit Tests ----

def _setup_basic_sprint():
    store_reset()
    host_grants_set("emma", ["admin"])
    base_sha = "1111111111111111111111111111111111111111"
    edges_setup_stream("s1", base_sha)
    bus_set_session("emma", "sess-coord-1")
    bus_set_session("w1", "sess-w1-1")
    bus_set_session("w2", "sess-w2-1")
    host_caller_set("emma")
    assert_true(hook_seat("emma", "coordinator")["ok"], "coord hook")
    assert_true(store_get(KEY_ROW + "emma")["value"]["held"], "coordinator held by default")
    assert_true(set_identity("Emma Antigravity", "emma@example.com", "init")["ok"], "identity set")
    host_caller_set("w1")
    assert_true(hook_seat("w1", "worker")["ok"], "w1 hook")
    host_caller_set("w2")
    assert_true(hook_seat("w2", "worker")["ok"], "w2 hook")
    host_caller_set("emma")
    assert_true(add_stream("s1", "mas-bandwidth/nexus")["ok"], "stream s1 added")
    return base_sha

def test_card_machine_lifecycle_and_deps():
    base_sha = _setup_basic_sprint()
    assert_true(add_card("s1", "c1", ["scripts/sprint/a.star"], ["pytest -q"])["ok"], "add c1")
    assert_true(add_card("s1", "c2", ["scripts/sprint/b.star"], ["pytest -q"], ["c1"])["ok"], "add c2")
    assert_eq(store_get(KEY_CARD + "c2")["value"]["state"], "waiting", "c2 waits on c1")

    # Held coordinator cannot be dealt work; double claim on c1 refused.
    assert_true(not deal_card("c1", "emma", "work", 100)["ok"], "held coord never dealt")
    d1 = deal_card("c1", "w1", "work", 100)
    assert_true(d1["ok"], "deal c1 to w1")
    assert_true(not deal_card("c1", "w2", "work", 110)["ok"], "double claim blocked")

    # Take idempotent & finish checks SHA / branch / authors / PATHS:
    cid = d1["value"]["id"]
    gen = d1["value"]["gen"]
    host_caller_set("w2")
    assert_true(not take_consumer(cid, gen, "w1", 118)["ok"], "w2 cannot impersonate w1 on take")
    host_caller_set("w1")
    assert_true(take_consumer(cid, gen, "w1", 120)["ok"], "take c1")
    assert_true(take_consumer(cid, gen, "w1", 125)["ok"], "repeat take idempotent")

    bad_sha = "aaaa111111111111111111111111111111111111"
    head_sha = "bbbb222222222222222222222222222222222222"
    edges_setup_head("s1", "sprint/s1/c1", base_sha, bad_sha, ["scripts/sprint/a.star", "README.md"], "Emma Antigravity", "emma@example.com", {"pytest -q": True})
    res_bad = finish_work(cid, gen, "w1", bad_sha, "Verdict: LAND\nHead: " + bad_sha)
    assert_true(not res_bad["ok"] and res_bad["code"] == "paths_violation", "PATHS violation refused")

    edges_setup_head("s1", "sprint/s1/c1", base_sha, head_sha, ["scripts/sprint/a.star"], "Emma Antigravity", "emma@example.com", {"pytest -q": True})
    res_fin = finish_work(cid, gen, "w1", head_sha, "Verdict: LAND\nHead: " + head_sha)
    assert_true(res_fin["ok"], "finish c1 accepted")
    assert_eq(store_get(KEY_CARD + "c1")["value"]["state"], "reading", "c1 enters reading")

    # Self-review refused; peer review w2 accepted; gates run; land promotes c2!
    host_caller_set("emma")
    assert_true(not deal_card("c1", "w1", "read", 150)["ok"], "author w1 cannot review own attempt")
    dr = deal_card("c1", "w2", "read", 160)
    assert_true(dr["ok"], "peer w2 dealt read")
    host_caller_set("w2")
    assert_true(submit_read(dr["value"]["id"], dr["value"]["gen"], "w2", "yes")["ok"], "read yes accepted")
    host_caller_set("emma")
    assert_true(judge_gates("c1", 170)["ok"], "gates green at Head")
    assert_eq(store_get(KEY_CARD + "c1")["value"]["state"], "ready_to_land", "ready_to_land reached")
    lres = land_card("c1", "", False, head_sha, "", 180)
    assert_true(lres["ok"] and lres["value"]["status"] == "landed", "c1 landed cleanly")
    assert_eq(store_get(KEY_CARD + "c2")["value"]["state"], "queued", "c2 promoted to queued once c1 landed")

def test_card_machine_cas_retry_hold_replace_and_rehook():
    _setup_basic_sprint()
    assert_true(add_card("s1", "c1", ["scripts/sprint/a.star"], ["ok"])["ok"], "add c1")
    assert_true(add_card("s1", "c2", ["scripts/sprint/b.star"], ["ok"], ["c1"])["ok"], "add c2")
    assert_true(add_card("s1", "c3", ["scripts/sprint/c.star"], ["ok"])["ok"], "add c3")
    d = deal_card("c1", "w1", "work", 10)
    assert_true(d["ok"], "deal c1")

    # Inject CAS conflict and prove replace retries atomically cleanly.
    store_inject_conflict(KEY_CARD + "c1")
    rep = replace_card("emma", "c1", "c3", "superseded by c3")
    assert_true(rep["ok"], "replace retries past CAS conflict")
    assert_eq(store_get(KEY_CARD + "c1")["value"]["state"], "dropped", "old c1 dropped")
    assert_true("c3" in store_get(KEY_CARD + "c2")["value"]["needs"], "c2 relinked onto c3")

    # Hold coordinator vs unhooked seat: rehook preserves held=True for coordinator, refuses unhooked.
    assert_true(rehook_seat("emma", "sess-coord-2", 50)["ok"], "rehook coord succeeds")
    assert_true(store_get(KEY_ROW + "emma")["value"]["held"], "coord stays held after rehook")
    host_caller_set("w2")
    assert_true(unhook_seat("w2")["ok"], "w2 unhook")
    assert_eq(rehook_seat("w2", "sess-w2-2", 60)["code"], "rehook_unhooked", "unhooked seat not stolen by rehook")

def test_card_machine_post_done_land_rate_and_refuted():
    _setup_basic_sprint()
    assert_true(add_card("s1", "c1", ["scripts/sprint/a.star"], ["ok"], [], "pro", 50, "producer", 0)["ok"], "add c1")
    # Simulate open land-rate judgement after stream finishes (active=0).
    d = deal_card("c1", "w1", "work", 10)
    cid = d["value"]["id"]
    gen = d["value"]["gen"]
    base = store_get(KEY_CARD + "c1")["value"]["base_sha"]
    edges_setup_head("s1", "sprint/s1/c1", base, "aaaa111111111111111111111111111111111111", ["scripts/sprint/a.star"], "Emma Antigravity", "emma@example.com", {"ok": True})
    host_caller_set("w1")
    assert_true(finish_work(cid, gen, "w1", "aaaa111111111111111111111111111111111111", "Verdict: LAND\nHead: aaaa111111111111111111111111111111111111")["ok"], "finish c1")
    host_caller_set("emma")
    assert_true(judge_gates("c1", 20)["ok"], "gate c1")
    assert_true(land_card("c1", "", False, "", "", 30)["ok"], "land c1")
    assert_eq(stream_active_count("s1"), 0, "stream active == 0")

    jid = "j-s1-land-rate"
    j = new_judgement(jid, "c1", "s1", "land-rate", ["retry", "hold"], "rate dip", 35)
    assert_true(store_cas_tx({KEY_JUDGE + jid: 0}, {KEY_JUDGE + jid: j})["ok"], "seed land-rate judgement")
    assert_eq(retry_judgement("emma", jid)["code"], "post_done_land_rate_retry_blocked", "no retry after stream done")
    assert_eq(judge_decision("emma", jid, "retry", "try again")["code"], "post_done_land_rate_retry_blocked", "judge retry blocked after stream done")
