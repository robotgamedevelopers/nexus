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

_INT_MIN = {
    "lease_ms": 1,
    "read_lease_ms": 1,
    "heartbeat_ms": 1,
    "reviews_required": 0,
    "max_cas_retries": 1,
    "max_reworks": 0,
    "max_in_hand": 1,
    "merge_batch_size": 1,
}

def _str_list(val):
    return list(val) if type(val) in ("list", "tuple") else []

def _nonempty_str(val):
    return type(val) == "string" and len(val) > 0

def policy_with(overrides = {}):
    if type(overrides) != "dict":
        fail("policy overrides must be a dict")
    cfg = dict(DEFAULT_POLICY)
    for k, v in overrides.items():
        if k in _INT_MIN:
            if type(v) != "int" or v < _INT_MIN[k]:
                fail("invalid policy int override for " + str(k))
        elif k in ("coordinator_default_held", "land_rate_retry_when_active_only"):
            if type(v) != "bool":
                fail("invalid policy bool override for " + str(k))
        cfg[k] = v
    return cfg

def score_card(card, dependants_count, policy = None):
    _p = policy if type(policy) == "dict" else DEFAULT_POLICY
    if type(card) != "dict":
        return 0
    dep = dependants_count if type(dependants_count) == "int" else 0
    prio = card.get("priority", 50)
    if type(prio) != "int":
        prio = 50
    rew = card.get("reworks", 0)
    if type(rew) != "int":
        rew = 0
    return dep * 100 + prio * 10 - rew * 2

def eligible_for_work(row, card, policy = None):
    if type(row) != "dict" or type(card) != "dict":
        return False
    cfg = policy if type(policy) == "dict" else DEFAULT_POLICY
    max_hand = cfg.get("max_in_hand", 1)
    if type(max_hand) != "int" or max_hand < 1:
        return False
    if not _nonempty_str(row.get("name")):
        return False
    if row.get("role") not in ["worker"]:
        return False
    if row.get("held", False) or row.get("retired", False) or not row.get("online", False):
        return False
    if row.get("session", "") == "" and row.get("kind", "ai") == "ai":
        return False
    hand = row.get("hand")
    if type(hand) not in ("list", "tuple"):
        return False
    if len(hand) >= max_hand:
        return False
    tiers = _str_list(row.get("tiers"))
    if len(tiers) > 0 and card.get("tier") not in tiers:
        return False
    return True

def eligible_for_read(row, card, existing_reviewers, policy = None):
    if type(row) != "dict" or type(card) != "dict":
        return False
    if type(existing_reviewers) not in ("list", "tuple"):
        return False
    cfg = policy if type(policy) == "dict" else DEFAULT_POLICY
    max_hand = cfg.get("max_in_hand", 1)
    if type(max_hand) != "int" or max_hand < 1:
        return False
    name = row.get("name")
    if not _nonempty_str(name):
        return False
    if row.get("role") not in ["worker", "reader"]:
        return False
    if row.get("held", False) or row.get("retired", False) or not row.get("online", False):
        return False
    if row.get("session", "") == "" and row.get("kind", "ai") == "ai":
        return False
    hand = row.get("hand")
    if type(hand) not in ("list", "tuple"):
        return False
    if len(hand) >= max_hand:
        return False
    if name in _str_list(card.get("author_seats")):
        return False
    if name in existing_reviewers:
        return False
    return True

def select_worker_seat(rows, card, policy = None):
    if type(rows) not in ("list", "tuple") or type(card) != "dict":
        return None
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
    if type(rows) not in ("list", "tuple") or type(card) != "dict":
        return None
    if type(existing_reviewers) not in ("list", "tuple"):
        return None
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
    assert_eq(score_card({"priority": "high", "reworks": None}, "bad"), 500, "non-int score inputs guarded")
    rows = [
        {"name": "coord", "role": "coordinator", "kind": "ai", "held": True, "retired": False, "online": True, "session": "s0", "hand": [], "tiers": ["pro"]},
        {"name": "w1", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "session": "s1", "hand": [], "tiers": ["pro"]},
        {"name": "w2", "role": "worker", "kind": "bench", "held": True, "retired": False, "online": True, "session": "s2", "hand": [], "tiers": ["pro"]},
        {"name": "w3", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "session": "s3", "hand": [], "tiers": ["pro"]},
        {"name": "", "role": "worker", "kind": "ai", "held": False, "retired": False, "online": True, "session": "s4", "hand": None, "tiers": None},
        "not-a-dict",
    ]
    assert_eq(select_worker_seat(rows, card), "w1", "coord, held w2, empty/malformed rows skipped")
    assert_eq(select_reader_seat(rows, card, []), "w3", "self-review author w1 and held seats excluded")
    assert_true(not eligible_for_work({"name": "w1", "role": "worker", "held": False, "retired": False, "online": True, "session": "s1", "hand": [], "tiers": None}, {"tier": "pro"}, {"max_in_hand": "bad"}), "bad policy max_in_hand rejected")
    assert_eq(select_worker_seat(None, card), None, "non-list rows safely return None")
    assert_eq(select_reader_seat(rows, card, None), None, "non-list existing_reviewers safely return None")
