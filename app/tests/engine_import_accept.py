#!/usr/bin/env python3
"""Counts what a v1.0.80 server directory holds, for the import's acceptance (roadmap row 5.8).

Usage: python3 -I engine_import_accept.py <v1 server directory>

It shares no code with the importer: it reads v1's files with its own reader, written from v1.0.80's
src/store/store.h, src/store/journal.h and src/sync/notes.h, and prints the lines
`app_engine_import_accept counts <v2 state dir>` prints for the import, so that the two outputs are compared with diff.
It only reads. It never prints a name, a text or an address: counts and checksums only.
"""
import fcntl
import hashlib
import json
import os
import re
import socket
import struct
import sys
import urllib.parse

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


class Driver:
    def __init__(self):
        self.turn, self.waiting, self.goes_on, self.working, self.goal_turn, self.mail = 0, [], b"", False, False, []
        self.next, self.session, self.summary, self.dir, self.account = 1, b"", False, b"", None


def driver(r):
    """The turn open and the prompts waiting; what follows them is tags()'s."""
    d = Driver()
    d.next = r.u64()
    d.turn = r.u64()
    d.session = r.str()
    d.waiting = [r.str() for _ in range(r.u32())]
    return d


def tags(r, d):
    """The tagged ends of a driver and of an info, in whatever order the two are written; True when one is 0xA5, closed."""
    closed = False
    while not r.done():
        tag = r.u8()
        if tag == 0xA1:
            d.account = r.str()
        elif tag == 0xA3:
            d.goes_on = r.str()
            for _ in range(r.u32()):
                r.str()
            r.u8()
        elif tag == 0xA4:
            r.str(), r.u64()
        elif tag == 0xA5:
            closed = True
        elif tag == 0xA6:
            d.working = True
        elif tag == 0xA7:
            d.goal_turn = r.u8() == 1
            for _ in range(r.u32()):
                r.u32()
        elif tag == 0xA8:
            for _ in range(r.u32()):
                r.u32()
        elif tag == 0xA9:
            r.str(), r.str(), r.str()
        elif tag == 0xAA:
            d.mail = [r.str() for _ in range(r.u32())]
        elif tag == 0xAC:
            r.u64()
        elif tag == 0xAE:
            r.u8()
            for _ in range(r.u32()):
                r.str()
            r.u64(), r.u64(), r.u8()
            for _ in range(r.u32()):
                r.str()
        elif tag not in (0xA2, 0xAB):
            raise ValueError("a session has an ending this reader does not know")
    return closed


class Session:
    def __init__(self):
        self.entries, self.queue, self.driver, self.ai, self.closed = [], 0, Driver(), b"", False
        self.harness, self.account, self.instance = b"", b"", b""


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
            s.harness, s.account, _model, _effort = f.str(), f.str(), f.str(), f.str()
            s.entries = [entry(f.str()) for _ in range(f.u32())]
            s.queue = f.u32()
            for _ in range(s.queue):
                f.str()
            s.driver = driver(f)
            s.driver.summary = f.u8() != 0
            s.driver.dir = f.str()
            s.instance = f.str()  # the instance stands between the driver's tail and its tags
            s.closed = tags(f, s.driver)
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
                    s.driver.summary = f.u8() != 0
                    s.driver.dir = f.str()
                    tags(f, s.driver)
            elif kind == 4:
                s.queue -= 1
            elif kind == 5:
                s.ai = f.str()
                s.harness, s.account, _model, _effort, s.instance = f.str(), f.str(), f.str(), f.str(), f.str()
                s.closed = tags(f, Driver())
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


# Where each vendor keeps its conversations in an account's home of v1's.
HELD_IN = {"claude": "projects", "codex": ".codex/sessions", "grok": ".grok/sessions",
           "antigravity": ".gemini/antigravity-cli", "muse": ".local/share/muse/sessions"}
SIGN_IN = re.compile(r"auth\.json|oauth|credential|^\.nexus-enroll|\.(pem|key|p12)$", re.I)


def tree(path):
    """Every plain file at or under a path, by its path there ("" for the file itself)."""
    if os.path.isfile(path) and not os.path.islink(path):
        return [""]
    out = []
    for top, _dirs, names in os.walk(path):
        out += [os.path.relpath(os.path.join(top, n), path) for n in names if not os.path.islink(os.path.join(top, n))]
    return out


# The file each harness resumes from, as the lines below begin; None where v1 does not say which it is.
READS = {"claude": "^{}\\.jsonl/", "codex": "{}\\.jsonl/", "muse": "^{}/session\\.jsonl ", "grok": "", "antigravity": ""}


def conversation(root, sid, own, merge):
    """The files of one conversation under a vendor's own place: the path from the part that names it, size, sha256.
    `own`: the folder names v1's session was filed under; `merge`: whatever folder it is in, v2 has it in one."""
    whole, found = re.compile("(?<![0-9A-Za-z])" + re.escape(sid) + "(?![0-9A-Za-z])"), {}
    for top, dirs, names in os.walk(root):
        hits = [n for n in dirs + names if whole.search(n) and not os.path.islink(os.path.join(top, n))]
        dirs[:] = [n for n in dirs if n not in hits and n not in ("log", "logs", "cache", "tmp")]
        for n in hits:
            for rel in tree(os.path.join(top, n)):
                if os.stat(os.path.join(top, n, rel) if rel else os.path.join(top, n)).st_nlink != 1:
                    continue
                if SIGN_IN.search(os.path.basename(rel or n)):
                    continue
                data = read(os.path.join(top, n, rel) if rel else os.path.join(top, n))
                here = os.path.basename(top) in own
                key = (n, rel) if here or merge else (top, n, rel)
                if key not in found or here:
                    found[key] = "%s/%s %d %s\n" % (n, rel, len(data), sha(data))
    return sorted(found.values())


def stopped(v1):
    """Whether v1's server is not running: nobody holds its store lock."""
    try:
        fd = os.open(os.path.join(v1, "store"), os.O_RDONLY)
    except FileNotFoundError:
        return False
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except OSError:
        return False
    finally:
        os.close(fd)


def rosters(v1):
    config = os.path.join(v1, "nexus-config")
    return (json.loads(read(os.path.join(config, "ais.json")) or read(os.path.join(config, "friends.json")) or b"{}"),
            json.loads(read(os.path.join(config, "accounts.json")) or b"{}"))


def on_default(ai, session):
    """v1 onDefaultInstance, once hub.cpp:3463-3495 has settled the session: none named, the first, or one that is gone."""
    others = [i["name"].encode() for i in (ai or {}).get("instances", [])[1:]]
    return session.instance not in others


def tabs(v1, sessions):
    """Each AI's tabs, in the roster's order: its sessions the person has not closed (an archived one is closed too:
    src/store/store.cpp:418-420), and the main one, where v1 puts its mail: the first of them on its default instance
    (src/sync/hub.cpp:1791-1797)."""
    counts, mains, names = [], [], b""
    roster, _accounts = rosters(v1)
    for ai in roster.get("ais", roster.get("friends", [])):
        open_ones = [i for i in sorted(sessions) if sessions[i].ai == ai["name"].encode() and not sessions[i].closed]
        counts.append(len(open_ones))
        mains.append(next((i for i in open_ones if on_default(ai, sessions[i])), 0))
        names += ai["name"].encode() + b"\n"
    if roster:
        print("tabs", *counts, "main", *mains, "names", sha(names))
    else:
        print("tabs none")


def homes(v1, sessions):
    """What the import at the switch brings of v1's homes and memories, by v1's own rules for going on."""
    roster, accounts = rosters(v1)
    provider = {a["name"]: a.get("provider", "") for a in accounts.get("accounts", [])}
    ais = {a["name"]: a for a in roster.get("ais", roster.get("friends", []))}
    free, first = stopped(v1), {}
    host = socket.gethostname()
    machines = {host.lower().encode(), host.split(".")[0].lower().encode()}
    machines.update(re.findall(rb"^machine[ \t]+(\S+)", (read(os.path.join(v1, "config")) or b"").lower(), re.M))
    for sid in sorted(sessions):
        if not sessions[sid].closed and on_default(ais.get(sessions[sid].ai.decode()), sessions[sid]):
            first.setdefault(sessions[sid].ai, sid)
    going, owed, files, lines = 0, 0, 0, []
    for sid in sorted(sessions):
        s, d = sessions[sid], sessions[sid].driver
        ai, account, kind = ais.get(s.ai.decode()), s.account.decode(), s.harness.decode()
        if ai and not (account in ai.get("accounts", []) and provider.get(account)) and not s.closed:
            given = ai.get("default") or (ai.get("accounts") or [""])[0]
            if first.get(s.ai) == sid or provider.get(given) == kind:
                account = given
        places = (ai or {}).get("instances", [])
        named = [i for i in places if not s.instance or i["name"].encode() == s.instance] or places
        here = named[0]["dir"].encode() if named else d.dir
        held = []
        if (free and d.session and d.account is not None and d.account.decode() == account and
                (s.closed or provider.get(account, kind) == kind) and (not d.dir or d.dir == here)):
            account_home, own = os.path.join(os.path.realpath(v1), "harness", kind, account), []
            if kind == "claude":
                own = [re.sub("[^0-9A-Za-z]", "-", p.decode()) for p in (here, os.path.realpath(here))]
            elif kind == "grok":
                own = [urllib.parse.quote(os.path.join(account_home, "room"), safe="")]
            held = conversation(os.path.join(account_home, HELD_IN[kind]), d.session.decode(), own,
                                kind == "grok" or (kind == "claude" and not (named and named[0]["machine"].lower().encode() in machines)))
            if not any(re.search(READS[kind].format(re.escape(d.session.decode())), h) for h in held):
                held = []
        if held:
            going, files = going + 1, files + len(held)
            lines += ["%d %s %s" % (sid, d.session.decode(), h) for h in held]
        owed += bool(d.summary or (d.session and not held and d.next > 1))
    print("conversations", going, "files", files, "summaries", owed, "sha256", sha("".join(lines).encode()))
    print("strangers 0 sign-ins 0")
    brought, files, size, lines = 0, 0, 0, []
    for name in sorted(ais) if free else []:
        root = os.path.join(v1, "ais", name, "memory")
        rels = [r for r in tree(root) if os.stat(os.path.join(root, r)).st_nlink == 1] if ais[name].get("memory", roster.get("memory", True)) is True else []
        brought += bool(rels)
        for rel in rels:
            data = read(os.path.join(root, rel))
            files, size = files + 1, size + len(data)
            lines.append("%s/%s %d %s\n" % (name, rel, len(data), sha(data)))
    print("memories", brought, "files", files, "bytes", size, "sha256", sha("".join(sorted(lines)).encode()))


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
    tabs(v1, sessions)
    print("entries person", kinds[b"P"], "bus", kinds[b"B"], "ai", kinds[b"A"], "other", kinds[b"N"])

    # Each session's copy of each message, as v1's next start would find it (src/sync/hub.cpp readHeld, holds).
    copies, lines, stage = {}, [], {"delivered": 0, "returned": 0, "held": 0}
    for sid in sorted(sessions):
        for kind, _text, prompt, _at in sessions[sid].entries:
            found = message(prompt) if kind == 5 and prompt else None
            if found is None:
                continue
            mid, native = found
            at = b"%d:%s" % (sid, mid)
            became = "delivered"
            if any(k.startswith(b"nexus:mail-returned:%s:%d:" % (mid, sid)) for k in applied):
                became = "returned"
            elif native and applied.get(b"nexus:held:" + at) and not applied.get(b"nexus:mail:" + at):
                left = applied.get(b"nexus:merge-moved:" + at, 0) % 2 or applied.get(b"nexus:merge-mail-back:" + at)
                became = "elsewhere" if left else "held"
            copies.setdefault(mid if native else (mid, len(copies)), {}).setdefault(sid, (became, mid))
    for held in copies.values():
        # One session's is the message's record: one that was given it, else one it came back from, else one it waits for.
        order = ["delivered", "returned", "held"]
        ranked = sorted((order.index(became), sid, mid) for sid, (became, mid) in held.items() if became in order)
        for n, (rank, sid, mid) in enumerate(ranked):
            if n == 0 or order[rank] == "held":
                stage[order[rank]] += 1
                lines.append(b"%s %d%s\n" % (mid, sid, b" held" if order[rank] == "held" else b""))
    print("messages", len(lines), "delivered", stage["delivered"], "returned", stage["returned"], "held",
          stage["held"], "sha256", sha(b"".join(sorted(lines))))

    wakes, board = notes(v1)
    # A wake the store says was sent is not owed again, though v1 had not yet taken it out of its notes.
    sent = set()
    for key, count in applied.items():
        if key.startswith(b"nexus:mail:") and count:
            sent.update(key.split(b":", 3)[3].split(b"+"))
    wakes = [w for w in wakes if w[2] or w[0] not in sent]
    for w in wakes:
        while w[2] and b"%s@%d" % (w[0], w[1]) in sent:
            w[1] += w[2]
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
    # What v1 would still do for each open session at its next start (src/server/drivers.cpp startSession).
    owing = {"sessions": 0, "open": 0, "waiting": 0, "queued": 0, "working": 0}
    for sid, s in sessions.items():
        d, prompts = s.driver, {message(e[2])[0]: e[2] for e in reversed(s.entries) if e[0] == 5 and message(e[2])}
        again = [m for m in dict.fromkeys(d.mail) if d.turn and m in prompts
                 and applied.get(b"nexus:mail:%d:%s" % (sid, m))
                 and not any(k.startswith(b"nexus:mail-returned:%s:%d:" % (m, sid)) for k in applied)
                 and not any(w.startswith(prompts[m] + b"\n\n(From nexus: ") for w in d.waiting)]
        goes_on = d.goes_on and not d.goal_turn
        if s.closed or not (d.turn or d.working or goes_on or d.waiting or again or s.queue):
            continue
        owing["sessions"] += 1
        owing["open"] += d.turn != 0
        owing["waiting"] += len(d.waiting) + len(again)
        owing["queued"] += s.queue
        owing["working"] += d.working
    print("owed", *(x for pair in owing.items() for x in pair))
    ais = {s.ai for s in sessions.values()}
    print("stopped", sum(applied.get(b"nexus:stopped:" + ai, 0) % 2 for ai in ais))
    config = os.path.join(v1, "nexus-config")
    roster = read(os.path.join(config, "ais.json"))
    if roster is None:
        roster = read(os.path.join(config, "friends.json"))
    homes(v1, sessions)
    print("roster", sha((read(os.path.join(config, "accounts.json")) or b"") + b"\n" + (roster or b"")))


main()
