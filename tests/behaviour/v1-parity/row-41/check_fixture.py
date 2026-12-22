#!/usr/bin/env python3
"""Replay tests/fixtures/v1-parity/row-41/cases.tsv against a reference model of v1 #1909.

The model is a line-for-line port of v1's `TerminalPointer::route` (src/terminal_pointer.h) and the guards in
`RemoteTerminals::pointer` (src/remote_terminals.cpp 448-505), at main 01058c7a, plus the SGR encoding the v1 test
pins. It checks only that the fixture agrees with itself. The C++ test in this directory checks v2.
No build, no network, no clock. Usage: check_fixture.py [path/to/cases.tsv]
"""
import os
import sys

COLS, ROWS = 80, 24


def parse(path):
    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\n")
        if not line or line.startswith("#"):
            continue
        f = line.split("\t")
        assert len(f) == 10, line
        yield f


class Tab:
    def __init__(self):
        self.modes = set()
        self.owner = None
        self.button = 0
        self.last = (1, 1)
        self.connected = True

    def reporting(self):
        return bool(self.modes & {"1000", "1002", "1003"})

    def route(self, ev, pid, hit, shift):
        hit = hit and not shift and self.reporting()
        if ev == "wheel":
            return hit
        if ev == "press":
            if not hit or self.owner is not None:
                return False
            self.owner = pid
            return True
        if ev == "move":
            return self.owner == pid if self.owner is not None else hit
        if self.owner != pid:
            return False
        self.owner = None
        return True

    def sgr(self, cb, cell, final):
        return "\\e[<%d;%d;%d%s" % (cb, cell[0], cell[1], final)

    def pointer(self, op, pid, button, at, shift):
        cancel = op == "cancel"
        if not cancel and not self.connected:
            return False, None
        if op == "press" and button > 2:
            return False, None
        if op == "release" and button != self.button:
            return False, None
        if at in ("-", ""):
            cell, hit = self.last, False
        elif at in ("gutter",):
            cell, hit = (1, 1), False
        elif at == "below":
            cell, hit = (1, ROWS), False
        elif at == "beyond":
            cell, hit = (COLS, ROWS), False
        else:
            c, r = (int(x) for x in at.split(","))
            cell, hit = (c, r), 1 <= c <= COLS and 1 <= r <= ROWS
        if cancel:
            cell = self.last
        ev = {"press": "press", "move": "move", "release": "release", "cancel": "release", "wheel_up": "wheel"}[op]
        if not self.route(ev, None if ev == "wheel" else pid, hit, shift):
            return False, None
        if ev != "wheel":
            self.last = cell
        if ev == "press":
            self.button = button
        if not self.connected:
            return True, None
        if "1006" not in self.modes:
            return True, None  # v1 lets the emulator pick X10/UTF-8; the fixture pins SGR only
        if ev == "press":
            return True, self.sgr(button, cell, "M")
        if ev == "release":
            return True, self.sgr(self.button, cell, "m")
        if ev == "wheel":
            return True, self.sgr(64, cell, "M")
        held = self.owner is not None
        return True, self.sgr(32 + (self.button if held else 3), cell, "M")

    def cancel_outstanding(self):
        if self.owner is None:
            return None
        return self.pointer("cancel", self.owner, self.button, "-", False)[1]


def parity_line(suite, passed, failed):
    line = "PARITY %s passed=%d failed=%d" % (suite, passed, failed)
    print(line)
    import os
    d = os.environ.get("NEXUS_PARITY_DIR")
    if d:
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, suite), "w", encoding="utf-8") as fh:
            fh.write(line + "\n")

def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.normpath(os.path.join(here, "..", "..", "..", ".."))
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "tests/fixtures/v1-parity/row-41/cases.tsv")
    t = Tab()
    bad = 0
    n = 0
    for step, op, modes, pid, button, at, shift, taken, want, src in parse(path):
        n += 1
        got_taken = "-"
        got = None
        if op == "serve":
            t.modes = set(m for m in modes.split(",") if m and m != "-")
        elif op == "hide":
            got = t.cancel_outstanding()
        elif op == "disconnect":
            t.connected = False
            got = t.cancel_outstanding()
        elif op == "reconnect":
            t.connected = True
        else:
            ok, got = t.pointer(op, None if pid == "-" else int(pid), 0 if button == "-" else int(button), at,
                                shift == "1")
            got_taken = "1" if ok else "0"
        got = got or "-"
        if got != want or (taken != "-" and got_taken != taken):
            bad += 1
            print("step %s (%s, %s): want taken=%s bytes=%s, got taken=%s bytes=%s" % (step, op, src, taken, want,
                                                                                         got_taken, got))
    print("row-41 fixture: %d steps, %d disagree" % (n, bad))
    parity_line("v1parity_row41_fixture_self_check", n - bad, bad)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
