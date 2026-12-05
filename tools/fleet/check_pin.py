"""Fail when the fleet plays nexus packages differ from the pinned nova-tools commit's (stage.py REV).

  python3 -I tools/fleet/check_pin.py --source NOVA_TOOLS_CHECKOUT [--stage STAGE]
  python3 -I tools/fleet/check_pin.py --fetch [--stage STAGE]

Every file of tools/toolkit/assets/fleet must be byte for byte the same file of cmd/nova-fleet at REV (what
`nova-fleet show` prints at that commit). With --stage, the staged controller's plays (STAGE/drivers/fleet) must be
exactly what stage.py makes from REV: its nova-tools.rev names REV, and every file under plays is the commit's,
with stage.py's own nexus bindings applied, and nothing else. --fetch makes a shallow clone of the public
nova-tools at REV in a temporary directory. Exit 0 when they match; 1 naming each difference; 2 when it cannot check.
"""
import argparse
import importlib.util
import io
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[2]
ASSETS = ROOT / "tools/toolkit/assets/fleet"
URL = "https://github.com/mas-bandwidth/nova-tools.git"


def load_stage():
    spec = importlib.util.spec_from_file_location("fleet_stage", Path(__file__).with_name("stage.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def pinned_files(source, rev, prefix):
    raw = subprocess.check_output(["git", "-C", str(source), "archive", rev, prefix])
    files = {}
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as archive:
        for item in archive.getmembers():
            if item.isfile():
                files[Path(item.name).relative_to(prefix)] = archive.extractfile(item).read()
    return files


def check_assets(files):
    wrong = []
    for asset in sorted(ASSETS.iterdir()):
        want = files.get(Path(asset.name))
        if want is None:
            wrong.append(f"assets/fleet/{asset.name}: no cmd/nova-fleet/{asset.name} at the pin")
        elif asset.read_bytes() != want:
            wrong.append(f"assets/fleet/{asset.name} differs from cmd/nova-fleet/{asset.name} at the pin")
    return wrong


def check_stage(stage_mod, files, staged):
    wrong = []
    rev_file = staged / "nova-tools.rev"
    got = rev_file.read_text().strip() if rev_file.exists() else "none"
    if got != stage_mod.REV:
        wrong.append(f"{rev_file}: staged from nova-tools {got}, the pin is {stage_mod.REV}")
    with tempfile.TemporaryDirectory() as temp:
        plays = Path(temp) / "plays"
        for rel, data in files.items():
            if rel.parts[0] not in {"templates", "group_vars", "roles", "tla"} and not (len(rel.parts) == 1 and rel.suffix in {".yml", ".tsv", ".json"}):
                continue
            dest = plays / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
        stage_mod.bind_nexus_helpers(plays)
        for name in ("nexus-bootstrap.yml", "nexus_bootstrap.py"):
            (plays / name).write_bytes(Path(stage_mod.__file__).with_name(name).read_bytes())
        want = {p.relative_to(plays): p.read_bytes() for p in plays.rglob("*") if p.is_file()}
    have = {p.relative_to(staged / "plays"): p.read_bytes() for p in (staged / "plays").rglob("*") if p.is_file()}
    for rel in sorted(set(want) | set(have)):
        if rel not in have:
            wrong.append(f"staged plays lack {rel}")
        elif rel not in want:
            wrong.append(f"staged plays have {rel}, which the pin does not")
        elif have[rel] != want[rel]:
            wrong.append(f"staged plays/{rel} differs from the pin's")
    return wrong


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    where = parser.add_mutually_exclusive_group(required=True)
    where.add_argument("--source", type=Path, help="a nova-tools checkout holding the pinned commit")
    where.add_argument("--fetch", action="store_true", help="shallow-clone nova-tools at the pin")
    parser.add_argument("--stage", type=Path, help="a staged release: check STAGE/drivers/fleet too")
    args = parser.parse_args()
    stage_mod = load_stage()
    with tempfile.TemporaryDirectory() as temp:
        source = args.source
        try:
            if args.fetch:
                source = Path(temp) / "nova-tools"
                subprocess.run(["git", "init", "-q", str(source)], check=True)
                subprocess.run(["git", "-C", str(source), "fetch", "-q", "--depth", "1", URL, stage_mod.REV], check=True)
            files = pinned_files(source, stage_mod.REV, stage_mod.PREFIX)
        except (subprocess.CalledProcessError, OSError) as e:
            print(f"check_pin: cannot read nova-tools {stage_mod.REV}: {e}", file=sys.stderr)
            return 2
    wrong = check_assets(files)
    if args.stage:
        wrong += check_stage(stage_mod, files, args.stage / "drivers/fleet")
    for line in wrong:
        print("check_pin: " + line, file=sys.stderr)
    if wrong:
        print(f"check_pin: {len(wrong)} difference(s) from nova-tools {stage_mod.REV[:10]}; refresh the copies from that commit, "
              "or move the pin in tools/fleet/stage.py and refresh them together", file=sys.stderr)
        return 1
    print(f"check_pin: {len(list(ASSETS.iterdir()))} packaged fleet files match nova-tools {stage_mod.REV[:10]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
