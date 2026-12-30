"""tools/nexus-at-login over a launchctl that is this file: what it puts in place, and what it leaves alone.

usage: nexus_at_login_test.py <source root> <scratch directory>
"""
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile


def launchctl(root, verb, *_):
    with open(root / "calls", "a") as f:
        f.write(verb + "\n")
    if verb == "print":
        if (root / "silent").exists():
            sys.exit(112)
        if not (root / "loaded").exists():
            sys.exit(113)
        print((root / "loaded").read_text())
    elif verb == "bootstrap":
        if (root / "refuses").exists():
            sys.exit(5)
        (root / "loaded").write_text("state = running\n\tpid = 7\n")
    else:
        (root / "loaded").unlink()


def main(source, scratch):
    with tempfile.TemporaryDirectory(dir=scratch) as at:
        root = Path(at).resolve()
        agents, app = root / "Library/LaunchAgents", root / "Applications/nexus.app"
        (app / "Contents").mkdir(parents=True)

        def version(v):
            (app / "Contents/Info.plist").write_bytes(plistlib.dumps({"CFBundleShortVersionString": v}))

        def run(verb):
            (root / "calls").write_text("")
            r = subprocess.run([sys.executable, "-I", source / "tools/nexus-at-login", verb, "--launchctl",
                                f"{sys.executable} -I {Path(__file__).resolve()} --launchctl {root}"],
                               env={"HOME": str(root), "PATH": "/usr/bin:/bin"}, capture_output=True, text=True)
            assert "Traceback" not in r.stderr, r.stderr
            return r.returncode, r.stdout + r.stderr, (root / "calls").read_text().split()

        header = (source / "app/engine/login_item.h").read_text()
        item = agents / (re.search(r'kLoginItem\[\] = "(.*)"', header)[1] + ".plist")
        version("1.0.80")
        code, said, _ = run("on")
        assert code == 1 and "not 2" in said and not item.exists(), said
        version("2.0.0")
        for fault, words in (("silent", "nothing was changed"), ("refuses", "it is off")):
            (root / fault).touch()
            code, said, _ = run("on")
            assert code == 1 and words in said and not item.exists(), said
            (root / fault).unlink()
        v1s = agents / "com.robotgamedevelopers.nexus-client.plist"
        agents.mkdir(parents=True, exist_ok=True)
        v1s.write_text("v1's")
        code, said, _ = run("on")
        assert code == 0 and "at login both open" in said and v1s.read_text() == "v1's", said
        job = plistlib.loads(item.read_bytes())
        end = re.search(r"kServiceEndSeconds = (\d+)", (source / "core/boot/ordered_stop.h").read_text())[1]
        assert job["Label"] == item.stem != v1s.stem and job["ProgramArguments"] == [str(app / "Contents/MacOS/Nexus")]
        assert job["KeepAlive"] == {"SuccessfulExit": False} and job["ThrottleInterval"] >= 10 and job["ExitTimeOut"] >= int(end)
        assert Path(job["StandardErrorPath"]).stat().st_mode & 0o077 == 0
        code, said, calls = run("on")
        assert code == 0 and calls == ["print"], calls          # a nexus that runs is not ended for it
        code, said, calls = run("off")
        assert code == 0 and "runs on" in said and calls == ["print"] and not item.exists() and v1s.read_text() == "v1's", said
        (root / "loaded").write_text("state = not running\n")
        code, said, calls = run("off")
        assert code == 0 and said == "off\n" and calls == ["print", "bootout"], (said, calls)
    print("nexus_at_login_test: passed")


if __name__ == "__main__":
    if sys.argv[1] == "--launchctl":
        launchctl(Path(sys.argv[2]), *sys.argv[3:])
    else:
        main(*map(Path, sys.argv[1:]))
