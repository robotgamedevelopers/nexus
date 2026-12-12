#!/usr/bin/env python3
"""Unit tests for tools/nexus-update-client: ad-hoc upgrade, signer pinning, --allow-resign, and per-folder TCC reset."""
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


def make_app(app: Path, marker_text: str, signer=None, version=None):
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
        '<key>CFBundleExecutable</key><string>Nexus</string>\n'
        '<key>LSUIElement</key><true/>\n'
        + (f'<key>CFBundleVersion</key><string>{version}</string>\n' if version else '')
        + '</dict></plist>\n'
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
        env = dict(os.environ, NEXUS_TCCUTIL=str(fake_tcc))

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

        # 6. Versions (CFBundleVersion): an older client is refused whoever signed it, the installed one untouched;
        #    the same or a newer one installs; --allow-downgrade installs an older one; one with no version is refused
        #    in place of one that has a version.
        vdst = tmp / "Versioned.app"
        v10 = tmp / "v1.0.10.app"
        v9 = tmp / "v1.0.9.app"
        v10b = tmp / "v1.0.10b.app"
        v11 = tmp / "v1.1.app"
        none = tmp / "vnone.app"
        make_app(v10, "1.0.10\n", signer1, version="1.0.10")
        make_app(v9, "1.0.9\n", signer1, version="1.0.9")
        make_app(v10b, "1.0.10b\n", signer1, version="1.0.10")
        make_app(v11, "1.1\n", signer1, version="1.1")
        make_app(none, "none\n", signer1)
        run(str(updater), str(v10), str(vdst), env=env)
        marker = vdst / "Contents/Resources/client-module.txt"
        old = run(str(updater), str(v9), str(vdst), env=env, check=False)
        assert old.returncode != 0 and "older than the installed 1.0.10" in old.stdout + old.stderr, old
        assert marker.read_text() == "1.0.10\n"
        nov = run(str(updater), str(none), str(vdst), env=env, check=False)
        assert nov.returncode != 0 and marker.read_text() == "1.0.10\n", nov
        run(str(updater), str(v10b), str(vdst), env=env)
        assert marker.read_text() == "1.0.10b\n"
        run(str(updater), str(v11), str(vdst), env=env)
        assert marker.read_text() == "1.1\n"
        run(str(updater), "--allow-downgrade", str(v9), str(vdst), env=env)
        assert marker.read_text() == "1.0.9\n"

    print("update_client_test: all 6 macOS upgrade/TCC/version cases passed")


if __name__ == "__main__":
    main()
