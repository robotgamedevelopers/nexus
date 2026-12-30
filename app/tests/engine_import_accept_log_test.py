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

# The whole store read before v1 is ended: a change of a kind nobody knows stops it, at its place; v1 itself passes over it.
def text(s):
    return struct.pack("<I", len(s)) + s


def change(kind):
    return struct.pack("<BBQI", 3, 3, 1, 1) + bytes([kind]) + text(text(b"\x01\x01" + text(b"Words."))) + text(b"") + struct.pack("<Q", 0)


with tempfile.TemporaryDirectory(dir=sys.argv[2]) as v1:
    os.mkdir(os.path.join(v1, "store"))
    body = struct.pack("<BBQII", 4, 4, 1, 0, 0)
    with open(os.path.join(v1, "store/snapshot"), "wb") as f:
        f.write(struct.pack("<4sIQII", b"NXSN", 1, AT, len(body), 0) + body)
    for kind, wrong in ((1, None), (9, "store/log record 10002 at byte 63: its change 1 of 1 is of kind 9, which nobody here knows"), (3, "store does not read to its end")):
        with open(os.path.join(v1, "store/log"), "wb") as f:
            f.write(record(AT + 1, change(1)) + record(AT + 2, change(kind)))
        r = subprocess.run([sys.executable, "-I", sys.argv[1], "--look", v1], capture_output=True, text=True)
        assert (r.returncode, r.stdout) == (int(wrong is not None), "") and (wrong or "") in r.stderr and "Words" not in r.stderr, (kind, r)
        print("ok   a change of kind", kind)
print("engine_import_accept_log_test: passed")
