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

def replace_pinned(path, old, new):
    source = path.read_text()
    if source.count(old) != 1:
        raise ValueError(f"unexpected pinned content in {path.name}")
    path.write_text(source.replace(old, new))


def bind_nexus_helpers(plays):
    # PostgreSQL is an optional workload on the target. The controller's
    # schema comes from the same packaged helper used for the MCP catalog.
    replace_pinned(plays / "postgres.yml", "  pre_tasks:\n",
                   '  vars:\n    nova_control_config: "{{ playbook_dir }}/../../../bin/nexus-config"\n  pre_tasks:\n')

    # The target calls the guard shipped in its Nexus installation. Keep the
    # upstream role's hook chaining, ownership checks and installation rules.
    role = plays / "roles/push-guard"
    defaults = role / "defaults/main.yml"
    with defaults.open("a") as stream:
        stream.write('\nnexus_guard_binary: "{{ nova_home }}/.nexus/server/current/bin/nexus-config"\n')
    tasks = role / "tasks/main.yml"
    replace_pinned(tasks, 'argv: ["{{ nova_bin_dir }}/nova-fleet", help, commit-guard]',
                'argv: ["{{ nexus_guard_binary }}", pre-push, --help]')
    replace_pinned(tasks, "{{ nova_bin_dir }}/nova-fleet has no commit-guard",
                "{{ nexus_guard_binary }} has no Nexus pre-push guard")
    replace_pinned(tasks, "run: nova-fleet install -- -e nova_tools_version=<a release with commit-guard> -l {{ inventory_hostname }}",
                "set nexus_guard_binary to the installed Nexus release's bin/nexus-config")
    replace_pinned(role / "templates/pre-push.j2",
                "{{ (nova_bin_dir ~ '/nova-fleet') | quote }} commit-guard --rules {{ nova_push_guard_rules | quote }} --pre-push \"$@\"",
                "{{ nexus_guard_binary | quote }} pre-push {{ nova_push_guard_rules | quote }}")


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
        bind_nexus_helpers(base / "plays")
        for name in ("nexus-bootstrap.yml", "nexus_bootstrap.py"):
            shutil.copyfile(Path(__file__).with_name(name), base / "plays" / name)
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
