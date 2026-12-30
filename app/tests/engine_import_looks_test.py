"""Each look of the import fails once with EIO: what is there, what it is, opening it, and each entry of a listing. A look that failed is
not "nothing there": the import refuses, or v2 has all of it all the same. So for the release, for the look at the secrets' names, and
for the two counters, whose word the switch goes by.

usage: engine_import_looks_test.py <nexus-engine> <app_engine_import_accept> <engine_import_accept.py> <look_fault library> <scratch> [every nth]
"""
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading

ENGINE, ACCEPT, COUNT, FAULT, SCRATCH = sys.argv[1:6]
STEP = int(sys.argv[6]) if len(sys.argv) > 6 else 1


def run(words, under=None, fail=0, log=None):
    env = dict(os.environ)
    if under:
        env.update(LD_PRELOAD=str(FAULT), LOOKS_UNDER=str(under), LOOKS_FAIL=str(fail), LOOKS_LOG=str(log))
    r = subprocess.run([str(w) for w in words], env=env, capture_output=True, text=True, errors="replace")
    return r.returncode, r.stdout, r.stderr


def looked(log):
    """(how many looks there were, which one failed)."""
    lines = log.read_text().splitlines() if log.exists() else []
    return max([int(l.split()[1]) for l in lines if l.startswith("looks ")] or [0]), next((l for l in lines if not l.startswith("looks ")), "")


wrong, done, refused = [], 0, 0
with tempfile.TemporaryDirectory(dir=SCRATCH) as at, concurrent.futures.ThreadPoolExecutor(8) as pool:
    at = Path(at).resolve()
    made = at / "made"
    made.mkdir()
    assert run([ACCEPT, "fixture", made / "v1"])[0] == 0
    parts = ["--from", made / "v1", "--home", made / "v1-home", "--client", made / "v1-client"]
    code, _out, err = run([ENGINE, "import", *parts, "--to", at / "good"])
    assert code == 0, err
    good = run([ACCEPT, "counts", at / "good"])[1]
    v1_good = run([sys.executable, "-I", COUNT, made / "v1", made / "v1-home", made / "v1-client"])
    assert good and good == v1_good[1], "the two do not agree on what the sweep goes by"
    said_good = run([ENGINE, "import", "--check-names", "--from", made / "v1", "--home", made / "v1-home"])[1]

    def import_it(n):
        room, log = at / f"import-{n}", at / f"import-{n}.log"
        shutil.copytree(made, room, symlinks=True)    # its own: an import holds v1's lock
        code, out, err = run([ENGINE, "import", "--from", room / "v1", "--home", room / "v1-home", "--client", room / "v1-client", "--to", room / "v2"],
                             room, n, log)
        why = None
        if code == 0 and "cannot be confirmed stopped" not in out:    # by that word nexus-switch stops, and a release refuses
            again = run([ACCEPT, "counts", room / "v2"])
            why = None if again[1] == good else "the import goes on and v2 has not all"
        elif code and (code != 1 or "nexus-engine import" not in err):
            why = f"exit {code}: {err[-300:]}"
        shutil.rmtree(room)
        return code, why, looked(log)

    def release_it(n):
        room, log = at / f"release-{n}", at / f"release-{n}.log"
        shutil.copytree(at / "good", room, symlinks=True)
        shutil.copytree(at / "good-vault-wrap", str(room) + "-vault-wrap", symlinks=True)
        words = [ENGINE, "import", "--release-v1", "--from", made / "v1", "--to", room]
        with one_at_a_time:     # it takes the lock of the very v1 that was imported
            code, out, err = run(words, room, n, log)
            second = run(words) if code else (0, "", "")
        # Cut or not, a second one ends it: all that v1 owed is v2's once.
        after = run([ACCEPT, "resolve", room])[1]
        why = None if second[0] == 0 and after == resolved else f"exit {code}, then {second[0]}: {err[-200:]} {second[2][-200:]} {after}"
        shutil.rmtree(room)
        shutil.rmtree(str(room) + "-vault-wrap")
        return code, why, looked(log)

    def says_the_same(words, want):
        def one(n):
            log = at / f"say-{n}.log"
            log.unlink(missing_ok=True)
            with one_at_a_time:
                code, out, _err = run(words, at, n, log)
            return code, None if code or out == want else "it goes on, and says something else", looked(log)
        return one

    one_at_a_time = threading.Lock()
    room = at / "resolved"
    shutil.copytree(at / "good", room, symlinks=True)
    shutil.copytree(at / "good-vault-wrap", str(room) + "-vault-wrap", symlinks=True)
    assert run([ENGINE, "import", "--release-v1", "--from", made / "v1", "--to", room])[0] == 0
    resolved = run([ACCEPT, "resolve", room])[1]
    assert "replies 2 reached 2" in resolved, resolved

    for what, one in (("the import", import_it), ("the release", release_it),
                      ("the look at the names", says_the_same([ENGINE, "import", "--check-names", "--from", made / "v1", "--home", made / "v1-home"], said_good)),
                      ("the counter of v2", says_the_same([ACCEPT, "counts", at / "good"], good)),
                      ("the counter of v1", says_the_same([sys.executable, "-I", COUNT, made / "v1", made / "v1-home", made / "v1-client"], good))):
        _code, why, (many, _which) = one(0)
        assert why is None and many > 5, (what, why, many)
        stopped = 0
        for n, (code, why, (_many, which)) in zip(range(1, many + 1, STEP), pool.map(one, range(1, many + 1, STEP))):
            done, stopped = done + 1, stopped + (code != 0)
            if why:
                wrong.append(f"{what}, {which}: {why}")
        print(f"     {what}: {many} looks, {stopped} of those that failed stopped it", flush=True)
        refused += stopped
for w in wrong[:40]:
    print("FAIL", w)
assert not wrong, f"{len(wrong)} of {done}"
assert refused > done // 4, "hardly a look mattered: the fault does not reach them"
print(f"engine_import_looks_test: passed, {done} looks")
