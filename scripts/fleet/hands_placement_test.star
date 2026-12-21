"""Synthetic tests discovered by the fleet Starlark harness."""

load("hands_capacity.star", "capacity", "health", "lease_expired")
load("hands_placement.star", "host_refusal", "plan_next", "prefer_host", "prefer_task", "queue_heads")

CAPACITY_CASES = [
    (None, 0, 0),
    # CPU limits capacity and the odd core is rounded down.
    ({"cores": 15, "ram_gb": 64, "studio": False, "load_slots": 0}, 7, 7),
    # RAM limits capacity and the partial slot is rounded down.
    ({"cores": 32, "ram_gb": 23, "studio": False, "load_slots": 0}, 5, 5),
    # A host with fewer than two cores cannot supply a slot.
    ({"cores": 1, "ram_gb": 8, "studio": False, "load_slots": 0}, 0, 0),
    # An explicit cap lowers capacity, including a cap of zero.
    ({"cores": 16, "ram_gb": 32, "studio": False, "hands_slots": 3, "load_slots": 1}, 3, 2),
    ({"cores": 16, "ram_gb": 32, "studio": False, "hands_slots": 0, "load_slots": 0}, 0, 0),
    ({"cores": 8, "ram_gb": 32, "studio": False, "hands_slots": 6, "load_slots": 0}, 4, 4),
    # The Studio cap works with or without a configured cap.
    ({"cores": 24, "ram_gb": 64, "studio": True, "load_slots": 1}, 4, 3),
    ({"cores": 24, "ram_gb": 64, "studio": True, "hands_slots": 6, "load_slots": 0}, 4, 4),
    ({"cores": 24, "ram_gb": 64, "studio": True, "hands_slots": 2, "load_slots": 0}, 2, 2),
    # Load consumes availability without changing total capacity.
    ({"cores": 12, "ram_gb": 32, "studio": False, "load_slots": 2}, 6, 4),
    ({"cores": 12, "ram_gb": 32, "studio": False, "load_slots": 6}, 6, 0),
    ({"cores": 12, "ram_gb": 32, "studio": False, "load_slots": 9}, 6, 0),
]

HEALTH_CASES = [
    (None, 100, "down"),
    ({"last_heartbeat": 100}, 100, "healthy"),  # Age zero.
    ({"last_heartbeat": 71, "draining": False}, 100, "healthy"),  # Age 29.
    ({"last_heartbeat": 70}, 100, "suspect"),  # Age 30.
    ({"last_heartbeat": 41}, 100, "suspect"),  # Age 59.
    ({"last_heartbeat": 40}, 100, "down"),  # Age 60.
    ({"last_heartbeat": 39}, 100, "down"),  # Age 61.
    ({}, 100, "down"),
    ({"last_heartbeat": 101}, 100, "down"),
    ({"last_heartbeat": "100"}, 100, "down"),
    ({"last_heartbeat": True}, 1, "down"),
    ({"last_heartbeat": 100, "draining": 0}, 100, "down"),
    ({"last_heartbeat": 100, "draining": ""}, 100, "down"),
    ({"last_heartbeat": 100, "draining": True}, 100, "draining"),
    ({"last_heartbeat": 70, "draining": True}, 100, "draining"),
    ({"last_heartbeat": 40, "draining": True}, 100, "draining"),
    ({"last_heartbeat": 101, "draining": True}, 100, "draining"),
    ({"draining": True}, 100, "draining"),
]

_WORKER = {"hands": "eligible", "state": "healthy", "studio": False}
_STUDIO = {"hands": "eligible", "state": "healthy", "studio": True}

# Each tuple contains the host record, free slots, task weight, and expected eligibility.
ELIGIBILITY_CASES = [
    (_WORKER, 0, "light", False),
    (_WORKER, 1, "light", True),
    (_WORKER, 3, "heavy", False),
    (_WORKER, 4, "heavy", True),
    (_WORKER, 5, "heavy", True),
    (_STUDIO, 0, "light", False),
    (_STUDIO, 1, "light", True),
    (_STUDIO, 5, "heavy", False),
    (_WORKER, -1, "light", False),
    (_WORKER, 5, "unknown", False),
    ({"hands": "never", "state": "healthy", "studio": False}, 5, "light", False),
    ({"hands": "eligible", "state": "suspect", "studio": False}, 5, "light", False),
    ({"hands": "eligible", "state": "down", "studio": False}, 5, "light", False),
    ({"hands": "eligible", "state": "draining", "studio": False}, 5, "light", False),
    ({"hands": "unknown", "state": "healthy", "studio": False}, 5, "light", False),
    ({"hands": "eligible", "state": "unknown", "studio": False}, 5, "light", False),
    ({"hands": "eligible", "state": "healthy", "studio": "false"}, 5, "light", False),
    ({"state": "healthy", "studio": False}, 5, "light", False),
    ({"hands": "eligible", "studio": False}, 5, "light", False),
    ({"hands": "eligible", "state": "healthy"}, 5, "light", False),
]

_REPO = "team/app"
_OTHER_REPO = "team/tools"
_ALPHA = {"name": "alpha", "available_slots": 4, "warm_repos": [_OTHER_REPO]}
_BETA = {"name": "beta", "available_slots": 4, "warm_repos": []}
_BETA_LARGE = {"name": "beta", "available_slots": 6, "warm_repos": []}
_ALPHA_WARM = {"name": "alpha", "available_slots": 4, "warm_repos": [_REPO]}
_BETA_WARM = {"name": "beta", "available_slots": 4, "warm_repos": [_OTHER_REPO, _REPO]}
_BETA_WARM_SMALL = {"name": "beta", "available_slots": 1, "warm_repos": [_REPO]}

PREFERENCE_CASES = [
    # Warmth for the requested repository outranks capacity and name.
    (_BETA_WARM_SMALL, _ALPHA, _REPO, True),
    (_ALPHA, _BETA_WARM_SMALL, _REPO, False),
    # Capacity decides between equally warm or equally cold hosts.
    (_BETA_LARGE, _ALPHA, _REPO, True),
    (_ALPHA, _BETA_LARGE, _REPO, False),
    (_ALPHA_WARM, _BETA_WARM_SMALL, _REPO, True),
    # Matching capacity and warmth are ordered lexicographically by name.
    (_ALPHA, _BETA, _REPO, True),
    (_BETA, _ALPHA, _REPO, False),
    (_ALPHA_WARM, _BETA_WARM, _REPO, True),
    (_BETA_WARM, _ALPHA_WARM, _REPO, False),
    (_ALPHA_WARM, _ALPHA_WARM, _REPO, False),
]

_ALPHA_FIRST = {"ai": "alpha", "id": "alpha-8"}
_ALPHA_LATER = {"ai": "alpha", "id": "alpha-2"}
_BRAVO_FIRST = {"ai": "bravo", "id": "bravo-4"}
_BRAVO_LATER = {"ai": "bravo", "id": "bravo-1"}
_CHARLIE = {"ai": "charlie", "id": "charlie-1"}
_UNASSIGNED = {"ai": "", "id": "unassigned-1"}

# Each tuple contains the submitted tasks and the selected task IDs in order.
QUEUE_CASES = [
    ([], []),
    ([_ALPHA_FIRST], ["alpha-8"]),
    ([_ALPHA_FIRST, _ALPHA_LATER], ["alpha-8"]),
    (
        [_BRAVO_FIRST, _ALPHA_FIRST, _BRAVO_LATER, _CHARLIE, _ALPHA_LATER],
        ["bravo-4", "alpha-8", "charlie-1"],
    ),
    ([_UNASSIGNED, _BRAVO_FIRST, _UNASSIGNED], ["bravo-4"]),
]

# Each tuple contains two tasks, active slots by AI, the cursor, and whether left wins.
FAIR_CASES = [
    # Slot counts take precedence over alphabetical and cursor order.
    (_CHARLIE, _ALPHA_FIRST, {"charlie": 1, "alpha": 2}, "bravo", True),
    (_BRAVO_FIRST, _ALPHA_FIRST, {"bravo": 2, "alpha": 1}, "alpha", False),
    (_CHARLIE, _ALPHA_FIRST, {"alpha": 1}, "", True),
    (_ALPHA_FIRST, _CHARLIE, {"alpha": 1}, "", False),
    # Equal counts start alphabetically when there is no cursor.
    (_ALPHA_FIRST, _BRAVO_FIRST, {"alpha": 1, "bravo": 1}, "", True),
    (_BRAVO_FIRST, _ALPHA_FIRST, {}, "", False),
    # Visit names strictly after the cursor first, in alphabetical order.
    (_BRAVO_FIRST, _ALPHA_FIRST, {}, "alpha", True),
    (_ALPHA_FIRST, _BRAVO_FIRST, {}, "alpha", False),
    (_BRAVO_FIRST, _CHARLIE, {}, "alpha", True),
    (_CHARLIE, _ALPHA_FIRST, {}, "beta", True),
    # Wrap to the smallest name when every candidate is at or before the cursor.
    (_ALPHA_FIRST, _BRAVO_FIRST, {}, "charlie", True),
    (_BRAVO_FIRST, _ALPHA_FIRST, {}, "bravo", False),
    (_ALPHA_FIRST, _ALPHA_LATER, {}, "charlie", False),
]

LEASE_CASES = [
    (100, 100, False),  # Renewal just received.
    (41, 100, False),  # Age 59 seconds.
    (40, 100, True),  # Age 60 seconds.
    (39, 100, True),  # Age 61 seconds.
    (None, 100, True),  # No renewal received.
    (100, None, True),
    ("100", 100, True),
    (100, "100", True),
    (True, 1, True),
    (1, True, True),
    (101, 100, True),  # Future renewal timestamp.
]

_SCHED_NOW = 100
_SCHED_STUDIO = {
    "name": "studio",
    "hands": "eligible",
    "studio": True,
    "cores": 16,
    "ram_gb": 32,
    "load_slots": 0,
    "last_heartbeat": _SCHED_NOW,
    "warm_repos": ["sample"],
}
_SCHED_REMOTE = {
    "name": "remote",
    "hands": "eligible",
    "studio": False,
    "cores": 16,
    "ram_gb": 32,
    "load_slots": 2,
    "last_heartbeat": _SCHED_NOW,
}

_SCHED_ALPHA_FIRST = {"id": "alpha-8", "ai": "alpha", "repo": "sample", "weight": "light"}
_SCHED_ALPHA_LATER = {"id": "alpha-2", "ai": "alpha", "repo": "sample", "weight": "light"}
_SCHED_BRAVO = {"id": "bravo-1", "ai": "bravo", "repo": "sample", "weight": "light"}
_SCHED_PINNED = {"id": "alpha-pinned", "ai": "alpha", "repo": "sample", "weight": "light", "host": "remote"}
_SCHED_HEAVY = {"id": "alpha-heavy", "ai": "alpha", "repo": "sample", "weight": "heavy"}

_SCHED_ALPHA_ACTIVE = {"ai": "alpha", "host": "remote", "slots": 1}
_SCHED_REMOTE_FULL = {"ai": "charlie", "host": "remote", "slots": 6}
_SCHED_STUDIO_FULL = {"ai": "delta", "host": "studio", "slots": 4}

# Tuples hold hosts, tasks, allocations, now, last_ai, expected task ID, and
# expected host name. Empty expected strings indicate no placement.
SCHEDULER_CASES = [
    ([_SCHED_STUDIO, _SCHED_REMOTE], [], [], _SCHED_NOW, "", "", ""),
    # Warm affinity wins even when the other host has more free slots.
    ([_SCHED_REMOTE, _SCHED_STUDIO], [_SCHED_ALPHA_FIRST], [], _SCHED_NOW, "", "alpha-8", "studio"),
    # An explicit target overrides the warmer host.
    ([_SCHED_STUDIO, _SCHED_REMOTE], [_SCHED_PINNED], [], _SCHED_NOW, "", "alpha-pinned", "remote"),
    # Reservations consume the remote's six slots left after measured load.
    ([_SCHED_REMOTE, _SCHED_STUDIO], [_SCHED_ALPHA_FIRST], [_SCHED_REMOTE_FULL, _SCHED_STUDIO_FULL], _SCHED_NOW, "", "", ""),
    # A full warm host is skipped in favor of an eligible cold host.
    ([_SCHED_STUDIO, _SCHED_REMOTE], [_SCHED_ALPHA_FIRST], [_SCHED_STUDIO_FULL], _SCHED_NOW, "", "alpha-8", "remote"),
    # A full explicit target keeps later tasks for the same AI behind its head.
    ([_SCHED_REMOTE, _SCHED_STUDIO], [_SCHED_PINNED, _SCHED_ALPHA_LATER], [_SCHED_REMOTE_FULL], _SCHED_NOW, "", "", ""),
    # FIFO follows submission order even when the later task ID sorts first.
    ([_SCHED_REMOTE], [_SCHED_ALPHA_FIRST, _SCHED_ALPHA_LATER], [], _SCHED_NOW, "", "alpha-8", "remote"),
    # A busy AI yields to an idle AI even when the cursor favors the busy AI.
    ([_SCHED_REMOTE], [_SCHED_ALPHA_FIRST, _SCHED_BRAVO], [_SCHED_ALPHA_ACTIVE], _SCHED_NOW, "bravo", "bravo-1", "remote"),
    # The warm Studio has four slots but heavy work must run remotely.
    ([_SCHED_STUDIO, _SCHED_REMOTE], [_SCHED_HEAVY], [], _SCHED_NOW, "", "alpha-heavy", "remote"),
    ([_SCHED_STUDIO], [_SCHED_HEAVY], [], _SCHED_NOW, "", "", ""),
]

def _expect(actual, expected, case):
    if actual != expected:
        fail("expected " + repr(expected) + ", got " + repr(actual) + " in " + repr(case))

def test_hands_capacity():
    for host, total, available in CAPACITY_CASES:
        _expect(capacity(host), {"total": total, "available": available}, host)
    return True

def test_hands_health_and_lease():
    for host, now, state in HEALTH_CASES:
        _expect(health(host, now), state, (host, now))
    for renewed, now, expired in LEASE_CASES:
        _expect(lease_expired(renewed, now), expired, (renewed, now))
    return True

def test_hands_eligibility():
    for host, slots, weight, allowed in ELIGIBILITY_CASES:
        _expect(host_refusal(host, slots, weight) == "", allowed, (host, slots, weight))
    for left, right, repo, preferred in PREFERENCE_CASES:
        _expect(prefer_host(left, right, repo), preferred, (left, right, repo))
    return True

def test_hands_queue():
    for tasks, ids in QUEUE_CASES:
        _expect([task["id"] for task in queue_heads(tasks)], ids, tasks)
    for left, right, active, last_ai, preferred in FAIR_CASES:
        _expect(prefer_task(left, right, active, last_ai), preferred, (left, right, active, last_ai))
    return True

def test_hands_placement():
    for hosts, tasks, allocations, now, last_ai, task, host in SCHEDULER_CASES:
        result = plan_next(hosts, tasks, allocations, now, last_ai)
        _expect((result["task"], result["host"]), (task, host), (tasks, allocations))
        if task:
            _expect(result["status"], "placed", result)
            weight = [t["weight"] for t in tasks if t["id"] == task][0]
            _expect(result["slots"], 4 if weight == "heavy" else 1, result)
    result = plan_next([_SCHED_STUDIO], [_SCHED_PINNED], [], _SCHED_NOW)
    _expect(result["status"], "refused", result)
    _expect(result["reason"], "alpha-pinned: remote: requested host is unknown", result)
    result = plan_next([_SCHED_REMOTE], [_SCHED_PINNED], [_SCHED_REMOTE_FULL], _SCHED_NOW)
    _expect(result["reason"], "alpha-pinned: remote: insufficient free slots", result)
    result = plan_next([_SCHED_REMOTE, _SCHED_REMOTE], [_SCHED_HEAVY], [], _SCHED_NOW)
    _expect(result["status"], "invalid", result)
    result = plan_next([None], [_SCHED_HEAVY], [], _SCHED_NOW)
    _expect((result["status"], result["reason"]), ("invalid", "invalid or duplicate host name"), result)
    result = plan_next([_SCHED_REMOTE], [_SCHED_HEAVY], [None], _SCHED_NOW)
    _expect((result["status"], result["reason"]), ("invalid", "invalid allocation record"), result)
    return True

def test_hands_rejects_multiple_studio_records():
    duplicate_studio = dict(_SCHED_STUDIO, name = "studio-alias")
    for hosts in [[_SCHED_STUDIO, duplicate_studio], [duplicate_studio, _SCHED_STUDIO]]:
        result = plan_next(hosts + [_SCHED_REMOTE], [_SCHED_ALPHA_FIRST], [_SCHED_STUDIO_FULL], _SCHED_NOW)
        _expect(result, {
            "status": "invalid",
            "task": "",
            "host": "",
            "slots": 0,
            "reason": "multiple Studio host records",
        }, hosts)
    return True

def test_hands_heavy_head_progress():
    tasks = [_SCHED_HEAVY, _SCHED_ALPHA_LATER, _SCHED_BRAVO]
    allocations = [{"ai": "charlie", "host": "remote", "slots": 3}]
    released = [{"ai": "charlie", "host": "remote", "slots": 2}]
    other_remote = dict(_SCHED_REMOTE, name = "other", hands_slots = 3)
    second_heavy_host = dict(_SCHED_REMOTE, name = "other")
    both_reserved = allocations + [{"ai": "charlie", "host": "other", "slots": 4}]
    externally_loaded = dict(_SCHED_REMOTE, load_slots = 5)
    pinned_light = dict(_SCHED_BRAVO, host = "remote")
    cases = [
        # Three of six slots are reserved. Let them drain so the heavy head can run.
        ("wait for reservations", [_SCHED_REMOTE], tasks, allocations, "", ("waiting", "", "", 0)),
        ("resume at four slots", [_SCHED_REMOTE], tasks, released, "", ("placed", "alpha-heavy", "remote", 4)),
        # Lighter work can fill a different host, even one with fewer free slots.
        ("backfill alternate host", [_SCHED_REMOTE, other_remote], tasks, allocations, "", ("placed", "bravo-1", "other", 1)),
        ("protect only one heavy-capable host", [second_heavy_host, _SCHED_REMOTE], tasks, both_reserved, "", ("placed", "bravo-1", "other", 1)),
        ("pinned light waits", [_SCHED_REMOTE, other_remote], [_SCHED_HEAVY, pinned_light], allocations, "", ("waiting", "", "", 0)),
        # Cursor and measured load can each leave the remote available to light work.
        ("prefer light by cursor", [_SCHED_REMOTE], tasks, allocations, "alpha", ("placed", "bravo-1", "remote", 1)),
        ("external load leaves three slots", [externally_loaded], tasks, [], "", ("placed", "bravo-1", "remote", 1)),
    ]
    for name, hosts, pending, reserved, last_ai, expected in cases:
        result = plan_next(hosts, pending, reserved, _SCHED_NOW, last_ai)
        _expect((result["status"], result["task"], result["host"], result["slots"]), expected, name)
    return True

def test_hands_expired_lease_keeps_slots_until_release():
    _expect(lease_expired(_SCHED_NOW - 60, _SCHED_NOW), True, "expired lease")
    _expect(health(_SCHED_REMOTE, _SCHED_NOW), "healthy", "independent heartbeat")
    result = plan_next([_SCHED_REMOTE], [_SCHED_HEAVY], [_SCHED_REMOTE_FULL], _SCHED_NOW)
    _expect(result["status"], "waiting", result)
    result = plan_next([_SCHED_REMOTE], [_SCHED_HEAVY], [], _SCHED_NOW)
    _expect((result["status"], result["slots"]), ("placed", 4), result)
    return True
