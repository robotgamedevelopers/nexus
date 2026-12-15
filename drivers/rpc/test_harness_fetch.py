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

    def test_only_https_and_only_the_three(self):
        with self.assertRaisesRegex(Refused, "HTTPS"):
            harness_fetch.get("http://x.ai/cli/stable")
        with self.assertRaisesRegex(Refused, "not codex"):
            fetch_harness("codex", self.dir, ("linux", "x86_64"), Vendors({}))
        self.assertEqual(harness_fetch.main(["grok", "relative/dir"]), 2)


if __name__ == "__main__":
    unittest.main()
