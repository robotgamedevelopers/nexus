"""Game Layer S8: Serialized per-stream merge queue with base-move re-gating."""

load(
    "game/sprint/schema.star",
    "KEY_CARD",
    "KEY_STREAM",
)
load(
    "game/sprint/card_machine.star",
    "add_card",
    "add_stream",
    "deal_card",
    "finish_work",
    "hold_target",
    "hook_seat",
    "judge_gates",
    "land_card",
    "set_identity",
    "submit_read",
    "unhold_target",
)

def _record_land_result(card_id, lres, landed, retest, conflicts, failed):
    if not lres["ok"]:
        failed.append({"id": card_id, "code": lres.get("code", "land_failed")})
        return
    status = lres["value"]["status"]
    if status == "landed":
        landed.append(card_id)
    elif status == "conflict":
        conflicts.append(card_id)
    else:
        retest.append(card_id)

def process_merge_queue(stream_name, batch_size = 4, now_ms = 0):
    if type(batch_size) != "int" or batch_size < 1:
        return {"ok": False, "code": "bad_batch_size", "why": "batch_size must be >= 1"}
    st_rec = store_get(KEY_STREAM + stream_name)
    if not st_rec["exists"]:
        return {"ok": False, "code": "unknown_stream", "why": "unknown stream " + stream_name}
    st = st_rec["value"]
    if st["parked"] or st.get("held", False) or st["mode"] == "hand":
        return {"ok": True, "landed": [], "retest": [], "conflicts": [], "failed": []}

    ready = []
    for item in store_prefix(KEY_CARD):
        c = item["value"]
        if c["stream"] == stream_name and c["state"] == "ready_to_land":
            ready.append(c)
    ready = sorted(ready, key = lambda c: (-c.get("priority", 50), c["id"]))

    landed = []
    retest = []
    conflicts = []
    failed = []
    for card in ready[:batch_size]:
        cur = store_get(KEY_CARD + card["id"])
        if not cur["exists"] or cur["value"]["state"] != "ready_to_land":
            continue
        cur_c = cur["value"]
        cur_base = edges_base_sha(stream_name)
        if cur_base and cur_c["base_sha"] != cur_base:
            # Base moved since gates ran; move back to judging & re-run gates before merging.
            lres = land_card(cur_c["id"], "", False, cur_c["head_sha"], "", now_ms)
            if not lres["ok"]:
                failed.append({"id": cur_c["id"], "code": lres.get("code", "land_failed")})
                continue
            if lres["value"]["status"] == "retest":
                g = judge_gates(cur_c["id"], now_ms)
                if not g["ok"] or g["value"]["state"] != "ready_to_land":
                    retest.append(cur_c["id"])
                    continue
                lres2 = land_card(cur_c["id"], "", False, cur_c["head_sha"], "", now_ms)
                _record_land_result(cur_c["id"], lres2, landed, retest, conflicts, failed)
            else:
                _record_land_result(cur_c["id"], lres, landed, retest, conflicts, failed)
            continue

        lres = land_card(cur_c["id"], "", False, cur_c["head_sha"], "", now_ms)
        _record_land_result(cur_c["id"], lres, landed, retest, conflicts, failed)
    return {"ok": True, "landed": landed, "retest": retest, "conflicts": conflicts, "failed": failed}

def _prep_ready_card(stream, card_id, scope_paths, base_sha, head_sha, touched_paths, gates_ok, now_ms, priority = 50):
    assert_true(add_card(stream, card_id, scope_paths, ["check"], [], "pro", priority)["ok"], card_id + " add")
    d = deal_card(card_id, "w1", "work", now_ms)
    assert_true(d["ok"], card_id + " deal work")
    edges_setup_head(stream, "sprint/" + stream + "/" + card_id, base_sha, head_sha, touched_paths, "Emma", "emma@example.com", gates_ok)
    assert_true(finish_work(d["value"]["id"], d["value"]["gen"], "w1", head_sha, "Verdict: LAND\nHead: " + head_sha)["ok"], card_id + " finish")
    dr = deal_card(card_id, "w2", "read", now_ms + 1)
    assert_true(dr["ok"], card_id + " deal read")
    assert_true(submit_read(dr["value"]["id"], dr["value"]["gen"], "w2", "yes")["ok"], card_id + " read")
    assert_true(judge_gates(card_id, now_ms + 2)["ok"], card_id + " gate")

def test_merge_queue_retests_when_base_moves():
    store_reset()
    b0 = "1111111111111111111111111111111111111111"
    b1 = "2222222222222222222222222222222222222222"
    h1 = "aaaa111111111111111111111111111111111111"
    h2 = "bbbb222222222222222222222222222222222222"
    h3 = "cccc333333333333333333333333333333333333"
    edges_setup_stream("s1", b0)
    bus_set_session("emma", "s0")
    bus_set_session("w1", "s1")
    bus_set_session("w2", "s2")
    assert_true(hook_seat("emma", "coordinator")["ok"], "coord")
    assert_true(set_identity("Emma", "emma@example.com", "id")["ok"], "id")
    assert_true(hook_seat("w1", "worker")["ok"], "w1")
    assert_true(hook_seat("w2", "worker")["ok"], "w2")
    assert_true(add_stream("s1", "mas-bandwidth/nexus")["ok"], "stream")

    _prep_ready_card("s1", "c1", ["game/sprint/x.star"], b0, h1, ["game/sprint/x.star"], {"check": True}, 10)

    # Simulate base moving before merge queue executes; gate re-runs against moved base b1 (fail -> queued).
    edges_setup_stream("s1", b1)
    edges_setup_head("s1", "sprint/s1/c1", b1, h1, ["game/sprint/x.star"], "Emma", "emma@example.com", {"check": False})
    res = process_merge_queue("s1", 4, 40)
    assert_true(res["ok"] and "c1" in res["retest"], "moved base forces retest")
    assert_eq(store_get(KEY_CARD + "c1")["value"]["state"], "queued", "failing retest re-queues card cleanly")

    # Invalid batch_size (<= 0 or non-int) must fail closed (never negative-slice queue or panic).
    for bad_bs in [0, -1, True, "1", None]:
        bad_res = process_merge_queue("s1", bad_bs, 50)
        assert_true(not bad_res["ok"] and bad_res["code"] == "bad_batch_size", "invalid batch_size must fail closed")

    # Held stream must not process merge queue.
    _prep_ready_card("s1", "c2", ["game/sprint/y.star"], b1, h2, ["game/sprint/y.star"], {"check": True}, 60, 90)
    _prep_ready_card("s1", "c3", ["game/sprint/z.star"], b1, h3, ["game/sprint/z.star"], {"check": True}, 70, 10)
    assert_true(hold_target("emma", "stream", "s1", "pause landings")["ok"], "hold stream")
    held_res = process_merge_queue("s1", 4, 80)
    assert_true(held_res["ok"] and held_res["landed"] == [] and held_res["failed"] == [], "held stream lands nothing")
    assert_true(unhold_target("emma", "stream", "s1", "resume")["ok"], "unhold stream")

    # batch_size = 1 lands only highest priority card (c2), leaving c3 ready_to_land.
    b1_res = process_merge_queue("s1", 1, 90)
    assert_eq(b1_res["landed"], ["c2"], "batch_size=1 lands only highest-priority card")
    assert_eq(store_get(KEY_CARD + "c3")["value"]["state"], "ready_to_land", "second card stays ready_to_land")

    # Moved base on c3 with passing gate on new base lands cleanly via lres2!
    b2 = store_get(KEY_STREAM + "s1")["value"]["base_sha"]
    edges_setup_head("s1", "sprint/s1/c3", b2, h3, ["game/sprint/z.star"], "Emma", "emma@example.com", {"check": True})
    retest_ok = process_merge_queue("s1", 4, 100)
    assert_eq(retest_ok["landed"], ["c3"], "moved base passing retest lands via lres2")

    # Conflict and land_card error reporting.
    b3 = store_get(KEY_STREAM + "s1")["value"]["base_sha"]
    _prep_ready_card("s1", "c4", ["game/sprint/w.star"], b3, h1, ["game/sprint/w.star"], {"check": True}, 110)
    edges_set_conflict("s1", True)
    conf_res = process_merge_queue("s1", 4, 120)
    assert_eq(conf_res["conflicts"], ["c4"], "merge conflict surfaced in conflicts")
    edges_set_conflict("s1", False)

    # Tampered/out-of-scope diff at land surfaces in failed list (both direct and moved-base paths).
    _prep_ready_card("s1", "c5", ["game/sprint/v.star"], b3, h2, ["game/sprint/v.star"], {"check": True}, 130)
    edges_setup_head("s1", "sprint/s1/c5", b3, h2, ["other/outside.star"], "Emma", "emma@example.com", {"check": True})
    fail_res = process_merge_queue("s1", 4, 140)
    assert_eq(fail_res["failed"], [{"id": "c5", "code": "paths_violation"}], "land error surfaced in failed")
