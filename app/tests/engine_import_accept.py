#!/usr/bin/env python3
"""Counts what a v1.0.80 server directory holds, for the import's acceptance (roadmap row 5.8).

Usage: python3 -I engine_import_accept.py <v1 server directory>

It shares no code with the importer: it reads v1's files with its own reader, written from v1.0.80's
src/store/store.h, src/store/journal.h and src/sync/notes.h, and prints the lines
`app_engine_import_accept counts <v2 state dir>` prints for the import, so that the two outputs are compared with diff.
It only reads. It never prints a name, a text or an address: counts and checksums only.
"""
import hashlib
import os
import re
import struct
import sys

NATIVE = re.compile(rb"nx-([0-9]{1,20})-[0-9a-f]{32}")


class Reader:
    def __init__(self, data):
        self.d, self.p = data, 0

    def take(self, n):
        if n > len(self.d) - self.p:
            raise ValueError("a field runs past its end")
        self.p += n
        return self.d[self.p - n:self.p]

    def u8(self):
        return self.take(1)[0]

    def u32(self):
        return struct.unpack("<I", self.take(4))[0]

    def u64(self):
        return struct.unpack("<Q", self.take(8))[0]

    def str(self):
        return self.take(self.u32())

    def done(self):
        return self.p == len(self.d)

    def peek(self):
        return -1 if self.done() else self.d[self.p]


def crc_table():
    out = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ (0x82F63B78 if c & 1 else 0)
        out.append(c)
    return out


CRC = crc_table()


def crc32c(data, crc=0):
    crc ^= 0xFFFFFFFF
    for b in data:
        crc = CRC[(crc ^ b) & 255] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


def entry(frame):
    r = Reader(frame)
    kind, _closed, text = r.u8(), r.u8(), r.str()
    prompt, at = b"", 0
    if kind == 2:
        for take in (r.u32, r.u32, r.u8, r.u8):
            if not r.done():
                take()
    elif kind == 5 and not r.done():
        prompt = r.str()
        if not r.done():
            r.u8()
    elif kind == 1:
        for _ in range(2):
            if not r.done():
                r.u8()
    elif kind == 3 and not r.done():
        r.u8()
    if (kind <= 3 or kind == 5) and not r.done():
        at = r.u64()
    return kind, text, prompt, at


def driver(r):
    """The turn open and the prompts waiting; the tail after it as far as the continuation (the tags 0xA1, 0xA3)."""
    r.u64()
    turn = r.u64()
    r.str()
    waiting = r.u32()
    for _ in range(waiting):
        r.str()
    return [turn, waiting, b""]


def continuation(r, drv):
    if r.peek() == 0xA1:
        r.u8()
        r.str()
    if r.peek() == 0xA3:
        r.u8()
        drv[2] = r.str()


class Session:
    def __init__(self):
        self.entries, self.queue, self.driver, self.ai = [], 0, [0, 0, b""], b""


def framed(r, what, newest):
    if r.u8() < newest or r.u8() > newest:
        raise ValueError(what + " is not in the format v1.0.80 writes")


def store(v1):
    """(sessions, next session id, applied counters), as v1 replays its snapshot and its log."""
    sessions, applied, following, seq = {}, {}, 1, 0
    snap = read(os.path.join(v1, "store", "snapshot"))
    if snap is not None:
        magic, fmt, seq, n, _crc = struct.unpack("<4sIQII", snap[:24])
        if magic != b"NXSN" or fmt != 1 or len(snap) != 24 + n:
            raise ValueError("store/snapshot is not v1's")
        r = Reader(memoryview(snap)[24:].tobytes())
        framed(r, "store/snapshot", 4)
        following = r.u64()
        for _ in range(r.u32()):
            f, s = Reader(r.str()), Session()
            sid = f.u64()
            s.ai = f.str()
            for _ in range(4):
                f.str()
            s.entries = [entry(f.str()) for _ in range(f.u32())]
            s.queue = f.u32()
            for _ in range(s.queue):
                f.str()
            s.driver = driver(f)
            f.u8()
            f.str()
            f.str()  # the instance stands between the driver's tail and its tags
            continuation(f, s.driver)
            sessions[sid] = s
        for _ in range(r.u32()):
            name = r.str()
            applied[name] = r.u64()
    log, at = read(os.path.join(v1, "store", "log")) or b"", 0
    while len(log) - at >= 16:
        n, crc, num = struct.unpack("<IIQ", log[at:at + 16])
        if n == 0 or n > len(log) - at - 16 or crc32c(log[at + 8:at + 16 + n], crc32c(log[at:at + 4])) != crc:
            break  # v1 cuts a torn tail
        payload, at = log[at + 16:at + 16 + n], at + 16 + n
        if num <= seq:
            continue
        r = Reader(payload)
        framed(r, "a record of store/log", 3)
        sid = r.u64()
        for _ in range(r.u32()):
            kind, f = r.u8(), Reader(r.str())
            if sid not in sessions:
                sessions[sid] = Session()
                following = sid + 1
            s = sessions[sid]
            if kind == 1:
                s.entries.append(entry(f.str()))  # an entry is framed in its change too
            elif kind == 2:
                s.queue += 1
            elif kind == 3:
                s.driver = driver(f)
                if not f.done():
                    f.u8()
                    f.str()
                    continuation(f, s.driver)
            elif kind == 4:
                s.queue -= 1
            elif kind == 5:
                s.ai = f.str()
        client = r.str()
        num = r.u64()
        if client:
            applied[client] = num
    return sessions, following, applied


def notes(v1):
    """(wakes as [id, due, every], notes as [id, text, taken by, files as (name, size)])"""
    text, wakes, board = read(os.path.join(v1, "notes", "notes")), [], []
    if text is None:
        return wakes, board
    at = text.index(b"\n") + 1
    if text[:at] not in (b"nexus-notes 1\n", b"nexus-notes 2\n"):
        raise ValueError("notes/notes is not v1's")

    def field():
        nonlocal at
        colon = text.index(b":", at)
        n = int(text[at:colon])
        at = colon + 1 + n
        return text[colon + 1:at]

    while at < len(text):
        kind = field()
        if kind in (b"next", b"epoch"):
            field()
        elif kind == b"wake":
            f = [field() for _ in range(8)]
            wakes.append([f[0], int(f[4]), 0])
        elif kind == b"wake-session":
            field(), field()
        elif kind == b"wake-every":
            field()
            wakes[-1][2] = int(field())
            field()
        elif kind == b"note":
            f = [field() for _ in range(7)]
            files = [(field(), int(field())) for _ in range(int(field()))]
            board.append([f[0], f[4], f[5], files])
        else:
            raise ValueError("notes/notes has a record of an unknown kind")
    return wakes, board


def message(prompt):
    """(id, native) of the message a bus entry's prompt gives, or None (src/sync/bus_envelope.cpp busPrompt)."""
    line = prompt.split(b"\n", 1)[0]
    cut = line.rfind(b" (id ")
    if cut < 0 or not line.endswith(b")"):
        return None
    mid, head = line[cut + 5:-1], line[:cut]
    if head.startswith(b"Nexus message from "):
        m = NATIVE.fullmatch(mid)
        return (mid, True) if m and int(m[1]) and len(head) > 19 else None
    if head.startswith(b"Message from ") and head.endswith(b" on the message bus") and len(head) > 32 and mid:
        return mid, False
    return None


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return None


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: python3 -I engine_import_accept.py <v1 server directory>")
    v1 = sys.argv[1]
    sessions, following, applied = store(v1)
    letter = {0: b"P", 5: b"B", 1: b"A"}
    kinds = {b"P": 0, b"B": 0, b"A": 0, b"N": 0}
    print("sessions", len(sessions), "next", following)
    for sid in sorted(sessions):
        h, timed = hashlib.sha256(), 0
        for kind, text, _prompt, at in sessions[sid].entries:
            k = letter.get(kind, b"N")
            kinds[k] += 1
            timed += at != 0
            h.update(b"%s %d %d\n%s" % (k, at, len(text), text))
        print("session", sid, "entries", len(sessions[sid].entries), "timed", timed, "sha256", h.hexdigest())
    print("entries person", kinds[b"P"], "bus", kinds[b"B"], "ai", kinds[b"A"], "other", kinds[b"N"])

    seen, lines, stage = set(), [], {"delivered": 0, "returned": 0, "held": 0}
    for sid in sorted(sessions):
        for kind, _text, prompt, _at in sessions[sid].entries:
            found = message(prompt) if kind == 5 and prompt else None
            if found is None or (found[1] and found[0] in seen):
                continue
            mid, native = found
            if native:
                seen.add(mid)
            tail = b"%d:%s" % (sid, mid)
            if any(k.startswith(b"nexus:mail-returned:%s:%d:" % (mid, sid)) for k in applied):
                stage["returned"] += 1
            elif b"nexus:held:" + tail in applied and b"nexus:mail:" + tail not in applied:
                stage["held"] += 1
            else:
                stage["delivered"] += 1
            lines.append(b"%s %d\n" % (mid, sid))
    print("messages", len(lines), "delivered", stage["delivered"], "returned", stage["returned"], "held",
          stage["held"], "sha256", sha(b"".join(sorted(lines))))

    wakes, board = notes(v1)
    lines, files, size = [], 0, 0
    for nid, text, taken, attached in board:
        lines.append(b"%s %d %s\n" % (nid, taken != b"", sha(text).encode()))
        for name, n in attached:
            data = read(os.path.join(os.fsencode(v1), b"notes", b"files", nid, name))
            if data is None or len(data) != n:
                raise ValueError("a note's file is missing or not its size")
            files, size = files + 1, size + n
            lines.append(b"%s/%s %d %s\n" % (nid, name, n, sha(data).encode()))
    print("notes", len(board), "taken", sum(b[2] != b"" for b in board), "files", files, "bytes", size, "sha256",
          sha(b"".join(sorted(lines))))
    print("wakes", len(wakes), "repeating", sum(w[2] != 0 for w in wakes), "sha256",
          sha(b"".join(sorted(b"%s %d %d\n" % tuple(w) for w in wakes))))
    owing = [s for s in sessions.values() if s.driver[0] or s.driver[1] or s.queue]
    print("owed sessions", len(owing), "open", sum(s.driver[0] != 0 for s in owing), "waiting",
          sum(s.driver[1] for s in owing), "queued", sum(s.queue for s in owing))
    ais = {s.ai for s in sessions.values()}
    print("stopped", sum(applied.get(b"nexus:stopped:" + ai, 0) % 2 for ai in ais))
    config = os.path.join(v1, "nexus-config")
    roster = read(os.path.join(config, "ais.json"))
    if roster is None:
        roster = read(os.path.join(config, "friends.json"))
    print("roster", sha((read(os.path.join(config, "accounts.json")) or b"") + b"\n" + (roster or b"")))


main()
