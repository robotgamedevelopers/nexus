"""Two values of v1 that change places: an import that exchanged them would leave a v2 the comparison of v1 with v2 must not take for whole.

usage: engine_import_accept_exchange_test.py <nexus-engine> <app_engine_import_accept> <engine_import_accept.py> <scratch directory>
The pairs of v1's store and notes are app_engine_import_accept's (fixture-rich <directory> <number>), those of its files are below.
"""
import concurrent.futures
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ENGINE, ACCEPT, COUNT, SCRATCH = sys.argv[1:5]
FILES = {"the logins of two accounts": ("v1/harness/codex/codex-a/.codex/auth.json", "v1/harness/codex/codex-b/.codex/auth.json"),
         "the Claude sign-ins of two accounts": ("v1/accounts/acct-north/oauth-token", "v1/accounts/acct-south/oauth-token"),
         "the memories of two AIs": ("v1/ais/alder/memory/MEMORY.md", "v1/ais/birch/memory/MEMORY.md")}
WORDS = {"what is typed to two AIs": ("composers.txt", b"Draft of alder", b"Draft of cedar"),
         "what waits in two AIs' prompts": ("composers.txt", b"Held of alder", b"Held of birch"),
         "which of two conversations is quiet": ("session-quiet.txt", b'" 1\n', b'" 0\n'),
         "two tabs": ("tab-layout.json", b"ai:dale", b"ai:birch")}


def said(*words):
    r = subprocess.run([str(w) for w in words], capture_output=True, text=True)
    assert r.returncode == 0, f"{Path(words[0]).name} exited {r.returncode}: {r.stderr[-600:]}"
    return r.stdout


def made(at, n=0):
    """(what changed places, v1 as it is counted, v2 as it is counted)"""
    at.mkdir()
    what = said(ACCEPT, "fixture-rich", at / "v1", *([n] if isinstance(n, int) and n else [])).strip()
    if n in FILES:
        a, b = (at / f for f in FILES[n])
        one, other = a.read_bytes(), b.read_bytes()
        a.write_bytes(other), b.write_bytes(one)
    elif n in WORDS:
        name, one, other = WORDS[n]
        text = (at / "v1-client" / name).read_bytes()
        assert one in text and other in text, n
        (at / "v1-client" / name).write_bytes(text.replace(one, b"\0").replace(other, one).replace(b"\0", other))
    (at / "v1-home").mkdir()
    said(ENGINE, "import", "--from", at / "v1", "--to", at / "v2", "--home", at / "v1-home", "--client", at / "v1-client")
    v1 = said(sys.executable, "-I", COUNT, at / "v1", at / "v1-home", at / "v1-client", "--quick").splitlines()
    v2 = said(ACCEPT, "counts", at / "v2", "--quick").splitlines()
    shutil.rmtree(at)
    return n if isinstance(n, str) else what, v1, v2


wrong = []
with tempfile.TemporaryDirectory(dir=SCRATCH) as at, concurrent.futures.ThreadPoolExecutor(4) as pool:
    root = Path(at).resolve()
    many, whole, v2 = made(root / "none")
    assert whole == v2, set(whole) ^ set(v2)
    pairs = [*range(1, int(many) + 1), *FILES, *WORDS]
    for what, v1, v2 in pool.map(lambda x: made(root / f"pair-{x[0]}", x[1]), enumerate(pairs)):
        seen = sorted({l.split()[0] for l in set(whole) ^ set(v2)})
        if v1 != v2:
            wrong.append(f"{what}: v1 and its own import differ: {sorted({l.split()[0] for l in set(v1) ^ set(v2)})}")
        elif not seen:
            wrong.append(f"{what}: not seen")
        print("ok  " if seen and v1 == v2 else "FAIL", what, ", ".join(seen))
assert not wrong, wrong
assert len(pairs) > 40, len(pairs)
print(f"engine_import_accept_exchange_test: passed, {len(pairs)} pairs")
