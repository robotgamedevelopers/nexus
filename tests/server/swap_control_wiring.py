"""Check direct references in Server::control only. The C++ swap_unit_check
exercises SwapControl::request. This lexical test does not follow callees.
"""

import re
import sys
from pathlib import Path
from textwrap import dedent

server = Path(sys.argv[1])


def strip_literals(text):
    # A raw string ends only at the opening delimiter repeated after a closing parenthesis.
    return re.sub(r'''//[^\n]*|/\*.*?\*/
                      |\b(?:u8|[uUL])?R"(?P<delimiter>[^\s()\\]{0,16})\(.*?\)(?P=delimiter)"
                      |"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*' ''',
                  " ", text, flags=re.S | re.X)


def code(filename):
    return strip_literals((server / filename).read_text(encoding="utf-8"))


# Both headers put namespace functions at column zero. The public methods of
# Builds are indented. Exclude constructors, which have no return type.
def declarations(text):
    return set(re.findall(r"^\w[\w:<>,*& ]*?[ \t]+(\w+)[ \t]*\(", text, re.M))


builds = code("builds.h")
public = re.search(r"class Builds\s*\{\s*public:(.*?)private:", builds, re.S)
if not public:
    sys.exit("Cannot find the Builds API. Update the swap wiring check.")
methods = declarations(dedent(public[1]))
free = declarations(builds) | declarations(code("build_manifest.h"))
metadata = {"readBuildManifest", "statBuild", "isHash"}
if not {"place", "makeCurrent", "verify"} <= methods or not (metadata | {"hashTree", "checkBuild"}) <= free:
    sys.exit("Could not read the build API. Update the swap wiring check.")


build_api = methods | (free - metadata)
swap_data = {"swap", "swapTarget_", "swapBinary_", "swapCheck_", "swapDeadline_", "swappedClients_"}


def forbidden(body):
    # Match references as well as calls, including auto rb = swapReadBack.
    tokens = re.findall(r"\w+|::|->|\S", body)
    for i, name in enumerate(tokens):
        if i >= 2 and tokens[i - 2:i] == ["std", "::"] and name in {"swap", "remove"}:
            continue
        if i >= 2 and tokens[i - 2:i] == ["builds", "::"] and name not in metadata:
            return name
        called = tokens[i + 1:i + 2] == ["("]
        if name in build_api and (called or (i and tokens[i - 1] in {".", "->", "::", "=", "&"})):
            return name
        if name.lower().startswith("sha256"):
            return name
        if name.startswith("swap") and name not in {"swapRecordVersion", "swapSessions"}:
            # Server fields and the local SwapControl variable are data.
            if name not in swap_data or called:
                return name
    return None


control = re.search(r"^void Server::control\([^)]*\)\s*\{(.*?)^\}", code("server.cpp"), re.M | re.S)
if not control:
    sys.exit("Cannot find Server::control. Update the swap wiring check.")
body = control[1]
if not re.search(r"\bSwapControl\s+(\w+)\s*\{[^}]*\}.*?\b\1\.request\s*\(", body, re.S):
    sys.exit("Server::control must dispatch the swap through the tested SwapControl request.")
found = forbidden(body)
if found:
    sys.exit(f"Server::control must leave build work to the swap worker. Found {found}.")


def plant(statement, expected):
    mutant = re.sub(r"\bSwapControl\b", strip_literals(statement) + " SwapControl", body, count=1)
    if forbidden(mutant) != expected:
        sys.exit(f"Swap wiring check misclassified {statement}")


for method in methods:
    for receiver in ("b.", "builds_->"):
        plant(f"{receiver}{method}();", method)
for function in free:
    plant(f"builds::{function}();", None if function in metadata else function)
for name in ("swapTarget", "swapReadBack", "swapBackBinary", "sha256File", "sha256Hex"):
    plant(f"{name}();", name)
plant("auto rb = swapReadBack;", "swapReadBack")
plant("place();", "place")
plant("builds::hashBuild();", "hashBuild")
plant("Sha256 digest;", "Sha256")
plant("std::swap(a, b); std::remove(first, last, x);", None)
plant('R"(say "swapReadBack" here)";', None)
plant('u8R"tag(foo )" Sha256 digest; // still text\n)tag"; swapReadBack();', "swapReadBack")
