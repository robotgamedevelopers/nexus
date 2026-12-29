"""Each morning gets a new v1 server, window and five synthetic projects."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def image(path):
    return {str(p.relative_to(path)): (("link", os.readlink(p)) if p.is_symlink()
                                      else ("file", p.read_bytes()) if p.is_file() else ("dir",))
            for p in path.rglob("*")}


def run(binary, repo, engine, seed):
    with tempfile.TemporaryDirectory(prefix="morning-") as work:
        root = Path(work)
        v1, v2, client, home = [root / name for name in ("v1", "v2", "client", "login")]
        home.mkdir()
        env = dict(os.environ, HOME=str(home), TMPDIR=work, XDG_CONFIG_HOME=str(home / ".config"))

        def invoke(*args, accepted=(0,)):
            r = subprocess.run(args, cwd=work, env=env, text=True, stdout=subprocess.PIPE)
            if r.returncode not in accepted:
                print(r.stdout[-2400:], flush=True)
                r.check_returncode()
            return r.stdout

        invoke(binary, repo, root, seed, "make")
        old = os.environ.get("MORNING_V1_READER")
        if old:
            # A real writer takes its gate (v1.0.80 src/store/posix_fs.cpp:297–301)
            # on the first open. Start from a store the writer has actually used.
            made = invoke(old, v1 / "store", "start")
            rows = invoke(old, v1 / "store", "inspect")
            if made != rows:
                raise RuntimeError("writer and reader disagree before switch")
            print("V1 BEFORE", seed, len(rows.splitlines()), "rows", rows.splitlines()[0], flush=True)
        attachment = next((root / "projects").glob("*/incoming/morning/beans.txt"))
        saved = attachment.read_bytes()
        original = image(v1), image(client)

        def unchanged(when):
            current = image(v1), image(client)
            for scope, before, after in zip(("v1", "client"), original, current):
                diff = sorted(k for k in before.keys() | after.keys() if before.get(k) != after.get(k))
                print("ROLLBACK", seed, when, scope, len(before), "changed", diff, flush=True)
            if original != current or attachment.read_bytes() != saved:
                raise RuntimeError("v1 source or queued file changed " + when)

        args = ["--from", v1, "--to", v2]
        try:
            report = invoke(engine, "import", *args, "--home", home, "--client", client)
            print("IMPORT", report.splitlines()[0], flush=True)
            for line in report.splitlines():
                if line.startswith("notice "):
                    print("NOTICE", line[:240])
            print("RELEASE", invoke(engine, "import", "--release-v1", *args).strip()[:320], flush=True)
            # As in nexus-switch open_(), self-check runs with every AI held.
            stub = root / "stub"
            shutil.copy(stub / "nexus-config/driver-launch.json", v2 / "nexus-config")
            for name in ("login-home", "harness-binaries"):
                shutil.copytree(stub / name, v2 / name, dirs_exist_ok=True)
            invoke(binary, repo, v2, seed, "prepare")
            opened = invoke(engine, "self-check", "--state-dir", v2, "--repo-root", repo, accepted=(0, 3))
            print("OPEN", opened[:180], flush=True)
            if "ais=held" not in opened:
                raise RuntimeError("first open did not keep the import hold")
            print("HOMES", invoke(engine, "import", "--check-homes", *args).strip()[:160], flush=True)
            codes = []
            archive = env.get("MORNING_ARCHIVE")
            if archive and archive not in ("held", "live", "settled", "bare", "twice", "stale", "later", "running", "listed", "again", "change"):
                raise ValueError(archive)
            for phase in ("morning", "after"):
                r = subprocess.run([binary, repo, v2, seed, phase], cwd=work, env=env)
                codes.append(r.returncode)
                if archive and old and phase == "morning" and archive in ("held", "bare"):
                    # Between quitting v2 under the hold and reopening v2.
                    # Take the ordinary v1 writer gate as well as comparing raw files.
                    unchanged("before-interim-v1")
                    if invoke(old, v1 / "store", "back") != rows:
                        raise RuntimeError("v1 reads different sessions in between")
                    unchanged("after-interim-v1")
                    token = ("WINTER_LINE_" + str(seed) + "_END").encode()
                    matches = [p for tree in (image(v1), image(client)) for p, item in tree.items()
                               if item[0] == "file" and token in item[1]]
                    print("INTERIM", seed, "v1 rows unchanged, token in", matches, flush=True)
                    if matches:
                        raise RuntimeError("v2 line in v1")
                if r.returncode not in (0, 1):
                    break
            if codes != [0, 0]:
                raise RuntimeError(f"seed {seed} launches {codes}")
        finally:
            unchanged("before-back")
            if old:
                if invoke(old, v1 / "store", "back") != rows:
                    raise RuntimeError("v1 reads different sessions after rollback")
                print("V1 BACK", seed, "15/15 rows unchanged", flush=True)
                unchanged("after-back")


if __name__ == "__main__":
    run(*(Path(x).resolve() for x in sys.argv[1:4]), sys.argv[4])
