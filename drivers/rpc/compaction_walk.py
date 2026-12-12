"""Pair repeated, stale, successful and failed compactions through both RPC readers."""

import argparse
from pathlib import Path
import random
from unittest.mock import patch

from nexus_rpc import driver
from nexus_rpc.compaction import Compaction


def muse_events(rng):
    yield from [("start", 1), ("start", 1), ("failed", 1), ("start", 1), ("start", 2), ("ok", 2)]
    while True:
        yield rng.choice(("start", "ok", "failed")), rng.randint(1, 6)


def grok_events(rng):
    # Grok pairs by stream order. A replay of the previous start cannot reopen it.
    key = 1
    while True:
        yield "start", key
        yield "start", key
        yield ("failed" if key == 1 else "ok" if key == 2 else rng.choice(("ok", "failed"))), key
        yield "start", key
        key += 1


def walk(seed, steps, faulty):
    rng = random.Random(seed)
    grok = seed % 2 == 0
    events = grok_events(rng) if grok else muse_events(rng)
    reader = Compaction()
    rows = []
    for _ in range(steps):
        op, key = next(events)
        with patch.object(driver, "emit") as emit:
            if grok:
                if op == "start":
                    reader.grok({"sessionUpdate": "auto_compact_started"}, {"eventId": str(key)})
                else:
                    reader.grok({"sessionUpdate": "auto_compact_completed", "tokens_after": 31,
                                 "compaction_recorded": op == "ok"}, {"eventId": f"end-{key}"})
            else:
                item = {"kind": "compaction", "itemId": str(key), "turnId": "turn"}
                if op == "start":
                    item["status"] = "inProgress"
                else:
                    item.update(status="completed", outcome="compacted" if op == "ok" else "noop")
                reader.muse("item/started" if op == "start" else "item/completed", item, "turn")
            emitted = emit.call_args_list
        report = "none"
        if emitted:
            [(args, fields)] = emitted
            if args != ("compaction",):
                raise ValueError(args)
            report = "start" if fields["phase"] == "start" else "ok" if fields["ok"] else "failed"
        if faulty and len(rows) == 2:
            report = "ok"
        rows.append(f'[op |-> "{op}", key |-> {key}, report |-> "{report}", active |-> {reader.active or 0}]')
    return ",\n".join(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("seed", type=int)
    parser.add_argument("steps", type=int)
    parser.add_argument("output", type=Path)
    parser.add_argument("--faulty-success", action="store_true")
    args = parser.parse_args()
    args.output.write_text("--------------------- MODULE DriverCompactionTraceData ---------------------\n"
                           f"Trace == <<\n{walk(args.seed, args.steps, args.faulty_success)}\n>>\n"
                           "=============================================================================\n")
