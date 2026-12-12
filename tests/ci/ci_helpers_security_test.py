#!/usr/bin/env python3
"""Security and reliability regression tests for .github/*.sh CI helper scripts."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def test_v2_build_env(root, work):
    script = root / ".github/v2-build-env.sh"
    ws = work / "ws"
    gh = ws / "checkout"
    gh.mkdir(parents=True)
    sentinel = gh / "keep.txt"
    sentinel.write_text("KEEP")
    (ws / "CMakeCache.txt").write_text("CMAKE_HOME_DIRECTORY:INTERNAL=/other/place\n")
    fake_bin = work / "bin"
    fake_bin.mkdir()
    for tool in ("cmake", "ccache"):
        p = fake_bin / tool
        p.write_text("#!/bin/sh\nexit 0\n")
        p.chmod(0o755)
    base_env = dict(os.environ, RUNNER_WORKSPACE=str(ws), GITHUB_WORKSPACE=str(gh),
                    RUNNER_ENVIRONMENT="self-hosted", RUNNER_NAME="r1",
                    HOME=str(work / "home"), PATH=f"{fake_bin}:{os.environ['PATH']}")

    for bad_name in ("", ".", "..", "foo..bar", "bad/name"):
        r = subprocess.run(["bash", str(script), bad_name], env=base_env, capture_output=True, text=True)
        assert r.returncode != 0, f"expected name={bad_name!r} rejection: {r}"
    assert sentinel.read_text() == "KEEP"

    bad_ws = str(work / "line1") + "\nINJECT=1"
    gh_env = work / "github_env"
    gh_env.write_text("")
    r_nl = subprocess.run(
        ["bash", str(script), "good"],
        env=dict(base_env, RUNNER_WORKSPACE=bad_ws, GITHUB_ENV=str(gh_env)),
        capture_output=True, text=True,
    )
    assert r_nl.returncode != 0 and gh_env.read_text() == "", f"newline in env not rejected: {r_nl}"

    r_ok = subprocess.run(["bash", str(script), "core-linux"], env=dict(base_env, GITHUB_ENV=str(gh_env)),
                          capture_output=True, text=True)
    assert r_ok.returncode == 0 and "export V2_BUILD=" in r_ok.stdout, f"valid v2-build-env failed: {r_ok}"


def test_ssh_localhost(root, work):
    script = root / ".github/ssh-localhost.sh"
    mock_bin = work / "bin"
    mock_bin.mkdir()
    kill_log = work / "kill.log"
    (mock_bin / "kill").write_text(f"#!/bin/sh\necho \"KILL:$*\" >> \"{kill_log}\"\n")
    (mock_bin / "kill").chmod(0o755)
    for bad_pid in ("-1", "", "abc", "0", "123 456"):
        sd = work / f"sd_{abs(hash(bad_pid))}"
        sd.mkdir()
        (sd / "sshd.pid").write_text(bad_pid + "\n")
        sh = f"enable -n kill; PATH=\"{mock_bin}:$PATH\"; source \"{script}\" --stop \"{sd}\""
        r = subprocess.run(["bash", "-c", sh], capture_output=True, text=True)
        assert r.returncode != 0, f"expected invalid pid {bad_pid!r} rejection: {r}"
    assert not kill_log.exists(), f"kill was called on invalid PID: {kill_log.read_text()}"


def test_tailscale_cache(root, work):
    script = root / ".github/tailscale-cache.sh"
    tc_root = work / "tc_root"
    tc_root.mkdir()
    for bad_key in ("../escape", ".", "..", "a/b", "bad key"):
        r = subprocess.run(["bash", str(script), str(tc_root), bad_key], capture_output=True, text=True)
        assert r.returncode != 0, f"expected bad key {bad_key!r} rejection: {r}"
    assert not (work / "escape").exists()

    r_ok = subprocess.run(["bash", str(script), str(tc_root) + "/", "fresh-key"], capture_output=True, text=True)
    assert r_ok.returncode == 0 and r_ok.stdout.strip() == f"{tc_root}/fresh-key", f"trailing slash broken: {r_ok}"


def test_ctest_sh(root, work):
    script = root / ".github/ctest.sh"
    bd = work / "bd"
    bd.mkdir()
    (bd / "CTestTestfile.cmake").write_text('add_test(my_test "true")\n')
    (bd / "test-targets.txt").write_text("my_test my_target\n")
    (bd / "target-files.txt").write_text(f"my_target {bd}/missing_bin\n")
    r = subprocess.run(["bash", str(script), f"--test-dir={bd}", "-N"], capture_output=True, text=True)
    assert r.returncode != 0 and "my_target" in (r.stdout + r.stderr) and "was not built" in (r.stdout + r.stderr), (
        f"--test-dir=DIR skipped check_programs: {r}"
    )


def test_model_programs_fetch_cleanup(root, work):
    script = root / ".github/model-programs-fetch.sh"
    fake_bin = work / "bin"
    fake_bin.mkdir()
    dest = work / "dest"
    cache = work / "cache"
    (fake_bin / "curl").write_text(
        "#!/bin/sh\n"
        "for a; do case \"$a\" in *artifacts*) echo '{\"artifacts\":[{\"id\":42,\"name\":\"model-programs\",\"expired\":false,\"created_at\":\"2026-01-01T00:00:00Z\",\"archive_download_url\":\"https://example.test/42.zip\"}]}'; exit 0;; esac; done\n"
        "out=\"\"; prev=\"\"; for a; do [ \"$prev\" = -o ] && out=$a; prev=$a; done; : > \"$out\"\n"
    )
    (fake_bin / "unzip").write_text("#!/bin/sh\nexit 2\n")
    for exe in (fake_bin / "curl", fake_bin / "unzip"):
        exe.chmod(0o755)
    r = subprocess.run(
        ["bash", str(script), str(dest), str(cache)],
        env=dict(os.environ, PATH=f"{fake_bin}:{os.environ['PATH']}",
                 GH_TOKEN="tok", GITHUB_REPOSITORY="o/r", GITHUB_RUN_ID="1"),
        capture_output=True, text=True,
    )
    assert r.returncode != 0
    leftovers = [p.name for p in cache.iterdir() if ".zip." in p.name or ".tar.zst." in p.name]
    assert not leftovers, f"temp files leaked on unzip failure: {leftovers}"


def test_model_select_no_glob(root, work):
    script = root / ".github/model-select.sh"
    fake_bin = work / "bin"
    fake_bin.mkdir()
    cwd = work / "cwd"
    cwd.mkdir()
    (cwd / "matched_file").write_text("x")
    (fake_bin / "ctest").write_text("#!/bin/sh\necho '  Test #1: matched_*'\n")
    (fake_bin / "ctest").chmod(0o755)
    r = subprocess.run(
        ["bash", str(script), str(work), "- -", "1/1"],
        cwd=str(cwd), env=dict(os.environ, PATH=f"{fake_bin}:{os.environ['PATH']}"),
        capture_output=True, text=True,
    )
    assert r.returncode == 0 and r.stdout.strip() == "^(matched_*)$", f"glob expanded test name: {r}"


def main():
    root = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="ci_sec_") as td:
        work = Path(td)
        for name, fn in (
            ("v2_build_env", test_v2_build_env),
            ("ssh_localhost", test_ssh_localhost),
            ("tailscale_cache", test_tailscale_cache),
            ("ctest_sh", test_ctest_sh),
            ("model_programs_fetch", test_model_programs_fetch_cleanup),
            ("model_select_no_glob", test_model_select_no_glob),
        ):
            sub = work / name
            sub.mkdir()
            fn(root, sub)
    print("ci_helpers_security_test: OK (6/6)")


if __name__ == "__main__":
    main()
