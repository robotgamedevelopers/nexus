"""Keep Server::control on the swap request path exercised by swap_unit_check."""

import re
import sys
from pathlib import Path


def control_body(source):
    control = re.search(r"^void Server::control\([^)]*\)\s*\{(.*?)^\}", source, re.M | re.S)
    if not control:
        sys.exit("Cannot find Server::control. Update the swap wiring check.")
    body = re.sub(r"//[^\n]*|/\*.*?\*/", "", control[1], flags=re.S)
    if not re.search(r"\bSwapControl\s+(\w+)\s*\{[^}]*\}.*?\b\1\.request\s*\(", body, re.S):
        sys.exit("Server::control must dispatch the swap through the tested SwapControl request.")
    return body


def inline_readback(body):
    # Direct full-build reads only. Manifest and metadata checks can stay on the loop.
    return re.search(r"\b(?:swapTarget|swapReadBack|swapBackBinary|checkBuild|hashBuild|hashTree|verifyBuild"
                     r"|builds_?\s*(?:\.|->)\s*(?:verify|checkSwitch))\s*\(", body)


body = control_body((Path(sys.argv[1]) / "server.cpp").read_text(encoding="utf-8"))
found = inline_readback(body)
if found:
    sys.exit(f"Server::control must leave the full read-back to the worker. Found {found[0]}")

# Plant each spelling beside the actual dispatch. Only detection of that exact call counts.
for call in ("swapTarget", "swapReadBack", "swapBackBinary", "builds::checkBuild", "builds::hashBuild",
             "builds::hashTree", "verifyBuild", "builds.verify", "builds_->checkSwitch"):
    mutant = re.sub(r"\bSwapControl\b", f"{call}(); SwapControl", body, count=1)
    found = inline_readback(mutant)
    if not found or found[0] != call.split("::")[-1] + "(":
        sys.exit(f"Swap wiring check missed the planted {call} call.")
