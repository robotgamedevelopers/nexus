"""Trace generator driving real S7/S8 Starlark modules for GameSprintTrace.tla."""

load("game/sprint/schema.star", "KEY_CARD", "KEY_CONSUMER", "KEY_JUDGE", "KEY_ROW", "new_judgement")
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
    seat_role = {}
    seat_held = {}
    seat_sess = {}
    seat_hand = {}
    all_cons = store_prefix(KEY_CONSUMER)

    for s in seats:
        r = store_get(KEY_ROW + s)["value"]
        seat_role[s] = r["role"] if r["role"] else "none"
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
    card_paths = {}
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
        card_paths[c] = ["in_scope"] if cv["paths_ok"] else []

    j_rec = store_get(KEY_JUDGE + "j-lr")
    land_rate_open = j_rec["exists"] and j_rec["value"]["state"] == "open"

    rec = {
        "op": op,
        "busGen": bus_gen,
        "seatRole": seat_role,
        "seatHeld": seat_held,
        "seatSession": seat_sess,
        "seatHand": seat_hand,
        "cardState": card_state,
        "cardAuthors": card_authors,
        "workHolders": work_holders,
        "cardReviewers": card_reviewers,
        "cardReadOk": card_read_ok,
        "cardGateOk": card_gate_ok,
        "cardPaths": card_paths,
        "landRateOpen": land_rate_open,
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
    hook_seat("coord", "coordinator", "sess1", "ai", ["pro"], True)
    set_identity("Emma Antigravity", "emma@example.com", "walk")
    hook_seat("w1", "worker", "sess1")
    hook_seat("w2", "worker", "sess1")
    add_stream("s1", "mas-bandwidth/nexus", "main", b0)
    add_card("s1", "c1", ["game/sprint/a.star"], ["ok"])
    add_card("s1", "c2", ["game/sprint/b.star"], ["ok"])
    j = new_judgement("j-lr", "c1", "s1", "land-rate", ["retry"], "walk", 0)
    store_cas_tx({KEY_JUDGE + "j-lr": 0}, {KEY_JUDGE + "j-lr": j})

    bus_gen = 1
    head_counter = 1
    rng = (seed * 1664525 + 1013904223) % 2147483647
    emitted = 0
    _snap("init", bus_gen)

    faulted = False
    for _ in range(steps * 8):
        if emitted >= steps + 12 and (faulty not in ["dealtoheld", "postdoneretry"] or faulted):
            break
        if emitted >= steps and stream_active_count("s1") == 0 and (faulty not in ["dealtoheld", "postdoneretry"] or faulted):
            break

        rng = (rng * 1103515245 + 12345) % 2147483647
        pick = (rng // 65536) % 10

        if faulty == "dealtoheld" and not faulted and emitted >= 2:
            # Force coord held + rehooked, then emit illegal deal_work to coord on a queued card!
            if store_get(KEY_ROW + "coord")["value"]["session"] != "sess" + str(bus_gen):
                if rehook_seat("coord", "sess" + str(bus_gen), emitted)["ok"]:
                    _snap("rehook", bus_gen, {"seat": "coord"})
                    emitted += 1
            if not store_get(KEY_ROW + "coord")["value"]["held"]:
                hold_target("coord", "row", "coord", "enforce hold")
                _snap("hold_seat", bus_gen, {"seat": "coord", "hold": True})
                emitted += 1
            for fc in ["c1", "c2"]:
                c_rec = store_get(KEY_CARD + fc)["value"]
                if c_rec["state"] == "queued":
                    snap = _build_snap("deal_work", bus_gen, {"card": fc, "seat": "coord"})
                    snap["seatHand"]["coord"] = list(snap["seatHand"]["coord"]) + [fc]
                    snap["cardState"][fc] = "working"
                    snap["workHolders"][fc] = ["coord"]
                    trace_emit(snap)
                    faulted = True
                    break
            if faulted:
                break

        # Rehook stale seats smoothly or let random rehook catch them.
        stale = []
        for s_name in ["coord", "w1", "w2"]:
            if store_get(KEY_ROW + s_name)["value"]["session"] != "sess" + str(bus_gen):
                stale.append(s_name)
        if stale and (pick == 1 or (rng % 2 == 0)):
            ts = stale[rng % len(stale)]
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
                res = rehook_seat(target_s, target_sess, emitted)
                if res["ok"]:
                    _snap("rehook", bus_gen, {"seat": target_s})
                    emitted += 1
                    continue

        if pick == 2 and faulty != "postdoneretry" and emitted < steps:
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

        if st == "queued" and emitted >= steps and faulty == "":
            for ws in ["w1", "w2"]:
                if store_get(KEY_ROW + ws)["value"]["held"]:
                    if unhold_target("coord", "row", ws, "drain")["ok"]:
                        _snap("hold_seat", bus_gen, {"seat": ws, "hold": False})
                        emitted += 1
                        break
        if st == "queued":
            if faulty == "":
                # Live guard probes: held coordinator and held workers MUST refuse deal_card!
                for probe_seat in ["coord", "w1", "w2"]:
                    if store_get(KEY_ROW + probe_seat)["value"]["held"]:
                        pr = deal_card(card_id, probe_seat, "work", emitted * 100)
                        if pr["ok"]:
                            _snap("deal_work", bus_gen, {"card": card_id, "seat": probe_seat})
                            emitted += 1
                            break
            if store_get(KEY_CARD + card_id)["value"]["state"] != "queued":
                continue
            worker = ["w1", "w2"][(rng // 7) % 2]
            res = deal_card(card_id, worker, "work", emitted * 100)
            if res["ok"]:
                _snap("deal_work", bus_gen, {"card": card_id, "seat": worker})
                emitted += 1
                continue
        elif st == "working":
            cons = _find_open_consumer(card_id, "work")
            if cons != None:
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
                fw = finish_work(cons["id"], cons["gen"], cons["seat"], head_sha, "Verdict: LAND\nHead: " + head_sha)
                if fw["ok"]:
                    _snap("finish_work", bus_gen, {"card": card_id, "seat": cons["seat"], "touched": ["in_scope"]})
                    emitted += 1
                    continue
        elif st == "reading":
            cons = _find_open_consumer(card_id, "read")
            if cons == None:
                if faulty == "" and len(c["author_seats"]) > 0:
                    # Live guard probe: author seat MUST be refused as reviewer!
                    auth_seat = c["author_seats"][0]
                    sr_probe = deal_card(card_id, auth_seat, "read", emitted * 100)
                    if sr_probe["ok"]:
                        _snap("deal_read", bus_gen, {"card": card_id, "seat": auth_seat})
                        emitted += 1
                        continue
                # Deal peer reviewer (never author)
                other = "w2" if "w1" in c["author_seats"] else "w1"
                dr = deal_card(card_id, other, "read", emitted * 100)
                if dr["ok"]:
                    _snap("deal_read", bus_gen, {"card": card_id, "seat": other})
                    emitted += 1
                    continue
            else:
                yes = True if (faulty == "postdoneretry" or emitted >= steps) else (((rng // 13) % 4) != 0)
                sr = submit_read(cons["id"], cons["gen"], cons["seat"], "yes" if yes else "fix", "" if yes else "a.star:1: tighten check")
                if sr["ok"]:
                    _snap("submit_read", bus_gen, {"card": card_id, "seat": cons["seat"], "yes": yes})
                    emitted += 1
                    continue
        elif st == "judging":
            gate_ok = True if (faulty == "postdoneretry" or emitted >= steps) else (((rng // 17) % 5) != 0)
            edges_setup_head("s1", c["branch"], c["base_sha"], c["head_sha"], c["paths"], "Emma Antigravity", "emma@example.com", {"ok": gate_ok})
            jg = judge_gates(card_id, emitted * 100)
            if jg["ok"]:
                _snap("run_gates", bus_gen, {"card": card_id, "ok": gate_ok})
                emitted += 1
                continue
        elif st == "ready_to_land":
            if faulty != "postdoneretry" and stream_active_count("s1") == 1 and emitted < steps - 1:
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
            # Live guard probe: retry_judgement MUST refuse once active == 0!
            post_rj = retry_judgement("coord", "j-lr", "post-done check")
            if post_rj["ok"]:
                _snap("retry_lr", bus_gen, {"retriedAfterDone": True})
                emitted += 1
            if faulty == "postdoneretry" and not faulted:
                _snap("retry_lr", bus_gen, {"retriedAfterDone": True})
                faulted = True
                emitted += 1
            break

        if stream_active_count("s1") > 0 and pick == 9 and faulty != "postdoneretry":
            rj = retry_judgement("coord", "j-lr", "check while active")
            if rj["ok"]:
                _snap("retry_lr", bus_gen)
                emitted += 1
                continue

        if stream_active_count("s1") == 0:
            post_rj = retry_judgement("coord", "j-lr", "post-done check")
            if post_rj["ok"]:
                _snap("retry_lr", bus_gen, {"retriedAfterDone": True})
                emitted += 1
            if faulty == "postdoneretry" and not faulted:
                _snap("retry_lr", bus_gen, {"retriedAfterDone": True})
                faulted = True
                emitted += 1
            break

    return emitted
