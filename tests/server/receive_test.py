#!/usr/bin/env python3
"""Unit test of tools/nexus-receive: the path it answers is durable. It receives one attachment into a working
directory of the test's own (the argument; the AI's workspace stands in for it), with os.fsync recorded, and checks that
the file, its folder, incoming/ and, when incoming/ was made, the working directory were each synced before the path
came back. No network, no server: the workspace lookup is replaced.

    receive_test.py <work dir>
"""
import importlib.machinery
import importlib.util
import io
import os
import shutil
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
loader = importlib.machinery.SourceFileLoader("nexus_receive", str(here.parent.parent / "tools" / "nexus-receive"))
spec = importlib.util.spec_from_loader("nexus_receive", loader)
receive = importlib.util.module_from_spec(spec)
loader.exec_module(receive)

work = Path(sys.argv[1]).resolve()
shutil.rmtree(work, ignore_errors=True)
working = work / "ai"
working.mkdir(parents=True)
receive.workspace = lambda server, ai, instance: working

synced = []
real_fsync = os.fsync


def recording_fsync(fd):
    st = os.fstat(fd)
    synced.append((st.st_dev, st.st_ino))
    real_fsync(fd)


os.fsync = recording_fsync
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("receive_test: FAILED: " + what, file=sys.stderr)


def node(path):
    st = os.stat(path)
    return (st.st_dev, st.st_ino)


for attempt in ("incoming made", "incoming there"):
    synced.clear()
    body = b"attachment bytes"
    stream = io.BytesIO(b"ada\nmain\nshot.png\n" + str(len(body)).encode() + b"\n" + body)
    answer = receive.receive(stream, work / "server")
    check(answer.startswith("incoming/") and answer.endswith("/shot.png"), attempt + ": the answer names the file")
    path = working / answer
    check(path.read_bytes() == body, attempt + ": the file holds what was sent")
    check(node(path) in synced, attempt + ": the file was synced")
    check(node(path.parent) in synced, attempt + ": its folder was synced after the rename")
    check(node(working / "incoming") in synced, attempt + ": incoming/ was synced after the folder was made")
    if attempt == "incoming made":
        check(node(working) in synced, attempt + ": the working directory was synced after incoming/ was made")

# Path traversal / invalid attachment filenames are rejected before touching disk.
for bad_name in ("", ".", "..", "a/b", "a\\b", "bad\x00name", "x" * 256):
    stream = io.BytesIO(b"ada\nmain\n" + bad_name.encode("utf-8") + b"\n1\nx")
    try:
        receive.receive(stream, work / "server")
        check(False, f"rejected bad filename {bad_name!r}")
    except ValueError:
        pass

# An os.fsync failure after os.rename must propagate the real OSError, not ENOTEMPTY from os.rmdir.
def fail_on_folder_fsync(fd):
    recording_fsync(fd)
    if len(synced) == 2:
        raise OSError(5, "injected fsync I/O error")

synced.clear()
os.fsync = fail_on_folder_fsync
try:
    body = b"fail bytes"
    stream = io.BytesIO(b"ada\nmain\nfail.png\n" + str(len(body)).encode() + b"\n" + body)
    try:
        receive.receive(stream, work / "server")
        check(False, "fsync failure must raise")
    except OSError as exc:
        check("injected fsync I/O error" in str(exc), f"propagated original fsync error, got: {exc}")
finally:
    os.fsync = recording_fsync

if failures:
    sys.exit(1)
print("receive_test: ok")
