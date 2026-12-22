"""Trace generator driving real S7/S8 Starlark modules for GameSprintTrace.tla."""

load("scripts/sprint/schema.star", "KEY_CARD", "KEY_CONSUMER", "KEY_JUDGE", "KEY_ROW", "new_judgement")
load(
    "scripts/sprint/card_machine.star",
    "add_card",
    "add_stream",
    "deal_card",
    "finish_work",
    "hold_target",
    "hook_seat",
    "judge_gates",
    "land_card",
    "rehook_seat",
    "retry_judgement",
    "set_identity",
    "stream_active_count",
    "submit_read",
    "take_consumer",
    "unhold_target",
)

def _build_snap(op, bus_gen, base_extra = {}):
    seats = ["coord", "w1", "w2"]
    cards = ["c1", "c2"]
    seat_held = {}
    seat_sess = {}
    seat_hand = {}
    all_cons = store_prefix(KEY_CONSUMER)

    for s in seats:
        r = store_get(KEY_ROW + s)["value"]
        seat_held[s] = r["held"]
        seat_sess[s] = 1 if r["session"] == "sess1" else (2 if r["session"] == "sess2" else 0)
        hand_cards = []
        for cid in r["hand"]:
            cr = store_get(KEY_CONSUMER + cid)
            if cr["exists"]:
                p = cr["value"]["card_id"]
                if p not in hand_cards:
                    hand_cards.append(p)
        seat_hand[s] = hand_cards

    card_state = {}
    card_authors = {}
    work_holders = {}
    card_reviewers = {}
    card_read_ok = {}
    card_gate_ok = {}
    for c in cards:
        cv = store_get(KEY_CARD + c)["value"]
        card_state[c] = cv["state"]
        card_authors[c] = list(cv["author_seats"])
        work_holders[c] = [cv["owner_seat"]] if cv["state"] == "working" and cv["owner_seat"] else []
        revs = []
        for item in all_cons:
            cons = item["value"]
            if cons["card_id"] == c and cons["kind"] == "read" and cons["state"] in ["dealt", "taken"]:
                if cons["seat"] not in revs:
                    revs.append(cons["seat"])
        card_reviewers[c] = revs
        card_read_ok[c] = cv["read_ok"]
        card_gate_ok[c] = cv["gate_ok"]

    rec = {
        "op": op,
        "busGen": bus_gen,
        "seatHeld": seat_held,
        "seatSession": seat_sess,
        "seatHand": seat_hand,
        "cardState": card_state,
        "cardAuthors": card_authors,
        "workHolders": work_holders,
        "cardReviewers": card_reviewers,
        "cardReadOk": card_read_ok,
        "cardGateOk": card_gate_ok,
        "retriedAfterDone": False,
    }
    for k, v in base_extra.items():
        rec[k] = v
    return rec

def _snap(op, bus_gen, base_extra = {}):
    rec = _build_snap(op, bus_gen, base_extra)
    trace_emit(rec)
    return rec

def _find_open_consumer(card_id, kind):
    for item in store_prefix(KEY_CONSUMER):
        cons = item["value"]
        if cons["card_id"] == card_id and cons["kind"] == kind and cons["state"] in ["dealt", "taken"]:
            return cons
    return None

def run_walk(seed, steps, faulty = ""):
    store_reset()
    b0 = "1111111111111111111111111111111111111111"
    edges_setup_stream("s1", b0)
    bus_set_session("coord", "sess1")
    bus_set_session("w1", "sess1")
    bus_set_session("w2", "sess1")
    host_grants_set("coord", ["admin"])
    host_caller_set("coord")
    hook_seat("coord", "coordinator", "sess1", "ai", ["pro"])
    set_identity("Emma Antigravity", "emma@example.com", "walk")
    host_caller_set("w1")
    hook_seat("w1", "worker", "sess1")
    host_caller_set("w2")
    hook_seat("w2", "worker", "sess1")
    host_caller_set("coord")
    add_stream("s1", "mas-bandwidth/nexus", "main", b0)
    add_card("s1", "c1", ["scripts/sprint/a.star"], ["ok"])
    add_card("s1", "c2", ["scripts/sprint/b.star"], ["ok"])
    j = new_judgement("j-lr", "c1", "s1", "land-rate", ["retry"], "walk", 0)
    store_cas_tx({KEY_JUDGE + "j-lr": 0}, {KEY_JUDGE + "j-lr": j})

    bus_gen = 1
    head_counter = 1
    rng = (seed * 1664525 + 1013904223) % 2147483647
    emitted = 0
    _snap("init", bus_gen)

    faulted = False
    for _ in range(steps * 4):
        if emitted >= steps and (faulty != "dealtoheld" or faulted):
            break

        rng = (rng * 1103515245 + 12345) % 2147483647
        pick = (rng // 65536) % 10

        host_caller_set("coord")
        if faulty == "dealtoheld" and not faulted and emitted >= steps - 2:
            # Force coord held, then emit illegal deal_work to coord!
            if not store_get(KEY_ROW + "coord")["value"]["held"]:
                hold_target("coord", "row", "coord", "enforce hold")
                _snap("hold_seat", bus_gen, {"seat": "coord", "hold": True})
                emitted += 1
            c_rec = store_get(KEY_CARD + "c1")["value"]
            if c_rec["state"] == "queued":
                snap = _build_snap("deal_work", bus_gen, {"card": "c1", "seat": "coord"})
                snap["seatHand"]["coord"] = ["c1"]
                snap["cardState"]["c1"] = "working"
                snap["workHolders"]["c1"] = ["coord"]
                trace_emit(snap)
                faulted = True
                break

        # Rehook stale seats smoothly or let random rehook catch them.
        stale = []
        for s_name in ["coord", "w1", "w2"]:
            if store_get(KEY_ROW + s_name)["value"]["session"] != "sess" + str(bus_gen):
                stale.append(s_name)
        if stale and (pick == 1 or (rng % 2 == 0)):
            ts = stale[rng % len(stale)]
            host_caller_set(ts)
            if rehook_seat(ts, "sess" + str(bus_gen), emitted)["ok"]:
                _snap("rehook", bus_gen, {"seat": ts})
                emitted += 1
                continue

        if pick == 0 and bus_gen == 1:
            bus_gen = 2
            bus_set_session("coord", "sess2")
            bus_set_session("w1", "sess2")
            bus_set_session("w2", "sess2")
            _snap("restart_bus", bus_gen)
            emitted += 1
            continue

        if pick == 1:
            target_s = ["coord", "w1", "w2"][rng % 3]
            r = store_get(KEY_ROW + target_s)["value"]
            target_sess = "sess" + str(bus_gen)
            if r["session"] != target_sess:
                host_caller_set(target_s)
                res = rehook_seat(target_s, target_sess, emitted)
                if res["ok"]:
                    _snap("rehook", bus_gen, {"seat": target_s})
                    emitted += 1
                    continue

        if pick == 2:
            target_s = ["w1", "w2"][rng % 2]
            r = store_get(KEY_ROW + target_s)["value"]
            if r["held"]:
                if unhold_target("coord", "row", target_s, "resume")["ok"]:
                    _snap("hold_seat", bus_gen, {"seat": target_s, "hold": False})
                    emitted += 1
                    continue
            else:
                if hold_target("coord", "row", target_s, "pause")["ok"]:
                    _snap("hold_seat", bus_gen, {"seat": target_s, "hold": True})
                    emitted += 1
                    continue

        # Ensure progress across cards cleanly
        card_id = ["c1", "c2"][(rng // 3) % 2]
        c = store_get(KEY_CARD + card_id)["value"]
        st = c["state"]

        if st == "queued":
            worker = ["w1", "w2"][(rng // 7) % 2]
            res = deal_card(card_id, worker, "work", emitted * 100)
            if res["ok"]:
                _snap("deal_work", bus_gen, {"card": card_id, "seat": worker})
                emitted += 1
                continue
        elif st == "working":
            cons = _find_open_consumer(card_id, "work")
            if cons != None:
                host_caller_set(cons["seat"])
                if cons["state"] == "dealt":
                    take_consumer(cons["id"], cons["gen"], cons["seat"], emitted * 100 + 1)
                head_counter += 1
                hx = "a" * 34 + "{:06x}".format(head_counter) if False else ""
                # Build exact 40-hex string using pure Starlark hex digits
                digits = "0123456789abcdef"
                n = head_counter
                suf = ""
                for _ in range(6):
                    suf = digits[n % 16] + suf
                    n = n // 16
                head_sha = "cafe000000000000000000000000000000" + suf
                edges_setup_head("s1", c["branch"], c["base_sha"], head_sha, c["paths"], "Emma Antigravity", "emma@example.com", {"ok": True})
                host_caller_set(cons["seat"])
                fw = finish_work(cons["id"], cons["gen"], cons["seat"], head_sha, "Verdict: LAND\nHead: " + head_sha)
                if fw["ok"]:
                    _snap("finish_work", bus_gen, {"card": card_id, "seat": cons["seat"], "touched": ["in_scope"]})
                    emitted += 1
                    continue
        elif st == "reading":
            cons = _find_open_consumer(card_id, "read")
            if cons == None:
                # Deal peer reviewer (never author)
                other = "w2" if "w1" in c["author_seats"] else "w1"
                dr = deal_card(card_id, other, "read", emitted * 100)
                if dr["ok"]:
                    _snap("deal_read", bus_gen, {"card": card_id, "seat": other})
                    emitted += 1
                    continue
            else:
                yes = ((rng // 13) % 4) != 0
                host_caller_set(cons["seat"])
                sr = submit_read(cons["id"], cons["gen"], cons["seat"], "yes" if yes else "fix", "" if yes else "a.star:1: tighten check")
                if sr["ok"]:
                    _snap("submit_read", bus_gen, {"card": card_id, "seat": cons["seat"], "yes": yes})
                    emitted += 1
                    continue
        elif st == "judging":
            gate_ok = ((rng // 17) % 5) != 0
            edges_setup_head("s1", c["branch"], c["base_sha"], c["head_sha"], c["paths"], "Emma Antigravity", "emma@example.com", {"ok": gate_ok})
            jg = judge_gates(card_id, emitted * 100)
            if jg["ok"]:
                _snap("run_gates", bus_gen, {"card": card_id, "ok": gate_ok})
                emitted += 1
                continue
        elif st == "ready_to_land":
            if stream_active_count("s1") == 1 and emitted < steps - 1:
                pass
            else:
                lc = land_card(card_id, "", False, c["head_sha"], "", emitted * 100)
                if lc["ok"] and lc["value"]["status"] == "landed":
                    _snap("land_card", bus_gen, {"card": card_id})
                    emitted += 1
                    continue
                if lc["ok"] and lc["value"]["status"] == "retest":
                    _snap("retest_base", bus_gen, {"card": card_id})
                    emitted += 1
                    continue
        elif st == "landed" and stream_active_count("s1") == 0:
            # Reset epoch cleanly for continuous trace steps (or retry only while active > 0)
            break

        if stream_active_count("s1") > 0 and pick == 9:
            rj = retry_judgement("coord", "j-lr", "check while active")
            if rj["ok"]:
                _snap("retry_lr", bus_gen)
                emitted += 1
                continue

        # Fallback: restart or re-cycle if needed
        if stream_active_count("s1") == 0:
            break

    # If faulty_dealtoheld wasn't triggered because cards landed early, emit clean trace on next fresh cycle!
    if faulty == "dealtoheld" and not faulted:
        snap = _build_snap("deal_work", bus_gen, {"card": "c1", "seat": "coord"})
        snap["seatHand"]["coord"] = ["c1"]
        snap["cardState"]["c1"] = "working"
        snap["workHolders"]["c1"] = ["coord"]
        trace_emit(snap)

    return emitted
