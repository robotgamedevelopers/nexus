"""Build the self-contained fleet controller in STAGE/drivers/fleet. Build inputs are never needed at runtime."""
import argparse
import hashlib
import io
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import zipfile

REV = "07c6fed583b731a8b2c285d771136d761da68002"
COLLECTIONS_SHA = "a9d06a68d73a06eb4651ac7ea0c3b0ad18ddffbdb4feb745855dea70e8891e75"
PREFIX = "cmd/nova-fleet/"

def stage(args):
    if hashlib.sha256(args.collections.read_bytes()).hexdigest() != COLLECTIONS_SHA:
        raise ValueError("expected the pinned ansible 14.6.0 wheel")
    dest_dir = args.stage/"drivers"
    dest_dir.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=args.stage) as temp:
        base = Path(temp)/"fleet"
        base.mkdir()
        python_root = base/"python"
        shutil.copytree(args.python_root.resolve(), python_root, symlinks=True)
        python = python_root/"bin/python3.13"
        version = subprocess.check_output([python,"-IB","-c","import platform; print(platform.python_version())"],text=True).strip()
        if version != "3.13.18":
            raise ValueError("expected standalone CPython 3.13.18")
        subprocess.run([args.uv,"pip","install","--no-config","--python",python,"--target",python_root/"lib/python3.13/site-packages","--only-binary",":all:","--require-hashes","--no-deps","-r",Path(__file__).with_name("requirements.lock")],check=True)
        with zipfile.ZipFile(args.collections) as archive:
            for member in archive.namelist():
                if member.startswith(("ansible_collections/ansible/posix/","ansible_collections/ansible/windows/")):
                    archive.extract(member,base/"collections")
        raw = subprocess.check_output(["git","-C",args.source,"archive",REV,"LICENSE",PREFIX])
        with tarfile.open(fileobj=io.BytesIO(raw),mode="r:") as archive:
            for item in archive.getmembers():
                if not item.isfile():
                    continue
                if item.name == "LICENSE":
                    dest = base/"nova-tools.LICENSE"
                else:
                    rel=Path(item.name).relative_to(PREFIX)
                    if rel.parts[0] not in {"templates","group_vars","roles","tla"} and not (len(rel.parts)==1 and rel.suffix in {".yml",".tsv",".json"}):
                        continue
                    dest = base/"plays"/rel
                dest.parent.mkdir(parents=True,exist_ok=True)
                dest.write_bytes(archive.extractfile(item).read())
                dest.chmod(item.mode & 0o755)
        for cache in base.rglob("__pycache__"):
            shutil.rmtree(cache)
        (base/"ansible.cfg").write_text("[defaults]\nretry_files_enabled=False\n")
        (base/"inventory.ini").write_text("[bench]\npreview ansible_connection=local\n[runner]\npreview\n[services]\npreview\n[windows]\nwin-preview ansible_connection=local\n")
        base.rename(dest_dir/"fleet")

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("stage",type=Path)
    p.add_argument("--source",type=Path,required=True)
    p.add_argument("--python-root",type=Path,required=True)
    p.add_argument("--collections",type=Path,required=True)
    p.add_argument("--uv",required=True)
    stage(p.parse_args())
