"""Keep Server::control on the swap request path exercised by swap_unit_check."""

import re
import sys
from pathlib import Path

server = Path(sys.argv[1])
source = (server / "server.cpp").read_text(encoding="utf-8")
control = re.search(r"^void Server::control\([^)]*\)\s*\{(.*?)^\}", source, re.M | re.S)
if not control:
    sys.exit("Cannot find Server::control. Update the swap wiring check.")
body = re.sub(r"//[^\n]*|/\*.*?\*/", "", control[1], flags=re.S)
if re.search(r"\b(swapTarget|swapReadBack|checkBuild)\s*\(", body):
    sys.exit("Server::control must leave the full read-back to the swap worker.")
if not re.search(r"\bSwapControl\s+(\w+)\s*\{[^}]*\}.*?\b\1\.request\s*\(", body, re.S):
    sys.exit("Server::control must dispatch the swap through the tested SwapControl request.")
