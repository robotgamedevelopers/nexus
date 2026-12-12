#!/usr/bin/env python3
"""Verify tools/ and .github/ macOS-targeted scripts stay compatible with macOS /bin/bash 3.2."""
import os
from pathlib import Path
import re
import subprocess
import sys
import shutil
import tempfile


BASH4_PATTERNS = (
    ("declare_A", re.compile(r'\b(?:declare|typeset|local)\s+-[^#\n]*A')),
    ("case_mod", re.compile(r'\$\{[^}]*(?:\^\^|\^\}|,,|,\})')),
    ("mapfile_readarray", re.compile(r'\b(?:mapfile|readarray)\b')),
    ("pipe_amp", re.compile(r'\|&|&>>')),
    ("wait_n", re.compile(r'\bwait\s+[^#\n]*-n\b')),
    ("coproc", re.compile(r'\bcoproc\b')),
    ("case_fall", re.compile(r';;&|;&')),
    ("globstar", re.compile(r'\bglobstar\b')),
)


def check_syntax_and_constructs(root: Path) -> None:
    tracked = subprocess.check_output(
        ["git", "-C", str(root), "ls-files", "tools", ".github"], text=True
    ).splitlines()
    for rel in tracked:
        p = root / rel
        if not p.is_file():
            continue
        text = p.read_text(errors="replace")
        first = text.splitlines()[0] if text.splitlines() else ""
        is_sh = rel.endswith((".sh", ".bash")) or (
            "#!" in first and ("bash" in first or first.rstrip().endswith("/sh") or " sh" in first)
        )
        if not (is_sh or rel.endswith((".yml", ".yaml"))):
            continue
        if is_sh:
            interp = "/bin/sh" if (first.rstrip().endswith("/sh") or "#!/bin/sh" in first) else ("/bin/bash" if Path("/bin/bash").exists() else "bash")
            res = subprocess.run([interp, "-n", str(p)], capture_output=True, text=True)
            assert res.returncode == 0, f"{interp} -n failed for {rel}: {res.stderr}"

        # Files that run exclusively on Linux runners may use bash 4+ features.
        if rel in (
            ".github/workflows/prax-upstream.yml",
            "tools/toolkit/assets/fleet/audit.yml",
        ):
            continue
        if rel.endswith((".yml", ".yaml")) and "macOS" not in text and "Darwin" not in text and not rel.startswith(".github/actions/"):
            continue
        for idx, line in enumerate(text.splitlines(), 1):
            stripped = line.lstrip()
            if stripped.startswith("#"):
                continue
            for name, pat in BASH4_PATTERNS:
                # nightly.yml has Linux-only jobs (sanitizers-linux) alongside macOS jobs.
                if rel == ".github/workflows/nightly.yml" and name == "wait_n" and idx >= 1659:
                    continue
                assert not pat.search(line), f"{rel}:{idx} uses bash 4+ construct {name}: {stripped}"


def extract_nightly_launcher_snippet(root: Path) -> str:
    lines = (root / ".github/workflows/nightly.yml").read_text().splitlines()
    start = next(i for i, l in enumerate(lines) if "launcher=()" in l and i > 280 and i < 320)
    end = next(i for i in range(start, start + 15) if "cmake -S ." in lines[i])
    return "\n".join(line.lstrip() for line in lines[start : end + 1])


def extract_nexus_build_selection_snippet(root: Path) -> str:
    lines = (root / ".github/actions/nexus-build/action.yml").read_text().splitlines()
    start = next(i for i, l in enumerate(lines) if 'if [ -n "$SELECTION" ]' in l)
    end = next(i for i in range(start + 1, start + 20) if lines[i] == "        fi")
    return "\n".join(line[8:] if line.startswith(" " * 8) else line for line in lines[start : end + 1])


def check_runtime_snippets(root: Path) -> None:
    bash_exe = "/bin/bash" if Path("/bin/bash").exists() else "bash"
    with tempfile.TemporaryDirectory(prefix="bash32_") as td:
        tmp = Path(td)
        fake_bin = tmp / "bin"
        fake_bin.mkdir()
        cmake_log = tmp / "cmake.log"
        resolved_bash = shutil.which(bash_exe) or bash_exe
        (fake_bin / "bash").symlink_to(resolved_bash)
        fake_date = fake_bin / "date"
        fake_date.write_text("#!/bin/sh\necho 1\n")
        fake_date.chmod(0o755)
        fake_cmake = fake_bin / "cmake"
        fake_cmake.write_text(f"#!/bin/sh\nprintf '%s\\n' \"$*\" >> \"{cmake_log}\"\n")
        fake_cmake.chmod(0o755)

        # 1. nightly.yml model-window configure without ccache (empty launcher=())
        snippet = extract_nightly_launcher_snippet(root)
        env = {"PATH": str(fake_bin), "HOME": str(tmp)}
        r1 = subprocess.run([bash_exe, "-c", f"set -euo pipefail\n{snippet}\n"], env=env, capture_output=True, text=True)
        assert r1.returncode == 0, f"nightly model-window empty launcher failed under {bash_exe}: {r1.stderr}"
        assert "-DCMAKE_C_COMPILER_LAUNCHER=ccache" not in cmake_log.read_text()

        # With ccache on PATH
        cmake_log.unlink()
        fake_ccache = fake_bin / "ccache"
        fake_ccache.write_text("#!/bin/sh\nexit 0\n")
        fake_ccache.chmod(0o755)
        r2 = subprocess.run([bash_exe, "-c", f"set -euo pipefail\n{snippet}\n"], env=env, capture_output=True, text=True)
        assert r2.returncode == 0, f"nightly model-window with ccache failed under {bash_exe}: {r2.stderr}"
        assert "-DCMAKE_C_COMPILER_LAUNCHER=ccache" in cmake_log.read_text()

        # 2. nexus-build action SELECTION whitespace-only must not fail with unbound selected[@]
        sel_snippet = extract_nexus_build_selection_snippet(root)
        sel_log = tmp / "build-tests.log"
        gh = tmp / "gh"
        (gh / ".github").mkdir(parents=True)
        (gh / ".github/build-tests.sh").write_text(f"#!/bin/sh\nprintf '%s\\n' \"$*\" >> \"{sel_log}\"\n")
        sel_env = {"PATH": str(fake_bin), "HOME": str(tmp), "SELECTION": "   ", "TARGETS": "", "DIR": "build-test"}
        r3 = subprocess.run(
            [bash_exe, "-c", f"set -euo pipefail\nstart=0\n{sel_snippet}\n"],
            cwd=gh, env=sel_env, capture_output=True, text=True,
        )
        assert r3.returncode == 0, f"nexus-build whitespace SELECTION failed under {bash_exe}: {r3.stderr}"
        assert not sel_log.exists(), f"whitespace SELECTION unexpectedly ran build-tests.sh: {sel_log.read_text()}"

        sel_env_ok = dict(sel_env, SELECTION="-L unit -R foo")
        r4 = subprocess.run(
            [bash_exe, "-c", f"set -euo pipefail\nstart=0\n{sel_snippet}\n"],
            cwd=gh, env=sel_env_ok, capture_output=True, text=True,
        )
        assert r4.returncode == 0, f"nexus-build SELECTION failed under {bash_exe}: {r4.stderr}"
        assert sel_log.read_text().strip() == "build-test -L unit -R foo", f"unexpected selection args: {sel_log.read_text()!r}"


def main() -> None:
    root = Path(sys.argv[1]).resolve()
    check_syntax_and_constructs(root)
    check_runtime_snippets(root)
    print("macos_bash32_compat_test: OK")


if __name__ == "__main__":
    main()
