"""nexus_health's answer (roadmap fa-health, t-fh-status-meter; Aurora, 2026-12-01: one short call before long work):
are the AI's tools up, does the bus deliver, its sub-agent slots, and the session status meter (context, tokens, cost,
quota). The words are defined once, in tests/driver/health_cases.json, and said the same by the Claude driver
(drivers/claude/src/health.ts healthText). Nothing here does I/O: the caller asks the bus and reads the slots
(driver.Turn.health)."""

import math


def _is_int(v):
    return type(v) is int


def fmt_tokens(n):
    """Format a non-negative token count concisely (`999`, `15.4k`, `1.2M`)."""
    if n < 1000:
        return str(n)
    if n >= 999_950:
        tenths = (n + 50_000) // 100_000
        unit = "M"
    else:
        tenths = (n + 50) // 100
        unit = "k"
    return f"{tenths // 10}{unit}" if tenths % 10 == 0 else f"{tenths // 10}.{tenths % 10}{unit}"


def fmt_cost(usd):
    """Format a non-negative USD cost with small-amount precision (`$0.00`, `$0.42`, `$0.0002`, `<$0.0001`)."""
    if usd == 0:
        return "$0.00"
    if usd >= 0.01:
        cents = math.floor(usd * 100 + 0.5)
        return f"${cents // 100}.{cents % 100:02d}"
    ten_k = math.floor(usd * 10000 + 0.5)
    if ten_k == 0:
        return "<$0.0001"
    raw = f"{ten_k // 10000}.{ten_k % 10000:04d}"
    while len(raw) > raw.index(".") + 3 and raw.endswith("0"):
        raw = raw[:-1]
    return "$" + raw


def _quota_text(minutes, model, used_percent):
    span = f"{minutes // 1440}d" if minutes % 1440 == 0 else f"{minutes // 60}h" if minutes % 60 == 0 else f"{minutes}m"
    pct = max(0, math.floor(used_percent + 0.5))
    label = f"{span} {model}" if model else span
    return f"{label} {pct}% used" if pct > 100 else f"{label} {100 - pct}% left"


class SessionMeter:
    """In-memory live usage meter tracked across turns of a driver process."""

    def __init__(self):
        self.quota = {}
        self.model_windows = {}
        self.reset_session()

    def reset_session(self):
        """Reset conversation-scoped telemetry when starting a fresh session; quota stays."""
        self.context_used = None
        self.context_window = None
        self.tokens_total = {"input": 0, "output": 0, "cached_read": 0, "cached_write": 0}
        self.has_tokens = False
        self.turn_live = {"input": 0, "output": 0, "cached_read": 0, "cached_write": 0}
        self.has_live = False
        self.cost_usd = None

    def begin_turn(self):
        """Fold any leftover in-flight tokens from an interrupted turn before starting the next."""
        self.finalize_live_tokens()

    def set_context(self, used=None, window=None):
        if _is_int(used) and 0 <= used < 2**53:
            self.context_used = used
        if _is_int(window) and 0 < window < 2**53:
            self.context_window = window

    def set_model_windows(self, windows):
        if not isinstance(windows, dict):
            return
        for mid, win in windows.items():
            if isinstance(mid, str) and mid and _is_int(win) and 0 < win < 2**53:
                self.model_windows[mid] = win

    def apply_model_window(self, model_id):
        if isinstance(model_id, str) and model_id in self.model_windows:
            self.context_window = self.model_windows[model_id]

    def _add_into(self, target, inp, out, read, write):
        wrote = False
        for key, value in (("input", inp), ("output", out), ("cached_read", read), ("cached_write", write)):
            if _is_int(value) and 0 <= value < 2**53:
                target[key] = min(target[key] + value, 2**53 - 1)
                wrote = True
        return wrote

    def add_tokens(self, inp=None, out=None, read=None, write=None):
        if self._add_into(self.tokens_total, inp, out, read, write):
            self.has_tokens = True

    def set_total_tokens(self, inp=None, out=None, read=None, write=None):
        updated = False
        next_totals = dict(self.tokens_total)
        for key, value in (("input", inp), ("output", out), ("cached_read", read), ("cached_write", write)):
            if _is_int(value) and 0 <= value < 2**53:
                next_totals[key] = value
                updated = True
        if updated:
            self.tokens_total = next_totals
            self.has_tokens = True

    def add_live_tokens(self, inp=None, out=None, read=None, write=None):
        if self._add_into(self.turn_live, inp, out, read, write):
            self.has_live = True

    def commit_live_tokens(self, inp=None, out=None, read=None, write=None):
        """Replace in-flight turn deltas with an authoritative end-of-turn summary."""
        self.turn_live = {"input": 0, "output": 0, "cached_read": 0, "cached_write": 0}
        self.has_live = False
        self.add_tokens(inp, out, read, write)

    def finalize_live_tokens(self):
        if self.has_live:
            self.add_tokens(self.turn_live["input"], self.turn_live["output"],
                            self.turn_live["cached_read"], self.turn_live["cached_write"])
            self.turn_live = {"input": 0, "output": 0, "cached_read": 0, "cached_write": 0}
            self.has_live = False

    def set_cost(self, usd):
        if type(usd) in (int, float) and not isinstance(usd, bool) and math.isfinite(usd) and usd >= 0:
            self.cost_usd = float(usd)

    def record_quota(self, minutes, percent, model=""):
        if (_is_int(minutes) and 1 <= minutes <= 525600
                and type(percent) in (int, float) and not isinstance(percent, bool)
                and math.isfinite(percent) and 0 <= percent <= 2147483647):
            key = (minutes, model if isinstance(model, str) else "")
            self.quota[key] = percent

    def snapshot(self):
        snap = {}
        if self.context_used is not None:
            snap["context_used"] = self.context_used
        if self.context_window is not None:
            snap["context_window"] = self.context_window
        if self.has_tokens or self.has_live:
            snap["tokens"] = {
                key: min(self.tokens_total[key] + self.turn_live[key], 2**53 - 1)
                for key in ("input", "output", "cached_read", "cached_write")
            }
        if self.cost_usd is not None:
            snap["cost_usd"] = self.cost_usd
        if self.quota:
            snap["quota"] = [
                {"minutes": minutes, "used_percent": pct, **({"model": model} if model else {})}
                for (minutes, model), pct in sorted(self.quota.items())
            ]
        return snap


def meter_line(meter=None):
    """Render the one-line Meter readout from observed telemetry without inventing absent fields."""
    if not isinstance(meter, dict) or not meter:
        return "Meter: no usage reported yet."
    parts = []
    used = meter.get("context_used")
    window = meter.get("context_window")
    has_used = _is_int(used) and used >= 0
    has_window = _is_int(window) and window > 0
    if has_used and has_window:
        pct = (used * 100 + window // 2) // window
        parts.append(f"context {fmt_tokens(used)}/{fmt_tokens(window)} ({pct}%)")
    elif has_used:
        parts.append(f"context {fmt_tokens(used)}")
    elif has_window:
        parts.append(f"context window {fmt_tokens(window)}")

    tokens = meter.get("tokens")
    if isinstance(tokens, dict):
        inp = tokens.get("input")
        out = tokens.get("output")
        read = tokens.get("cached_read", 0)
        write = tokens.get("cached_write", 0)
        if _is_int(inp) and inp >= 0 and _is_int(out) and out >= 0:
            cached = (read if _is_int(read) and read >= 0 else 0) + (write if _is_int(write) and write >= 0 else 0)
            if cached > 0:
                parts.append(f"tokens {fmt_tokens(inp)} in ({fmt_tokens(cached)} cached), {fmt_tokens(out)} out")
            else:
                parts.append(f"tokens {fmt_tokens(inp)} in, {fmt_tokens(out)} out")

    cost = meter.get("cost_usd")
    if type(cost) in (int, float) and not isinstance(cost, bool) and math.isfinite(cost) and cost >= 0:
        parts.append(f"cost {fmt_cost(cost)}")

    quota = meter.get("quota")
    if isinstance(quota, list) and quota:
        rows = []
        for entry in quota:
            if not isinstance(entry, dict):
                continue
            mins = entry.get("minutes")
            pct = entry.get("used_percent")
            model = entry.get("model") if isinstance(entry.get("model"), str) else ""
            if _is_int(mins) and mins >= 1 and type(pct) in (int, float) and not isinstance(pct, bool) and math.isfinite(pct) and pct >= 0:
                rows.append((mins, model, pct))
        if rows:
            rows.sort(key=lambda r: (r[0], r[1]))
            parts.append("quota " + ", ".join(_quota_text(mins, model, pct) for mins, model, pct in rows))

    if not parts:
        return "Meter: no usage reported yet."
    return "Meter: " + "; ".join(parts) + "."


def bus_line(bus):
    """The bus's line. bus is {"kind": "query", "error": ..., "text": ...} with the server's answer to a pending query;
    {"kind": "native"} for an AI that sends natively on a server that answers no bus query; {"kind": "sender"} for one
    that sends over the message bus; {"kind": "none"} for one with no bus."""
    kind = bus["kind"]
    if kind == "query":
        said = bus["text"].split("\n", 1)[0]
        if bus["error"]:
            return f"Bus: not answering: {said.rstrip('.')}."
        # "Waiting 3 (2 in driver, oldest 18m)": the count, then what the server says of where they are.
        count, _, where = said.removeprefix("Waiting ").partition(" (")
        where = f" ({where}" if where else ""
        return f"Bus: delivering; {count} message{'' if count == '1' else 's'} waiting for this turn{where}."
    if kind == "native":
        return ("Bus: nexus_bus_send is yours; delivery is not checked here (this nexus server answers no bus query:"
                " update it).")
    if kind == "sender":
        return "Bus: you send over the message bus (nexus_bus_send); delivery is not checked here."
    return "Bus: none for this AI."


def health_text(drops, bus, capacity, meter=None):
    """The whole answer: drops are the (cause, outcome) of each time the tools dropped and came back on this host,
    oldest first; capacity is the slots' readout (spawn_slots); meter is the live session telemetry snapshot."""
    tools = "Tools: up (this call came over them)."
    if drops:
        tools += (f" They dropped and came back {len(drops)} time{'s' if len(drops) != 1 else ''} on this host; the"
                  f" last cause: {drops[-1][0]}.")
    return "\n".join([tools, bus_line(bus), capacity, meter_line(meter)])
