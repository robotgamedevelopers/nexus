"""Live MSP items and direct Grok ACP notifications, scoped to one root stream.
See docs/compaction.md for wire evidence and models/DriverCompaction.tla for pairing.
"""


class Compaction:
    def __init__(self):
        self.active = None
        self.seen = set()

    def _report(self, key, ok):
        from .driver import emit

        if not isinstance(key, str) or not key or key in self.seen:
            return
        if ok is None:
            if self.active is None:
                self.active = key
                emit("compaction", phase="start")
        elif self.active == key:
            self.seen.add(key)
            self.active = None
            emit("compaction", phase="end", ok=ok)

    def muse(self, method, item, tid):
        if not isinstance(item, dict) or item.get("kind") != "compaction" or item.get("turnId") != tid:
            return
        if method == "item/started" and item.get("status") == "inProgress":
            self._report(item.get("itemId"), None)
        elif method == "item/completed":
            self._report(item.get("itemId"), item.get("status") == "completed" and item.get("outcome") == "compacted")

    def grok(self, update, meta):
        # ACP gives every notification its own ID. A terminal event names no item;
        # it closes the one open start on this stream. Resume replay is history.
        if not isinstance(meta, dict) or meta.get("isReplay", False) is not False:
            return
        event = meta.get("eventId")
        if not isinstance(event, str) or not event or event in self.seen:
            return
        kind = update.get("sessionUpdate")
        if kind == "auto_compact_started":
            self._report(event, None)
        elif event != self.active:
            if kind == "auto_compact_completed":
                tokens = update.get("tokens_after")
                if type(tokens) is not int or tokens < 0:
                    return
            elif kind not in ("auto_compact_failed", "auto_compact_cancelled"):
                return
            self.seen.add(event)
            if self.active:
                # Older completions may omit the flag. An explicit false never records a cut.
                self._report(self.active, kind == "auto_compact_completed"
                             and update.get("compaction_recorded", True) is True)
