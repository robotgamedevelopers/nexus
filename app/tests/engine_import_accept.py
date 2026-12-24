#!/usr/bin/env python3
"""Counts what a v1.0.80 server directory holds, for the import's acceptance (roadmap row 5.8).

Usage: python3 -I engine_import_accept.py <v1 server directory> [<the home of v1's login>]

It shares no code with the importer: it reads v1's files with its own reader, written from v1.0.80's
src/store/store.h, src/store/journal.h and src/sync/notes.h, and prints the lines
`app_engine_import_accept counts <v2 state dir>` prints for the import, so that the two outputs are compared with diff.
It only reads. It never prints a name, a text or an address: counts and checksums only. Of the secret stores it reads the
names, which sops leaves in the clear, and never a value or a key: that each value arrived is the import's own check.
"""
import hashlib
import json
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


class Driver:
    def __init__(self):
        self.turn, self.waiting, self.goes_on, self.working, self.goal_turn, self.mail = 0, [], b"", False, False, []


def driver(r):
    """The turn open and the prompts waiting; what follows them is tags()'s."""
    d = Driver()
    r.u64()
    d.turn = r.u64()
    r.str()
    d.waiting = [r.str() for _ in range(r.u32())]
    return d


def tags(r, d):
    """The tagged ends of a driver and of an info, in whatever order the two are written; True when one is 0xA5, closed."""
    closed = False
    while not r.done():
        tag = r.u8()
        if tag == 0xA1:
            r.str()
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
                    f.u8()
                    f.str()
                    tags(f, s.driver)
            elif kind == 4:
                s.queue -= 1
            elif kind == 5:
                s.ai = f.str()
                for _ in range(5):
                    f.str()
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


def sops_names(path):
    """The names a nova-secrets file holds: its top-level keys with a value sealed in them (tools/secrets plainTop)."""
    text = read(path) or b""
    return set(re.findall(rb"^([A-Za-z_][A-Za-z0-9_]{0,127}): ENC\[", text, re.M))


def folded(account, what):
    return ("ACCT_" + re.sub("[^A-Za-z0-9]", "_", account) + "_" + re.sub("[^A-Za-z0-9]", "_", what)).upper()[:120].encode()


def spent(folder):
    """Whether v1 left a renewal of the account's grant unfinished (nexus-claude-auth): any record but a guard's."""
    record = read(os.path.join(folder, ".verified-claude-renew", "source.json"))
    try:
        return record is not None and json.loads(record).get("phase") != "guard"
    except (ValueError, AttributeError):
        return True


def secrets(v1, home):
    """Every (seat, name) the import should hold (docs/design/import-decisions.md kinds 1, 2 and 4)."""
    config, out = os.path.join(v1, "nexus-config"), set()

    def settings(name):
        return json.loads(read(os.path.join(config, name)) or b"{}")

    ais, given = settings("ais.json"), settings("credentials.json")
    ais = ais.get("ais", ais.get("friends", []))  # v1.0.80 reads the older name too
    store = os.path.join(home or "", ".config", "nova-secrets")
    admin = next((a["name"] for a in ais if a.get("admin")), None)
    held, servers = set(), set()
    has_server_key = os.path.exists(os.path.join(store, "nexus-server.key"))
    if home and admin and os.path.isdir(store):
        seats = {f[:-4] for f in os.listdir(store) if f.endswith(".key") and f != "recovery.key"}
        machines, host = seats - {"nexus-server"}, os.uname().nodename.split(".")[0]
        for seat in (seats & {"nexus-server"}) | (machines if len(machines) == 1 else machines & {host}):
            for tail in (".yaml", ".grants.yaml"):
                names = sops_names(os.path.join(store, "store", seat + tail))
                held |= names
                servers |= names if seat == "nexus-server" else set()  # what v1's own Discord, mail and Bluesky calls read
        out |= {(who, name) for who in (admin.encode(), b"server") for name in held}
    for a in ais:
        mine = given.get("ais", {}).get(a["name"], {})
        for service, kind in (("discord", b"DISCORD_"), ("mail", b"MOX_"), ("bsky", b"BSKY_")):
            name = given.get(service, {}).get(mine.get(service), {}).get("secret", "").encode()
            seat = held if service == "discord" and not has_server_key else servers
            if name in seat and name.startswith(kind):
                out.add((a["name"].encode(), name))
        vault = os.path.join(v1, "vault", a["name"])
        for account in os.listdir(vault) if os.path.isdir(vault) else []:
            for tail in ("owner.yaml", "owner.grants.yaml"):
                path = os.path.join(vault, account, ".config", "nova-secrets", "store", tail)
                out |= {(a["name"].encode(), n) for n in sops_names(path)}
    for account in settings("accounts.json").get("accounts", []):
        if account["provider"] != "claude":
            continue
        folder = os.path.join(v1, "accounts", account["name"])
        what = "verified-claude.json" if account.get("email") else "oauth-token"
        if (read(os.path.join(folder, what)) or b"").strip() and not (account.get("email") and spent(folder)):
            out.add((b"server", folded(account["name"], what)))
    return out


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return None


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit("usage: python3 -I engine_import_accept.py <v1 server directory> [<the home of v1's login>]")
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
    kept = secrets(v1, sys.argv[2] if len(sys.argv) == 3 else None)
    print("secrets", len(kept), "sha256", sha(b"".join(b"%s\n%s\n" % k for k in sorted(kept))))
    roster = read(os.path.join(config, "ais.json"))
    if roster is None:
        roster = read(os.path.join(config, "friends.json"))
    # The profile each AI's driver starts by (docs/policy.md, "AI identity at startup"): its identities.json.
    lines = [line.split() for line in (read(os.path.join(v1, "drivers")) or b"").split(b"\n")]
    by = {w[1]: w for w in lines if w[:1] == [b"driver"] and len(w) > 2}
    says = {w[1]: w[2] for w in lines if w[:1] in ([b"ai"], [b"friend"]) and len(w) in (3, 4)}
    provider = {a["name"]: a["provider"] for a in
                json.loads(read(os.path.join(config, "accounts.json")) or b"{}").get("accounts", [])}
    known = json.loads(roster or b"{}")
    known, files = known.get("ais", known.get("friends", [])), []
    for ai in known:
        name = ai["name"].encode()
        runs = {says[name]} if name in says else {provider.get(a, "").encode() for a in ai.get("accounts", [])} or {b""}
        mine = []
        for words in (by.get(harness, []) for harness in runs):
            cut = next((n for n in range(len(words) - 6) if words[n:n + 3] == [b"-I", b"-m", b"nexus_policy"] and
                        words[n + 3] in (b"ai-driver", b"friend-driver")), None)
            mine.append(read(os.path.join(words[cut + 4], b"identities.json")) if cut is not None else None)
        files.append(mine)
    one = next((f for mine in files for f in mine if f), b"")
    print("identities", int(bool(one)), "sha256", sha(one), "ais", len(known), "without_definition",
          sum(not all(mine) for mine in files))
    print("roster", sha((read(os.path.join(config, "accounts.json")) or b"") + b"\n" + (roster or b"")))


main()
