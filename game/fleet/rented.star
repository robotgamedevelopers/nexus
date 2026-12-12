"""Game Layer S5: Rented Machine Cost, Return-By Alerts, and Unattached Volume Checks."""

load("records.star", "err", "ok_res")

def _days_from_civil(y, m, d):
    if m <= 2:
        y = y - 1
    era = y // 400
    yoe = y - era * 400
    m_adj = m + (-3 if m > 2 else 9)
    doy = (153 * m_adj + 2) // 5 + d - 1
    doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    return era * 146097 + doe - 719468

def _days_in_month(yr, mo):
    if mo in [1, 3, 5, 7, 8, 10, 12]:
        return 31
    if mo in [4, 6, 9, 11]:
        return 30
    leap = (yr % 4 == 0) and ((yr % 100 != 0) or (yr % 400 == 0))
    return 29 if leap else 28

def _is_ascii_digits(s):
    if type(s) != "string" or not s:
        return False
    for ch in s.elems():
        if ch < "0" or ch > "9":
            return False
    return True

def parse_rfc3339_ms(text):
    if type(text) != "string" or len(text) != 20:
        return None
    if text[4] != "-" or text[7] != "-" or text[10] != "T" or text[13] != ":" or text[16] != ":" or text[19] != "Z":
        return None
    dstr = text[0:4] + text[5:7] + text[8:10] + text[11:13] + text[14:16] + text[17:19]
    if not _is_ascii_digits(dstr):
        return None
    yr = int(text[0:4])
    mo = int(text[5:7])
    dy = int(text[8:10])
    hr = int(text[11:13])
    mn = int(text[14:16])
    sc = int(text[17:19])
    if yr < 1970 or mo < 1 or mo > 12 or hr > 23 or mn > 59 or sc > 59:
        return None
    if dy < 1 or dy > _days_in_month(yr, mo):
        return None
    days = _days_from_civil(yr, mo, dy)
    return (days * 86400 + hr * 3600 + mn * 60 + sc) * 1000

def parse_price_ten_thousandths(price_str):
    if type(price_str) != "string" or not price_str:
        return None
    parts = price_str.split(".")
    if len(parts) > 2 or not _is_ascii_digits(parts[0]):
        return None
    whole = int(parts[0]) * 10000
    frac = 0
    if len(parts) == 2:
        f = parts[1]
        if not _is_ascii_digits(f) or len(f) > 4:
            return None
        padded = f + "0" * (4 - len(f))
        frac = int(padded)
    return whole + frac

def format_usd_from_ten_thousandths(val):
    whole = val // 10000
    rem = val % 10000
    s = str(rem)
    return str(whole) + "." + ("0" * (4 - len(s))) + s

def report_rented(rows, now_ms, volumes = None):
    if type(rows) != "list":
        return err("bad_rows", "rows must be a list")
    if type(now_ms) != "int":
        return err("bad_time", "now_ms must be integer epoch ms")
    if volumes == None:
        volumes = []
    if type(volumes) != "list":
        return err("bad_volumes", "volumes must be a list")
    for r in rows:
        if type(r) != "dict" or type(r.get("name", "")) != "string" or not r.get("name", ""):
            return err("bad_rows", "each rented row must be a dict with string name")
    active_ids = {}
    bills = []
    overdue_alerts = []
    missing_return_alerts = []
    total_rate = 0
    total_cost = 0
    unknown = 0
    past_count = 0

    fault = host_fault_mode()

    for r in sorted(rows, key = lambda x: x["name"]):
        pid = r.get("provider_id", "")
        if type(pid) == "string" and pid:
            active_ids[pid] = r["name"]
        rat = parse_rfc3339_ms(r.get("rented_at", ""))
        rby = parse_rfc3339_ms(r.get("return_by", ""))
        rate = parse_price_ten_thousandths(r.get("price", ""))
        hours_ms = (now_ms - rat) if (rat != None and now_ms > rat) else 0
        hours_x100 = (hours_ms * 100) // 3600000
        known = rat != None and rate != None
        cost = 0
        if known:
            cost = (rate * hours_ms) // 3600000
            total_rate += rate
            total_cost += cost
        else:
            unknown += 1
        if rate != None and not known:
            total_rate += rate

        past = rby != None and now_ms > rby
        if past and fault != "overdueignored":
            past_count += 1
            overdue_alerts.append({
                "name": r["name"],
                "provider": r.get("provider", ""),
                "rented_by": r.get("rented_by", ""),
                "return_by": r.get("return_by", ""),
                "overdue_ms": now_ms - rby,
            })
        if rby == None:
            missing_return_alerts.append(r["name"])

        bills.append({
            "name": r["name"],
            "provider": r.get("provider", ""),
            "provider_id": r.get("provider_id", ""),
            "market": r.get("market", ""),
            "price": r.get("price", ""),
            "price_from": r.get("price_from", ""),
            "purpose": r.get("purpose", ""),
            "return_by": r.get("return_by", ""),
            "hours": str(hours_x100 // 100) + "." + ("0" if (hours_x100 % 100) < 10 else "") + str(hours_x100 % 100),
            "cost_usd": format_usd_from_ten_thousandths(cost) if known else "0.0000",
            "known": known,
            "past": past if fault != "overdueignored" else False,
        })

    unattached_volumes = []
    for v in volumes:
        if type(v) != "dict":
            return err("bad_volumes", "each volume entry must be a dict")
        att = v.get("attached_to", "")
        if type(att) != "string":
            att = ""
        vol_id = v.get("volume_id", "")
        vol_prov = v.get("provider", "")
        if not att or att not in active_ids:
            unattached_volumes.append({
                "volume_id": vol_id if type(vol_id) == "string" else "",
                "provider": vol_prov if type(vol_prov) == "string" else "",
                "size_gb": v.get("size_gb", 0) if (type(v.get("size_gb", 0)) == "int" and v.get("size_gb", 0) >= 0) else 0,
                "reason": "unattached" if not att else ("orphaned from unknown instance " + att),
            })

    return ok_res({
        "machines": bills,
        "total": {
            "machines": len(bills),
            "unknown": unknown,
            "past": past_count,
            "hourly_rate_usd": format_usd_from_ten_thousandths(total_rate),
            "daily_rate_usd": format_usd_from_ten_thousandths(total_rate * 24),
            "accrued_cost_usd": format_usd_from_ten_thousandths(total_cost),
        },
        "overdue_alerts": overdue_alerts,
        "missing_return_by": missing_return_alerts,
        "unattached_volumes": unattached_volumes,
    })

def walk_is_overdue_reported(is_overdue):
    rep = report_rented(
        [{"name": "m1", "provider": "latitude", "provider_id": "srv-1", "price": "1.00", "price_from": "provider",
          "purpose": "test", "rented_by": "emma", "rented_at": "2026-12-06T00:00:00Z",
          "return_by": "2026-12-06T01:00:00Z" if is_overdue else "2099-01-01T00:00:00Z"}],
        parse_rfc3339_ms("2026-12-06T02:00:00Z"),
    )
    return {"reported": len(rep["overdue_alerts"]) > 0}

def _assert(cond, msg):
    if not cond:
        fail(msg)

def test_rented():
    t0 = parse_rfc3339_ms("2026-12-06T00:00:00Z")
    t1 = parse_rfc3339_ms("2026-12-06T06:00:00Z")
    _assert(t1 - t0 == 6 * 3600 * 1000, "exact 6h elapsed ms")
    rows = [
        {"name": "aws-1", "provider": "aws", "provider_id": "i-111", "market": "spot", "price": "2.50", "price_from": "provider",
         "purpose": "soak", "rented_by": "emma", "rented_at": "2026-12-06T00:00:00Z", "return_by": "2026-12-06T04:00:00Z"},
        {"name": "lat-1", "provider": "latitude", "provider_id": "lat-22", "market": "", "price": "1.00", "price_from": "recalled",
         "purpose": "bench", "rented_by": "rowan", "rented_at": "2026-12-06T03:00:00Z", "return_by": ""},
    ]
    vols = [
        {"volume_id": "vol-1", "provider": "aws", "size_gb": 100, "attached_to": "i-111"},
        {"volume_id": "vol-orphan", "provider": "aws", "size_gb": 250, "attached_to": ""},
    ]
    rep = report_rented(rows, t1, vols)
    _assert(rep["total"]["machines"] == 2 and rep["total"]["past"] == 1, "overdue count exact")
    _assert(rep["total"]["hourly_rate_usd"] == "3.5000", "hourly rate aggregates cleanly")
    _assert(rep["total"]["accrued_cost_usd"] == "18.0000", "6h*2.5 + 3h*1.0 = $18.0000")
    _assert(len(rep["overdue_alerts"]) == 1 and rep["overdue_alerts"][0]["name"] == "aws-1", "overdue alert surfaced")
    _assert(rep["missing_return_by"] == ["lat-1"], "missing return_by flagged")
    _assert(len(rep["unattached_volumes"]) == 1 and rep["unattached_volumes"][0]["volume_id"] == "vol-orphan", "unattached volume surfaced")
    _assert(parse_rfc3339_ms("2026-02-29T00:00:00Z") == None and parse_rfc3339_ms("2024-02-29T00:00:00Z") != None, "leap year validation")
    _assert(parse_rfc3339_ms("2026-04-31T00:00:00Z") == None and parse_rfc3339_ms(None) == None, "invalid civil date and non-string rejected")
    rep_bad_rby = report_rented([{"name": "corrupt-1", "provider": "aws", "price": "1.00", "rented_at": "2026-12-06T00:00:00Z", "return_by": "not-a-timestamp"}], t1)
    _assert("corrupt-1" in rep_bad_rby["missing_return_by"], "unparseable return_by must trigger missing_return_by alert")
    _assert(parse_rfc3339_ms("\u00b2026-12-06T00:00:00Z") == None, "Unicode digit in timestamp refused without int() crash")
    _assert(parse_price_ten_thousandths("\u00b2.50") == None and parse_price_ten_thousandths("1.\u00b25") == None, "Unicode digit in price refused without int() crash")
    rep_nan_vol = report_rented(rows, t1, [{"volume_id": "vol-nan", "provider": "aws", "size_gb": float("nan"), "attached_to": ""}])
    _assert(rep_nan_vol["ok"] and rep_nan_vol["unattached_volumes"][0]["size_gb"] == 0, "NaN volume size_gb handled without int() crash")
    _assert(not report_rented(rows, float("nan"))["ok"], "NaN now_ms refused cleanly")
    rep_unhash_pid = report_rented(
        [{"name": "bad-pid", "provider": "aws", "provider_id": ["i-1"], "price": "1.00", "rented_at": "2026-12-06T00:00:00Z"}],
        t1,
        [{"volume_id": "v1", "provider": "aws", "size_gb": 10, "attached_to": ["i-1"]}],
    )
    _assert(rep_unhash_pid["ok"] and len(rep_unhash_pid["unattached_volumes"]) == 1, "unhashable provider_id/attached_to handled without crash")
    return True
