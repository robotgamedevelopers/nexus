"""Plan one hands placement from the server’s authoritative snapshot."""

load("hands_capacity.star", "capacity", "health")

def host_refusal(host, slots, weight):
    """Return an empty string for an eligible host or a refusal reason.

    The host inventory supplies hands eligibility, health state, and a Studio
    flag. The caller supplies free slots after load and reservations.
    """
    if type(host) != "dict":
        return "invalid host record"

    hands = host.get("hands")
    if hands == "never":
        return "host excludes hands placement"
    if hands != "eligible":
        return "unknown host hands eligibility"

    state = host.get("state")
    if state in ["suspect", "down", "draining"]:
        return "host is " + state
    if state != "healthy":
        return "unknown host health state"

    studio = host.get("studio")
    if type(studio) != "bool":
        return "invalid Studio flag"
    if weight == "light":
        required = 1
    elif weight == "heavy":
        if studio:
            return "Studio accepts only light work"
        required = 4
    else:
        return "unknown task weight"

    if type(slots) != "int" or slots < 0:
        return "invalid free slot count"
    if slots < required:
        return "insufficient free slots"
    return ""

def prefer_host(left, right, repo):
    """Return whether left ranks ahead of right for repo."""
    left_warm = repo in left["warm_repos"]
    right_warm = repo in right["warm_repos"]
    if left_warm != right_warm:
        return left_warm
    if left["available_slots"] != right["available_slots"]:
        return left["available_slots"] > right["available_slots"]
    return left["name"] < right["name"]

def queue_heads(tasks):
    """Return each AI's oldest pending task in submission order."""
    seen = {}
    heads = []
    for task in tasks:
        ai = task["ai"]
        if ai and ai not in seen:
            seen[ai] = True
            heads.append(task)
    return heads

def prefer_task(left, right, active_slots, last_ai):
    """Prefer the AI using fewer slots, then rotate in lexical AI order."""
    left_ai = left["ai"]
    right_ai = right["ai"]
    left_slots = active_slots.get(left_ai, 0)
    right_slots = active_slots.get(right_ai, 0)
    if left_slots != right_slots:
        return left_slots < right_slots

    # A missing cursor starts at the first AI in lexical order.
    # Otherwise, visit names strictly after the cursor before wrapping.
    if last_ai:
        left_after_cursor = left_ai > last_ai
        right_after_cursor = right_ai > last_ai
        if left_after_cursor != right_after_cursor:
            return left_after_cursor
    return left_ai < right_ai

def _result(status, task = "", host = "", slots = 0, reason = ""):
    return {"status": status, "task": task, "host": host, "slots": slots, "reason": reason}

def _host_snapshots(hosts, reserved, now):
    snapshots = {}
    studio_seen = False
    for host in hosts:
        if type(host) != "dict":
            return (None, "invalid or duplicate host name")
        name = host.get("name")
        if type(name) != "string" or not name or name in snapshots:
            return (None, "invalid or duplicate host name")
        studio = host.get("studio")
        if type(studio) == "bool" and studio:
            if studio_seen:
                return (None, "multiple Studio host records")
            studio_seen = True
        warm_repos = host.get("warm_repos", [])
        slots_after_load = capacity(host)["available"]
        snapshots[name] = {
            "name": name,
            "hands": host.get("hands"),
            "state": health(host, now),
            "studio": studio,
            "available_slots": max(0, slots_after_load - reserved.get(name, 0)),
            "slots_after_load": slots_after_load,
            "warm_repos": warm_repos if type(warm_repos) == "list" else [],
        }
    return (snapshots, "")

def _choose_host(snapshots, task, protected_host = "", before_allocations = False):
    slot_key = "slots_after_load" if before_allocations else "available_slots"
    explicit = task.get("host", "")
    if explicit:
        host = snapshots.get(explicit)
        if host == None:
            return (None, "requested host is unknown")
        reason = host_refusal(host, host[slot_key], task["weight"])
        if reason or explicit == protected_host:
            return (None, reason)
        return (host, "")

    best = None
    for host in snapshots.values():
        if host["name"] == protected_host or host_refusal(host, host[slot_key], task["weight"]):
            continue
        if best == None or prefer_host(host, best, task["repo"]):
            best = host
    return (best, "")

def plan_next(hosts, tasks, allocations, now, last_ai = ""):
    """Plan one placement or return an explicit-host refusal if none can run.

    Tasks are validated records in submission order. The caller provides an
    authoritative host and allocation snapshot with at most one Studio record.
    Keep allocations whose lease expired until termination is confirmed.
    Measured load_slots excludes the listed allocations. A placement requires
    an atomic reservation against that snapshot before starting any work.
    """
    reserved = {}
    active = {}
    for allocation in allocations:
        if type(allocation) != "dict":
            return _result("invalid", reason = "invalid allocation record")
        host = allocation.get("host")
        ai = allocation.get("ai")
        slots = allocation.get("slots")
        if type(host) != "string" or not host or type(ai) != "string" or not ai or type(slots) != "int" or slots <= 0:
            return _result("invalid", reason = "invalid allocation record")
        reserved[host] = reserved.get(host, 0) + slots
        active[ai] = active.get(ai, 0) + slots

    snapshots, snapshot_error = _host_snapshots(hosts, reserved, now)
    if snapshot_error:
        return _result("invalid", reason = snapshot_error)

    best_task = None
    best_host = None
    refused_task = None
    refusal = ""
    blocked_heavy = None
    protected_host = None
    runnable = []
    for task in queue_heads(tasks):
        host, reason = _choose_host(snapshots, task)
        if reason and (refused_task == None or prefer_task(task, refused_task, active, last_ai)):
            refused_task = task
            refusal = task["host"] + ": " + reason
        if host != None:
            runnable.append((task, host))
            if best_task == None or prefer_task(task, best_task, active, last_ai):
                best_task = task
                best_host = host
        elif (
            task["weight"] == "heavy" and
            not task.get("host") and
            (blocked_heavy == None or prefer_task(task, blocked_heavy, active, last_ai))
        ):
            future_host, _ = _choose_host(snapshots, task, before_allocations = True)
            if future_host != None:
                blocked_heavy = task
                protected_host = future_host["name"]

    # Let existing hands allocations drain on one host for a higher-priority
    # heavy head. Only protect capacity already free of measured external load.
    if (
        blocked_heavy != None and
        best_host != None and
        best_host["name"] == protected_host and
        prefer_task(blocked_heavy, best_task, active, last_ai)
    ):
        best_task = None
        best_host = None
        for task, host in runnable:
            if host["name"] == protected_host:
                host, _ = _choose_host(snapshots, task, protected_host = protected_host)
            if host != None and (best_task == None or prefer_task(task, best_task, active, last_ai)):
                best_task = task
                best_host = host
    if best_task != None:
        slots = 4 if best_task["weight"] == "heavy" else 1
        return _result("placed", best_task["id"], best_host["name"], slots)
    if refused_task != None:
        return _result("refused", reason = refused_task["id"] + ": " + refusal)
    return _result("waiting")
