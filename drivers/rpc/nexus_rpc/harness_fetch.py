"""nexus's own copy of a harness's vendor program, fetched for this machine's platform and verified before it is kept.

    python -m nexus_rpc.harness_fetch <grok|antigravity|muse|codex> <directory> [<version>]

The program goes to <directory>/<harness>-<version>-<platform>/<program> (setup passes the server directory's
harness-binaries), and its path is the last line printed. A copy already there is checked again and kept. Nothing is
kept that was not verified, and nothing is run. Only Codex takes a version (its newest without one): the server's
harness updater fetches the version its check found for a Codex nexus holds in its own folder (src/server/
harness_update.cpp ownCopy), places it beside the one before, and switches the program's link to it.

Each vendor, as its own installer reads it (2026-12-04):
- Grok: https://x.ai/cli/grok-<version>-<os>-<arch> (x.ai/cli/install.sh). xAI publishes no checksum or signature for
  its CLI (grok-<...>.sha256 and .sig answer 404), so nexus fetches only the release whose model-facing schema it
  audited (grok_account.AUDITED_VERSION) and holds it to the SHA-256 nexus measured of each platform's file. The macOS
  arm64 one is the file the Studio's audited Grok is (the same hash).
- Antigravity: its updater's manifest for the platform (antigravity.google/cli/install.sh) names the version, the
  archive and its SHA-512; the archive holds the program `antigravity`.
- Muse: the muse-stable channel (dev.meta.ai/install.sh) names the version and the release manifest, which names each
  platform's file, its size and its SHA-256.
- Codex: the GitHub release (tag rust-v<version>; the latest without a version) names each asset and its SHA-256
  (`digest`), the checksum Codex's own installer holds its download to (scripts/install/install.sh in openai/codex,
  read 2026-12-22); the asset codex-<target>.tar.gz holds the one program, codex-<target>.
"""

import hashlib
import io
import json
import os
import platform as platforms
import re
import secrets
import sys
import tarfile
import urllib.request
from pathlib import Path

from . import tls

LIMIT = 1 << 30   # no vendor program is a gigabyte; anything larger is refused before it is kept
TIMEOUT = 300

GROK_VERSION = "1.0.88"   # grok_account.AUDITED_VERSION
GROK_SHA256 = {
    ("linux", "x86_64"): "a33013fe73ea63d2f18df636f90f84060a88712f9932b77cda0447dd83b4bfe5",
    ("linux", "aarch64"): "55f285af4b68fe53cc2f45b00a4392c8c4871509671e0185e0237804194ccf29",
    ("macos", "aarch64"): "b0185133b3362c406069653e40c9864876342fd6d667555e0438f7f26a1f785e",
    ("macos", "x86_64"): "4ec4d61a50d1aff49139bc0c84878d0b37e9b62949eb45c561fd57ed52305739",
}
AGY_MANIFEST = "https://antigravity-cli-auto-updater-974169037036.us-central1.run.app/manifests/{platform}.json"
AGY_PLATFORMS = {("linux", "x86_64"): "linux_amd64", ("linux", "aarch64"): "linux_arm64",
                 ("macos", "aarch64"): "darwin_arm64"}
MUSE_CHANNEL = "https://api.meta.ai/muse-code/channels/muse-stable"
MUSE_PLATFORMS = {("linux", "x86_64"): "x86_linux", ("linux", "aarch64"): "aarch64_linux",
                  ("macos", "x86_64"): "x86_macos", ("macos", "aarch64"): "aarch64_macos"}
CODEX_RELEASES = "https://api.github.com/repos/openai/codex/releases"
CODEX_DOWNLOADS = "https://github.com/openai/codex/releases/download/"
CODEX_TARGETS = {("linux", "x86_64"): "x86_64-unknown-linux-musl", ("linux", "aarch64"): "aarch64-unknown-linux-musl",
                 ("macos", "x86_64"): "x86_64-apple-darwin", ("macos", "aarch64"): "aarch64-apple-darwin"}
VERSION = re.compile(r"[0-9][0-9A-Za-z.-]{0,63}")
PROGRAMS = {"grok": "grok", "antigravity": "agy", "muse": "muse", "codex": "codex"}


class Refused(Exception):
    """Why nothing was kept, in one line."""


def this_platform(system=None, machine=None):
    """(os, arch) in Grok's words: linux or macos, x86_64 or aarch64."""
    system = (system or sys.platform).lower()
    machine = (machine or platforms.machine()).lower()
    os_name = "macos" if system == "darwin" else "linux" if system.startswith("linux") else None
    arch = {"x86_64": "x86_64", "amd64": "x86_64", "arm64": "aarch64", "aarch64": "aarch64"}.get(machine)
    if os_name is None or arch is None:
        raise Refused(f"no vendor build is fetched for {system} on {machine}: nexus fetches for Linux and macOS, on "
                      "x86-64 and arm64 (on Windows, run nexus in WSL2)")
    return os_name, arch


def get(url, limit=LIMIT):
    """The body at url over HTTPS, at most `limit` bytes."""
    if not url.startswith("https://"):
        raise Refused(f"{url} is not an HTTPS address")
    with urllib.request.urlopen(url, timeout=TIMEOUT, context=tls.context()) as response:
        body = response.read(limit + 1)
    if len(body) > limit:
        raise Refused(f"{url} is larger than {limit} bytes")
    return body


def checked(body, algorithm, expected, what):
    got = hashlib.new(algorithm, body).hexdigest()
    if not isinstance(expected, str) or got != expected.lower():
        raise Refused(f"{what}: its {algorithm.upper()} is {got}, and the vendor's is {expected}: not kept")
    return body


def json_of(body, what):
    try:
        value = json.loads(body)
    except ValueError:
        raise Refused(f"{what} is not JSON") from None
    if not isinstance(value, dict):
        raise Refused(f"{what} is not a JSON object")
    return value


def grok(plat, fetch):
    expected = GROK_SHA256.get(plat)
    if expected is None:
        raise Refused(f"Grok {GROK_VERSION} has no measured build for {plat[0]} {plat[1]}")
    url = f"https://x.ai/cli/grok-{GROK_VERSION}-{plat[0]}-{plat[1]}"
    return GROK_VERSION, checked(fetch(url), "sha256", expected, url), expected, "sha256"


def antigravity(plat, fetch):
    name = AGY_PLATFORMS.get(plat)
    if name is None:
        raise Refused(f"Antigravity's updater has no build for {plat[0]} {plat[1]}")
    where = AGY_MANIFEST.format(platform=name)
    manifest = json_of(fetch(where, 1 << 16), where)
    version, url, expected = manifest.get("version"), manifest.get("url"), manifest.get("sha512")
    if not all(isinstance(v, str) and v for v in (version, url, expected)):
        raise Refused(f"{where} does not name a version, an archive and its SHA-512")
    archive = checked(fetch(url), "sha512", expected, url)
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:gz") as tar:
        # Read from the archive, never extracted: only the member named antigravity, at its top.
        members = [m for m in tar.getmembers() if m.name in ("antigravity", "./antigravity")]
        if len(members) != 1 or not members[0].isreg():
            raise Refused(f"{url} does not hold one program named antigravity")
        program = tar.extractfile(members[0]).read()
    return version, program, hashlib.sha256(program).hexdigest(), "sha256"


def muse(plat, fetch):
    name = MUSE_PLATFORMS.get(plat)
    if name is None:
        raise Refused(f"Muse's release has no build for {plat[0]} {plat[1]}")
    channel = json_of(fetch(MUSE_CHANNEL, 1 << 16), MUSE_CHANNEL)
    where = channel.get("manifest_url")
    if not isinstance(where, str):
        raise Refused(f"{MUSE_CHANNEL} names no release manifest")
    manifest = json_of(fetch(where, 1 << 20), where)
    version, artifact = manifest.get("version"), (manifest.get("artifacts") or {}).get(name)
    if manifest.get("checksum_algorithm") != "sha256" or not isinstance(version, str) or not isinstance(artifact, dict):
        raise Refused(f"{where} does not name a SHA-256 checked {name} file")
    url, expected, size = artifact.get("url"), artifact.get("checksum"), artifact.get("size")
    if not isinstance(url, str) or not isinstance(size, int):
        raise Refused(f"{where} does not name the {name} file's address and size")
    body = fetch(url)
    if len(body) != size:
        raise Refused(f"{url} is {len(body)} bytes, and the vendor's manifest says {size}: not kept")
    return version, checked(body, "sha256", expected, url), expected, "sha256"


def codex(plat, fetch, version=None):
    target = CODEX_TARGETS.get(plat)
    if target is None:
        raise Refused(f"Codex has no release for {plat[0]} {plat[1]}")
    where = f"{CODEX_RELEASES}/tags/rust-v{version}" if version else f"{CODEX_RELEASES}/latest"
    release = json_of(fetch(where, 1 << 24), where)
    tag = release.get("tag_name")
    if not isinstance(tag, str) or not tag.startswith("rust-v"):
        raise Refused(f"{where} names no rust-v release")
    found = tag[len("rust-v"):]
    if version and found != version:
        raise Refused(f"{where} is the release of {found}, not {version}")
    name = f"codex-{target}.tar.gz"
    assets = [a for a in release.get("assets") or [] if isinstance(a, dict) and a.get("name") == name]
    if len(assets) != 1:
        raise Refused(f"the Codex {found} release has no one asset {name}")
    url, digest = assets[0].get("browser_download_url"), assets[0].get("digest")
    if not isinstance(url, str) or not url.startswith(CODEX_DOWNLOADS):
        raise Refused(f"the Codex {found} release's {name} is not at {CODEX_DOWNLOADS}")
    if not isinstance(digest, str) or not re.fullmatch(r"sha256:[0-9a-fA-F]{64}", digest):
        raise Refused(f"the Codex {found} release names no SHA-256 for {name}")
    archive = checked(fetch(url), "sha256", digest[len("sha256:"):], url)
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:gz") as tar:
        # Read from the archive, never extracted: only the member named codex-<target>, at its top.
        members = [m for m in tar.getmembers() if m.name in (f"codex-{target}", f"./codex-{target}")]
        if len(members) != 1 or not members[0].isreg():
            raise Refused(f"{url} does not hold one program named codex-{target}")
        program = tar.extractfile(members[0]).read()
    return found, program, hashlib.sha256(program).hexdigest(), "sha256"


VENDORS = {"grok": grok, "antigravity": antigravity, "muse": muse, "codex": codex}


def fetch_harness(harness, directory, plat=None, fetch=get, version=None):
    """Fetches `harness` for `plat` (this machine's by default) into `directory`; the program's path. A version is
    Codex's alone: the others fetch the one their vendor names."""
    if harness not in VENDORS:
        raise Refused(f"nexus fetches Grok, Antigravity, Muse and Codex, not {harness}")
    if version and harness != "codex":
        raise Refused(f"nexus fetches the version {harness}'s vendor names, not one asked for")
    if version and not VERSION.fullmatch(version):
        raise Refused(f"{version!r} is not a version")
    plat = plat or this_platform()
    if harness == "codex":
        version, program, digest, algorithm = codex(plat, fetch, version or None)
    else:
        version, program, digest, algorithm = VENDORS[harness](plat, fetch)
    if not VERSION.fullmatch(version):
        raise Refused(f"the vendor's version {version!r} is not a version")
    home = Path(directory) / f"{harness}-{version}-{plat[0]}-{plat[1]}"
    home.mkdir(mode=0o700, parents=True, exist_ok=True)
    target = home / PROGRAMS[harness]
    if target.is_file() and hashlib.new(algorithm, target.read_bytes()).hexdigest() == digest:
        return target
    tmp = home / (".fetch-" + secrets.token_hex(8))
    try:
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o700)
        with os.fdopen(fd, "wb") as out:
            out.write(program)
            out.flush()
            os.fsync(out.fileno())
        os.replace(tmp, target)
    finally:
        tmp.unlink(missing_ok=True)
    return target


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) not in (2, 3) or argv[0] not in VENDORS or not os.path.isabs(argv[1]):
        print("usage: python -m nexus_rpc.harness_fetch <grok|antigravity|muse|codex> <absolute directory> [<version>]",
              file=sys.stderr)
        return 2
    try:
        path = fetch_harness(argv[0], argv[1], version=argv[2] if len(argv) == 3 else None)
    except Refused as refused:
        print(f"nexus_rpc.harness_fetch: {argv[0]}: {refused}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"nexus_rpc.harness_fetch: {argv[0]}: {exc}", file=sys.stderr)
        return 1
    print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
