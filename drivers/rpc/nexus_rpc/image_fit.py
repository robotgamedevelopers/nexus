"""A pasted image fitted to every limit a harness takes, as drivers/claude/src/images.ts fits one (docs/driver-protocol.md
"Pasted images"): a large paste is never refused for its size (Glenn, 2026-12-09: "I need to be able to paste large
images!"). One past the limits is scaled down in memory, the file on disk left the original: to FIT_SIDE pixels a
side (the API's limit for each image once a request holds more than 20, which a long conversation reaches), and within
its share of the prompt's bytes. The scaling is the machine's own image tool's: sips on macOS, else Pillow when it
is installed, else ImageMagick's magick or convert. With none, a large image cannot be given, and says so."""

import os
import shutil
import subprocess
import sys
import tempfile

IMAGE_BYTES = (5 * 1024 * 1024 * 3) // 4
FIT_SIDE = 2000
PROMPT_IMAGE_BYTES = 16 * 1024 * 1024
PASTE_BYTES = 32 * 1024 * 1024
SCALE_PIXELS = 16384 * 16384

_EXT = {"image/png": "png", "image/jpeg": "jpg", "image/gif": "gif", "image/webp": "webp"}


def fitted(size, side):
    """`size` with its longer side `side` (never larger), the ratio kept, each side at least one pixel."""
    k = min(1.0, side / max(size))
    return max(1, round(size[0] * k)), max(1, round(size[1] * k))


def _pillow(data, kind, side, to):
    import io
    from PIL import Image  # an optional package: only when it is installed
    with Image.open(io.BytesIO(data)) as im:
        im.seek(0)
        im = im.convert("RGB" if to == "image/jpeg" else "RGBA")
        im = im.resize(fitted(im.size, side), Image.Resampling.LANCZOS)
        out = io.BytesIO()
        if to == "image/jpeg":
            im.save(out, "JPEG", quality=85)
        else:
            im.save(out, "PNG", optimize=True)
        return out.getvalue()


def system_scaler(tool=None, run=None):
    """A scale(data, kind, side, to) -> bytes or None on the machine's tool, or None when it has none. `tool` names it
    ("pillow", or a sips, magick or convert path); `run` runs an argv and answers whether it exited 0 (tests)."""
    if tool is None:
        if sys.platform == "darwin" and os.path.exists("/usr/bin/sips"):
            tool = "/usr/bin/sips"
        else:
            try:
                import PIL.Image  # noqa: F401
                tool = "pillow"
            except ImportError:
                tool = shutil.which("magick") or shutil.which("convert")
    if not tool:
        return None
    if tool == "pillow":
        def scale_pillow(data, kind, side, to):
            try:
                return _pillow(data, kind, side, to)
            except Exception:  # a damaged image, or one Pillow cannot read
                return None
        return scale_pillow
    if run is None:
        def run(argv):
            try:
                return subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL, timeout=120).returncode == 0
            except (OSError, subprocess.SubprocessError):
                return False
    sips = tool.endswith("/sips") or tool == "sips"

    def scale(data, kind, side, to):
        # The bytes go through a folder of the driver's own (mode 0700), never the AI's file, which may change.
        with tempfile.TemporaryDirectory(prefix="nexus-image-") as folder:
            source = os.path.join(folder, "in." + _EXT[kind])
            out = os.path.join(folder, "out." + _EXT[to])
            with open(source, "wb") as f:
                f.write(data)
            jpeg = to == "image/jpeg"
            if sips:
                argv = [tool, "-s", "format", "jpeg" if jpeg else "png", *(["-s", "formatOptions", "85"] if jpeg else []),
                        "-Z", str(side), source, "--out", out]
            else:
                argv = [tool, source + "[0]", "-auto-orient", "-resize", f"{side}x{side}>",
                        *(["-quality", "85"] if jpeg else []), out]
            if not run(argv):
                return None
            try:
                with open(out, "rb") as f:
                    return f.read()
            except OSError:
                return None
    return scale


def fit_image(data, kind, size, budget, scale, sniff, extent):
    """(bytes, kind, size, scaled) within FIT_SIDE a side and `budget` bytes: as it is when it fits; else scaled to
    FIT_SIDE (a PNG, GIF or WebP as a PNG, a JPEG as a JPEG), then as a JPEG at that side, then smaller, until it fits.
    Or why it cannot be, in words. `sniff` and `extent` read a kind and a size from bytes."""
    if max(size) <= FIT_SIDE and len(data) <= budget:
        return data, kind, size, False
    if size[0] * size[1] > SCALE_PIXELS:
        return f"it is {size[0]} x {size[1]} pixels, past the {SCALE_PIXELS} pixels nexus scales"
    if scale is None:
        return "this machine has no image tool to scale it (sips, Pillow or ImageMagick)"
    side = min(FIT_SIDE, max(size))
    to = "image/jpeg" if kind == "image/jpeg" else "image/png"
    jpeg_tried = False
    for _ in range(12):
        out = scale(data, kind, side, to)
        got = sniff(out) if out else None
        out_size = extent(out, got) if got else None
        if not (got == to and out_size and out_size[0] > 0 and out_size[1] > 0 and max(out_size) <= side):
            return f"no image tool on this machine could read this {kind[6:].upper()}"
        if len(out) <= budget:
            return out, to, out_size, True
        if to == "image/png" and not jpeg_tried:
            to, jpeg_tried = "image/jpeg", True
            continue
        side = int(side * min(0.9, (budget / len(out)) ** 0.5 * 0.95))
        if side < 16:
            break
    return f"it could not be made as small as {budget} bytes"
