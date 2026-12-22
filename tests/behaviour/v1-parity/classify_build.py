# The two v2-parity jobs build different targets. This reads the CTestTestfile.cmake
# files configure just wrote and prints one line per executable those tests run:
# "gate <target>" or "inverse <target>".
# v1-parity-not-run is neither. v1-parity-expected-fail is the inverse job.
# Any other v1-parity test is the gate. A command argument counts when its file name
# is a target (the test binary, or nexus_broker_host, which cairn runs).
import sys
from pathlib import Path

def tokens(line, opener):
    s = line.strip()
    prefix = opener + "("
    if not (s.startswith(prefix) and s.endswith(")")):
        return None
    s = s[len(prefix):-1]
    out = []
    i = 0
    while i < len(s):
        if s[i].isspace():
            i += 1
            continue
        if s.startswith("[=[", i):
            j = s.find("]=]", i + 3)
            if j < 0:
                return None
            out.append(s[i + 3:j])
            i = j + 3
            continue
        if s[i] == '"':
            j = i + 1
            buf = []
            while j < len(s) and s[j] != '"':
                buf.append(s[j])
                j += 1
            out.append("".join(buf))
            i = j + 1
            continue
        j = i
        while j < len(s) and not s[j].isspace():
            j += 1
        out.append(s[i:j])
        i = j
    return out

def labels_from(line):
    k = line.find("LABELS")
    if k < 0:
        return None
    rest = line[k + len("LABELS"):].lstrip()
    if rest.startswith('"'):
        j = rest.find('"', 1)
        return rest[1:j].split(";")
    if rest.startswith("[=["):
        j = rest.find("]=]")
        return rest[3:j].split(";")
    return None

def basename(arg):
    slash = chr(92)
    base = arg.replace(slash, "/").rsplit("/", 1)[-1]
    if base.endswith(".exe"):
        base = base[:-4]
    return base

def main():
    tests = {}
    for root in (Path(a) for a in sys.argv[1:]):
        if not root.is_dir():
            continue
        for path in root.rglob("CTestTestfile.cmake"):
            for line in path.read_text(errors="replace").splitlines():
                if line.startswith("add_test("):
                    tok = tokens(line, "add_test")
                    if tok:
                        tests[tok[0]] = {"labels": [], "args": tok[1:]}
                elif line.startswith("set_tests_properties("):
                    tok = tokens(line, "set_tests_properties")
                    labs = labels_from(line)
                    if tok and labs is not None and tok[0] in tests:
                        tests[tok[0]]["labels"] = labs
    gate, inverse = [], []
    for info in tests.values():
        labs = set(info["labels"])
        if "v1-parity" not in labs and "v1-parity-expected-fail" not in labs:
            continue
        if "v1-parity-not-run" in labs:
            continue
        bucket = inverse if "v1-parity-expected-fail" in labs else gate
        for arg in info["args"]:
            if arg.startswith("-"):
                continue
            base = basename(arg)
            if not base or "." in base or base in bucket:
                continue
            bucket.append(base)
    for name in gate:
        print("gate", name)
    for name in inverse:
        print("inverse", name)

if __name__ == "__main__":
    main()
