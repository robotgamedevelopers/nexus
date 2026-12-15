"""Checks cases.json against v1 itself: each step through main's driver check (drivers/rpc/nexus_rpc/house_tool.py
house_fields, the same refusals as drivers/claude/src/house.ts) and, when the driver sends it on, main's House through
v1_house_cli. Run on a bench, never the Studio:
    python3 -I check_v1.py <main checkout at 01058c7a> <v1_house_cli binary>
Prints one line per step and exits 1 on any mismatch."""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIXTURE = HERE.parent


def expand(v):
    if isinstance(v, dict) and set(v) == {"$repeat"}:
        s, n = v["$repeat"]
        return s * n
    if isinstance(v, dict):
        return {k: expand(x) for k, x in v.items()}
    return v


def main():
    main_tree, cli = Path(sys.argv[1]), sys.argv[2]
    sys.path.insert(0, str(main_tree / "drivers" / "rpc"))
    from nexus_rpc import house_tool  # noqa: E402  (main's driver)

    cases = json.loads((FIXTURE / "cases.json").read_text(encoding="utf-8"))
    bad = 0
    n = 0
    for sc in cases["scenarios"]:
        with tempfile.TemporaryDirectory() as tmp:
            house = Path(tmp) / "house"
            if sc["seed"]:
                shutil.copytree(FIXTURE / "seeds" / sc["seed"], house)
            else:
                house.mkdir()
            for i, st in enumerate(sc["steps"]):
                if st.get("restart"):
                    continue  # every CLI call loads afresh from disk
                n += 1
                args = expand(st["arguments"])
                try:
                    action, fields = house_tool.house_fields("nexus_asked", args)
                    if action == "asked":
                        argv = [cli, str(house), "show", st["ai"]]
                    else:
                        hx = lambda k: fields.get(k, "").encode().hex()
                        argv = [cli, str(house), "answer", st["ai"], str(st.get("now_ms", 0)),
                                hx("round"), hx("good"), hx("comfortable"), hx("love")]
                    tag, _, body = subprocess.run(argv, check=True, capture_output=True, text=True).stdout.strip().partition(" ")
                    got = (tag == "E", bytes.fromhex(body).decode())
                except house_tool.Refused as why:
                    got = (True, str(why))
                want = (st["isError"], st["text"])
                ok = got == want
                bad += not ok
                print(("ok  " if ok else "BAD ") + f"{sc['name']}[{i}]")
                if not ok:
                    print(f"    want {want!r}\n    got  {got!r}")
    print(f"{n} steps, {bad} mismatched")
    sys.exit(1 if bad else 0)


main()
