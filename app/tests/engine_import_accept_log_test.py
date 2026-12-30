"""engine_import_accept.py's own reading of v1's store/log against its snapshot, over made-up stores.

usage: engine_import_accept_log_test.py <engine_import_accept.py> <scratch directory>
The importer's reading of the same cases: importer_sessions_test.cpp log_and_snapshot.
"""
import os
import struct
import subprocess
import sys
import tempfile


def crc32c(data):
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 & -(crc & 1))
    return crc ^ 0xFFFFFFFF


def record(num, payload=b"made up"):
    size, tail = struct.pack("<I", len(payload)), struct.pack("<Q", num) + payload
    return size + struct.pack("<I", crc32c(size + tail)) + tail


def broken(num):
    one = bytearray(record(num))
    one[-1] ^= 0x5A
    return bytes(one)


AT = 10000
CASES = (
    ("an empty log", b"", None),
    ("a log that goes on from the snapshot", record(AT + 1) + record(AT + 2), None),
    ("a log older than the snapshot that goes on past it", record(AT - 1) + record(AT) + record(AT + 1), None),
    ("a torn end", record(AT + 1) + record(AT + 2)[:-3], None),
    ("a last record whose sum is wrong", record(AT + 1) + broken(AT + 2), None),
    ("the only record torn", record(AT + 1)[:9], None),
    ("damage inside what the snapshot holds", record(AT - 2) + broken(AT - 1) + record(AT), None),
    ("the first record broken, a whole one behind it", broken(AT + 1) + record(AT + 2), "damaged at byte 0, and 1 whole records are behind it, to number 10002"),
    ("broken in the middle", record(AT + 1) + broken(AT + 2) + record(AT + 3), "damaged at byte 23, and 1 whole records are behind it, to number 10003"),
    ("a log that ends before the snapshot", record(AT - 9) + record(AT - 8), "ends at record 9992, before the 10000"),
    ("the same, torn at its end", record(AT - 9) + record(AT - 8)[:-3], "ends at record 9991, before the 10000"),
    ("the same, its first record broken", broken(AT - 9) + record(AT - 8), "ends at record 9992, before the 10000"),
    ("a record missing after the snapshot", record(AT + 2), "no record 10001"),
)

with tempfile.TemporaryDirectory(dir=sys.argv[2]) as v1:
    os.mkdir(os.path.join(v1, "store"))
    with open(os.path.join(v1, "store/snapshot"), "wb") as f:
        f.write(struct.pack("<4sIQII", b"NXSN", 1, AT, 0, 0))
    for what, log, wrong in CASES:
        with open(os.path.join(v1, "store/log"), "wb") as f:
            f.write(log)
        r = subprocess.run([sys.executable, "-I", sys.argv[1], "--log", v1], capture_output=True, text=True)
        assert (r.returncode, r.stdout) == (int(wrong is not None), "") and (wrong or "") in r.stderr and bool(r.stderr) == bool(wrong), (what, r)
        print("ok  ", what)

# The whole store as v1 itself would open it, which is asked before v2 is ended (--as-v1): a damaged snapshot is not passed over.
def text(s):
    return struct.pack("<I", len(s)) + s


with tempfile.TemporaryDirectory(dir=sys.argv[2]) as v1:
    os.mkdir(os.path.join(v1, "store"))
    os.mkdir(os.path.join(v1, "nexus-config"))
    for name, words in (("accounts", '{"accounts": [{"name": "north", "provider": "codex"}, {"name": "south", "provider": "codex"}, {"name": "west", "provider": "grok"}]}'),
                        ("ais", '{"ais": [{"name": "alder", "accounts": ["north", "south"]}, {"name": "birch", "accounts": ["north", "west"], "default": "west"},'
                                ' {"name": "cedar", "accounts": ["north"]}, {"name": "dale", "accounts": []}]}')):
        with open(os.path.join(v1, "nexus-config", name + ".json"), "w") as f:
            f.write(words)

    def snapshot(body, seq=AT, crc=None, n=None):
        head = struct.pack("<4sIQI", b"NXSN", 1, seq, len(body) if n is None else n)
        return head + struct.pack("<I", crc32c(head + body) if crc is None else crc) + body

    def session(sid, ai, account, closed):
        info = b"".join(text(x) for x in (ai, b"codex", account, b"", b"")) + struct.pack("<II", 0, 0)
        driver = struct.pack("<QQ", 1, 0) + text(b"") + struct.pack("<I", 0) + b"\0" + text(b"") + text(b"")
        return text(struct.pack("<Q", sid) + info + driver + (b"\xa5" if closed else b""))
    whole = struct.pack("<BBQI", 4, 4, 9, 3) + session(1, b"alder", b"north", True) + session(2, b"alder", b"south", False) + session(3, b"cedar", b"west", False) + struct.pack("<I", 0)
    good = snapshot(whole)
    for what, snap, log, wrong in (
            ("a whole snapshot", good, b"", None), ("a torn end of the log", good, record(AT + 1)[:-3], None),
            ("one bit of the checksum", good[:20] + bytes([good[20] ^ 1]) + good[21:], b"", "store/snapshot is damaged"),
            ("a checksum of 0", snapshot(whole, crc=0), b"", "store/snapshot is damaged"), ("one bit of what is in it", good[:-1] + bytes([good[-1] ^ 1]), b"", "store/snapshot is damaged"),
            ("record 0", snapshot(whole, seq=0), b"", "store/snapshot is not v1's"), ("another magic", b"NXSM" + good[4:], b"", "store/snapshot is not v1's"),
            ("cut at its end", good[:-1], b"", "store/snapshot is not v1's"), ("cut in its first bytes", good[:20], b"", "store/snapshot is cut"),
            ("no log", good, None, "store/log is not")):
        for name, data in (("snapshot", snap), ("log", log)):
            at = os.path.join(v1, "store", name)
            if data is None:
                os.unlink(at)
                continue
            with open(at, "wb") as f:
                f.write(data)
        r = subprocess.run([sys.executable, "-I", sys.argv[1], v1, v1, "--quick", "--as-v1"], capture_output=True, text=True)
        assert (r.returncode != 0) == (wrong is not None) and (wrong or "") in r.stderr, (what, r)
        print("ok  ", what)
    with open(os.path.join(v1, "store/log"), "wb") as f:
        f.write(b"")
    with open(os.path.join(v1, "store/snapshot"), "wb") as f:
        f.write(good)
    r = subprocess.run([sys.executable, "-I", sys.argv[1], "--starts-on", v1], capture_output=True, text=True)
    # The session it goes on in, not the closed one; what ais.json gives; an account it no longer has; none.
    assert r.returncode == 0 and r.stdout == "alder\tsouth\nbirch\twest\ncedar\tnorth\ndale\t\n", r
    print("ok   the account each AI starts on")
print("engine_import_accept_log_test: passed")
