"""Desktop pictures, using the v1.0.80 Claude images.test.ts screenshot dimensions."""

import base64
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib


def chunk(kind, payload):
    return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))


def screenshot(width, height, rgb):
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    rows = (b"\0" + rgb * width) * height
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def verify(state, seat, seed, expected):
    token = f"SCREEN_{seat}_{seed}_END"
    frames = [line for line in (state / (seat + ".io")).read_text().splitlines() if token in line]
    assert len(frames) == 1, (seat, "prompt count", len(frames))
    frame = frames[0]
    assert ("SCREEN_codex" if seat == "claude" else "SCREEN_claude") not in frame
    packet = json.loads(frame[frame.index("{"):])
    parts = packet["message"]["content"] if seat == "claude" else packet["params"]["input"]
    if seed == 304:
        assert "incoming/" not in frame and "iVBOR" not in frame and "scaled" not in frame
        return
    assert isinstance(parts, list), (seat, "missing image block")
    images = [part for part in parts if part["type"] == "image"]
    assert len(images) == 1, (seat, "image count", len(images))
    if seat == "claude":
        source = images[0]["source"]
        assert source["media_type"] == "image/png"
        payload = source["data"]
    else:
        prefix, payload = images[0]["url"].split(",", 1)
        assert prefix == "data:image/png;base64"
    data = base64.b64decode(payload, validate=True)
    assert data.startswith(b"\x89PNG\r\n\x1a\n") and data.endswith(chunk(b"IEND", b""))
    width, height = struct.unpack_from(">II", data, 16)
    print(seat, width, height, len(data), flush=True)
    assert (width, height) == expected and len(data) <= 3932160
    if seed == 306:
        assert data == (state / (seat + ".png")).read_bytes() and "attached scaled" not in frame
    else:
        # The dimensions in the AI's copy must agree with what the prompt tells it.
        assert f"attached scaled to {width} x {height}" in frame and "the file is the original" in frame


def run(binary, repo, seed):
    with tempfile.TemporaryDirectory(prefix="picture-day-") as tmp:
        state = Path(tmp, "state")
        state.mkdir()
        small = seed == 306
        size = (2000, 40) if small else (3292, 1176)
        (state / "claude.png").write_bytes(screenshot(*size, b"\xff\x10\x10"))
        if seed == 303:
            (state / "codex.png").write_bytes(screenshot(1176, 3292, b"\x10\x10\xff"))
        env = dict(os.environ, HOME=tmp, TMPDIR=tmp, XDG_CONFIG_HOME=str(state / "config"))
        subprocess.run([binary, repo, state, str(seed), "first"], env=env, cwd=tmp, check=True)
        if seed == 303:
            verify(state, "codex", seed, (714, 2000))
        verify(state, "claude", seed, size if small else (2000, 714))


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), int(sys.argv[3]))
