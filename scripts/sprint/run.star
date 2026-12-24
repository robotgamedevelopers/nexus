"""Scripting Layer S8: Deterministic sprint run_tick (reclaim, judge, merge queue, deal, stream completion)."""

__exports__ = ("run_tick",)

load(
    "scripts/sprint/schema.star",
    "ACTIVE_CARD_STATES",
    "KEY_CARD",
    "KEY_CONSUMER",
    "KEY_JUDGE",
    "KEY_META",
    "KEY_ROW",
    "KEY_STREAM",
)
load(
    "scripts/sprint/default.star",
    "DEFAULT_POLICY",
    "policy_with",
    "score_card",
    "select_reader_seat",
    "select_worker_seat",
)
load(
    "scripts/sprint/card_machine.star",
    "add_card",
    "add_stream",
    "deal_card",
    "finish_work",
    "hook_seat",
    "judge_gates",
    "release_consumer",
    "set_identity",
    "submit_read",
)
load("scripts/sprint/merge_queue.star", "process_merge_queue")

def _dependants_map(cards):
    deps = {}
    for c in cards:
        deps[c["id"]] = 0
    for c in cards:
        for n in c.get("needs", []):
            if n in deps:
                deps[n] = deps[n] + 1
    return deps

def _undo_deal(tc, summary, consumer, seat, step, why, claimed):
    """A deal whose claim or DEAL was refused is taken back at once: the consumer is returned (the card is queued
    again and the seat's hand is free, rather than counted loaded until the lease runs out) and a claim made for it
    is released. Each refusal, and any step of the undo that is itself refused, is recorded."""
    summary["refused"].append({"consumer": consumer["id"], "seat": seat, "step": step, "why": why})
    back = release_consumer(tc, consumer["id"], consumer["gen"], step + " refused: " + why)
    if not back["ok"]:
        summary["refused"].append({"consumer": consumer["id"], "seat": seat, "step": "return", "why": back.get("why", "")})
    if claimed:
        rel = jobs_try_reserve_release(seat)
        if not rel["ok"]:
            summary["refused"].append({"consumer": consumer["id"], "seat": seat, "step": "release", "why": rel["why"]})

def _after_deal(rows, seat, cfg):
    """The free seats once `seat` was dealt a card: its row as it is now, or without it when its hand is full."""
    out = []
    for r in rows:
        if r["name"] == seat:
            r = store_get(KEY_ROW + seat)["value"]
            if len(r["hand"]) >= cfg["max_in_hand"]:
                continue
        out.append(r)
    return out

def _without(rows, seat):
    return [r for r in rows if r["name"] != seat]

def run_tick(now_ms, policy_overrides = {}):
    tc = host_caller()
    if not tc or not tc.strip():
        return {"ok": False, "code": "refused", "why": "missing authenticated transport caller"}
    if not host_has_grant(tc, "sprint.coordinate"):
        return {"ok": False, "code": "forbidden", "why": tc + " lacks capability 'sprint.coordinate'"}
    cfg = policy_with(policy_overrides)
    meta_rec = store_get(KEY_META)
    coord = meta_rec["value"].get("coordinator", "") if meta_rec["exists"] else ""

    summary = {
        "reclaimed": [],
        "judged": [],
        "landed": [],
        "dealt_reads": [],
        "dealt_work": [],
        "streams_done": [],
        # An act the host refused (the bus a DEAL or STREAM DONE, the ledger a claim or its release): recorded,
        # undone where it was a deal, and the rest of the tick runs. A refused STREAM DONE is sent again next tick.
        "refused": [],
    }

    # 1. Advance any waiting sentinels whose needs all landed cleanly.
    all_c_items = store_prefix(KEY_CARD)
    c_by_id = {}
    c_vers = {}
    for item in all_c_items:
        c_by_id[item["value"]["id"]] = dict(item["value"])
        c_vers[item["value"]["id"]] = item["version"]
    for cid, c in c_by_id.items():
        if c["kind"] == "sentinel" and c["state"] == "waiting":
            ready = True
            for nid in c["needs"]:
                if nid not in c_by_id or c_by_id[nid]["state"] != "landed":
                    ready = False
                    break
            if ready:
                c["state"] = "landed"
                c["read_ok"] = True
                c["gate_ok"] = True
                c["paths_ok"] = True
                store_cas_tx({KEY_CARD + cid: c_vers[cid]}, {KEY_CARD + cid: c})

    # 2. Reclaim expired leases or offline seat hands.
    for item in store_prefix(KEY_CONSUMER):
        cons = item["value"]
        if cons["state"] not in ["dealt", "taken"]:
            continue
        r_rec = store_get(KEY_ROW + cons["seat"])
        offline = (not r_rec["exists"]) or (not r_rec["value"]["online"]) or r_rec["value"]["retired"]
        expired = cons["lease_until_ms"] <= now_ms
        if offline or expired:
            why = "offline seat reclaim" if offline else "lease expired"
            rel = release_consumer(tc, cons["id"], cons["gen"], why)
            if rel["ok"]:
                freed = jobs_try_reserve_release(cons["seat"])
                if not freed["ok"]:
                    summary["refused"].append({"consumer": cons["id"], "seat": cons["seat"], "step": "release", "why": freed["why"]})
                summary["reclaimed"].append(cons["id"])

    # 3. Run gates on judging cards.
    to_land = {}
    for item in store_prefix(KEY_CARD):
        c = item["value"]
        if c["state"] == "ready_to_land":
            to_land[c["stream"]] = True
        if c["state"] == "judging":
            jg = judge_gates(c["id"], now_ms)
            if jg["ok"]:
                summary["judged"].append(c["id"])
                to_land[c["stream"]] = True

    # 4. Run the merge queue of each unparked stream that may have a card to land. It reads every card, so it is not
    #    asked for the others.
    for s_item in store_prefix(KEY_STREAM):
        st = s_item["value"]
        if st["name"] not in to_land:
            continue
        mq = process_merge_queue(st["name"], cfg["merge_batch_size"], now_ms)
        if mq["ok"]:
            for l in mq["landed"]:
                summary["landed"].append(l)

    # 5. Refresh cards & rows, deal reads first, then highest-priority queued work. A seat the bus does not have
    #    live is never dealt (its DEAL could not reach it), nor one whose deal was refused earlier in this tick.
    #    The free seats are read once and followed from there: read again for every card, a sprint of a few hundred
    #    cards ran a tick out of its memory, and a tick that runs out leaves nothing.
    rows = []
    for r_item in store_prefix(KEY_ROW):
        r = r_item["value"]
        if r["role"] in ["worker", "reader"] and len(r["hand"]) < cfg["max_in_hand"] and bus_who(r["name"]) != "":
            rows.append(r)

    cards = [item["value"] for item in store_prefix(KEY_CARD)]
    dep_counts = _dependants_map(cards)
    reading_cards = sorted(
        [c for c in cards if c["state"] == "reading"],
        key = lambda c: (-score_card(c, dep_counts.get(c["id"], 0), cfg), c["id"]),
    )
    reviewers = {}
    if reading_cards:
        for c_item in store_prefix(KEY_CONSUMER):
            oc = c_item["value"]
            if oc["kind"] == "read" and oc["state"] in ["dealt", "taken", "done"]:
                at = oc["card_id"] + "@" + str(oc["attempt"])
                reviewers[at] = reviewers.get(at, []) + [oc["seat"]]
    for c in reading_cards:
        if not rows:
            break
        open_revs = reviewers.get(c["id"] + "@" + str(c["attempt"]), [])
        if len(open_revs) >= c["reviews_required"]:
            continue
        seat = select_reader_seat(rows, c, open_revs, cfg)
        if seat != None:
            dr = deal_card(c["id"], seat, "read", now_ms, cfg["read_lease_ms"])
            if dr["ok"]:
                sent = bus_try_send(seat, "DEAL", {"consumer": dr["value"]["id"], "gen": dr["value"]["gen"], "kind": "read"})
                if not sent["ok"]:
                    _undo_deal(tc, summary, dr["value"], seat, "deal", sent["why"], False)
                    rows = _without(rows, seat)
                    continue
                rows = _after_deal(rows, seat, cfg)
                summary["dealt_reads"].append(dr["value"]["id"])

    queued_cards = sorted(
        [c for c in cards if c["state"] == "queued" and c["kind"] == "producer"],
        key = lambda c: (-score_card(c, dep_counts.get(c["id"], 0), cfg), c["id"]),
    )
    no_seat = []  # tiers no free seat works at; a deal or a refusal only takes seats away
    for c in queued_cards:
        if not rows:
            break
        if c["tier"] in no_seat:
            continue
        seat = select_worker_seat(rows, c, cfg)
        if seat == None:
            no_seat.append(c["tier"])
        else:
            dw = deal_card(c["id"], seat, "work", now_ms, cfg["lease_ms"])
            if dw["ok"]:
                claimed = jobs_try_reserve_claim(seat, c["id"])
                if not claimed["ok"]:
                    _undo_deal(tc, summary, dw["value"], seat, "claim", claimed["why"], False)
                    rows = _without(rows, seat)
                    continue
                sent = bus_try_send(seat, "DEAL", {"consumer": dw["value"]["id"], "gen": dw["value"]["gen"], "kind": "work"})
                if not sent["ok"]:
                    _undo_deal(tc, summary, dw["value"], seat, "deal", sent["why"], True)
                    rows = _without(rows, seat)
                    continue
                rows = _after_deal(rows, seat, cfg)
                summary["dealt_work"].append(dw["value"]["id"])

    # 6. Stream completion check: emit STREAM DONE / STREAM DONE WITH FAILURES when active == 0,
    #    closing open land-rate judgements without looping retries. The mark and the coordinator's notice are committed
    #    together with the rest of the tick. A notice the bus refuses leaves the stream as it was, and the next tick
    #    sends it again (as v1 keeps its queue and resends).
    #    Counted in one pass over the cards as step 5 read them: a deal, or its undoing, leaves an active card active.
    active_in = {}
    failed_in = {}
    for c in cards:
        if c["state"] in ACTIVE_CARD_STATES:
            active_in[c["stream"]] = active_in.get(c["stream"], 0) + 1
        elif c["state"] == "failed":
            failed_in[c["stream"]] = failed_in.get(c["stream"], 0) + 1
    judge_items = None
    for s_item in store_prefix(KEY_STREAM):
        st = dict(s_item["value"])
        if active_in.get(st["name"], 0) == 0 and not st["done_emitted"]:
            failed_n = failed_in.get(st["name"], 0)
            outcome = "STREAM DONE WITH FAILURES" if failed_n > 0 else "STREAM DONE"
            st["done_emitted"] = True
            st["done_outcome"] = outcome
            expected = {s_item["key"]: s_item["version"]}
            writes = {s_item["key"]: st}
            if judge_items == None:
                judge_items = store_prefix(KEY_JUDGE)
            for j_item in judge_items:
                jv = j_item["value"]
                if jv["stream"] == st["name"] and jv["state"] == "open" and jv["kind"] == "land-rate":
                    jc = dict(jv)
                    jc["state"] = "closed"
                    jc["chosen"] = "stream_done"
                    jc["reason"] = "stream active=0; stopped land-rate checks"
                    jc["closed_by"] = "run"
                    expected[j_item["key"]] = j_item["version"]
                    writes[j_item["key"]] = jc
            if coord:
                sent = bus_try_send(coord, outcome, {"stream": st["name"], "failed": failed_n})
                if not sent["ok"]:
                    summary["refused"].append({"stream": st["name"], "seat": coord, "step": "stream_done", "why": sent["why"]})
                    continue
            if not store_cas_tx(expected, writes)["ok"]:
                # Its records were read in this call, so only a write from elsewhere can do this. The notice is staged
                # already: an error leaves all of the tick undone, rather than a notice without its mark.
                fail("stream " + st["name"] + " changed while the tick ran")
            summary["streams_done"].append({"stream": st["name"], "outcome": outcome})

    return summary

def test_run_tick_full_stream_and_lease_reclaim():
    store_reset()
    host_grants_set("emma", ["admin"])
    b0 = "1111111111111111111111111111111111111111"
    h1 = "aaaa111111111111111111111111111111111111"
    edges_setup_stream("s1", b0)
    bus_set_session("emma", "s0")
    bus_set_session("w1", "s1")
    bus_set_session("w2", "s2")
    host_caller_set("emma")
    assert_true(hook_seat("emma", "coordinator")["ok"], "coord")
    assert_true(set_identity("Emma", "emma@example.com", "id")["ok"], "id")
    host_caller_set("w1")
    assert_true(hook_seat("w1", "worker")["ok"], "w1")
    host_caller_set("w2")
    assert_true(hook_seat("w2", "worker")["ok"], "w2")
    host_caller_set("emma")
    assert_true(add_stream("s1", "mas-bandwidth/nexus")["ok"], "stream")
    assert_true(add_card("s1", "c1", ["scripts/sprint/x.star"], ["ok"])["ok"], "c1")

    # Tick 1 deals c1 to w1 (never coord).
    jobs_set_now_ms(1000)
    t1 = run_tick(1000)
    assert_eq(len(t1["dealt_work"]), 1, "c1 dealt")
    assert_eq(store_get(KEY_ROW + "emma")["value"]["hand"], [], "held coord stays empty")

    # Lease expires at 1000 + 600000 -> reclaim returns card and deals cleanly to w2.
    c1_cons = t1["dealt_work"][0]
    w_holder = store_get(KEY_CONSUMER + c1_cons)["value"]["seat"]
    other = "w2" if w_holder == "w1" else "w1"
    r_off = dict(store_get(KEY_ROW + w_holder)["value"])
    r_off["online"] = False
    store_cas_tx({KEY_ROW + w_holder: store_get(KEY_ROW + w_holder)["version"]}, {KEY_ROW + w_holder: r_off})
    jobs_set_now_ms(700000)
    t2 = run_tick(700000)
    assert_true(c1_cons in t2["reclaimed"], "offline holder card reclaimed")
    assert_eq(len(t2["dealt_work"]), 1, "reclaimed card immediately dealt to live seat")
    assert_eq(store_get(KEY_CONSUMER + t2["dealt_work"][0])["value"]["seat"], other, "dealt to live seat")

    # Finish work -> tick 3 deals peer read to re-onlined w_holder -> submit read -> tick 4 gates & lands & emits STREAM DONE.
    r_on = dict(store_get(KEY_ROW + w_holder)["value"])
    r_on["online"] = True
    store_cas_tx({KEY_ROW + w_holder: store_get(KEY_ROW + w_holder)["version"]}, {KEY_ROW + w_holder: r_on})
    d2 = store_get(KEY_CONSUMER + t2["dealt_work"][0])["value"]
    edges_setup_head("s1", "sprint/s1/c1", b0, h1, ["scripts/sprint/x.star"], "Emma", "emma@example.com", {"ok": True})
    host_caller_set(d2["seat"])
    assert_true(finish_work(d2["id"], d2["gen"], d2["seat"], h1, "Verdict: LAND\nHead: " + h1)["ok"], "finish")
    host_caller_set("emma")
    jobs_set_now_ms(701000)
    t3 = run_tick(701000)
    assert_eq(len(t3["dealt_reads"]), 1, "read dealt")
    rc = store_get(KEY_CONSUMER + t3["dealt_reads"][0])["value"]
    assert_true(rc["seat"] != d2["seat"], "reader != author")
    host_caller_set(rc["seat"])
    assert_true(submit_read(rc["id"], rc["gen"], rc["seat"], "yes")["ok"], "submit read")
    host_caller_set("emma")
    jobs_set_now_ms(702000)
    t4 = run_tick(702000)
    assert_eq(t4["landed"], ["c1"], "c1 landed by merge queue")
    assert_eq(t4["streams_done"], [{"stream": "s1", "outcome": "STREAM DONE"}], "STREAM DONE emitted")
