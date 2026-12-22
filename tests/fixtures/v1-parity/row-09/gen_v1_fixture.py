"""Regenerates cases.json's v1 outputs from v1's own code at release v1.0.80 (PR #2052), offline.

Run from the repo root:  python3 -I tests/fixtures/v1-parity/row-09/gen_v1_fixture.py > /tmp/v1-said.json
It extracts driver_failure() from drivers/rpc/nexus_rpc/driver.py at v1.0.80 (lines 1992-2004; 1783-1795 at main 01058c7a) and calls it on the
fixture's raised exceptions, each raised from code compiled under a synthetic file name, so "(at <file>:<line> in
<function>)" is computed exactly as v1 computes it. Synthetic data only; nothing is started, nothing reaches a network.
"""
import json
import re
import subprocess
import sys
from pathlib import Path

V1 = "6f6b54693"  # release v1.0.80; first run at main 01058c7a
src = subprocess.run(["git", "show", f"{V1}:drivers/rpc/nexus_rpc/driver.py"], check=True, capture_output=True,
                     text=True).stdout
start = src.index("def driver_failure(exc):")
end = src.index("\n\n\n", start)
DRIVER_DIR = "/synthetic/drivers/rpc/nexus_rpc"
ns = {"Path": Path, "__file__": f"{DRIVER_DIR}/driver.py"}
exec(compile(src[start:end], f"{DRIVER_DIR}/driver.py", "exec"), ns)
driver_failure = ns["driver_failure"]

# Each raiser: (file it is compiled under, source); line 3 is the raise, inside function `run` (as v1's Turn.run).
def raiser(filename, body):
    code = "def run(exc):\n    # synthetic\n    " + body + "\n"
    g = {}
    exec(compile(code, filename, "exec"), g)
    return g["run"]

in_driver = raiser(f"{DRIVER_DIR}/driver.py", "raise exc")
outside = raiser("/synthetic/site-packages/somelib/lib.py", "raise exc")
in_driver_calling_outside = raiser(f"{DRIVER_DIR}/driver.py", "outside(exc)")
in_driver_calling_outside.__globals__["outside"] = outside

cases = [
    ("type-error", TypeError("'GrokBatchRunner' object is not callable"), in_driver),
    ("key-error", KeyError("agentCapabilities"), in_driver),
    ("runtime-error", RuntimeError("an error of the driver's own"), in_driver),
    ("empty-message", RuntimeError(), in_driver),
    ("whitespace-collapsed", ValueError("line one\n\tline two   three"), in_driver),
    ("long-message-cut", RuntimeError("x" * 400), in_driver),
    ("innermost-driver-frame", AttributeError("no attribute 'agents'"), in_driver_calling_outside),
    ("no-driver-frame", AttributeError("no attribute 'agents'"), outside),
]
out = {}
for name, exc, fn in cases:
    try:
        fn(exc)
    except Exception as caught:
        out[name] = driver_failure(caught)
json.dump(out, sys.stdout, indent=1, ensure_ascii=False)
print()
