"""Check driver event pairing on repeated, stale, successful and failed MSP items."""

import argparse
from pathlib import Path
import random
from unittest.mock import patch

from nexus_rpc import driver
from nexus_rpc.compaction import Compaction


def walk(seed, steps, faulty):
    rng = random.Random(seed)
    reader = Compaction()
    events = [("start", 1), ("start", 1), ("failed", 1), ("start", 1), ("start", 2), ("ok", 2)]
    events += [(rng.choice(("start", "ok", "failed")), rng.randint(1, 6)) for _ in range(steps)]
    rows = []
    for op, key in events[:steps]:
        item = {"kind": "compaction", "itemId": str(key), "turnId": "turn"}
        if op == "start":
            item["status"] = "inProgress"
        else:
            item.update(status="completed", outcome="compacted" if op == "ok" else "failed")
        with patch.object(driver, "emit") as emit:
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
