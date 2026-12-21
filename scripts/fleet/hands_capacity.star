"""Host slot capacity before scheduler reservations."""

def _nonnegative_int(value):
    return type(value) == "int" and value >= 0

def capacity(host):
    """Calculate total slots and availability after measured load.

    Host records supply integer cores, ram_gb and load_slots, a studio boolean,
    and an optional integer hands_slots cap. Missing or invalid measurements
    leave no slots available for placement.
    """
    if type(host) != "dict":
        return {"total": 0, "available": 0}

    cores = host.get("cores")
    ram_gb = host.get("ram_gb")
    cap = host.get("hands_slots")
    studio = host.get("studio")
    if not _nonnegative_int(cores) or not _nonnegative_int(ram_gb) or type(studio) != "bool":
        return {"total": 0, "available": 0}
    if cap != None and not _nonnegative_int(cap):
        return {"total": 0, "available": 0}

    total = min(cores // 2, ram_gb // 4)
    if cap != None:
        total = min(total, cap)
    if studio:
        total = min(total, 4)

    load_slots = host.get("load_slots")
    if not _nonnegative_int(load_slots):
        return {"total": total, "available": 0}
    return {"total": total, "available": max(0, total - load_slots)}

def health(host, now):
    """Return the host state from integer timestamps and an optional boolean drain flag."""
    if type(host) != "dict":
        return "down"

    draining = host.get("draining", False)
    if type(draining) != "bool":
        return "down"
    if draining:
        return "draining"

    last_heartbeat = host.get("last_heartbeat")
    if type(now) != "int" or type(last_heartbeat) != "int":
        return "down"

    age = now - last_heartbeat
    if age < 0 or age >= 60:
        return "down"
    if age >= 30:
        return "suspect"
    return "healthy"

LEASE_SECONDS = 60

def lease_expired(last_renewed, now):
    """Return whether the hands channel must stop its processes as parent lost.

    The caller supplies integer seconds from the same local monotonic clock.
    Record last_renewed when a renewal is received, and pass None until the
    first renewal. Host heartbeats do not renew this lease.
    """
    if type(last_renewed) != "int" or type(now) != "int":
        return True
    if last_renewed > now:
        return True
    return now - last_renewed >= LEASE_SECONDS
