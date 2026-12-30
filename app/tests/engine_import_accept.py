#!/usr/bin/env python3
"""Counts what a v1.0.80 server directory holds, for the import's acceptance (roadmap row 5.8).

Usage: python3 -I engine_import_accept.py <v1 server directory> [<the home of v1's login> [<v1 window directory>]]

What a directory it is not given would hold is said to be not looked at, never counted as none.

It shares no code with the importer: it reads v1's files with its own reader, written from v1.0.80's
src/store/store.h, src/store/journal.h and src/sync/notes.h, and prints the lines
`app_engine_import_accept counts <v2 state dir>` prints for the import, so that the two outputs are compared with diff.
With --as-v1 what v1 itself would open and an import must not is counted as v1 opens it, and said.
With --released it says what v2 is to have once released: what waited is then given, in v1's order (nexus-engine import --release-v1).
With --without <path in v1, or client:<file>>, as often as wanted, that one is read as though it were not there: what the import says it left.
With --log and that directory alone it only looks whether store/log goes on from the snapshot, whole: what is wrong, or nothing.
With --look and that directory alone it reads v1's store, notes and roster whole and prints how many there are, or what does not read:
v1 may be running, nothing is compared, and it is this reader's word and not the import's.
It only reads. It never prints a name, a text or an address: counts and checksums only. Of the secret stores it reads the
names, which sops leaves in the clear, and never a value or a key: that each value arrived is the import's own check.
"""
import calendar
import fcntl
import hashlib
import json
import os
import re
import stat
import socket
import struct
import sys
import time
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
    """(kind, text, what the AI was given of a message, when, its marks): src/store/store.cpp get_entry."""
    r = Reader(frame)
    kind, _closed, text = r.u8(), r.u8(), r.str()
    prompt, at, marks = b"", 0, dict.fromkeys(("peer", "answer", "continues", "compaction", "detail", "email"), 0)
    tail = {1: (("continues", r.u8), ("peer", r.u8)), 2: (("email", r.u32), ("detail", r.u32), ("answer", r.u8), ("compaction", r.u8)),
            3: (("peer", r.u8),), 5: (("prompt", r.str), ("peer", r.u8))}
    for name, take in tail.get(kind, ()):
        if r.done():
            break
        if name == "prompt":
            prompt = take()
        else:
            marks[name] = take()
    if (kind <= 3 or kind == 5) and not r.done():
        at = r.u64()
    return kind, text, prompt, at, marks


UNMARKED = dict.fromkeys(("peer", "answer", "continues", "compaction", "detail", "email"), 0)


class Driver:
    def __init__(self):
        self.turn, self.waiting, self.goes_on, self.working, self.goal_turn, self.mail = 0, [], b"", False, False, []
        self.refused, self.model_limit = [], False  # the accounts at their limit, or the model, that what goes on was cut by
        self.goals, self.queued_goals = [], []  # the places of the goal commands among those that wait, and the queued
        self.next, self.live, self.ended, self.later, self.notice = 1, 0, [], [], (0, 0, 0)
        self.session, self.summary, self.dir, self.account = b"", False, b"", None


def driver(r):
    """The turn open and the prompts waiting; what follows them is tags()'s."""
    d = Driver()
    d.next = r.u64()
    d.turn = r.u64()
    d.session = r.str()
    d.waiting = [r.str() for _ in range(r.u32())]
    return d


class Info:
    """What the tags of an info say."""

    def __init__(self):
        self.closed, self.goal, self.goal_next, self.auto, self.clean = False, b"", 0, False, False
        self.harness_name, self.prompt_name, self.archived, self.kept = b"", b"", 0, False
        self.name = b""  # the person's own


def tags(r, d):
    """The tagged ends of a driver and of an info, in whatever order the two are written; the info's are returned."""
    i = Info()
    while not r.done():
        tag = r.u8()
        if tag == 0xA1:
            d.account = r.str()
        elif tag == 0xA3:
            d.goes_on = r.str()
            d.refused = [r.str() for _ in range(r.u32())]
            d.model_limit = r.u8() == 1
        elif tag == 0xA4:
            i.goal, i.goal_next = r.str(), r.u64()
        elif tag == 0xA5:
            i.closed = True
        elif tag == 0xA6:
            d.working = True
        elif tag == 0xA7:
            d.goal_turn = r.u8() == 1
            d.goals = [r.u32() for _ in range(r.u32())]
        elif tag == 0xA8:
            d.queued_goals = [r.u32() for _ in range(r.u32())]
        elif tag == 0xA9:
            i.name, i.harness_name, i.prompt_name = r.str(), r.str(), r.str()
        elif tag == 0xAA:
            d.mail = [r.str() for _ in range(r.u32())]
        elif tag == 0xAC:
            i.archived, i.kept = r.u64(), True
        elif tag == 0xAE:
            d.live = r.u8()
            d.ended = [r.str() for _ in range(r.u32())]
            d.notice = (r.u64(), r.u64(), r.u8())
            d.later = [r.str() for _ in range(r.u32())]
        elif tag == 0xA2:
            i.auto = True
        elif tag == 0xAB:
            i.clean = True
        else:
            raise ValueError("a session has an ending this reader does not know")
    return i


def shown(entries):
    """Where v1's server begins a transcript: after the last /clear, an entry of kind 4 (src/server/durable.cpp held)."""
    return max((n + 1 for n, e in enumerate(entries) if e[0] == 4), default=0)


def turns(entries):
    """The turn v2 is to file each entry under, which v1 does not store: the person's words and an AI's message open one, but for those
    that came into the turn that ran. The AI's next words go on after such; or a message is no peer talk, in a turn of the person's."""
    went_on, after = [False] * len(entries), False
    for n in range(len(entries) - 1, -1, -1):
        went_on[n] = after
        if entries[n][0] == 1:
            after = entries[n][4]["continues"] == 1
    turn, persons, out = 0, False, []
    for (kind, _text, _prompt, _at, marks), on in zip(entries, went_on):
        if kind == 0 or kind == 5:
            into = turn and (on or (kind == 5 and persons and marks["peer"] != 1))
            turn += not into
            persons = kind == 0 or (persons and bool(into))
        out.append(turn)
    return out


class Session:
    def __init__(self):
        self.entries, self.queue, self.driver, self.ai, self.info = [], [], Driver(), b"", Info()
        self.harness = self.instance = self.account = self.model = self.effort = b""


def framed(r, what, newest):
    if r.u8() < newest or r.u8() > newest:
        raise ValueError(what + " is not in the format v1.0.80 writes")


def record_at(log, at):
    """(its number, where it ends) when a whole record begins here, else None."""
    if at + 16 > len(log):
        return None
    size, crc, num = struct.unpack_from("<IIQ", log, at)
    end = at + 16 + size
    if size == 0 or end > len(log) or crc32c(log[at + 8:end], crc32c(log[at:at + 4])) != crc:
        return None
    return num, end


def records(log, covers):
    """[(number, where its payload begins, where it ends)] of the records of store/log that v1 opens with, for a snapshot that
    stands for the first `covers`: src/store/journal.h, "Open recovers". ValueError where v1 does
    not open it, and where it would go on without records that are whole: those only noted with --as-v1."""
    run, at = [], 0
    while (one := record_at(log, at)) and (not run or one[0] == run[-1][0] + 1):
        run.append((one[0], at + 16, one[1]))
        at = one[1]
    last = run[-1][0] if run else 0
    # Behind the first byte that is of no such record: a number that is nobody's here is not worth its checksum.
    behind, from_ = [], at
    while at + 16 <= len(log):
        num = struct.unpack_from("<Q", log, at + 8)[0]
        one = record_at(log, at) if min(abs(num - last), abs(num - covers)) <= len(log) else None
        if one and num > last:
            behind.append(one)
        at = one[1] if one else at + 1
    if any(num > covers for num, _end in behind):
        said = "store/log is damaged at byte %d, and %d whole records are behind it, to number %d" % (
            from_, len(behind), max(num for num, _end in behind))
        if not AS_V1:
            raise ValueError(said)
        print(said + ": v1 keeps them in store/log.cut.* when it starts, and goes on without them", file=sys.stderr)
        behind = [one for one in behind if one[0] <= covers]
    if behind and behind[-1] == (covers, len(log)):
        return []  # an old log the snapshot has all of
    if (run and last < covers) or (behind and behind[-1][0] < covers):
        raise ValueError("store/log ends at record %d, before the %d the snapshot stands for" % (max([last] + [n for n, _e in behind]), covers))
    after = [r for r in run if r[0] > covers]
    if after and after[0][0] != covers + 1:
        raise ValueError("store/log has no record %d" % (covers + 1))
    return after


def look(v1):
    """v1's store, notes and roster as a whole, read by this reader and nothing made: how many there are, or a ValueError with what does
    not read. v1 may be running. No word of what is in them is said."""
    log_alone(v1)
    at = "store"
    try:
        sessions, _next, applied = store(v1)
        at = "notes/notes"
        wakes, board = notes(v1)
        at = "nexus-config"
        ais, accounts = rosters(v1)
        settings_of(v1, {n: s for n, s in sessions.items() if n and s.ai}, applied)
    except (ValueError, KeyError, IndexError, TypeError, AttributeError, struct.error) as e:
        said = str(e)  # this reader's own words name the file; another error may quote what it is about
        raise ValueError(said if said.startswith(("store/", "notes/")) else "%s does not read to its end (%s)" % (at, type(e).__name__))
    print("read: sessions", len(sessions), "entries", sum(len(s.entries) for s in sessions.values()), "wakes", len(wakes), "notes", len(board),
          "ais", len(ais.get("ais", ais.get("friends", []))), "accounts", len(accounts.get("accounts", [])))


def log_alone(v1):
    """store/log against the snapshot's number, and nothing read of what is in them."""
    try:
        with open(os.path.join(v1, "store", "snapshot"), "rb") as f:
            covers = struct.unpack("<4sIQII", f.read(24))[2]
    except FileNotFoundError:
        covers = 0
    records(read(os.path.join(v1, "store", "log")) or b"", covers)


def store(v1):
    """(sessions, next session id, applied counters), as v1 replays its snapshot and its log."""
    sessions, applied, following, seq = {}, {}, 1, 0
    snap = read(os.path.join(v1, "store", "snapshot"))
    if snap is not None:
        if read(os.path.join(v1, "store", "log")) is None:
            raise ValueError("store/snapshot is there and store/log is not: v1 itself does not open that")
        if len(snap) < 24:
            raise ValueError("store/snapshot is cut in its first bytes: v1 itself does not open that")
        magic, fmt, seq, n, crc = struct.unpack("<4sIQII", snap[:24])
        if magic != b"NXSN" or fmt != 1 or len(snap) != 24 + n or seq == 0:
            raise ValueError("store/snapshot is not v1's, or not whole: v1 itself does not open that")
        if crc32c(snap[24:], crc32c(snap[:20])) != crc:
            raise ValueError("store/snapshot is damaged, its checksum is not that of what is in it: v1 itself does not open that")
        r = Reader(memoryview(snap)[24:].tobytes())
        framed(r, "store/snapshot", 4)
        following = r.u64()
        for _ in range(r.u32()):
            f, s = Reader(r.str()), Session()
            sid = f.u64()
            s.ai, s.harness, s.account, s.model, s.effort = (f.str() for _ in range(5))
            s.entries = [entry(f.str()) for _ in range(f.u32())]
            s.queue = [f.str() for _ in range(f.u32())]
            s.driver = driver(f)
            s.driver.summary = f.u8() != 0
            s.driver.dir = f.str()
            s.instance = f.str()  # the instance stands between the driver's tail and its tags
            s.info = tags(f, s.driver)
            sessions[sid] = s
        for _ in range(r.u32()):
            name = r.str()
            applied[name] = r.u64()
    log = read(os.path.join(v1, "store", "log")) or b""
    for num_of, at, end in records(log, seq):
        r = Reader(log[at:end])
        framed(r, "a record of store/log", 3)
        sid = r.u64()
        changes = r.u32()
        for n in range(changes):
            kind, f = r.u8(), Reader(r.str())
            if kind not in (1, 2, 3, 4, 5):
                said = "store/log record %d at byte %d: its change %d of %d is of kind %d, which nobody here knows" % (num_of, at - 16, n + 1, changes, kind)
                if not AS_V1:
                    raise ValueError(said)
                print(said + ": v1 passes over it", file=sys.stderr)
                continue
            made = sid not in sessions
            if made:
                sessions[sid] = Session()
                following = sid + 1
            s = sessions[sid]
            if kind == 1:
                s.entries.append(entry(f.str()))  # an entry is framed in its change too
                s.info.clean = s.info.clean and s.entries[-1][0] in (1, 2, 3)
            elif kind == 2:
                s.queue.append(f.str())
                s.info.clean = False
            elif kind == 3:
                s.driver = driver(f)
                if not f.done():
                    s.driver.summary = f.u8() != 0
                    s.driver.dir = f.str()
                    tags(f, s.driver)
            elif kind == 4:
                s.queue.pop(0)
            elif kind == 5:
                s.ai, s.harness, s.account, s.model, s.effort = (f.str() for _ in range(5))
                s.instance = f.str()
                clean, s.info = s.info.clean, tags(f, Driver())
                s.info.clean = not s.info.closed and (s.info.clean if made else clean)
        client = r.str()
        num = r.u64()
        if client:
            applied[client] = num
    return sessions, following, applied


def millis(text):
    """A time as a message's header has it, in ms; 0 for none."""
    try:
        return calendar.timegm(time.strptime((text or b"").decode(), "%Y-%m-%dT%H:%M:%SZ")) * 1000
    except ValueError:
        return 0


def starts_on(v1, sessions=None):
    """{AI: the account it starts on}, whose login is in its first home: that of the session it goes on in, as v1 settles it at its next start
    (src/sync/hub.cpp 3463-3495), else the one ais.json gives it."""
    roster, accounts = rosters(v1)
    provider, sessions = {a["name"]: a.get("provider", "") for a in accounts.get("accounts", [])}, store(v1)[0] if sessions is None else sessions
    out = {}
    for ai in roster.get("ais", roster.get("friends", [])):
        given = ai.get("default") or (ai.get("accounts") or [""])[0]
        out[ai["name"]] = given
        for sid in sorted(sessions):
            s = sessions[sid]
            if s.ai != ai["name"].encode() or s.info.closed or not on_default(ai, s):
                continue
            account = s.account.decode()
            if not (account in ai.get("accounts", []) and provider.get(account) in HARNESSES) and given and provider.get(given) in HARNESSES:
                account = given
            out[ai["name"]] = account or given
            break
    return out


LOGIN_AT = {"codex": ".codex/auth.json", "grok": ".grok/auth.json", "muse": ".config/muse/auth.json",
            "antigravity": ".gemini/antigravity-cli/antigravity-oauth-token"}


def logins(v1, sessions):
    """Each account's own sign-in, and the one home it is to be in, for two that renew one login end it: that of the first AI that starts on
    the account (of one named as the account before others), else of the first it is given to that has a conversation open on it, else of the
    first it is given to. Its first home is that of the account it starts on; each further account has its own."""
    roster, accounts = rosters(v1)
    starts, out = starts_on(v1, sessions), []
    ais = {a["name"]: a for a in roster.get("ais", roster.get("friends", []))}
    working = {(s.ai.decode(errors="replace"), on_account[sid].decode(errors="replace")) for sid, s in sessions.items() if not s.info.closed}
    for account in accounts.get("accounts", []):
        name, rel = account["name"], LOGIN_AT.get(account["provider"])
        at = next((p for p in (os.path.join(v1, "harness", account["provider"], name, rel), os.path.join(v1, "accounts", name, rel)) if stat_of(p, follow=False)), None) if rel else None
        if not at or is_link(at) or not is_file(at) or os.stat(at).st_nlink != 1 or not 0 < os.stat(at).st_size <= 1 << 20 or not is_open_to_us(at):
            continue  # none, or one the import names: that account signs in again
        first = sorted((ai for ai in ais if starts[ai] == name), key=lambda ai: ai.lower() != name.lower())
        given = [ai for ai in ais if name in ais[ai].get("accounts", [])]
        whose = next(iter(first or [ai for ai in given if (ai, name) in working] or given), None)
        if whose:
            out.append(b"%s %s %s %s\n" % (name.encode(), whose.encode(), b"first" if starts[whose] == name else b"own", sha(read(at)).encode()))
    return out


def notes(v1):
    """(wakes as [id, due, every, start, session, author, to, posted, subject, body, key], notes as [id, text, taken by, files as (name,
    size), author, to, posted, taken at])"""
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
            wakes.append([f[0], int(f[4]), 0, 0, 0, f[1], f[2], int(f[3]), f[5], f[6], f[7]])
        elif kind == b"wake-session":
            field()
            wakes[-1][4] = int(field())
        elif kind == b"wake-every":
            field()
            wakes[-1][2], wakes[-1][3] = int(field()), int(field())
        elif kind == b"note":
            f = [field() for _ in range(7)]
            files = [(field(), int(field())) for _ in range(int(field()))]
            board.append([f[0], f[4], f[5], files, f[1], f[2], int(f[3]), int(f[6])])
        else:
            raise ValueError("notes/notes has a record of an unknown kind")
    return wakes, board


def note_numbers(v1):
    """(the next id, the epoch) of notes/notes, which stand at its head."""
    text = read(os.path.join(v1, "notes", "notes")) or b""
    out = {b"next": b"1", b"epoch": b""}
    for name in out:
        m = re.search(rb"%d:%s([0-9]+):" % (len(name), name), text[:200])
        if m:
            out[name] = text[m.end():m.end() + int(m[1])]
    return int(out[b"next"]), out[b"epoch"]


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


def notice(d):
    """The notice of ended work v1's next start would give (src/server/supervisor.cpp), or None."""
    lines, (nid, carried, why) = list(d.ended), d.notice
    if carried:
        why = 1
        for new in d.later:
            key, cut = new.split(b"): ")[0] + b"): ", b"): " in new
            at = next((n for n, line in enumerate(lines) if cut and line.startswith(key)), len(lines))
            lines[at:at + 1] = [new + b" (an update: newer evidence than an earlier notice gave)"]
    if d.live:
        lines.append(b"your previous driver, and the background programs and sub-agents it ran: unknown. nexus did not see "
                     b"that driver end (the server ended without ending it: a crash, a kill, a power loss or a failed swap), "
                     b"so it cannot say whether any of it still runs, or how it ended; check before starting anything again")
    if not lines:
        return None
    again = (b"", b"; possibly repeated (nexus restarted before it was confirmed)",
             b"; possibly repeated (its driver ended before it was confirmed)")[why]
    return (b"[nexus: notice ended-work-%d, what became of your previous driver's background work%s. nexus started none of it "
            b"again for you, and reading this starts nothing; start again only what you still need, after checking that it is "
            b"not still running:%s]" % (nid or d.next, again, b"".join(b"\n- " + line for line in lines)))


def heads(applied, kind):
    """Every beginning, up to a colon, of the applied keys of `kind`: whether one begins so is looked up, not searched for each time."""
    out = set()
    for key in applied:
        if key.startswith(kind):
            at = key.find(b":", len(kind))
            while at >= 0:
                out.add(key[:at + 1])
                at = key.find(b":", at + 1)
    return out


def kept(applied, head, parts):
    """(ai, id, the fields of the hex body, the counter) of each applied key of src/sync/ledger.h under `head`."""
    for key, count in applied.items():
        if key.startswith(head):
            ai, own, body = key[len(head):].split(b":", 2)
            fields = bytes.fromhex(body.decode()).split(b"\x1f")
            if len(fields) == parts:
                yield ai, own, fields, count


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


def claude_logins(v1):
    """Each Claude account's sign-in, by the name v2's vault has for it: a checksum of the value."""
    out = []
    for account in rosters(v1)[1].get("accounts", []):
        what = "verified-claude.json" if account.get("email") else "oauth-token"
        folder = os.path.join(v1, "accounts", account["name"])
        value = (read(os.path.join(folder, what)) or b"").rstrip(b"\n\r ") if account["provider"] == "claude" else b""
        if value and not (account.get("email") and spent(folder)):
            out.append(b"%s %s\n" % (folded(account["name"], what), sha(value).encode()))
    return out


def secrets(v1, home):
    """Every (seat, name) the import should hold (docs/design/import-decisions.md kinds 1, 2 and 4)."""
    config, out = os.path.join(v1, "nexus-config"), set()

    def settings(name):
        return json.loads(read(os.path.join(config, name)) or b"{}")

    ais, given = settings("ais.json"), settings("credentials.json")
    ais = ais.get("ais", ais.get("friends", []))  # v1.0.80 reads the older name too
    store = os.path.join(home or "", ".config", "nova-secrets")
    admins = [a["name"].encode() for a in ais if a.get("admin")]
    held, servers = set(), set()
    has_server_key = stat_of(os.path.join(store, "nexus-server.key")) is not None
    if home and is_dir(store):
        seats = {f[:-4] for f in os.listdir(store) if f.endswith(".key") and f != "recovery.key"}
        machines, host = seats - {"nexus-server"}, os.uname().nodename.split(".")[0]
        for seat in (seats & {"nexus-server"}) | (machines if len(machines) == 1 else machines & {host}):
            for tail in (".yaml", ".grants.yaml"):
                names = sops_names(os.path.join(store, "store", seat + tail))
                held |= names
                servers |= names if seat == "nexus-server" else set()  # what v1's own Discord, mail and Bluesky calls read
        out |= {(who, name) for who in (*admins, b"server") for name in held}
    for a in ais:
        mine = given.get("ais", {}).get(a["name"], {})
        for service, kind in (("discord", b"DISCORD_"), ("mail", b"MOX_"), ("bsky", b"BSKY_")):
            name = given.get(service, {}).get(mine.get(service), {}).get("secret", "").encode()
            seat = held if service == "discord" and not has_server_key else servers
            if name in seat and name.startswith(kind):
                out.add((a["name"].encode(), name))
        vault = os.path.join(v1, "vault", a["name"])
        for account in os.listdir(vault) if is_dir(vault) else []:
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


WITHOUT = set()  # what the import said stays in v1: read as though it were not there, and all the rest compared


def left_out(path):
    at = os.fsdecode(path)
    return any(at == one or at.startswith(one + "/") for one in WITHOUT)


def read(path):
    if left_out(path):
        return None
    try:
        with open(path, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return None


def stat_of(path, follow=True):
    """None: it is not there. A look that fails is an error, and never that."""
    if left_out(path):
        return None
    try:
        return os.stat(path) if follow else os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return None


def is_dir(path):
    st = stat_of(path)
    return st is not None and stat.S_ISDIR(st.st_mode)


def is_file(path):
    st = stat_of(path)
    return st is not None and stat.S_ISREG(st.st_mode)


def is_link(path):
    st = stat_of(path, follow=False)
    return st is not None and stat.S_ISLNK(st.st_mode)


def is_open_to_us(path):
    try:
        os.close(os.open(path, os.O_RDONLY | os.O_NONBLOCK))
        return True
    except PermissionError:
        return False


def walk(top):
    def failed(e):
        if not isinstance(e, (FileNotFoundError, NotADirectoryError)):
            raise e
    for at, dirs, names in os.walk(top, onerror=failed):
        if left_out(at):
            dirs[:] = []
            continue
        yield at, dirs, [n for n in names if not left_out(os.path.join(at, n))]


def beginning(text):
    """An entry as v2 has it: of one over 32 MiB its beginning (app/migration/importer_sessions.cpp cut_entry)."""
    if len(text) <= 32 << 20:
        return text
    at = 1 << 20
    while at and text[at] & 0xc0 == 0x80:
        at -= 1
    return text[:at] + b"\n[nexus: the rest of this entry is in v1's store only: it was %d bytes]" % len(text)


def sha(data):
    return hashlib.sha256(data).hexdigest()


NAME = re.compile(rb"[A-Za-z0-9_][A-Za-z0-9._-]{0,63}")  # src/accounts/name.h isName


def blocks(text, header, word, sizes):
    """{(server, AI): texts} of composers.txt or kept-drafts.txt, each text by its length; none where v1 does not take the file
    (src/tab_order.cpp parseComposers, parseKeptDrafts)."""
    if text is None or not text.startswith(header):
        return {}
    at, out = len(header), {}
    while at < len(text):
        end = text.find(b"\n", at)
        words = text[at:end].split(b" ") if end >= 0 else []
        if len(words) != 3 + sizes or words[0] != word or (words[1], words[2]) in out:
            return {}
        if not re.fullmatch(rb"[^\x00-\x20\x7f]{1,255}", words[1]) or not (NAME.fullmatch(words[2]) or (sizes == 2 and words[2] == b"@primary")):
            return {}
        at, texts = end + 1, []
        for n in words[3:]:
            if not re.fullmatch(rb"[0-9]{1,18}", n) or text[at + int(n):at + int(n) + 1] != b"\n":
                return {}
            texts.append(text[at:at + int(n)])
            at += int(n) + 1
        out[words[1], words[2]] = texts
    return out


def one_of_each(pairs):
    out = dict(pairs)
    if len(out) != len(pairs):
        raise ValueError("a key stands twice")
    return out


def layout_of(text):
    """(the AIs' order, the selected AI or b"") of tab-layout.json, or None where v1 takes its older files instead
    (src/tab_order.cpp parseLayout)."""
    try:
        doc = json.loads(text, object_pairs_hook=one_of_each)
        rows, selected = doc["tabs"], doc["selected"]
        good = type(doc["version"]) is int and doc["version"] == 1 and isinstance(selected, str) and isinstance(rows, list)
    except (ValueError, KeyError, TypeError):
        return None
    current = lambda key: "ai:" + key[7:] if key.startswith("friend:") else key
    keys = []
    for row in rows if good else ():
        if not isinstance(row, list) or len(row) != 3 or not all(isinstance(field, str) for field in row):
            return None
        key, detail = current(row[0]), row[2]
        if re.fullmatch("(terminal|extension):[1-9][0-9]{0,19}", key, re.A):
            good = detail != "" or key[0] == "t"
        else:
            good = detail == "" and (key in ("sprint", "primary") or (key[:3] == "ai:" and NAME.fullmatch(key[3:].encode()) is not None))
        if not good or key in keys:
            return None
        keys.append(key)
    if not good or (selected and current(selected) not in keys):
        return None
    of = lambda key: key[3:].encode() if key.startswith("ai:") else b""
    return [of(key) for key in keys if of(key)], of(current(selected))


def second_line(text, *headers):
    """The line after the header of a file that has one of these, else b""."""
    first, _, rest = (text or b"").partition(b"\n")
    return rest.partition(b"\n")[0].strip(b" \t\r") if first in headers else b""


def server_of(config):
    """(the server v1's window is linked to, whether its config names one or cannot be read)."""
    named = None
    for line in (config or b"").split(b"\n"):
        line = line.strip(b" \t\r")
        if not line or line[:1] == b"#":
            continue
        key, value = (re.split(rb"[ \t]", line, maxsplit=1) + [b""])[:2]
        value = value.strip(b" \t\r")
        if (key not in (b"server", b"nova-config", b"server-command") or not value or
                (key == b"server" and not re.fullmatch(rb"[^\x00-\x20\x7f]{1,255}", value)) or
                (key == b"nova-config" and not re.fullmatch(rb"/[^\x00-\x1f\x7f]{0,4095}", value))):
            return b"localhost", True
        if key == b"server":
            named = value
    return named or b"localhost", named is not None


def is_text(data):
    try:
        return bool(data.decode()) or data == b""
    except UnicodeDecodeError:
        return False


def typed_to(client, sessions, listed):
    """The sessions whose tab has something typed and not sent."""
    return window(client, sessions, listed, {}, print=lambda *_a: None)


def window(client, sessions, listed, unset, print=print):
    """What of v1's window directory v2's window starts with (src/tab_order.h, policy/native/src/ui_layer.rs): each file as v1's
    own window reads it, and as though it were not there where v1 does not take it."""
    get = (lambda name: read(os.path.join(client, name))) if client else (lambda name: None)
    layer, log = get("ui-layer.json"), get("ui-layer-history.jsonl") or b""
    try:
        parsed = json.loads(layer) if layer is not None else {"version": 1}
        if type(parsed["version"]) is not int or parsed["version"] != 1 or not isinstance(parsed.get("settings", {}), dict):
            raise ValueError("not a layer v1 reads")
        lines = [line for line in log[:log.rfind(b"\n") + 1].split(b"\n") if line]
        try:
            changes = [json.loads(line) for line in lines]
        except ValueError:
            lines, changes = [], []
        # No layer sets dashboards: v1 reads none that does, and the import leaves that setting and its changes out.
        lines = [line for line, change in zip(lines, changes)
                 if not (isinstance(change, dict) and str(change.get("key", "")).split(".")[0] == "dashboards")]
        if "dashboards" in parsed.get("settings", {}):
            del parsed["settings"]["dashboards"]
            layer = json.dumps(parsed, separators=(",", ":"), sort_keys=True, ensure_ascii=False).encode()
    except (ValueError, KeyError, TypeError, AttributeError):
        layer, lines = None, []
    log = b"".join(line + b"\n" for line in lines)
    print("ui_layer", int(layer is not None), "sha256", sha(layer or b""), "changes", log.count(b"\n"), "sha256", sha(log))
    tabs = {}
    for sid, s in sorted(sessions.items()):
        others = [i["name"].encode() for i in listed.get(s.ai, {}).get("instances", [])[1:]]
        if not s.info.closed and s.instance not in others:  # its AI's default one, or one the roster no longer has
            tabs.setdefault(s.ai, sid)
    layout = get("tab-layout.json")
    layout = layout_of(layout) if layout is not None else None
    if layout is None:
        first, *names = (get("tab-order.txt") or b"").split(b"\n")
        names = [name for name in names if NAME.fullmatch(name)] if first == b"nexus tab order 1" else []
        tab = second_line(get("selected-tab.txt"), b"nexus selected tab 2", b"nexus selected tab 1")
        layout = list(dict.fromkeys(names)), next((tab[len(w):] for w in (b"ai ", b"friend ") if tab.startswith(w)), b"")
    order, selected = layout
    order = b"nexus tab order 1\n" + b"".join(ai + b"\n" for ai in order) if order else b""
    if selected in tabs:
        selected = struct.pack("<II", 1, len(selected)) + selected + struct.pack("<Q", tabs[selected])
    else:
        selected = b""
    scale = second_line(get("text-scale.txt"), b"nexus text scale 1")
    scale = b"nexus text scale 1\n" + scale + b"\n" if re.fullmatch(rb"-?[0-9]{1,6}", scale) else b""
    typed = blocks(get("composers.txt"), b"nexus composers 1\n", b"composer", 2)
    kept = blocks(get("kept-drafts.txt"), b"nexus kept drafts 2\n", b"draft", 1)
    quiet, rows, at = {}, get("session-quiet.txt") or b"", 0
    while row := re.compile(rb'\s*"((?:[^"\\]|\\.)*)"\s*([01])(?![0-9])', re.S).match(rows, at):
        quiet[re.sub(rb"\\(.)", rb"\1", row[1])], at = row[2], row.end()
    # The server whose directory this is, by the name the window has for it. A window linked to another machine's has nothing here.
    (server, named), host = server_of(get("config")), socket.gethostname().lower()
    named = named or bool(client) and left_out(os.path.join(client, "config"))  # one that is there and not read says nothing of the rest
    brief = host.split(".")[0]
    if server.decode(errors="replace").lower() not in {"localhost", "127.0.0.1", "::1"} | ({host, brief, brief + ".local"} if brief else set()):
        server = b"localhost"
    known = {where for where, _ai in [*typed, *kept]} | {key.split(b" ")[0] for key in quiet}
    if not named and server not in known and len(known) == 1:
        server = known.pop()
    texts = {}
    for ai, sid in tabs.items():
        held, draft = (text if is_text(text) else b"" for text in typed.get((server, ai), (b"", b"")))
        late = next((text for text in kept.get((server, ai), ()) if is_text(text)), b"")
        if late:
            draft = late if draft in late else draft + b"\n\n" + late
        if held or draft:
            texts[sid] = held, draft
    typed_in = set(texts)
    for sid, goal in unset.items() if client else ():
        if sid not in typed_in:  # what somebody typed is his: then the goal is in the conversation
            texts[sid] = b"", b"/goal " + goal
    helds, lines = ([b"%d %s\n" % (sid, sha(both[n]).encode()) for sid, both in texts.items() if both[n]] for n in (0, 1))
    print("window_order sha256", sha(order))
    print("window_selected sha256", sha(selected))
    print("window_scale sha256", sha(scale))
    print("window_drafts", len(lines), "sha256", sha(b"".join(sorted(lines))))
    print("window_held", len(helds), "sha256", sha(b"".join(sorted(helds))))
    lines = []
    for sid, s in sessions.items():
        value = quiet.get(b"%s %d %s %s" % (server, sid, s.ai, s.account))
        if value is not None:
            lines.append(b"%d %s %s\n" % (sid, s.ai, value))
    print("quiet_default", int(get("quiet.txt") == b"on\n"))
    print("quiet", len(lines), "sha256", sha(b"".join(sorted(lines))))
    return typed_in


# Where each vendor keeps its conversations in an account's home of v1's.
HELD_IN = {"claude": "projects", "codex": ".codex/sessions", "grok": ".grok/sessions",
           "antigravity": ".gemini/antigravity-cli", "muse": ".local/share/muse/sessions"}


def tree(path):
    """Every plain file at or under a path, by its path there ("" for the file itself)."""
    if is_file(path) and not is_link(path):
        return [""]
    out = []
    for top, _dirs, names in walk(path):
        out += [os.path.relpath(os.path.join(top, n), path) for n in names if not is_link(os.path.join(top, n))]
    return out


# The file each harness resumes from, as the lines below begin; None where v1 does not say which it is.
READS = {"claude": "^{}\\.jsonl/", "codex": "{}\\.jsonl/", "muse": "^{}/session\\.jsonl ", "grok": "", "antigravity": ""}


CHILD = re.compile("[0-9A-Fa-f]{8}(-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}\\Z")  # a vendor's id: a directory that is one conversation


def conversation(root, sid, own, merge, quick):
    """The files of one conversation under a vendor's own place: the path from the part that names it, size, sha256.
    `own`: the folder names v1's session was filed under; `merge`: whatever folder it is in, v2 has it in one.
    `quick`: of a directory what is directly in it, and no file's bytes (nexus-engine import --check-homes looks deeper)."""
    whole, found = re.compile("(?<![0-9A-Za-z])" + re.escape(sid) + "(?![0-9A-Za-z])"), {}
    for top, dirs, names in walk(root):
        hits = [n for n in dirs + names if whole.search(n) and not is_link(os.path.join(top, n))]
        dirs[:] = [n for n in dirs if n not in hits and n not in ("log", "logs", "cache", "tmp") and not CHILD.match(n)]
        for n in hits:
            at = os.path.join(top, n)
            if not is_dir(at) and os.stat(at).st_nlink != 1:
                continue
            for rel in sorted(os.listdir(at)) if quick and is_dir(at) else tree(at):
                here = os.path.basename(top) in own
                key = (n, rel) if here or merge else (top, n, rel)
                if key not in found or here:
                    if quick:
                        one = os.path.join(at, rel) if rel else at
                        size = os.path.getsize(one) if is_file(one) and not is_link(one) else -1
                        found[key] = "%s/%s %d\n" % (n, rel, size)
                    else:
                        data = read(os.path.join(at, rel) if rel else at)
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
    except BlockingIOError:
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
        open_ones = [i for i in sorted(sessions) if sessions[i].ai == ai["name"].encode() and not sessions[i].info.closed]
        counts.append(len(open_ones))
        mains.append(next((i for i in open_ones if on_default(ai, sessions[i])), 0))
        names += ai["name"].encode() + b"\n"
    if roster:
        print("tabs", *counts, "main", *mains, "names", sha(names))
    else:
        print("tabs none")


on_account = {}  # {session: the account it goes on with}, by settings_of
held_at = {}  # {session: the directory its AI works in here}, by on_with


# What v1 says to an AI that is given a message again (src/server/supervisor.cpp replayPrompt), and the server's own prompts, before
# which nothing is put.
AGAIN = (b"\n\n(From nexus: this message is given to you again. A restart of nexus cut the turn it was first given in, so you may already have "
         b"read it and acted on it. Check what you did before you act on it again, above all before anything that goes outside nexus.)")
SERVERS_OWN = (b"The session was interrupted. Please continue", b"Switched to another account. Please continue")
HARNESSES = ("claude", "codex", "grok", "antigravity", "muse", "mock")


def not_given(sid, s, applied):
    """The other AIs' messages in a session its AI was not given, or would be given again since its turn was cut (src/sync/hub.cpp)."""
    returned, out = heads(applied, b"nexus:mail-returned:"), set()
    for kind, _text, prompt, _at, _marks in s.entries[shown(s.entries):]:
        mid, native = (message(prompt) if kind == 5 and prompt else None) or (b"", False)
        at = b"%d:%s" % (sid, mid)
        if not native or b"nexus:mail-returned:%s:%d:" % (mid, sid) in returned:
            continue
        given = applied.get(b"nexus:mail:" + at)
        moved = applied.get(b"nexus:merge-moved:" + at, 0) % 2 or applied.get(b"nexus:merge-mail-back:" + at)
        if (given and s.driver.turn and mid in s.driver.mail) or (not given and applied.get(b"nexus:held:" + at) and not moved):
            out.add(mid)
    return out


def waited_of(sid, s, applied):
    """All a session holds: entries, prompts not sent, messages not given, an open turn, a goal, a notice of ended work."""
    d = s.driver
    return (len(s.entries), len(d.waiting) + len(s.queue) + bool(d.goes_on), len(not_given(sid, s, applied)), int(d.turn != 0), int(bool(s.info.goal)),
            int(notice(d) is not None))


# The head of a waiting line that clears the AI's goal, and what a request that is gone on with begins with (src/server/supervisor.cpp).
CLEARS = b"[nexus: the person's stop ends the goal] "
GO_ON = (b"[nexus: Continue the unfinished request below from the point where the provider stopped. Use the recorded replies and tool activity as "
         b"progress. Check the current workspace or external state before repeating any operation whose outcome is uncertain. Do not repeat completed "
         b"work.]\n\n")


def goal_cleared(s):
    return any(w.startswith(CLEARS) for w in s.driver.waiting)


def given_of(sid, s, kept_in, account, harness, halted):
    """What v1's next start gives a session's driver, in order (src/server/supervisor.cpp, the constructor), as v2 holds it once released:
    None when it is nothing. `kept_in`: [(prompt, whether it is a goal's command)] of what waited."""
    d, queue, returned, limit = s.driver, [], 0, b"000"
    item = lambda text, peer=False, wake=False, seen=False, command=False, cut=False, entry=b"": queue.append(
        b"\n %d%d%d%d%d %s %s" % (peer, wake, seen, command, cut, sha(text).encode(), entry))
    peer = lambda text: message(text) is not None
    told = any(w == SERVERS_OWN[0] for w, _g in kept_in) or bool(kept_in and kept_in[0][0] == SERVERS_OWN[1])
    tried = []
    if d.turn:
        returned = 1
    if not d.turn and d.goes_on:
        at_limit = d.model_limit or account in d.refused
        if at_limit:
            left = d.model_limit or not s.info.auto
            limit = b"%d%d1" % (3 if left else 1, d.model_limit)
            tried = [] if left else d.refused
        if d.goal_turn:
            item(d.goes_on, seen=True, command=True, cut=at_limit)
        else:
            item(d.goes_on if at_limit else GO_ON + d.goes_on, peer=peer(d.goes_on), seen=True, cut=at_limit, entry=b"v1-continued")
    elif (d.turn or d.working) and not told:
        returned = 1
        if not halted:
            item(SERVERS_OWN[0], wake=True)
    cleared = False
    for n, (text, goal) in enumerate(kept_in):
        if text.startswith(CLEARS):
            cleared = harness in (b"claude", b"codex", b"grok")
        elif goal:
            item(text, seen=True, command=True)
        elif text in SERVERS_OWN:
            if not (halted and text == SERVERS_OWN[0]):
                item(text, wake=True)
        else:
            item(text, peer=peer(text), seen=True, entry=b"v1-waiting-%d" % n)
    for n, text in enumerate(s.queue):
        command = n in d.queued_goals
        item(text, peer=not command and peer(text), command=command)
    line = b" %d%d0 %s%s" % (returned, cleared, limit, b"".join(b" " + sha(a).encode() for a in tried))
    return (b"%d" % sid + line + b"".join(queue) + b"\n", len(queue)) if queue or line != b" 000 000" else None


def settings_of(v1, sessions, applied):
    """{field: a line for each session}: its AI, whether it is put away, its title, and what its driver is started on at v1's next start (src/sync/hub.cpp
    3463-3495: an open one whose account its AI no longer has goes to the one the roster gives, the main one with its harness too)."""
    roster, accounts = rosters(v1)
    provider = {a["name"]: a.get("provider", "") for a in accounts.get("accounts", [])}
    known = {a["name"].encode(): a for a in roster.get("ais", roster.get("friends", []))}
    main, of, drives, dropped = {}, {}, {}, 0
    fresh, owns = {}, {}  # when the person last cleared a session; {AI: [(when, the number)] of its declarations}
    for key, count in applied.items():
        if (m := re.fullmatch(rb"nexus:fresh:([0-9]+):([0-9]+)", key)) and count:
            fresh[int(m[1])] = max(fresh.get(int(m[1]), 0), int(m[2]))
    for ai, own, (_session, since, _until, _what, _stop), _count in kept(applied, b"nexus:own:", 5):
        owns.setdefault(ai, []).append((int(since), int(own[4:])))
    for sid in sorted(sessions):
        s = sessions[sid]
        ai, account = known.get(s.ai), s.account.decode()
        was = s.harness.decode() if s.harness.decode() in HARNESSES else "mock"
        harness = was
        if roster and not s.info.closed:
            mine = on_default(ai, s) and main.setdefault(s.ai, sid) == sid
            harness = provider.get(account, "")
            if ai and not (account in ai.get("accounts", []) and harness in HARNESSES):
                given = ai.get("default") or (ai.get("accounts") or [""])[0]
                if provider.get(given) in HARNESSES and (mine or provider[given] == s.harness.decode()):
                    account, harness = given, provider[given]
            harness = harness if harness in HARNESSES else was
        model, effort = (s.model, s.effort) if harness == was else (b"", b"")
        on_account[sid] = account.encode()
        drives[sid], dropped = harness.encode(), dropped + (harness != was and bool(s.model or s.effort))
        seen = s.entries[shown(s.entries):]
        elsewhere = next((i["name"] for i in (ai or {}).get("instances", [])[1:] if i["name"].encode() == s.instance), "")
        for field, value in (("ai", s.ai + b"\n" + s.ai), ("archived", s.info.closed), ("instance", elsewhere), ("harness", harness), ("account", account),
                             ("model", model), ("effort", effort), ("title", s.info.name + b"\n" + s.info.name), ("pinned", not s.info.auto),
                             ("stopped", applied.get(b"nexus:stopped:" + s.ai, 0) % 2 == 1), ("replied", any(e[0] == 1 for e in seen)),
                             ("turns", max(1, s.driver.next, max(turns(seen), default=0) + 1)),
                             ("declared", max((n + 1 for since, n in owns.get(s.ai, []) if since < fresh.get(sid, 0)), default=0))):
            value = value if isinstance(value, bytes) else str(int(value) if isinstance(value, bool) else value).encode()
            of.setdefault(field, []).append(b"%d %s\n" % (sid, sha(value).encode()))
    return of, drives, dropped


def on_with(v1, sessions):
    """{session: the files of its conversation} of those that go on with it, by v1's own rules."""
    roster, accounts = rosters(v1)
    provider = {a["name"]: a.get("provider", "") for a in accounts.get("accounts", [])}
    ais = {a["name"]: a for a in roster.get("ais", roster.get("friends", []))}
    free, first = stopped(v1), {}
    host = socket.gethostname()
    machines = {host.lower().encode(), host.split(".")[0].lower().encode()}
    machines.update(re.findall(rb"^machine[ \t]+(\S+)", (read(os.path.join(v1, "config")) or b"").lower(), re.M))
    for sid in sorted(sessions):
        if not sessions[sid].info.closed and on_default(ais.get(sessions[sid].ai.decode()), sessions[sid]):
            first.setdefault(sessions[sid].ai, sid)
    out = {}
    for sid in sorted(sessions):
        s, d = sessions[sid], sessions[sid].driver
        ai, account, kind = ais.get(s.ai.decode()), s.account.decode(), s.harness.decode()
        if ai and not (account in ai.get("accounts", []) and provider.get(account)) and not s.info.closed:
            given = ai.get("default") or (ai.get("accounts") or [""])[0]
            if first.get(s.ai) == sid or provider.get(given) == kind:
                account = given
        places = (ai or {}).get("instances", [])
        named = [i for i in places if not s.instance or i["name"].encode() == s.instance] or places
        here = named[0]["dir"].encode() if named else d.dir
        held_at[sid] = os.path.realpath(here) if named and named[0]["machine"].lower().encode() in machines else b""
        held = []
        if (free and d.session and d.account is not None and d.account.decode() == account and
                (s.info.closed or provider.get(account, kind) == kind) and (not d.dir or d.dir == here)):
            account_home, own = os.path.join(os.path.realpath(v1), "harness", kind, account), []
            if kind == "claude":
                own = [re.sub("[^0-9A-Za-z]", "-", p.decode()) for p in (here, os.path.realpath(here))]
            elif kind == "grok":
                own = [urllib.parse.quote(os.path.join(account_home, "room"), safe="")]
            held = conversation(os.path.join(account_home, HELD_IN[kind]), d.session.decode(), own,
                                kind == "grok" or (kind == "claude" and not (named and named[0]["machine"].lower().encode() in machines)), QUICK)
            if not any(re.search(READS[kind].format(re.escape(d.session.decode())), h) for h in held):
                held = []
        if held:
            out[sid] = held
    return out


def homes(v1, sessions, on):
    """What the import at the switch brings of v1's homes and memories."""
    roster, _accounts = rosters(v1)
    ais, free = {a["name"]: a for a in roster.get("ais", roster.get("friends", []))}, stopped(v1)
    going, owed, files, lines = 0, 0, 0, []
    for sid in sorted(sessions):
        d, held = sessions[sid].driver, on.get(sid)
        if held:
            going, files = going + 1, files + len(held)
            lines += ["%d %s %s" % (sid, d.session.decode(), h) for h in held]
        owed += bool(d.summary or (d.session and not held and d.next > 1))
    print("conversations", going, "files", files, "summaries", owed, "sha256", sha("".join(lines).encode()))
    print("strangers - sign-ins -" if QUICK else "strangers 0 sign-ins 0")
    brought, files, size, lines = 0, 0, 0, []
    for name in sorted(ais) if free else []:
        root = os.path.join(v1, "ais", name, "memory")
        # One shut to this login stays in v1, and the import names it.
        rels = [r for r in tree(root) if os.stat(os.path.join(root, r)).st_nlink == 1 and is_open_to_us(os.path.join(root, r))] if ais[name].get("memory", roster.get("memory", True)) is True else []
        brought += bool(rels)
        for rel in rels:
            data = read(os.path.join(root, rel))
            files, size = files + 1, size + len(data)
            lines.append("%s/%s %d %s\n" % (name, rel, len(data), sha(data)))
    print("memories", brought, "files", files, "bytes", size, "sha256", sha("".join(sorted(lines)).encode()))


QUICK = "--quick" in sys.argv
AS_V1 = "--as-v1" in sys.argv
RELEASED = "--released" in sys.argv


def main():
    if sys.argv[1:2] == ["--starts-on"] and len(sys.argv) == 3:
        for ai, account in sorted(starts_on(sys.argv[2]).items()):
            print(ai + "\t" + account)
        return
    if sys.argv[1:2] in (["--log"], ["--look"]) and len(sys.argv) == 3:
        try:
            (look if sys.argv[1] == "--look" else log_alone)(sys.argv[2])
        except (ValueError, struct.error) as e:
            sys.exit(str(e) or "store/snapshot is not v1's")
        return
    left = []
    while "--without" in sys.argv[:-1]:
        at = sys.argv.index("--without")
        left.append(sys.argv[at + 1])
        del sys.argv[at:at + 2]
    sys.argv[:] = [a for a in sys.argv if a not in ("--as-v1", "--quick", "--released")]
    if len(sys.argv) not in (2, 3, 4):
        sys.exit("usage: python3 -I engine_import_accept.py <v1 server directory> [<the home of v1's login> [<v1 window directory>]] [--quick]")
    v1 = sys.argv[1]
    for rel in left:
        at = os.path.join(sys.argv[3] if len(sys.argv) == 4 else "", rel[7:]) if rel.startswith("client:") else os.path.join(v1, rel)
        WITHOUT.add(at)
    sessions, following, applied = store(v1)
    nobodys = sorted(n for n, s in sessions.items() if n == 0 or not s.ai)  # no AI can show them: counted, and then left out
    nobodys = [(sid, *waited_of(sid, sessions.pop(sid), applied)) for sid in nobodys]
    for s in sessions.values():
        if s.harness not in (b"claude", b"codex", b"grok", b"antigravity", b"muse", b"mock"):
            s.info.kept = s.info.kept or not s.info.closed
            s.info.closed = True  # nothing of v2's can go on with it: archived
    for s in sessions.values():  # listed by its first prompt, wherever that stands (src/server/durable.cpp archivedPage)
        first = next((n for n, e in enumerate(s.entries) if e[0] == 0), len(s.entries))
        if s.info.closed and not (s.info.name or s.info.harness_name or s.info.prompt_name) and first < shown(s.entries):
            line = s.entries[first][1].strip(b" \t\n\r\f\v").partition(b"\n")[0].strip(b" \t\n\r\f\v").decode(errors="surrogateescape")
            s.info.prompt_name = (line[:48] + ("\u2026" if len(line) > 48 else "")).encode(errors="surrogateescape")
    roster = json.loads(read(os.path.join(v1, "nexus-config", "ais.json")) or read(os.path.join(v1, "nexus-config", "friends.json")) or b"null")
    listed = {a["name"].encode(): a for a in (roster or {}).get("ais", (roster or {}).get("friends", []))}
    going = on_with(v1, sessions)
    fields, drives, dropped = settings_of(v1, sessions, applied)
    client = sys.argv[3] if len(sys.argv) == 4 else None
    # A goal its harness held in a conversation that does not go on is nowhere set: its words are in the tab's prompt, or, where
    # something was typed there, a line of the conversation.
    unset = {sid: s.info.goal for sid, s in sessions.items() if s.info.goal and not s.info.closed and sid not in going and not s.info.goal_next
             and drives[sid] in (b"claude", b"codex", b"grok")}
    drafted = typed_to(client, sessions, listed) if client else set(unset)
    # What v2 is to have of each entry: what it is, its marks, its time and its words. A kind v1 does not know it shows as a notice.
    letter, kinds = {0: b"P", 1: b"A", 3: b"T", 5: b"B"}, dict.fromkeys((b"P", b"A", b"N", b"T", b"B"), 0)
    print("sessions", len(sessions), "next", following)
    for sid in sorted(sessions):
        h, timed = hashlib.sha256(), 0
        seen = sessions[sid].entries[shown(sessions[sid].entries):]
        s = sessions[sid]
        filed = turns(seen)
        unsent = ([s.driver.goes_on] if s.driver.goes_on else []) + s.driver.waiting + s.queue
        if s.info.closed and s.info.kept and unsent:
            # What v1 writes into an archived session when it is opened again (src/sync/hub.cpp loadSession).
            seen = seen + [(4, "Not sent: these prompts were waiting when this session was archived; send again any you still want:".encode()
                            + b"".join(b"\n\xe2\x80\xa2 " + p for p in unsent), b"", s.info.archived, UNMARKED)]
            filed.append(0)
        if sid in unset and sid in drafted:
            seen = seen + [(2, "This session's goal was not carried on: its conversation did not go on. Type /goal with it to set it again:\n\u2022 ".encode()
                            + unset[sid], b"", seen[-1][3] if seen else 0, UNMARKED)]
            filed.append(0)
        for turn, (kind, text, _prompt, at, marks) in zip(filed, seen):
            text = beginning(text)
            k = letter.get(kind, b"N")
            kinds[k] += 1
            timed += at != 0
            detail, email = (marks[m] if marks[m] <= len(text) else 0 for m in ("detail", "email"))  # past its end it marks nothing
            source = (message(_prompt) or (b"",))[0] if kind == 5 else b""
            h.update(b"%s%s %d %d %d%d%d%d %d %d %d %s\n%s" % (k, b"+" if kind == 1 and marks["continues"] != 1 else b"", turn, at, marks["peer"] == 1, marks["answer"] == 1, marks["continues"] == 1,
                                                      marks["compaction"] == 1, detail, email, len(text), source, text))
        print("session", sid, "entries", len(seen), "timed", timed, "sha256", h.hexdigest())
    tabs(v1, sessions)
    print("entries person", kinds[b"P"], "ai", kinds[b"A"], "notice", kinds[b"N"], "tool", kinds[b"T"], "bus", kinds[b"B"])
    # The goal each open session goes on with, but for one that is nowhere set, which the import says (left_out goals).
    fields["goal"] = [b"%d %s\n" % (sid, sha(s.info.goal + b"\n%d" % s.info.goal_next).encode()) for sid, s in sessions.items()
                      if s.info.goal and not s.info.closed and sid not in unset and not (RELEASED and goal_cleared(s))]
    fields["dir"] = [b"%d %s\n" % (sid, sha(held_at[sid]).encode()) for sid in going if drives[sid] in (b"claude", b"codex")]
    print("settings", len(sessions))
    ais = {s.ai for s in sessions.values()} | set(listed)
    print("ais", len(ais), "sha256", sha(b"".join(sorted(b"%s %d\n" % (ai, roster is not None and ai not in listed) for ai in ais))))
    for field, lines in fields.items():
        print("setting_" + field, len(lines), "sha256", sha(b"".join(sorted(lines))))

    duty = {}
    for ai, n, (what, since, until, note), _count in kept(applied, b"nexus:duty:", 4):
        if int(n) >= duty.get(ai, (0,))[0]:
            duty[ai] = int(n), what, b"%s %s %s %s %d %s\n" % (ai.lower(), what, since, until, int(n), sha(note).encode())

    roster = json.loads(read(os.path.join(v1, "nexus-config", "ais.json")) or read(os.path.join(v1, "nexus-config", "friends.json")) or b"null")
    listed = {a["name"].encode(): a for a in (roster or {}).get("ais", (roster or {}).get("friends", []))}
    gone = {s.ai for s in sessions.values()} - set(listed) if roster is not None else set()

    returned = heads(applied, b"nexus:mail-returned:")

    def waits(sid, s):
        """The prompts waiting for a session's driver at v1's next start: those of the turn cut there again, then the rest."""
        if s.ai in gone:  # its turn's go back to their senders
            return [], s.driver.waiting
        d, prompts = s.driver, {message(e[2])[0]: e[2] for e in reversed(s.entries[shown(s.entries):])
                                if e[0] == 5 and message(e[2])}
        return [prompts[m] + AGAIN for m in dict.fromkeys(d.mail) if d.turn and m in prompts
                and applied.get(b"nexus:mail:%d:%s" % (sid, m))
                and b"nexus:mail-returned:%s:%d:" % (m, sid) not in returned
                and not any(w.startswith(prompts[m] + b"\n\n(From nexus: ") for w in d.waiting)], d.waiting

    def kept_back(sid, s):
        """Of those, the messages an AI off duty is not given: they wait with its held mail."""
        if s.info.closed or duty.get(s.ai, (0, b"0"))[1] != b"2":
            return []
        mine = {e[2] for e in s.entries if e[0] == 5 and message(e[2])}
        again, rest = waits(sid, s)
        return again + [w for w in rest if w in mine or w.split(b"\n\n(From nexus: ")[0] in mine]

    # Each session's copy of each message, as v1's next start would find it (src/sync/hub.cpp readHeld, holds).
    cleared_mail = 0
    copies, lines, stage = {}, [], {"delivered": 0, "returned": 0, "held": 0}
    in_order = {}  # {session: the messages it waits for, as they stand in it}
    order = ["delivered", "returned", "held"]
    for sid in sorted(sessions):
        s = sessions[sid]
        start, back = shown(s.entries), kept_back(sid, s)
        for n, (kind, text, prompt, at_ms, _marks) in enumerate(s.entries):
            found = message(prompt) if kind == 5 and prompt else None
            if found is None:
                continue
            mid, native = found
            at = b"%d:%s" % (sid, mid)
            became = "delivered"
            if b"nexus:mail-returned:%s:%d:" % (mid, sid) in returned:
                became = "returned"
            elif native and applied.get(b"nexus:held:" + at) and not applied.get(b"nexus:mail:" + at):
                left = applied.get(b"nexus:merge-moved:" + at, 0) % 2 or applied.get(b"nexus:merge-mail-back:" + at)
                became = "elsewhere" if left or n < start else "held"  # cleared: v1's readHeld finds it no more
                cleared_mail += not left and n < start
            elif (native and n >= start and s.ai in gone and not s.info.closed and s.driver.turn and mid in s.driver.mail
                  and applied.get(b"nexus:mail:" + at)):
                became = "returned"
            if became == "delivered" and any(w.startswith(prompt) for w in back):
                became = "held"
            given = next((w for p in (prompt, prompt + AGAIN) for w in back if w == p), prompt) if became == "held" else prompt
            here = copies.setdefault(mid if native else (mid, len(copies)), {})
            if became not in order:
                continue
            sender, _, words = text.partition(b"\n")
            sender = prompt.split(b"\n", 1)[0].rsplit(b" (id ", 1)[0]
            sender = sender[len(b"Nexus message from "):] if native else sender[len(b"Message from "):-len(b" on the message bus")]
            head = dict(l.split(b": ", 1) for l in prompt.split(b"\nWhat ", 1)[0].split(b"\n")[1:] if b": " in l)
            one = (order.index(became), n, mid, b"%s %s %d %d %s %s %s" % (
                sha(sender).encode(), sha(s.ai).encode(), millis(head.get(b"Sent")) or at_ms, 0 if became == "held" else at_ms,
                sha(head.get(b"In reply to", b"")).encode(), sha(words).encode(), sha(given).encode()))
            here[sid] = min(here.get(sid, one), one)
    for held in copies.values():
        # One session's is the message's record: one that was given it, else one it came back from, else one it waits for.
        ranked = sorted((rank, sid, mid, what) for sid, (rank, _n, mid, what) in held.items())
        for n, (rank, sid, mid, what) in enumerate(ranked):
            if order[rank] == "held":
                in_order.setdefault(sid, []).append((held[sid][1], mid))
            if n == 0 or order[rank] == "held":
                stage[order[rank]] += 1
                put_away = RELEASED and order[rank] == "held" and sessions[sid].info.closed  # v1 keeps it with the archived session
                lines.append(b"%s %d %s %s 1\n" % (mid, sid, b"kept" if put_away else order[rank].encode(), what))
    print("messages", len(lines), "delivered", stage["delivered"], "returned", stage["returned"], "held",
          stage["held"], "sha256", sha(b"".join(sorted(lines))))

    outside = {found[0] for s in sessions.values() for e in s.entries if e[0] == 5 and e[2] and (found := message(e[2])) and not found[1]}
    print("from_outside", len(outside), "sha256", sha(b"".join(sorted(mid + b"\n" for mid in outside))))
    print("held_in_order", len(in_order), "sha256", sha(b"".join(sorted(b"%d %s\n" % (sid, b" ".join(mid for _n, mid in sorted(all_))) for sid, all_ in in_order.items()))))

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
    for nid, text, taken, attached, author, to, posted, taken_at in board:
        came = []
        for name, n in attached:
            data = read(os.path.join(os.fsencode(v1), b"notes", b"files", nid, name))
            if data is None and taken:
                continue  # v1 removes a taken note's files, and its record names them still
            if data is None or len(data) != n:
                print("a note's file is missing or not its size: v2 has the note without it", file=sys.stderr)
                continue
            files, size = files + 1, size + n
            lines.append(b"%s/%s %d %s\n" % (nid, name, n, sha(data).encode()))
            came.append(name + b"\n")
        lines.append(b"%s %s %s %d %s %d %s %s\n" % (nid, sha(author).encode(), sha(to).encode(), posted, sha(taken).encode(), taken_at,
                                                    sha(text).encode(), sha(b"".join(came)).encode()))
    print("notes", len(board), "taken", sum(b[2] != b"" for b in board), "files", files, "bytes", size, "sha256",
          sha(b"".join(sorted(lines))))
    print("wakes", len(wakes), "repeating", sum(w[2] != 0 for w in wakes), "sha256",
          sha(b"".join(sorted(b"%s %d %d %d %d %d %s %d %s\n" % (*w[:5], w[7], b" ".join(sha(w[i]).encode() for i in (5, 6, 6)), w[4],
                                                                b" ".join(sha(w[i]).encode() for i in (8, 9, 10))) for w in wakes))))
    numbers = note_numbers(v1)
    print("numbers note", numbers[0], "epoch", sha(numbers[1]))
    # What v1 would still do for each open session at its next start (src/server/drivers.cpp startSession).
    owing, lines, given_lines, by_entry = {"sessions": 0, "open": 0, "waiting": 0, "queued": 0, "working": 0}, [], [], []
    for sid, s in sessions.items():
        d, (again, rest) = s.driver, waits(sid, s)
        first = 1 if again and rest and rest[0] in SERVERS_OWN else 0
        back = set(kept_back(sid, s))
        own = [(w, n in d.goals) for n, w in enumerate(rest)]
        kept_in = [(w, goal) for w, goal in own[:first] + [(w, False) for w in again] + own[first:] if w not in back]
        prompts = [w for w, _goal in kept_in]
        waiting = len(prompts)
        goes_on = d.goes_on
        if s.info.closed or not (d.turn or d.working or goes_on or waiting or s.queue):
            continue
        # The entry each of them is shown by: of two with the same words the later one's is the later entry.
        seen = s.entries[shown(s.entries):]
        end = len(seen)
        for source, words in [(b"v1-waiting-%d" % n, w) for n, w in reversed(list(enumerate(prompts)))] + [(b"v1-continued", goes_on)] * bool(goes_on):
            at = next((n for n in range(end - 1, -1, -1) if seen[n][0] == 0 and seen[n][1] == words), None)
            if at is not None:
                end = at
                by_entry.append(b"%d %d %s\n" % (sid, at, source))
        given_lines += filter(None, [given_of(sid, s, kept_in, on_account[sid], drives[sid], applied.get(b"nexus:stopped:" + s.ai, 0) % 2 == 1)])
        owing["sessions"] += 1
        owing["open"] += d.turn != 0
        owing["waiting"] += waiting
        owing["queued"] += len(s.queue)
        owing["working"] += d.working
        lines.append(b"%d %d %d %d %s waiting%s queued%s goals%s queued goals%s limit %d%s\n" % (sid, d.turn, d.working, bool(d.goal_turn and goes_on), sha(goes_on).encode(),
                                                             b"".join(b" " + sha(p).encode() for p in prompts),
                                                             b"".join(b" " + sha(p).encode() for p in s.queue),
                                                             b"".join(b" %d" % n for n, (_w, goal) in enumerate(kept_in) if goal),
                                                             b"".join(b" %d" % n for n in d.queued_goals),
                                                             bool(d.model_limit and goes_on),
                                                             b"".join(b" " + sha(a).encode() for a in d.refused if goes_on)))
    if RELEASED:
        print("given sessions", len(given_lines), "prompts", sum(n for _l, n in given_lines), "sha256", sha(b"".join(sorted(l for l, _n in given_lines))))
    else:
        print("owed", *(x for pair in owing.items() for x in pair), "sha256", sha(b"".join(sorted(lines))))
    if RELEASED:
        print("still_gated 0")
    print("prompts_shown", len(by_entry), "sha256", sha(b"".join(sorted(by_entry))))
    halted = {ai.lower() for ai in ais if applied.get(b"nexus:stopped:" + ai, 0) % 2}
    print("stopped", len(halted), "sha256", sha(b"".join(sorted(ai + b"\n" for ai in halted))))
    of = lambda text: sha(text).encode()
    # The bus folds a name's case: of two that differ in it alone, the roster's counts.
    names = {a["name"].encode() for a in json.loads(read(os.path.join(v1, "nexus-config", "ais.json")) or b"{}").get("ais", [])}
    duty = {ai.lower(): duty[ai] for ai in sorted(duty, key=lambda ai: (ai in names, [-c for c in ai]))}
    print("duty", len(duty), "off", sum(d[1] == b"2" for d in duty.values()), "sha256",
          sha(b"".join(sorted(d[2] for d in duty.values()))))
    lines = [b"%d %s\n" % (sid, of(notice(s.driver))) for sid, s in sessions.items() if notice(s.driver) is not None]
    print("ended_work", len(lines), "sha256", sha(b"".join(sorted(lines))))
    lines, last = [], 0
    for ai, own, (session, since, until, what, stop), count in kept(applied, b"nexus:own:", 5):
        last = max(last, int(own[4:]))
        if count == 1:
            lines.append(b"%s/%s %d %d %d %s %s\n" % (ai, own, int(session), int(since) // 1000, int(until) // 1000, of(what), of(stop)))
    print("own_work", len(lines), "next", last + 1, "sha256", sha(b"".join(sorted(lines))))
    out = {}
    for line in (read(os.path.join(v1, "credits")) or b"").split(b"\n"):
        m = re.fullmatch(rb"([A-Za-z0-9._@+-]{1,128})\t([0-9]{1,16})", line)
        if m and 0 < int(m[2]) <= 1 << 53:
            out[m[1]] = int(m[2])
    print("credits", len(out), "sha256", sha(b"".join(sorted(b"%s %d\n" % o for o in out.items()))))
    lines, sums = [], [0] * 5
    for sid, s in sessions.items():
        i, left = s.info, s.driver.goes_on if s.driver.goal_turn else b""
        has = [bool(i.goal or left), bool(i.harness_name or i.prompt_name), i.archived != 0, i.auto, i.clean]
        sums = [a + b for a, b in zip(sums, has)]
        if any(has):
            lines.append(b"%d %s %d %s %s %s %d %d %d\n" % (sid, of(i.goal), i.goal_next, of(left), of(i.harness_name),
                                                            of(i.prompt_name), i.archived, i.auto, i.clean))
    print("session_facts goals", sums[0], "names", sums[1], "archived", sums[2], "automatic", sums[3], "clean", sums[4],
          "sha256", sha(b"".join(sorted(lines))))
    lines = [key[len(b"nexus:notify:"):] + b"\n" for key, count in applied.items()
             if key.startswith(b"nexus:notify:") and count % 2]
    print("notes_off ais", len({line.rsplit(b":", 1)[0] for line in lines}), "kinds", len(lines), "sha256",
          sha(b"".join(sorted(lines))))
    if len(sys.argv) < 4:
        print("v1's window: not looked at (its directory was not given)", file=sys.stderr)
    window(sys.argv[3] if len(sys.argv) == 4 else None, sessions, listed, unset)
    # What the import leaves out on purpose, by this reader's own rules: its notices say as many.
    before = [n for n in (sum(e[0] != 4 for e in s.entries[:shown(s.entries)]) for s in sessions.values()) if n]
    print("left_out cleared", sum(before), "tabs", len(before), "mail", cleared_mail, "settings", dropped, "goals", len(unset), "unsent",
          sum(s.info.closed and not s.info.kept and bool(s.driver.goes_on or s.driver.waiting or s.queue) for s in sessions.values()),
          "cut", sum(len(e[1]) > 32 << 20 for s in sessions.values() for e in s.entries[shown(s.entries):]))
    sums = [sum(n[i] for n in nobodys) for i in range(1, 7)]
    print("no_ai", len(nobodys), *(x for pair in zip(("entries", "prompts", "messages", "turns", "goals", "ended_work"), sums) for x in pair), "sha256",
          sha(b"".join(sorted(b"%d %d %d %d %d %d %d\n" % n for n in nobodys))))
    lines = claude_logins(v1)
    print("claude_logins", len(lines), "sha256", sha(b"".join(sorted(lines))))
    lines = logins(v1, sessions)
    print("logins", len(lines), "sha256", sha(b"".join(sorted(lines))))
    if len(sys.argv) == 2:
        print("the login's own secrets: not looked at (its home was not given)", file=sys.stderr)
    held = secrets(v1, sys.argv[2] if len(sys.argv) > 2 else None)
    print("secrets", len(held), "sha256", sha(b"".join(b"%s\n%s\n" % k for k in sorted(held))))
    for seat in sorted({k[0] for k in held}):
        print("secrets_of", seat.decode(), sum(k[0] == seat for k in held), "sha256", sha(b"".join(b"%s\n" % k[1] for k in sorted(held) if k[0] == seat)))
    programs, settings = {}, (read(os.path.join(v1, "config")) or b"").split(b"\n")
    commands = {b"driver": {}, b"primary-driver": {}}
    for line in (read(os.path.join(v1, "drivers")) or b"").split(b"\n"):
        words = line.strip().split(None, 2)
        if len(words) == 3 and words[0] in commands:
            command = words[2].split()
            if words[0] == b"primary-driver" and words[2].startswith(b"["):
                command = [w.encode() for w in json.loads(words[2])]
            commands[words[0]][words[1]] = command
    for sort in commands.values():
        for harness, words in sort.items():
            found = [b for a, b in zip(words, words[1:]) if a in (b"--claude", b"--binary") and b.startswith(b"/")]
            if found:
                programs.setdefault(harness, found[0])
    named = [line.strip().split(None, 1)[1] for line in settings if line.split()[:1] == [b"claude"] and len(line.split()) > 1]
    if named:
        programs.setdefault(b"claude", named[0])
    print("driver_launch", len(programs), "sha256", sha(b"".join(b"%s %s\n" % p for p in sorted(programs.items()))),
          "machine", sha(next((w[1] for w in map(bytes.split, settings) if w[:1] == [b"machine"]), b"")))
    print("reserve capacity", int(read(os.path.join(v1, "reserve", "capacity")) or b"1"), "leases 0")
    for kind in ("cairn", "fleet-config", "house", "nexus-config/credentials.json", "nova-registry.json", "services.json", "ssh-identities.json",
                 "tool-grants"):
        found, top = {}, os.path.join(v1, kind)
        for path in [top] if is_file(top) else [os.path.join(at, f) for at, _dirs, fs in walk(top) for f in fs]:
            rel = os.path.relpath(path, v1)
            if is_link(path) or not is_file(path) or os.stat(path).st_nlink != 1:
                continue  # no plain file of its own: the import leaves it, and says so
            if not rel.startswith("fleet-config/runs/") and not rel.endswith((".tmp", "/lock")):
                found[rel] = read(path)
                if kind == "house":  # its whole lines, of the files v1 knows: edges, turns, and a round asked
                    whole = found.pop(rel)
                    whole = whole[:whole.rfind(b"\n") + 1]
                    head = {"edges": b"nexus-house-edges ", "turns": b"", "asked/started": b""}.get(rel[6:], b"nexus-house-asked ")
                    if whole.startswith(head) and whole and re.fullmatch(r"house/(edges|turns|asked/(started|[0-9]{4}(-[0-9]{2}){2}(-[0-9]{1,5})?))", rel):
                        found[rel] = whole
        if kind == "tool-grants":
            found.setdefault(kind, b"")  # once v1 is stopped, v2 has a file of its own, whatever v1 had
        lines = sorted(b"%s %s\n" % (os.fsencode(rel), of(data)) for rel, data in found.items())
        print("files", kind, len(lines), "sha256", sha(b"".join(lines)))
    client, left = sys.argv[3] if len(sys.argv) == 4 else None, []
    for n, line in enumerate(settings, 1):
        word = line.split()[:1]
        if word and word[0] in (b"bus-launcher", b"bus-names", b"retire-at-idle", b"mock-provider"):
            left.append(b"setting\t" + word[0])
        elif word and word[0][:1] != b"#" and word[0] not in (b"machine", b"claude", b"dashboard", b"asked-every"):
            left.append(b"setting\tline %d (not a setting v1 has)" % n)
    for n, line in enumerate(((client and read(os.path.join(client, "config"))) or b"").split(b"\n"), 1):
        if line.split() and not line.split()[0].startswith(b"#"):
            known = line.split()[0] in (b"nova-config", b"server", b"server-command")
            left.append(b"window_setting\t" + (line.split()[0] if known else b"line %d (not a setting v1 has)" % n))
    for words in map(bytes.split, (read(os.path.join(v1, "drivers")) or b"").split(b"\n")):
        if words and words[0] in (b"signin", b"ai", b"friend"):
            left.append(b"drivers\t" + b" ".join(words[:2]))
        elif words and words[0].startswith(b"primary") and words[0] != b"primary-driver":
            left.append(b"drivers\t" + words[0])
    jobs = os.path.join(v1, "vault-jobs")
    for at, _dirs, names in walk(jobs):
        if os.path.relpath(at, jobs).count("/") == 1:
            left += [b"vault_job\t" + os.fsencode(os.path.relpath(at, jobs) + "/" + n[:-5]) for n in names if n.endswith(".json")]
    left += [b"installed\t" + n.encode() for n in ("nightly", "push-guard", "profile")
             if stat_of(os.path.join(v1, n), follow=False) is not None]
    print("left_behind", len(set(left)), "sha256", sha(b"".join(line + b"\n" for line in sorted(set(left)))))
    asked = [w[1] for w in map(bytes.split, settings) if w[:1] == [b"asked-every"] and len(w) == 2]
    print("asked_every", (asked or [b"none"])[0].decode())
    config = os.path.join(v1, "nexus-config")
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
    homes(v1, sessions, going)
    print("roster", sha((read(os.path.join(config, "accounts.json")) or b"") + b"\n" + (roster or b"")))


main()
