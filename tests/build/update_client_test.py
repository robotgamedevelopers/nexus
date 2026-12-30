#!/usr/bin/env python3
"""Unit tests for tools/nexus-update-client: ad-hoc upgrade, signer pinning, --allow-resign, and per-folder TCC reset, an app installed
beside another, and v1 kept when v2 takes its place."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

IDENTIFIER = "com.robotgamedevelopers.nexus"
EXPECTED_TCC_SERVICES = [
    "SystemPolicyDownloadsFolder",
    "SystemPolicyDesktopFolder",
    "SystemPolicyDocumentsFolder",
    "SystemPolicyRemovableVolumes",
]


def run(*args, env=None, check=True):
    return subprocess.run(args, check=check, capture_output=True, text=True, env=env)


def make_local_signer(base: Path, name: str):
    d = base / name
    d.mkdir(parents=True, exist_ok=True)
    pw = f"pw-{name}-12345"
    kc = d / "macos-signing.keychain-db"
    cnf = d / "ext.cnf"
    cnf.write_text(
        "[req]\ndistinguished_name = dn\nx509_extensions = v3_codesign\nprompt = no\n"
        "[dn]\nCN = Nexus Local Signer\n[v3_codesign]\nbasicConstraints = critical,CA:FALSE\n"
        "keyUsage = critical,digitalSignature\nextendedKeyUsage = critical,codeSigning\nsubjectKeyIdentifier = hash\n"
    )
    run("/usr/bin/openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
        "-keyout", str(d / "key.pem"), "-out", str(d / "cert.pem"), "-days", "30", "-sha256", "-config", str(cnf))
    run("/usr/bin/openssl", "pkcs12", "-export", "-inkey", str(d / "key.pem"), "-in", str(d / "cert.pem"),
        "-out", str(d / "signer.p12"), "-passout", f"pass:{pw}")
    fp = run("/usr/bin/openssl", "x509", "-in", str(d / "cert.pem"), "-noout", "-fingerprint", "-sha1").stdout
    cert_hash = fp.split("=", 1)[1].strip().replace(":", "").lower()
    run("/usr/bin/security", "create-keychain", "-p", pw, str(kc))
    run("/usr/bin/security", "set-keychain-settings", str(kc))
    run("/usr/bin/security", "unlock-keychain", "-p", pw, str(kc))
    run("/usr/bin/security", "import", str(d / "signer.p12"), "-k", str(kc), "-P", pw, "-T", "/usr/bin/codesign")
    run("/usr/bin/security", "set-key-partition-list", "-S", "apple-tool:,apple:,codesign:", "-s", "-k", pw, str(kc))
    req = f'designated => identifier "{IDENTIFIER}" and certificate root = H"{cert_hash}"'
    return cert_hash, kc, req


def make_app(app: Path, marker_text: str, signer=None, version="2.0.0"):
    macos = app / "Contents" / "MacOS"
    res = app / "Contents" / "Resources"
    macos.mkdir(parents=True)
    res.mkdir(parents=True)
    shutil.copyfile("/usr/bin/true", macos / "Nexus")
    os.chmod(macos / "Nexus", 0o755)
    (app / "Contents" / "Info.plist").write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
        '<plist version="1.0"><dict>\n'
        f'<key>CFBundleIdentifier</key><string>{IDENTIFIER}</string>\n'
        f'<key>CFBundleShortVersionString</key><string>{version}</string>\n'
        '<key>CFBundleExecutable</key><string>Nexus</string>\n'
        '<key>LSUIElement</key><true/>\n'
        '</dict></plist>\n'
    )
    (res / "client-module.txt").write_text(marker_text)
    if signer is None:
        run("/usr/bin/codesign", "--force", "--sign", "-", "--identifier", IDENTIFIER, "--timestamp=none", str(app))
    else:
        cert_hash, kc, req = signer
        run("/usr/bin/codesign", "--force", "--sign", cert_hash, "--keychain", str(kc),
            "--identifier", IDENTIFIER, "--timestamp=none", f"-r={req}", str(app))


def main():
    root = Path(sys.argv[1]).resolve()
    updater = root / "tools" / "nexus-update-client"
    with tempfile.TemporaryDirectory(prefix="nexus-upd-test-") as td:
        tmp = Path(td)
        signer1 = make_local_signer(tmp, "s1")
        signer2 = make_local_signer(tmp, "s2")

        tcc_log = tmp / "tcc.log"
        fake_tcc = tmp / "fake_tccutil"
        fake_tcc.write_text(
            f"#!/bin/sh\nprintf '%s\\n' \"$*\" >> \"{tcc_log}\"\n"
        )
        os.chmod(fake_tcc, 0o755)
        env = dict(os.environ, NEXUS_TCCUTIL=str(fake_tcc), HOME=str(tmp / "home"))

        adhoc_app = tmp / "src-adhoc.app"
        s1_v1 = tmp / "src-s1-v1.app"
        s1_v2 = tmp / "src-s1-v2.app"
        s2_v1 = tmp / "src-s2-v1.app"
        make_app(adhoc_app, "adhoc\n")
        make_app(s1_v1, "s1-v1\n", signer1)
        make_app(s1_v2, "s1-v2\n", signer1)
        make_app(s2_v1, "s2-v1\n", signer2)

        dst = tmp / "Nexus.app"

        # 1. Fresh install of adhoc app -> no TCC reset called.
        run(str(updater), str(adhoc_app), str(dst), env=env)
        assert (dst / "Contents/Resources/client-module.txt").read_text() == "adhoc\n"
        assert not tcc_log.exists()

        # 2. Upgrade from adhoc -> persistent local signer 1 without --allow-resign:
        #    succeeds AND resets only the 4 per-folder TCC services (never SystemPolicyAllFiles).
        run(str(updater), str(s1_v1), str(dst), env=env)
        assert (dst / "Contents/Resources/client-module.txt").read_text() == "s1-v1\n"
        calls = tcc_log.read_text().splitlines()
        assert calls == [f"reset {svc} {IDENTIFIER}" for svc in EXPECTED_TCC_SERVICES], calls
        assert all("SystemPolicyAllFiles" not in c for c in calls)

        # 3. Subsequent upgrade with SAME persistent signer 1 -> ZERO TCC resets.
        tcc_log.unlink()
        run(str(updater), str(s1_v2), str(dst), env=env)
        assert (dst / "Contents/Resources/client-module.txt").read_text() == "s1-v2\n"
        assert not tcc_log.exists()

        # 4. Different persistent signer 2 without --allow-resign -> refused, dst untouched, zero TCC resets.
        fail = run(str(updater), str(s2_v1), str(dst), env=env, check=False)
        assert fail.returncode != 0
        assert (dst / "Contents/Resources/client-module.txt").read_text() == "s1-v2\n"
        assert not tcc_log.exists()

        # 5. Different persistent signer 2 WITH --allow-resign -> succeeds and resets the 4 per-folder services.
        run(str(updater), "--allow-resign", str(s2_v1), str(dst), env=env)
        assert (dst / "Contents/Resources/client-module.txt").read_text() == "s2-v1\n"
        calls2 = tcc_log.read_text().splitlines()
        assert calls2 == [f"reset {svc} {IDENTIFIER}" for svc in EXPECTED_TCC_SERVICES], calls2

        # 6. v2 beside a running v1, one identity for both: --beside names v1's app. The same signer installs, again and
        #    again, with no reset: a reset by the identifier would take v1's own grants.
        def marker(app):
            return (app / "Contents/Resources/client-module.txt").read_text()

        tcc_log.unlink()
        apps = tmp / "Applications"
        apps.mkdir()
        v1 = apps / "nexus.app"
        make_app(v1, "v1\n", signer1, version="1.0.80")
        drive = apps / "Nexus v2.app"
        for source in (s1_v1, s1_v2):
            run(str(updater), "--beside", str(v1), str(source), str(drive), env=env)
            assert marker(drive) == marker(source)
        # Another signer, ad hoc too, would make macOS ask again and lose v1's grants: refused, even with --allow-resign.
        for source in (adhoc_app, s2_v1):
            fail = run(str(updater), "--allow-resign", "--beside", str(v1), str(source), str(drive), env=env, check=False)
            assert fail.returncode != 0 and marker(drive) == "s1-v2\n", fail
        # --beside forgotten, and the grants would be reset: not while v1's app is where apps are.
        other = tmp / "other"
        other.mkdir()
        run(str(updater), str(adhoc_app), str(other / "drive.app"), env=dict(env, HOME=str(tmp)))
        run(str(updater), str(s1_v1), str(other / "drive.app"), env=dict(env, HOME=str(tmp)))
        assert marker(other / "drive.app") == "s1-v1\n" and not tcc_log.exists()
        # Never in v1's own place, under any spelling of its name.
        for place in (v1, apps / "Nexus.app"):
            fail = run(str(updater), "--beside", str(v1), str(s1_v1), str(place), env=env, check=False)
            assert fail.returncode != 0, fail
        assert marker(v1) == "v1\n"
        assert not tcc_log.exists()

        # 7. v2 in v1's place, at the switch: refused until --keep says where v1's app goes, and then it is there whole.
        fail = run(str(updater), str(s1_v1), str(v1), env=env, check=False)
        assert fail.returncode != 0 and "--keep" in fail.stderr and marker(v1) == "v1\n", fail
        kept = tmp / "kept.app"
        run(str(updater), "--keep", str(kept), str(s1_v1), str(v1), env=env)
        assert marker(v1) == "s1-v1\n" and marker(kept) == "v1\n"
        run("/usr/bin/codesign", "--verify", "--deep", "--strict", str(kept))
        # Said again, as after a cut that hid the end, it touches nothing.
        again = run(str(updater), "--keep", str(kept), str(s1_v1), str(v1), env=env)
        assert "Already installed" in again.stdout and marker(v1) == "s1-v1\n" and marker(kept) == "v1\n", again
        # Its own place, under any spelling, is no place to keep it, whatever is there; and a damaged app there is no app kept.
        for own in (v1, apps / "Nexus.app"):
            for source in (s1_v2, adhoc_app):
                fail = run(str(updater), "--keep", str(own), str(source), str(v1), env=env, check=False)
                assert fail.returncode != 0 and "is replaced" in fail.stderr and marker(v1) == "s1-v1\n", fail
        broken = tmp / "broken.app"
        run("/usr/bin/ditto", str(v1), str(broken))
        (broken / "Contents/Resources/client-module.txt").write_text("damaged\n")
        fail = run(str(updater), "--keep", str(broken), str(s1_v2), str(v1), env=env, check=False)
        assert fail.returncode != 0 and marker(v1) == "s1-v1\n" and marker(broken) == "damaged\n", fail
        # A kept app is never written over, and the way back is the same step.
        fail = run(str(updater), "--keep", str(kept), str(s1_v2), str(v1), env=env, check=False)
        assert fail.returncode != 0 and marker(v1) == "s1-v1\n" and marker(kept) == "v1\n", fail
        run(str(updater), "--keep", str(tmp / "kept-v2.app"), str(kept), str(v1), env=env)
        assert marker(v1) == "v1\n" and marker(tmp / "kept-v2.app") == "s1-v1\n"
        # The switch again: v1 is kept there already.
        run(str(updater), "--keep", str(kept), str(s1_v1), str(v1), env=env)
        assert marker(v1) == "s1-v1\n" and marker(kept) == "v1\n"
        run(str(updater), "--keep", str(tmp / "kept-v2.app"), str(kept), str(v1), env=env)
        assert marker(v1) == "v1\n" and marker(tmp / "kept-v2.app") == "s1-v1\n"
        # Cut before the two change places, the new app lies where the old one goes: the same command goes on.
        cut = tmp / "cut.app"
        run("/usr/bin/ditto", str(s1_v1), str(cut))
        run(str(updater), "--keep", str(cut), str(s1_v1), str(v1), env=env)
        assert marker(v1) == "s1-v1\n" and marker(cut) == "v1\n"
        assert not tcc_log.exists()

        # 8. A damaged installed destination does not block putting a verified build in its place (with or without --keep).
        damaged_dst = tmp / "damaged-dst.app"
        run("/usr/bin/ditto", str(s1_v1), str(damaged_dst))
        (damaged_dst / "Contents/Resources/client-module.txt").write_text("corrupted\n")
        run(str(updater), str(s1_v2), str(damaged_dst), env=env)
        assert marker(damaged_dst) == "s1-v2\n"
        run("/usr/bin/codesign", "--verify", "--deep", "--strict", str(damaged_dst))

        (damaged_dst / "Contents/Resources/client-module.txt").write_text("corrupted-again\n")
        kept_damaged = tmp / "aside-damaged.app"
        run(str(updater), "--keep", str(kept_damaged), str(s1_v1), str(damaged_dst), env=env)
        assert marker(damaged_dst) == "s1-v1\n" and marker(kept_damaged) == "corrupted-again\n"
        run("/usr/bin/codesign", "--verify", "--deep", "--strict", str(damaged_dst))

    print("update_client_test: all 8 macOS upgrade/TCC cases passed")


if __name__ == "__main__":
    main()
