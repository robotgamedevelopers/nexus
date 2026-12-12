"""Game Layer S8 sprint policy defaults, scoring, and non-held seat selection."""

DEFAULT_POLICY = {
    "lease_ms": 600000,
    "read_lease_ms": 300000,
    "heartbeat_ms": 60000,
    "reviews_required": 1,
    "max_cas_retries": 5,
    "max_reworks": 4,
    "max_in_hand": 1,
    "coordinator_default_held": True,
    "land_rate_retry_when_active_only": True,
    "merge_batch_size": 4,
}

def policy_with(overrides = {}):
    cfg = dict(DEFAULT_POLICY)
    for k, v in overrides.items():
        cfg[k] = v
    return cfg

def score_card(card, dependants_count, policy = None):
    _p = policy if policy != None else DEFAULT_POLICY
    return dependants_count * 100 + card.get("priority", 50) * 10 - card.get("reworks", 0) * 2

def eligible_for_work(row, card, policy = None):
    cfg = policy if policy != None else DEFAULT_POLICY
    if row["role"] not in ["worker"]:
        return False
    if row["held"] or row["retired"] or not row["online"] or row.get("stopped", False) or row.get("credits_out", False):
        return False
    if row["session"] == "" and row.get("kind", "ai") == "ai":
        return False
    if len(row["hand"]) >= cfg["max_in_hand"]:
        return False
    tiers = row.get("tiers", [])
    if len(tiers) > 0 and card["tier"] not in tiers:
        return False
    return True

def eligible_for_read(row, card, existing_reviewers, policy = None):
    cfg = policy if policy != None else DEFAULT_POLICY
    if row["role"] not in ["worker", "reader"]:
        return False
    if row["held"] or row["retired"] or not row["online"] or row.get("stopped", False) or row.get("credits_out", False):
        return False
    if row["session"] == "" and row.get("kind", "ai") == "ai":
        return False
    if len(row["hand"]) >= cfg["max_in_hand"]:
        return False
    if row["name"] in card.get("author_seats", []):
        return False
    if row["name"] in existing_reviewers:
        return False
    return True

def select_worker_seat(rows, card, policy = None):
    cands = [r for r in rows if eligible_for_work(r, card, policy)]
    if not cands:
        return None
    # Prefer least loaded, then benches before subscription kin, deterministic by name
    best = cands[0]
    for r in cands[1:]:
        r_key = (len(r["hand"]), 0 if r.get("kind") == "bench" else 1, r["name"])
        b_key = (len(best["hand"]), 0 if best.get("kind") == "bench" else 1, best["name"])
        if r_key < b_key:
            best = r
    return best["name"]

def select_reader_seat(rows, card, existing_reviewers, policy = None):
    cands = [r for r in rows if eligible_for_read(r, card, existing_reviewers, policy)]
    if not cands:
        return None
    best = cands[0]
    for r in cands[1:]:
        if (len(r["hand"]), r["name"]) < (len(best["hand"]), best["name"]):
            best = r
    return best["name"]

def test_default_policy_excludes_held_coord_and_author():
    card = {"id": "c1", "tier": "pro", "priority": 80, "reworks": 1, "author_seats": ["w1"]}
    assert_eq(score_card(card, 2), 2 * 100 + 80 * 10 - 2, "critical-path score")
    rows = [
        {"name": "coord", "role": "coordinator", "kind": "ai", "held": True, "retired": False, "online": True, "session": "s0", "hand": [], "tiers": ["pro"]},
        {"name": "w1", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "session": "s1", "hand": [], "tiers": ["pro"]},
        {"name": "w2", "role": "worker", "kind": "bench", "held": True, "retired": False, "online": True, "session": "s2", "hand": [], "tiers": ["pro"]},
        {"name": "w3", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "session": "s3", "hand": [], "tiers": ["pro"]},
    ]
    assert_eq(select_worker_seat(rows, card), "w1", "coord and held w2 skipped")
    assert_eq(select_reader_seat(rows, card, []), "w3", "self-review author w1 and held seats excluded")
    rows_stopped = [
        {"name": "w_stop", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "stopped": True, "session": "s4", "hand": [], "tiers": ["pro"]},
        {"name": "w_ooc", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "credits_out": True, "session": "s5", "hand": [], "tiers": ["pro"]},
    ]
    assert_eq(select_worker_seat(rows_stopped, card), None, "stopped and out-of-credits seats excluded from work")
    assert_eq(select_reader_seat(rows_stopped, card, []), None, "stopped and out-of-credits seats excluded from read")
    rows_stopped.append({"name": "w_ok", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "stopped": False, "credits_out": False, "session": "s6", "hand": [], "tiers": ["pro"]})
    assert_eq(select_worker_seat(rows_stopped, card), "w_ok", "live seat still selected past stopped/ooc seats")
    assert_eq(select_reader_seat(rows_stopped, card, []), "w_ok", "live seat still selected for read past stopped/ooc seats")
