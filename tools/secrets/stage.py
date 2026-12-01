"""Stage the vault helpers and their Go module license notices.

nexus-secrets is a verb of the one program (tools/nexusgo): it is staged as a link to bin/nexus, never as a copy, and
its notices come from the modules tools/secrets imports, at the versions tools/nexusgo builds it with. nexus-sops and nexus-age-keygen are third-party programs,
copied from the build with the notices of the modules their binaries record."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("build", type=Path)
parser.add_argument("bin", type=Path)
parser.add_argument("--go", default="go")
args = parser.parse_args()
src = Path(__file__).resolve().parent
args.bin.mkdir(parents=True, exist_ok=True)
notices = {}
link = args.bin/"nexus-secrets"
if link.is_symlink() or link.exists():
    link.unlink()
link.symlink_to("nexus")
# At the versions nexus links: tools/nexusgo's module, which every Go helper is built in.
secrets_modules = subprocess.check_output([args.go, "list", "-deps", "-f", "{{with .Module}}mod {{.Path}} {{.Version}}{{end}}",
                                           "nexus.local/secrets"], cwd=src.parent/"nexusgo", text=True)
for name, directory in (("nexus-secrets", src), ("nexus-sops", src/"deps"), ("nexus-age-keygen", src/"deps")):
    if name == "nexus-secrets":
        metadata = secrets_modules
    else:
        binary = args.build/name
        target = args.bin/name
        shutil.copyfile(binary, target)
        target.chmod(0o755)
        metadata = subprocess.check_output([args.go, "version", "-m", binary], text=True)
    for line in metadata.splitlines():
        fields = line.split()
        if fields[:1] not in (["dep"], ["mod"]) or len(fields) < 3 or fields[1].startswith("nexus.local/"):
            continue
        module = fields[1]
        if module in notices:
            continue
        data = json.loads(subprocess.check_output([args.go, "list", "-m", "-json", module], cwd=directory))
        folder = Path(data["Dir"])
        files = sorted(p for p in folder.iterdir() if p.is_file() and p.name.upper().startswith(("LICENSE","LICENCE","COPYING","NOTICE")))
        # Some nested Go modules inherit a license from their parent module.
        if not files:
            raise SystemExit("Missing license for " + module)
        notices[module] = module + " " + fields[2] + "\n" + "\n".join(p.read_text(errors="replace") for p in files)
text = (src/"LICENSE").read_text() + "\n" + "\n\n".join(notices[m] for m in sorted(notices))
(args.bin/"nexus-secrets.LICENSE").write_text(text)
