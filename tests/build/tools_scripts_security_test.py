#!/usr/bin/env python3
"""Security and reliability regression tests for tools/ shell, Python, and CMake scripts."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile


def extract_block(text, name):
    start_marker = f"# BEGIN {name}"
    end_marker = f"# END {name}"
    i = text.index(start_marker)
    j = text.index(end_marker, i)
    return text[i:j + len(end_marker)]


def test_deploy_lock(deploy_text, work):
    block = extract_block(deploy_text, "acquire_deploy_lock")
    lock = work / "deploy.lock"
    script = work / "lock_test.sh"
    script.write_text(f"#!/bin/bash\nset -euo pipefail\n{block}\nacquire_deploy_lock \"$1\"\necho LOCKED\nsleep \"$2\"\n")

    # Symlink lock target must be refused.
    sym = work / "sym.lock"
    sym.symlink_to(work / "target.txt")
    sym_run = subprocess.run(["bash", str(script), str(sym), "0"], capture_output=True, text=True)
    assert sym_run.returncode != 0, f"expected symlink lock refusal: {sym_run}"

    holder = subprocess.Popen(["bash", str(script), str(lock), "2"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        ready = holder.stdout.readline()
        assert ready == "LOCKED\n", f"holder did not acquire lock: ready={ready!r}, err={holder.stderr.read()}"
        contended = subprocess.run(["bash", str(script), str(lock), "0"], capture_output=True, text=True)
        assert contended.returncode != 0 and "another deploy holds" in contended.stderr, (
            f"expected concurrent deploy lock refusal, got {contended}"
        )
    finally:
        out, err = holder.communicate(timeout=10)
        assert holder.returncode == 0, f"holder failed: {out} {err}"

    after = subprocess.run(["bash", str(script), str(lock), "0"], capture_output=True, text=True)
    assert after.returncode == 0, f"lock was not released after holder exited: {after}"


def test_deploy_last_validation_and_runtime_rollback(deploy_text, work):
    nm_block = extract_block(deploy_text, "restore_claude_node_modules")
    repo = work / "repo"
    (repo / "drivers/claude/node_modules/typescript/bin").mkdir(parents=True)
    (repo / "drivers/claude/node_modules/typescript/bin/tsc").write_text("")
    (repo / "drivers/claude/package-lock.json").write_text("{}\n")
    (repo / "drivers/rpc/nexus_rpc").mkdir(parents=True)
    (repo / "drivers/rpc/nexus_rpc/mod.py").write_text("VAL = 1\n")
    (repo / "policy").mkdir(parents=True)
    (repo / "policy/nexus_policy.py").write_text("OK = 1\n")
    (repo / "policy/ai_identity.py").write_text("ID = 1\n")
    (repo / "policy/nova_steer.py").write_text("STEER = 1\n")

    git_env = dict(os.environ, GIT_CONFIG_GLOBAL="/dev/null", GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t",
                   GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")
    subprocess.run(["git", "-C", str(repo), "init", "-q"], env=git_env, check=True)
    subprocess.run(["git", "-C", str(repo), "add", "-A"], env=git_env, check=True)
    subprocess.run(["git", "-C", str(repo), "commit", "-q", "-m", "init"], env=git_env, check=True)
    head = subprocess.check_output(["git", "-C", str(repo), "rev-parse", "HEAD"], text=True).strip()

    evil = work / "evil-git-diff-output"
    for bad_last in (f"--output={evil}", "", "deadbeef" * 5, f"{head} extra"):
        sh = f"set -euo pipefail\n{nm_block}\ncd \"{repo}\"\nrestore_claude_node_modules \"$1\" \"{work}/npm.log\"\n"
        r = subprocess.run(["bash", "-c", sh, "_", bad_last], capture_output=True, text=True)
        assert r.returncode != 0, f"expected LAST={bad_last!r} rejection, got {r}"
    assert not evil.exists(), "git diff --output flag injection created output file"

    ok_sh = f"set -euo pipefail\n{nm_block}\ncd \"{repo}\"\nrestore_claude_node_modules \"$1\" \"{work}/npm.log\"\n"
    r_ok = subprocess.run(["bash", "-c", ok_sh, "_", head], capture_output=True, text=True)
    assert r_ok.returncode == 0, f"valid commit LAST rejected: {r_ok}"

    # policy_runtime_update atomic update + full rollback test.
    pr_block = extract_block(deploy_text, "policy_runtime_update")
    runtime = work / "runtime"
    sp = runtime / "lib/python3.13/site-packages"
    (runtime / "bin").mkdir(parents=True)
    (sp / "nexus_rpc").mkdir(parents=True)
    py_shim = runtime / "bin/python"
    py_shim.write_text(
        f"#!{sys.executable}\n"
        f"import sys\n"
        f"sys.path.insert(0, {str(sp)!r})\n"
        f"exec(sys.argv[sys.argv.index('-c') + 1])\n"
    )
    py_shim.chmod(0o755)
    (sp / "nexus_policy.py").write_text("OLD = 'policy'\n")
    (sp / "ai_identity.py").write_text("OLD = 'identity'\n")
    (sp / "nova_steer.py").write_text("OLD = 'steer'\n")
    (sp / "nexus_rpc/mod.py").write_text("OLD = 'rpc'\n")

    # Good update
    bak1 = work / "bak1"
    pr_sh = f"set -euo pipefail\n{pr_block}\ncd \"{repo}\"\npolicy_runtime_update \"{runtime}\" \"{bak1}\"\n"
    r1 = subprocess.run(["bash", "-c", pr_sh], capture_output=True, text=True)
    assert r1.returncode == 0, f"valid policy_runtime_update failed: {r1}"
    assert (sp / "nexus_policy.py").read_text() == "OK = 1\n"
    assert (sp / "ai_identity.py").read_text() == "ID = 1\n"
    assert (sp / "nova_steer.py").read_text() == "STEER = 1\n"
    assert (sp / "nexus_rpc/mod.py").read_text() == "VAL = 1\n"

    # Bad update (syntax error in nova_steer.py) -> must restore ALL 3 .py files + nexus_rpc!
    (repo / "policy/nexus_policy.py").write_text("BROKEN_POLICY = 2\n")
    (repo / "policy/ai_identity.py").write_text("BROKEN_ID = 2\n")
    (repo / "policy/nova_steer.py").write_text("def broken(:\n")
    (repo / "drivers/rpc/nexus_rpc/mod.py").write_text("BROKEN_RPC = 2\n")
    bak2 = work / "bak2"
    pr_sh2 = f"set -euo pipefail\n{pr_block}\ncd \"{repo}\"\npolicy_runtime_update \"{runtime}\" \"{bak2}\"\n"
    r2 = subprocess.run(["bash", "-c", pr_sh2], capture_output=True, text=True)
    assert r2.returncode != 0 and "restored previous policy modules" in r2.stderr, f"expected rollback failure, got {r2}"
    assert (sp / "nexus_policy.py").read_text() == "OK = 1\n", "nexus_policy.py not rolled back"
    assert (sp / "ai_identity.py").read_text() == "ID = 1\n", "ai_identity.py not rolled back"
    assert (sp / "nova_steer.py").read_text() == "STEER = 1\n", "nova_steer.py not rolled back"
    assert (sp / "nexus_rpc/mod.py").read_text() == "VAL = 1\n", "nexus_rpc not rolled back"

    # run_server_install must handle unset/empty/multi-arg INSTALL_FLAGS under /bin/bash (including macOS bash 3.2 set -u).
    inst_block = extract_block(deploy_text, "run_server_install")
    fake_n = work / "fake-nexus"
    args_log = work / "install-args.log"
    fake_n.write_text("#!/bin/sh\nprintf 'CALL:%s\\n' \"$*\" >> \"" + str(args_log) + "\"\n")
    fake_n.chmod(0o755)
    for idx, (env_val, expected_line) in enumerate((
        (None, "CALL:server install H --dir D"),
        ("", "CALL:server install H --dir D"),
        ("   ", "CALL:server install H --dir D"),
        ("--flag-a --flag-b", "CALL:server install H --dir D --flag-a --flag-b"),
    )):
        args_log.unlink(missing_ok=True)
        env = dict(os.environ)
        if env_val is None:
            env.pop("INSTALL_FLAGS", None)
        else:
            env["INSTALL_FLAGS"] = env_val
        r_inst = subprocess.run(
            ["/bin/bash", "-c", f"set -euo pipefail\n{inst_block}\nrun_server_install \"{fake_n}\" H D\n"],
            env=env, capture_output=True, text=True,
        )
        assert r_inst.returncode == 0, f"run_server_install failed for case {idx} (INSTALL_FLAGS={env_val!r}): {r_inst}"
        assert args_log.read_text().strip() == expected_line, f"unexpected args for case {idx}: {args_log.read_text()!r}"

    # Structural hardening assertions on full nexus-deploy-main.
    assert "FULL_SHA=$(git rev-parse --verify \"${REF}^{commit}\")" in deploy_text
    assert 'printf \'%s\\n\' "$FULL_SHA" > "$WORK/nexus-deployed-sha.tmp.$$"' in deploy_text
    assert '${install_flags[@]+"${install_flags[@]}"}' in deploy_text


def test_driver_files_traversal(root, work):
    helper = root / "tools/nexus-deploy-driver-files.cmake"
    for bad in ("../../outside.json", "/etc/passwd", "sub\\evil"):
        case = work / ("df_" + str(abs(hash(bad))))
        (case / "driver").mkdir(parents=True)
        (case / "from").mkdir()
        (case / "to").mkdir()
        (case / "driver/package.json").write_text(
            json.dumps({"scripts": {"build": f"cp ['{bad}']"}}) + "\n"
        )
        r = subprocess.run(["cmake", f"-DDRIVER={case / 'driver'}", f"-DFROM={case / 'from'}",
                            f"-DTO={case / 'to'}", "-P", str(helper)],
                           capture_output=True, text=True)
        assert r.returncode != 0 and "unsafe filename" in (r.stdout + r.stderr), f"expected refusal for {bad}: {r}"


def test_ios_device_run(root, work):
    script = root / "tools/ios-device-run"
    assert subprocess.run(["sh", "-n", str(script)], check=False).returncode == 0
    fake_home = work / "ios_home"
    profs = fake_home / "Library/Developer/Xcode/UserData/Provisioning Profiles"
    profs.mkdir(parents=True)
    (profs / "dev.mobileprovision").write_text("dummy")
    build = work / "ios_build"
    (build / "nexus.app").mkdir(parents=True)
    out = work / "ios_out"

    # Invalid team/device inputs must be refused before CMake/grep interpolation.
    for team, dev in (("BAD TEAM", "dev-1"), ("TEAM123456", "a.*"), ("TEAM;rm", "dev-1"), ("TEAM123456", "../etc")):
        r = subprocess.run(["sh", str(script), team, dev, str(build), str(out)],
                           env=dict(os.environ, HOME=str(fake_home)), capture_output=True, text=True)
        assert r.returncode == 2, f"expected invalid arg rejection for {team!r}, {dev!r}: {r}"

    # Expired profile must be rejected even under non-C locale (awk LC_ALL=C).
    fake_bin = work / "ios_bin"
    fake_bin.mkdir()
    (fake_bin / "security").write_text("#!/bin/sh\ncat <<'PLIST'\n<string>DEV123</string>\nPLIST\n")
    (fake_bin / "plutil").write_text(
        "#!/bin/sh\ncase \"$2\" in\n"
        "  Entitlements.application-identifier) echo \"TEAM123456.com.robotgamedevelopers.nexus\" ;;\n"
        "  ExpirationDate) echo \"2020-01-01T00:00:00Z\" ;;\n"
        "esac\n"
    )
    (fake_bin / "cmake").write_text("#!/bin/sh\necho cmake-called >&2; exit 99\n")
    for exe in (fake_bin / "security", fake_bin / "plutil", fake_bin / "cmake"):
        exe.chmod(0o755)
    r_exp = subprocess.run(["sh", str(script), "TEAM123456", "DEV123", str(build), str(out)],
                           env=dict(os.environ, HOME=str(fake_home), PATH=f"{fake_bin}:{os.environ['PATH']}", LC_ALL="C.UTF-8"),
                           capture_output=True, text=True)
    assert r_exp.returncode != 0 and "asking Xcode to make one" in r_exp.stdout, f"expired profile was accepted: {r_exp}"


def test_android_apk_spaces(root, work):
    script = root / "tools/android-apk.sh"
    assert subprocess.run(["sh", "-n", str(script)], check=False).returncode == 0

    case = work / "space work"
    android_home = case / "android sdk"
    ndk_root = case / "android ndk"
    tools = android_home / "build-tools/37.0.0"
    plat = android_home / "platforms/android-35"
    strip_dir = ndk_root / "toolchains/llvm/prebuilt/linux-x86_64/bin"
    fake_bin = case / "fake bin"
    build_dir = case / "build dir"
    (build_dir / "android").mkdir(parents=True)
    tools.mkdir(parents=True)
    plat.mkdir(parents=True)
    strip_dir.mkdir(parents=True)
    fake_bin.mkdir(parents=True)
    (plat / "android.jar").write_text("jar")
    (build_dir / "android/AndroidManifest.xml").write_text("<manifest/>")
    (build_dir / "libnexus.so").write_bytes(b"ELF")
    (case / "debug.keystore").write_bytes(b"KS")

    # Symlink/copy script + minimal src/android with a space in a java filename via temp repo root.
    repo_with_space = case / "repo dir"
    (repo_with_space / "tools").mkdir(parents=True)
    (repo_with_space / "src/android").mkdir(parents=True)
    shutil.copy2(script, repo_with_space / "tools/android-apk.sh")
    (repo_with_space / "src/android/Nexus Activity.java").write_text("class A {}")

    log = case / "calls.log"
    (fake_bin / "javac").write_text(
        f"#!/bin/sh\necho \"javac:$*\" >> \"{log}\"\n"
        "d=\"\"; prev=\"\"\n"
        "for a; do\n"
        "  [ \"$prev\" = -d ] && d=$a; prev=$a\n"
        "  case \"$a\" in @*) cat \"${a#@}\" >> \"" + str(log) + "\";; esac\n"
        "done\n"
        "mkdir -p \"$d\" && : > \"$d/Nexus Activity.class\"\n"
    )
    (tools / "d8").write_text(
        f"#!/bin/sh\necho \"d8:$*\" >> \"{log}\"\n"
        "for a; do case \"$a\" in @*) cat \"${a#@}\" >> \"" + str(log) + "\";; esac; done\n"
        "out=\"\"; prev=\"\"; for a; do [ \"$prev\" = --output ] && out=$a; prev=$a; done\n"
        ": > \"$out/classes.dex\"\n"
    )
    (tools / "aapt2").write_text(
        "#!/usr/bin/env python3\nimport sys, zipfile\n"
        "out = sys.argv[sys.argv.index('-o') + 1]\n"
        "with zipfile.ZipFile(out, 'w') as z: z.writestr('AndroidManifest.xml', b'<manifest/>')\n"
    )
    (strip_dir / "llvm-strip").write_text("#!/bin/sh\nout=\"\"; prev=\"\"; for a; do [ \"$prev\" = -o ] && out=$a; prev=$a; done; cp \"$4\" \"$out\"\n")
    (tools / "zipalign").write_text("#!/bin/sh\ncp \"$5\" \"$6\"\n")
    (tools / "apksigner").write_text("#!/bin/sh\n[ \"$1\" = sign ] && { out=\"\"; prev=\"\"; for a; do [ \"$prev\" = --out ] && out=$a; prev=$a; done; : > \"$out\"; }; exit 0\n")
    for p in list(tools.iterdir()) + [fake_bin / "javac", strip_dir / "llvm-strip"]:
        p.chmod(0o755)

    out_apk = case / "out app.apk"
    r = subprocess.run(
        ["sh", str(repo_with_space / "tools/android-apk.sh"), str(build_dir), str(out_apk), str(case / "debug.keystore")],
        env=dict(os.environ, ANDROID_HOME=str(android_home), ANDROID_NDK_ROOT=str(ndk_root),
                 PATH=f"{fake_bin}:{os.environ['PATH']}"),
        capture_output=True, text=True,
    )
    assert r.returncode == 0, f"android-apk.sh failed with space paths: {r}"
    calls = log.read_text()
    assert '"Nexus Activity.java"' in calls or 'Nexus Activity.java"' in calls, f"sources.txt not quoted: {calls}"
    assert '"Nexus Activity.class"' in calls or 'Nexus Activity.class"' in calls, f"class-files.txt not quoted: {calls}"


def main():
    root = Path(sys.argv[1]).resolve()
    deploy_text = (root / "tools/nexus-deploy-main").read_text()
    with tempfile.TemporaryDirectory(prefix="tools_sec_") as td:
        work = Path(td)
        for name, fn in (
            ("deploy_lock", lambda w: test_deploy_lock(deploy_text, w)),
            ("deploy_last_and_runtime", lambda w: test_deploy_last_validation_and_runtime_rollback(deploy_text, w)),
            ("driver_files_traversal", lambda w: test_driver_files_traversal(root, w)),
            ("ios_device_run", lambda w: test_ios_device_run(root, w)),
            ("android_apk_spaces", lambda w: test_android_apk_spaces(root, w)),
        ):
            sub = work / name
            sub.mkdir()
            fn(sub)
    print("tools_scripts_security_test: OK (5/5)")


if __name__ == "__main__":
    main()
