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

# Hardening checks: non-digit sizes, invalid filenames, workspace traversal, symlinked incoming/,
# and post-rename fsync failure cleanup (must preserve original OSError and remove un-synced file/folder).
def expect_raises(fn, exc_type, what):
    try:
        fn()
    except exc_type as err:
        return err
    except BaseException as err:
        failures.append(f"{what}: expected {exc_type.__name__}, got {type(err).__name__}: {err}")
        print(f"receive_test: FAILED: {what}: got {type(err).__name__}: {err}", file=sys.stderr)
        return None
    failures.append(f"{what}: did not raise {exc_type.__name__}")
    print(f"receive_test: FAILED: {what}: did not raise {exc_type.__name__}", file=sys.stderr)
    return None


for bad_size in (b"1_000", b"+4", b" 4", b"4 ", b"-1", b""):
    s = io.BytesIO(b"ada\nmain\nshot.png\n" + bad_size + b"\n1234")
    expect_raises(lambda s=s: receive.receive(s, work / "server"), ValueError, f"reject size {bad_size!r}")

for bad_name in (b"", b".", b"..", b"a/b.png", b"a\\b.png", b"bad\x00name", b"a" * 256):
    s = io.BytesIO(b"ada\nmain\n" + bad_name + b"\n1\nx")
    expect_raises(lambda s=s: receive.receive(s, work / "server"), ValueError, f"reject filename {bad_name!r}")

# Relative or .. workspace rejected
orig_ws = receive.workspace
receive.workspace = lambda server, ai, instance: Path("relative/path")
expect_raises(lambda: receive.receive(io.BytesIO(b"ada\nmain\na.txt\n1\nx"), work / "server"),
              ValueError, "reject relative workspace")
receive.workspace = lambda server, ai, instance: working / ".." / "escape"
expect_raises(lambda: receive.receive(io.BytesIO(b"ada\nmain\na.txt\n1\nx"), work / "server"),
              ValueError, "reject traversal workspace")

# Symlinked incoming/ rejected (O_NOFOLLOW)
sym_ws = work / "ai_sym"
sym_target = work / "outside"
sym_ws.mkdir(parents=True)
sym_target.mkdir(parents=True)
os.symlink(sym_target, sym_ws / "incoming")
receive.workspace = lambda server, ai, instance: sym_ws
expect_raises(lambda: receive.receive(io.BytesIO(b"ada\nmain\na.txt\n1\nx"), work / "server"),
              OSError, "reject symlinked incoming dir")
receive.workspace = orig_ws

# Post-rename fsync failure on dest folder must surface the original OSError (not ENOTEMPTY)
# and clean up both the renamed file and the folder.
fail_ws = work / "ai_fsync_fail"
fail_ws.mkdir(parents=True)
(fail_ws / "incoming").mkdir()
receive.workspace = lambda server, ai, instance: fail_ws
fsync_calls = [0]
dest_inode = None


def failing_second_fsync(fd):
    fsync_calls[0] += 1
    if fsync_calls[0] == 2:
        raise OSError("simulated dest dir fsync failure")
    real_fsync(fd)


os.fsync = failing_second_fsync
try:
    err = expect_raises(
        lambda: receive.receive(io.BytesIO(b"ada\nmain\nfail.png\n4\nabcd"), work / "server"),
        OSError, "post-rename fsync failure surfaces original OSError",
    )
    check(err is not None and "simulated dest dir fsync failure" in str(err),
          "post-rename fsync error not masked by ENOTEMPTY")
    check(list((fail_ws / "incoming").iterdir()) == [],
          "post-rename fsync failure cleaned up file and folder")
finally:
    os.fsync = recording_fsync
    receive.workspace = orig_ws

if failures:
    sys.exit(1)
print("receive_test: ok")
