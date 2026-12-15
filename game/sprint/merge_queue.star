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
    "hook_seat",
    "judge_gates",
    "land_card",
    "set_identity",
    "submit_read",
)

def process_merge_queue(stream_name, batch_size = 4, now_ms = 0):
    if type(stream_name) != "string" or not stream_name:
        return {"ok": False, "code": "bad_request", "why": "stream_name must be a non-empty string"}
    if type(batch_size) != "int" or batch_size < 1:
        return {"ok": False, "code": "invalid_batch_size", "why": "batch_size must be an int >= 1"}
    if type(now_ms) != "int" or now_ms < 0:
        return {"ok": False, "code": "bad_request", "why": "now_ms must be a non-negative int"}

    st_rec = store_get(KEY_STREAM + stream_name)
    if not st_rec["exists"]:
        return {"ok": False, "code": "unknown_stream", "why": "unknown stream " + stream_name}
    st = st_rec["value"]
    if st.get("parked", False) or st.get("mode", "auto") == "hand":
        return {"ok": True, "landed": [], "retest": [], "conflicts": []}

    ready = []
    for item in store_prefix(KEY_CARD):
        c = item["value"]
        if c.get("stream") == stream_name and c.get("state") == "ready_to_land":
            ready.append(c)
    ready = sorted(ready, key = lambda c: (-(c["priority"] if type(c.get("priority")) == "int" else 50), c.get("id", "")))

    landed = []
    retest = []
    conflicts = []
    for card in ready[:batch_size]:
        cur = store_get(KEY_CARD + card["id"])
        if not cur["exists"] or cur["value"].get("state") != "ready_to_land":
            continue
        cur_c = cur["value"]
        cur_base = edges_base_sha(stream_name)
        if cur_base and cur_c["base_sha"] != cur_base:
            # Base moved since gates ran; move back to judging & re-run gates before merging.
            lres = land_card(cur_c["id"], "", False, cur_c["head_sha"], "", now_ms)
            if lres["ok"] and lres["value"]["status"] == "retest":
                g = judge_gates(cur_c["id"], now_ms)
                if not g["ok"] or g["value"]["state"] != "ready_to_land":
                    retest.append(cur_c["id"])
                    continue
                lres2 = land_card(cur_c["id"], "", False, cur_c["head_sha"], "", now_ms)
                if lres2["ok"] and lres2["value"]["status"] == "landed":
                    landed.append(cur_c["id"])
                elif lres2["ok"] and lres2["value"]["status"] == "conflict":
                    conflicts.append(cur_c["id"])
                else:
                    retest.append(cur_c["id"])
            elif lres["ok"] and lres["value"]["status"] == "conflict":
                conflicts.append(cur_c["id"])
            else:
                retest.append(cur_c["id"])
            continue

        lres = land_card(cur_c["id"], "", False, cur_c["head_sha"], "", now_ms)
        if lres["ok"]:
            status = lres["value"]["status"]
            if status == "landed":
                landed.append(cur_c["id"])
            elif status == "conflict":
                conflicts.append(cur_c["id"])
            else:
                retest.append(cur_c["id"])
    return {"ok": True, "landed": landed, "retest": retest, "conflicts": conflicts}

def test_merge_queue_retests_when_base_moves():
    store_reset()
    b0 = "1111111111111111111111111111111111111111"
    b1 = "2222222222222222222222222222222222222222"
    h1 = "aaaa111111111111111111111111111111111111"
    edges_setup_stream("s1", b0)
    bus_set_session("emma", "s0")
    bus_set_session("w1", "s1")
    bus_set_session("w2", "s2")
    assert_true(hook_seat("emma", "coordinator")["ok"], "coord")
    assert_true(set_identity("Emma", "emma@example.com", "id")["ok"], "id")
    assert_true(hook_seat("w1", "worker")["ok"], "w1")
    assert_true(hook_seat("w2", "worker")["ok"], "w2")
    assert_true(add_stream("s1", "mas-bandwidth/nexus")["ok"], "stream")
    assert_true(add_card("s1", "c1", ["game/sprint/x.star"], ["check"])["ok"], "c1")

    d = deal_card("c1", "w1", "work", 10)
    edges_setup_head("s1", "sprint/s1/c1", b0, h1, ["game/sprint/x.star"], "Emma", "emma@example.com", {"check": True})
    assert_true(finish_work(d["value"]["id"], d["value"]["gen"], "w1", h1, "Verdict: LAND\nHead: " + h1)["ok"], "finish")
    dr = deal_card("c1", "w2", "read", 20)
    assert_true(submit_read(dr["value"]["id"], dr["value"]["gen"], "w2", "yes")["ok"], "read")
    assert_true(judge_gates("c1", 30)["ok"], "gate green on b0")

    # Simulate base moving before merge queue executes; gate re-runs against moved base b1 (fail -> queued).
    edges_setup_stream("s1", b1)
    edges_setup_head("s1", "sprint/s1/c1", b1, h1, ["game/sprint/x.star"], "Emma", "emma@example.com", {"check": False})
    res = process_merge_queue("s1", 4, 40)
    assert_true(res["ok"] and "c1" in res["retest"], "moved base forces retest")
    assert_eq(store_get(KEY_CARD + "c1")["value"]["state"], "queued", "failing retest re-queues card cleanly")

    # Reject negative/zero/non-int batch_size and bad stream_name/now_ms instead of negative-slicing!
    assert_eq(process_merge_queue("s1", -1, 40)["code"], "invalid_batch_size", "negative batch_size refused")
    assert_eq(process_merge_queue("s1", 0, 40)["code"], "invalid_batch_size", "zero batch_size refused")
    assert_eq(process_merge_queue("s1", True, 40)["code"], "invalid_batch_size", "bool batch_size refused")
    assert_eq(process_merge_queue(123, 4, 40)["code"], "bad_request", "non-string stream refused")
    assert_eq(process_merge_queue("s1", 4, -5)["code"], "bad_request", "negative now_ms refused")
