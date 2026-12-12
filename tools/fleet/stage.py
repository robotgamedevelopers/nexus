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
# Digests come from the release profile for the build platform. Check versions
# too, after verifying the staged bytes, to catch a pin for the wrong release.
UV_VERSION = "0.13.10"
PYTHON_VERSION = "CPython 3.13.18"


def file_digest(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def python_digest(root):
    """Pin the extracted distribution, including libraries loaded before main."""
    root = root.resolve(strict=True)
    digest = hashlib.sha256()
    # iterdir propagates a read error instead of silently omitting a subtree.
    def entries(directory):
        for child in sorted(directory.iterdir()):
            yield child
            if not child.is_symlink() and child.is_dir():
                yield from entries(child)

    for path in entries(root):
        if path.is_symlink():
            target = path.readlink()
            if target.is_absolute() or not path.resolve().is_relative_to(root):
                raise ValueError(f"Python link outside distribution: {path.relative_to(root)}")
            entry = b"link " + bytes(target)
        elif path.is_file():
            entry = b"file " + file_digest(path).encode("ascii")
        elif path.is_dir():
            entry = b"dir"
        else:
            raise ValueError(f"unsupported Python entry: {path.relative_to(root)}")
        digest.update(bytes(path.relative_to(root)) + b"\0" + entry + b"\0")
    return digest.hexdigest()


def replace_pinned(path, old, new):
    source = path.read_text()
    if source.count(old) != 1:
        raise ValueError(f"unexpected pinned content in {path.name}")
    path.write_text(source.replace(old, new))


# The push-guard role of mas-bandwidth/nova-tools PR #6697 (PUSH_GUARD_OVERLAY_REV), byte for byte: no hook of the
# guard's runs a repository's own .git/hooks (the guard's hooks run as the host's login wherever git runs with its
# core.hooksPath, the admin AI's shell and the person's git in an AI's repository among them, and an AI writes its own
# .git/hooks); a check a repository needs is a gate, a read-only copy pinned by sha256 run only in the one repository it
# names (nova_push_guard_gates). tools/fleet/test_push_guard_hooks.py holds the staged role to it, and the overlay to
# that commit. Drop the overlay, this and its call once REV is at or past that PR's merge: the pinned files are then
# these, and laying them over changes nothing.
PUSH_GUARD_OVERLAY = Path(__file__).resolve().with_name("push-guard-overlay")
PUSH_GUARD_OVERLAY_REV = "946d495bdcdabd85d156864ffd59cdfbd72ac5b1"


def overlay_push_guard(plays):
    for src in sorted(PUSH_GUARD_OVERLAY.rglob("*")):
        if src.is_file():
            dest = plays / src.relative_to(PUSH_GUARD_OVERLAY)
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(src.read_bytes())
            dest.chmod(0o755 if src.stat().st_mode & 0o100 else 0o644)
    chain = plays / "roles/push-guard/files/chain"
    if chain.exists():
        chain.unlink()


def bind_nexus_helpers(plays):
    # PostgreSQL is an optional workload on the target. The controller's
    # schema comes from the same packaged helper used for the MCP catalog.
    replace_pinned(plays / "postgres.yml", "  pre_tasks:\n",
                   '  vars:\n    nova_control_config: "{{ playbook_dir }}/../../../bin/nexus-config"\n  pre_tasks:\n')

    # The push guard runs no hook of a repository's own, only gates pinned by sha256: nova-tools PR #6697's role,
    # laid over the pinned one (overlay_push_guard) before the bindings below.
    overlay_push_guard(plays)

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
    dest_dir = args.stage/"drivers"
    dest_dir.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=args.stage) as temp:
        # Use the same private copy for verification, version and install.
        uv_source = shutil.which(args.uv)
        if uv_source is None:
            raise ValueError("uv executable not found")
        uv = Path(temp).resolve() / "uv"
        shutil.copyfile(uv_source, uv)
        if file_digest(uv) != args.uv_sha256:
            raise ValueError("uv SHA-256 mismatch")
        uv.chmod(0o700)
        base = Path(temp).resolve() / "fleet"
        base.mkdir()
        python_root = base/"python"
        shutil.copytree(args.python_root.resolve(), python_root, symlinks=True)
        if python_digest(python_root) != args.python_sha256:
            raise ValueError("Python SHA-256 mismatch")
        check_uv(uv)
        python = python_root/"bin/python3.13"
        check_python(python)
        subprocess.run([uv,"pip","install","--no-config","--python",python,"--target",python_root/"lib/python3.13/site-packages","--only-binary",":all:","--require-hashes","--no-deps","-r",Path(__file__).with_name("requirements.lock")],check=True)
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
    p.add_argument("--uv-sha256", required=True, help="trusted SHA-256 of the unpacked uv executable")
    p.add_argument("--python-sha256", required=True, help="trusted python_digest of the extracted distribution")
    stage(p.parse_args())
