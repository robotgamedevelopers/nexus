"""nexus's own copy of a vendor's harness program (harness_fetch): the address read for each platform, the vendor's
checksum held to, and nothing kept that fails it. No network: the vendors answer from a table here."""

import hashlib
import io
import json
import os
import tarfile
import tempfile
import unittest
import unittest.mock
from pathlib import Path

from nexus_rpc import grok_account, harness_fetch
from nexus_rpc.harness_fetch import Refused, fetch_harness


def tar_of(name, body):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w:gz") as tar:
        info = tarfile.TarInfo(name)
        info.size = len(body)
        info.mode = 0o755
        tar.addfile(info, io.BytesIO(body))
    return out.getvalue()


class Vendors:
    """The vendors' answers, by address; every address asked is kept."""

    def __init__(self, answers):
        self.answers = answers
        self.asked = []

    def __call__(self, url, limit=harness_fetch.LIMIT):
        self.asked.append(url)
        if url not in self.answers:
            raise OSError(f"no answer for {url}")
        return self.answers[url]


class Fetch(unittest.TestCase):
    def setUp(self):
        self.dir = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def test_the_platform_is_named_in_grok_words_and_windows_is_sent_to_wsl2(self):
        self.assertEqual(harness_fetch.this_platform("linux", "x86_64"), ("linux", "x86_64"))
        self.assertEqual(harness_fetch.this_platform("linux", "aarch64"), ("linux", "aarch64"))
        self.assertEqual(harness_fetch.this_platform("darwin", "arm64"), ("macos", "aarch64"))
        with self.assertRaisesRegex(Refused, "WSL2"):
            harness_fetch.this_platform("win32", "AMD64")

    def test_grok_is_the_audited_release_and_its_measured_hash(self):
        self.assertIn(f"grok {harness_fetch.GROK_VERSION} ".encode(), grok_account.AUDITED_VERSION)
        url = f"https://x.ai/cli/grok-{harness_fetch.GROK_VERSION}-linux-x86_64"
        planted = b"not the audited grok"
        with self.assertRaisesRegex(Refused, "not kept"):
            fetch_harness("grok", self.dir, ("linux", "x86_64"), Vendors({url: planted}))
        self.assertEqual(list(self.dir.rglob("*grok*")), [], "nothing is kept that fails its hash")
        body = b"the audited grok"
        with unittest.mock.patch.dict(harness_fetch.GROK_SHA256,
                                      {("linux", "x86_64"): hashlib.sha256(body).hexdigest()}):
            path = fetch_harness("grok", self.dir, ("linux", "x86_64"), Vendors({url: body}))
            self.assertEqual(path, self.dir / f"grok-{harness_fetch.GROK_VERSION}-linux-x86_64" / "grok")
            self.assertEqual(path.read_bytes(), body)
            self.assertTrue(os.access(path, os.X_OK))
            # Already there and still the file: kept, and nothing is asked of xAI.
            vendors = Vendors({url: body})
            self.assertEqual(fetch_harness("grok", self.dir, ("linux", "x86_64"), vendors), path)
            self.assertEqual(vendors.asked, [url], "the vendor is asked, and the copy there is kept as it is")

    def test_antigravity_is_its_manifests_archive_held_to_its_sha512(self):
        program = b"agy for linux arm64"
        archive = tar_of("antigravity", program)
        where = harness_fetch.AGY_MANIFEST.format(platform="linux_arm64")
        url = "https://storage.googleapis.com/antigravity-public/antigravity-cli/1.5.24/cli_linux_arm64.tar.gz"
        manifest = {"version": "1.5.24", "url": url, "sha512": hashlib.sha512(archive).hexdigest()}
        path = fetch_harness("antigravity", self.dir, ("linux", "aarch64"),
                             Vendors({where: json.dumps(manifest).encode(), url: archive}))
        self.assertEqual(path, self.dir / "antigravity-1.5.24-linux-aarch64" / "agy")
        self.assertEqual(path.read_bytes(), program)
        manifest["sha512"] = "0" * 128
        with self.assertRaisesRegex(Refused, "SHA512"):
            fetch_harness("antigravity", self.dir / "x", ("linux", "aarch64"),
                          Vendors({where: json.dumps(manifest).encode(), url: archive}))
        # An archive with anything but the one program named antigravity: refused.
        other = tar_of("../antigravity", program)
        manifest["sha512"] = hashlib.sha512(other).hexdigest()
        with self.assertRaisesRegex(Refused, "one program"):
            fetch_harness("antigravity", self.dir / "y", ("linux", "aarch64"),
                          Vendors({where: json.dumps(manifest).encode(), url: other}))
        with self.assertRaisesRegex(Refused, "no build"):
            fetch_harness("antigravity", self.dir, ("macos", "x86_64"), Vendors({}))

    def test_muse_is_its_channels_release_held_to_its_size_and_sha256(self):
        body = b"muse for linux"
        manifest_url = "https://lookaside.facebook.com/lookaside/muse/download/?file=manifest.json"
        url = "https://lookaside.facebook.com/lookaside/muse/download/?file=muse-x86-linux"
        channel = {"version": "1.4.25-R9361.1", "manifest_url": manifest_url}
        manifest = {"version": "1.4.25-R9361.1", "checksum_algorithm": "sha256", "artifacts": {
            "x86_linux": {"url": url, "checksum": hashlib.sha256(body).hexdigest(), "size": len(body)}}}

        def vendors(m, b=body):
            return Vendors({harness_fetch.MUSE_CHANNEL: json.dumps(channel).encode(),
                            manifest_url: json.dumps(m).encode(), url: b})
        path = fetch_harness("muse", self.dir, ("linux", "x86_64"), vendors(manifest))
        self.assertEqual(path, self.dir / "muse-1.4.25-R9361.1-linux-x86_64" / "muse")
        self.assertEqual(path.read_bytes(), body)
        with self.assertRaisesRegex(Refused, "bytes"):
            fetch_harness("muse", self.dir / "x", ("linux", "x86_64"), vendors(manifest, body + b"!"))
        bad = json.loads(json.dumps(manifest))
        bad["artifacts"]["x86_linux"]["checksum"] = "0" * 64
        with self.assertRaisesRegex(Refused, "not kept"):
            fetch_harness("muse", self.dir / "y", ("linux", "x86_64"), vendors(bad))
        bad["checksum_algorithm"] = "md5"
        with self.assertRaisesRegex(Refused, "SHA-256"):
            fetch_harness("muse", self.dir / "z", ("linux", "x86_64"), vendors(bad))

    def codex_release(self, version, target, archive, digest=None):
        url = f"{harness_fetch.CODEX_DOWNLOADS}rust-v{version}/codex-{target}.tar.gz"
        digest = digest or "sha256:" + hashlib.sha256(archive).hexdigest()
        release = {"tag_name": f"rust-v{version}", "assets": [
            {"name": f"codex-{target}.tar.gz.sigstore", "browser_download_url": url + ".sigstore",
             "digest": "sha256:" + "1" * 64},
            {"name": f"codex-{target}.tar.gz", "browser_download_url": url, "digest": digest}]}
        return url, json.dumps(release).encode()

    def test_codex_is_its_github_release_held_to_the_digest_github_names(self):
        # The way the harness updater installs a Codex nexus holds in its own folder: the version its check found, for
        # this machine, beside the one before (each version its own directory), held to the release's SHA-256.
        program = b"codex for macos arm64"
        archive = tar_of("codex-aarch64-apple-darwin", program)
        url, release = self.codex_release("0.179.0", "aarch64-apple-darwin", archive)
        where = f"{harness_fetch.CODEX_RELEASES}/tags/rust-v0.179.0"
        before = self.dir / "codex-0.167.2-macos-aarch64" / "codex"
        before.parent.mkdir()
        before.write_bytes(b"codex 0.167.2")
        path = fetch_harness("codex", self.dir, ("macos", "aarch64"), Vendors({where: release, url: archive}),
                             version="0.179.0")
        self.assertEqual(path, self.dir / "codex-0.179.0-macos-aarch64" / "codex")
        self.assertEqual(path.read_bytes(), program)
        self.assertTrue(os.access(path, os.X_OK))
        self.assertEqual(before.read_bytes(), b"codex 0.167.2", "the version before is never written")
        # No version: the latest release.
        latest = f"{harness_fetch.CODEX_RELEASES}/latest"
        self.assertEqual(fetch_harness("codex", self.dir / "l", ("macos", "aarch64"),
                                       Vendors({latest: release, url: archive})),
                         self.dir / "l" / "codex-0.179.0-macos-aarch64" / "codex")
        # A digest that is not the archive's, a release of another version, an archive without the one program, an
        # asset elsewhere than the release's downloads: nothing kept.
        _, bad = self.codex_release("0.179.0", "aarch64-apple-darwin", archive, "sha256:" + "0" * 64)
        with self.assertRaisesRegex(Refused, "not kept"):
            fetch_harness("codex", self.dir / "x", ("macos", "aarch64"), Vendors({where: bad, url: archive}),
                          version="0.179.0")
        self.assertEqual(list((self.dir / "x").rglob("codex")), [], "nothing is kept that fails its hash")
        with self.assertRaisesRegex(Refused, "not 0.180.0"):
            fetch_harness("codex", self.dir / "y", ("macos", "aarch64"),
                          Vendors({f"{harness_fetch.CODEX_RELEASES}/tags/rust-v0.180.0": release, url: archive}),
                          version="0.180.0")
        other = tar_of("../codex-aarch64-apple-darwin", program)
        url, release = self.codex_release("0.179.0", "aarch64-apple-darwin", other)
        with self.assertRaisesRegex(Refused, "one program"):
            fetch_harness("codex", self.dir / "z", ("macos", "aarch64"), Vendors({where: release, url: other}),
                          version="0.179.0")
        moved = json.loads(release)
        moved["assets"][1]["browser_download_url"] = "https://example.com/codex-aarch64-apple-darwin.tar.gz"
        with self.assertRaisesRegex(Refused, "is not at"):
            fetch_harness("codex", self.dir / "w", ("macos", "aarch64"),
                          Vendors({where: json.dumps(moved).encode()}), version="0.179.0")
        with self.assertRaisesRegex(Refused, "not a version"):
            fetch_harness("codex", self.dir, ("macos", "aarch64"), Vendors({}), version="../1")

    def test_only_https_only_these_and_a_version_only_for_codex(self):
        with self.assertRaisesRegex(Refused, "HTTPS"):
            harness_fetch.get("http://x.ai/cli/stable")
        with self.assertRaisesRegex(Refused, "not claude"):
            fetch_harness("claude", self.dir, ("linux", "x86_64"), Vendors({}))
        with self.assertRaisesRegex(Refused, "not one asked for"):
            fetch_harness("grok", self.dir, ("linux", "x86_64"), Vendors({}), version="1.0.90")
        self.assertEqual(harness_fetch.main(["grok", "relative/dir"]), 2)
        self.assertEqual(harness_fetch.main(["codex", "/abs", "1.0.0", "more"]), 2)


if __name__ == "__main__":
    unittest.main()
