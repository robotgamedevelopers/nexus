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

# The nova-tools commit whose plays nexus packages: drivers/fleet here and tools/toolkit/assets/fleet, which
# tools/fleet/check_pin.py holds to it (CI). Follow nova-tools main: a pin that lags it ships plays that would undo
# the fleet (2026-12-04: the runner sandbox, gone from every runner unit on a run of the 11-27 pin).
REV = "082ba5ca77892e7298dd001b6a1ca1bb1fccbfa5"
COLLECTIONS_SHA = "a9d06a68d73a06eb4651ac7ea0c3b0ad18ddffbdb4feb745855dea70e8891e75"
PREFIX = "cmd/nova-fleet/"
# The uv that installs requirements.lock. A version uv reports of itself guards
# against a drifted uv, not a hostile one; the packages it installs are held by
# the lock's hashes (--require-hashes).
UV_VERSION = "0.13.10"
# The CPython the controller ships. --python-root is an extracted tree, not the
# distribution's archive, so there is no archive digest to check here, and a
# per-platform digest of bin/python3.13 can only be read from each downloaded
# distribution. The archive is checked where it is downloaded; here the
# interpreter is checked by implementation and version, which it reports itself.
PYTHON_VERSION = "CPython 3.13.18"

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
    # upstream role's ownership checks and installation rules.
    role = plays / "roles/push-guard"
    defaults = role / "defaults/main.yml"
    with defaults.open("a") as stream:
        stream.write('\nnexus_guard_binary: "{{ nova_home }}/.nexus/server/current/bin/nexus-config"\n')
    tasks = role / "tasks/main.yml"
    replace_pinned(tasks, 'argv: ["{{ nova_bin_dir }}/nova-fleet", help, commit-guard]',
                'argv: ["{{ nexus_guard_binary }}", pre-push, --help]')
    replace_pinned(tasks, "{{ nova_bin_dir }}/nova-fleet has no commit-guard",
                "{{ nexus_guard_binary }} has no nexus pre-push guard")
    replace_pinned(tasks, "run: nova-fleet install -- -e nova_tools_version=<a release with commit-guard> -l {{ inventory_hostname }}",
                "set nexus_guard_binary to the installed nexus release's bin/nexus-config")
    replace_pinned(role / "templates/pre-push.j2",
                "{{ (nova_bin_dir ~ '/nova-fleet') | quote }} commit-guard --rules {{ nova_push_guard_rules | quote }} --pre-push \"$@\"",
                "{{ nexus_guard_binary | quote }} pre-push {{ nova_push_guard_rules | quote }}")

    # No hook of the guard's runs a hook of the repository's own. The guard's hooks run as the host's login wherever
    # git runs with core.hooksPath naming them (the admin AI's shell, the person's git in an AI's repository), and an
    # AI writes its own .git/hooks, so the upstream role's chaining (pre-push, then the repository's pre-push; a stub
    # under every other hook name running the repository's hook of that name) would run the AI's code as the host's
    # login. The stubs a run of the upstream role left are removed; pre-push runs the guard alone.
    # tools/fleet/test_push_guard_hooks.py holds it.
    replace_pinned(role / "templates/pre-push.j2",
                   "# a guarded person's address (nova-fleet help commit-guard), then run the repository's own pre-push hook with the same\n"
                   "# lines on its stdin.\n",
                   "# a guarded person's address (nova-fleet help commit-guard). Packaged by nexus: no hook of the repository's own\n"
                   "# runs (tools/fleet/stage.py).\n")
    replace_pinned(role / "templates/pre-push.j2",
                   'own="$(git rev-parse --git-common-dir)/hooks/pre-push"\n[ -x "$own" ] || exit 0\n"$own" "$@" < "$updates"\n',
                   "")
    replace_pinned(tasks,
                   "- name: each other hook runs the repository's own\n"
                   "  ansible.builtin.copy:\n"
                   "    src: chain\n"
                   '    dest: "{{ nova_push_guard_hooks }}/{{ item }}"\n'
                   '    mode: "0755"\n',
                   "- name: no hook runs the repository's own (a chaining hook an earlier run put here is removed)\n"
                   "  ansible.builtin.file:\n"
                   '    path: "{{ nova_push_guard_hooks }}/{{ item }}"\n'
                   "    state: absent\n")
    (role / "files/chain").unlink()


def check_uv(uv):
    reported = subprocess.run([uv, "--version"], check=True, capture_output=True, text=True).stdout.split()
    if reported[:2] != ["uv", UV_VERSION]:
        raise ValueError(f"expected uv {UV_VERSION}, got {' '.join(reported[:2]) or 'no version'}")


def check_python(python):
    reported = subprocess.check_output([python, "-IB", "-c",
                                        "import platform; print(platform.python_implementation(), platform.python_version())"],
                                       text=True).strip()
    if reported != PYTHON_VERSION:
        raise ValueError(f"expected standalone {PYTHON_VERSION}, got {reported}")


def stage(args):
    if hashlib.sha256(args.collections.read_bytes()).hexdigest() != COLLECTIONS_SHA:
        raise ValueError("expected the pinned ansible 14.6.0 wheel")
    check_uv(args.uv)
    dest_dir = args.stage/"drivers"
    dest_dir.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=args.stage) as temp:
        base = Path(temp)/"fleet"
        base.mkdir()
        python_root = base/"python"
        shutil.copytree(args.python_root.resolve(), python_root, symlinks=True)
        python = python_root/"bin/python3.13"
        check_python(python)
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
        (base/"nova-tools.rev").write_text(REV+"\n")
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
