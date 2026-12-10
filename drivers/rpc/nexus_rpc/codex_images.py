"""Codex generated image staging and Markdown block formatting."""

import base64
import binascii
import hashlib
import logging
import os
from pathlib import Path
import re
import secrets
import stat

MAX_GENERATED_IMAGE_BYTES = 20 * 1024 * 1024
MAX_IMAGE_SIDE = 8192
MAX_IMAGE_PIXELS = 32 * 1024 * 1024
MAX_ALT_CHARS = 80
MAX_STEM_CHARS = 96

_MIME_TO_EXT = {
    "image/png": ".png",
    "image/jpeg": ".jpg",
    "image/gif": ".gif",
    "image/webp": ".webp",
}
_COMPAT_EXTS = {
    "image/png": frozenset({".png"}),
    "image/jpeg": frozenset({".jpg", ".jpeg"}),
    "image/gif": frozenset({".gif"}),
    "image/webp": frozenset({".webp"}),
}
_DATA_URL_RE = re.compile(r"^data:image/(?:png|jpeg|jpg|gif|webp);base64,", re.IGNORECASE)
_UNSAFE_BASENAME_RE = re.compile(r"[^A-Za-z0-9._-]+")
_ALT_STRIP_RE = re.compile(r"[\x00-\x1f\x7f-\x9f\u2028\u2029\[\]()<>`]+")

_DIR_NOFOLLOW = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
_FILE_NOFOLLOW = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK


def _image_type(data):
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return "image/png"
    if data[:3] == b"\xff\xd8\xff":
        return "image/jpeg"
    if data[:6] in (b"GIF87a", b"GIF89a"):
        return "image/gif"
    if data[:4] == b"RIFF" and data[8:12] == b"WEBP":
        return "image/webp"
    return None


def _image_extent(data, kind):
    if kind == "image/png":
        return (int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big")) if data[12:16] == b"IHDR" else None
    if kind == "image/gif":
        return (int.from_bytes(data[6:8], "little"), int.from_bytes(data[8:10], "little")) if len(data) >= 10 else None
    if kind == "image/webp":
        if len(data) < 30:
            return None
        chunk = data[12:16]
        if chunk == b"VP8X":
            return int.from_bytes(data[24:27], "little") + 1, int.from_bytes(data[27:30], "little") + 1
        if chunk == b"VP8 ":
            return int.from_bytes(data[26:28], "little") & 0x3FFF, int.from_bytes(data[28:30], "little") & 0x3FFF
        if chunk == b"VP8L" and data[20] == 0x2F:
            bits = int.from_bytes(data[21:25], "little")
            return (bits & 0x3FFF) + 1, ((bits >> 14) & 0x3FFF) + 1
        return None
    at = 2
    while at + 4 <= len(data):
        if data[at] != 0xFF:
            return None
        marker = data[at + 1]
        if marker == 0xFF:
            at += 1
            continue
        if marker in (0xD8, 0x01) or 0xD0 <= marker <= 0xD7:
            at += 2
            continue
        if marker in (0xD9, 0xDA):
            return None
        length = int.from_bytes(data[at + 2 : at + 4], "big")
        if length < 2:
            return None
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):
            return (int.from_bytes(data[at + 7 : at + 9], "big"), int.from_bytes(data[at + 5 : at + 7], "big")) \
                if at + 9 <= len(data) else None
        at += 2 + length
    return None


def _valid_image(data):
    if not data or len(data) > MAX_GENERATED_IMAGE_BYTES:
        return None
    kind = _image_type(data)
    if kind is None:
        return None
    size = _image_extent(data, kind)
    if not size or size[0] <= 0 or size[1] <= 0:
        return None
    if max(size) > MAX_IMAGE_SIDE or size[0] * size[1] > MAX_IMAGE_PIXELS:
        return None
    return kind


def _read_regular_nofollow(base_dir, rel_parts):
    if not rel_parts:
        return None
    fd = os.open(base_dir, os.O_RDONLY | os.O_DIRECTORY)
    try:
        for part in rel_parts[:-1]:
            nxt = os.open(part, _DIR_NOFOLLOW, dir_fd=fd)
            os.close(fd)
            fd = nxt
        leaf_fd = os.open(rel_parts[-1], _FILE_NOFOLLOW, dir_fd=fd)
    finally:
        os.close(fd)
    try:
        with os.fdopen(leaf_fd, "rb", closefd=True) as stream:
            st = os.fstat(stream.fileno())
            if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1 or not (0 < st.st_size <= MAX_GENERATED_IMAGE_BYTES):
                return None
            data = stream.read(MAX_GENERATED_IMAGE_BYTES + 1)
            if len(data) != st.st_size or len(data) > MAX_GENERATED_IMAGE_BYTES:
                return None
            return data
    except OSError:
        return None


def _under_any(target, dirs):
    for d in dirs:
        try:
            d_real = Path(d).resolve(strict=True)
            if target == d_real or target.is_relative_to(d_real):
                return True
        except (OSError, ValueError):
            continue
    return False


def _read_saved_image(saved_path, home_dir, cwd_dir, keep_out=()):
    if not isinstance(saved_path, str) or not saved_path or "\x00" in saved_path or not os.path.isabs(saved_path):
        return None, None, False
    raw_parts = Path(saved_path).parts
    if any(p in ("", ".", "..") for p in raw_parts[1:]):
        return None, None, False
    try:
        resolved_target = Path(saved_path).resolve(strict=True)
    except OSError:
        return None, None, False

    if keep_out and _under_any(resolved_target, keep_out):
        return None, None, False

    candidates = [(cwd_dir, True)]
    if home_dir is not None:
        candidates.append((home_dir / ".codex" / "generated_images", False))
        candidates.append((home_dir / "generated_images", False))

    for base, is_cwd in candidates:
        try:
            base_real = base.resolve(strict=True)
            rel = resolved_target.relative_to(base_real)
        except (OSError, ValueError):
            continue
        if not rel.parts:
            continue
        try:
            data = _read_regular_nofollow(base_real, rel.parts)
        except OSError:
            continue
        if data is not None:
            preserve = is_cwd and not any(part.startswith(".") for part in rel.parts)
            return data, str(resolved_target), preserve
    return None, None, False


def _decode_result(result_text):
    if not isinstance(result_text, str):
        return None
    payload = result_text.strip()
    if not payload:
        return None
    m = _DATA_URL_RE.match(payload)
    if m:
        payload = payload[m.end() :]
    elif payload.lower().startswith("data:"):
        return None
    compact = "".join(payload.split())
    if not compact or len(compact) > ((MAX_GENERATED_IMAGE_BYTES + 2) // 3) * 4 + 4:
        return None
    try:
        data = base64.b64decode(compact, validate=True)
    except (binascii.Error, ValueError):
        return None
    return data if 0 < len(data) <= MAX_GENERATED_IMAGE_BYTES else None


def _safe_basename(candidate, kind):
    ext = _MIME_TO_EXT[kind]
    raw = Path(candidate).name if isinstance(candidate, str) and candidate else ""
    cleaned = _UNSAFE_BASENAME_RE.sub("-", raw).lstrip("._-")
    if not cleaned:
        return f"generated{ext}"
    p = Path(cleaned)
    cur_ext = p.suffix.lower()
    if cur_ext in _COMPAT_EXTS[kind]:
        stem = p.stem.strip("._-") or "generated"
        return f"{stem[:MAX_STEM_CHARS]}{cur_ext}"
    stem = cleaned.strip("._-") or "generated"
    return f"{stem[:MAX_STEM_CHARS]}{ext}"


def _open_or_mkdir_nofollow(parent_fd, name):
    try:
        os.mkdir(name, 0o755, dir_fd=parent_fd)
    except FileExistsError:
        pass
    return os.open(name, _DIR_NOFOLLOW, dir_fd=parent_fd)


def _read_exact_existing(dir_fd, name, expected_bytes):
    try:
        fd = os.open(name, _FILE_NOFOLLOW, dir_fd=dir_fd)
    except FileNotFoundError:
        return False, False
    except OSError:
        return True, False
    try:
        with os.fdopen(fd, "rb", closefd=True) as stream:
            st = os.fstat(stream.fileno())
            if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1 or st.st_size != len(expected_bytes):
                return True, False
            return True, stream.read(len(expected_bytes) + 1) == expected_bytes
    except OSError:
        return True, False


def _stage_into_generated(cwd_dir, candidate_name, kind, data):
    cwd_real = cwd_dir.resolve(strict=True)
    base_name = _safe_basename(candidate_name, kind)
    cwd_fd = os.open(cwd_real, os.O_RDONLY | os.O_DIRECTORY)
    incoming_fd = -1
    gen_fd = -1
    try:
        incoming_fd = _open_or_mkdir_nofollow(cwd_fd, "incoming")
        gen_fd = _open_or_mkdir_nofollow(incoming_fd, "generated")
        final_name = base_name
        exists, same = _read_exact_existing(gen_fd, final_name, data)
        if exists and same:
            return str(cwd_real / "incoming" / "generated" / final_name)
        if exists:
            p = Path(base_name)
            digest = hashlib.sha256(data).hexdigest()[:12]
            final_name = f"{p.stem[:MAX_STEM_CHARS - 13]}-{digest}{p.suffix}"
            exists2, same2 = _read_exact_existing(gen_fd, final_name, data)
            if exists2 and same2:
                return str(cwd_real / "incoming" / "generated" / final_name)
            if exists2:
                final_name = f"{p.stem[:MAX_STEM_CHARS - 20]}-{digest}-{secrets.token_hex(3)}{p.suffix}"

        tmp_name = f".tmp.{os.getpid()}.{secrets.token_hex(6)}"
        tmp_fd = os.open(tmp_name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o644, dir_fd=gen_fd)
        try:
            view = memoryview(data)
            written = 0
            while written < len(data):
                n = os.write(tmp_fd, view[written:])
                if n <= 0:
                    raise OSError("short write staging generated image")
                written += n
            os.fchmod(tmp_fd, 0o644)
            os.fsync(tmp_fd)
        except Exception:
            os.close(tmp_fd)
            try:
                os.unlink(tmp_name, dir_fd=gen_fd)
            except OSError:
                pass
            raise
        os.close(tmp_fd)
        try:
            os.replace(tmp_name, final_name, src_dir_fd=gen_fd, dst_dir_fd=gen_fd)
        except Exception:
            try:
                os.unlink(tmp_name, dir_fd=gen_fd)
            except OSError:
                pass
            raise
        os.fsync(gen_fd)
        return str(cwd_real / "incoming" / "generated" / final_name)
    finally:
        if gen_fd >= 0:
            os.close(gen_fd)
        if incoming_fd >= 0:
            os.close(incoming_fd)
        os.close(cwd_fd)


def sanitize_alt(revised_prompt):
    if not isinstance(revised_prompt, str):
        return "Generated image"
    cleaned = " ".join(_ALT_STRIP_RE.sub(" ", revised_prompt).split())
    if not cleaned:
        return "Generated image"
    return cleaned if len(cleaned) <= MAX_ALT_CHARS else cleaned[: MAX_ALT_CHARS - 1].rstrip() + "\u2026"


def format_markdown(alt, abs_path):
    if "<" not in abs_path and ">" not in abs_path and any(ch.isspace() or ch in "()" for ch in abs_path):
        return f"![{alt}](<{abs_path}>)"
    return f"![{alt}]({abs_path})"


def _turn_cwd(turn):
    cwd = getattr(turn, "cwd", None)
    if not cwd and hasattr(turn, "args"):
        cwd = getattr(turn.args, "cwd", None)
    return Path(cwd) if cwd else None


def _turn_home(turn):
    home = getattr(turn, "account_home", None) or getattr(turn, "home", None)
    if not home and hasattr(turn, "args"):
        home = getattr(turn.args, "account_home", None)
    return Path(home) if home else None


class CodexTurnImages:
    """Stages completed Codex imageGeneration items once per turn and emits Markdown image blocks."""

    def __init__(self, turn):
        self.turn = turn
        self.seen_ids = set()
        self.seen_paths = set()

    def handle(self, item):
        if not isinstance(item, dict) or item.get("type") != "imageGeneration":
            return None
        if item.get("status") != "completed" or item.get("failure") is not None:
            return None
        item_id = item.get("id")
        if isinstance(item_id, str) and item_id:
            if item_id in self.seen_ids:
                return None
            self.seen_ids.add(item_id)

        cwd_dir = _turn_cwd(self.turn)
        if cwd_dir is None:
            return None
        home_dir = _turn_home(self.turn)

        keep_out = getattr(self.turn, "keep_out", ()) or ()
        saved_path = item.get("savedPath")
        data, resolved_src, preserve_in_cwd = _read_saved_image(saved_path, home_dir, cwd_dir, keep_out=keep_out)
        if resolved_src is not None and resolved_src in self.seen_paths:
            return None
        if data is None:
            data = _decode_result(item.get("result"))
        if data is None:
            return None

        kind = _valid_image(data)
        if kind is None:
            return None
        if resolved_src is not None:
            self.seen_paths.add(resolved_src)

        if preserve_in_cwd and resolved_src is not None and not any(ch in resolved_src for ch in "\x00\r\n<>"):
            staged = resolved_src
        else:
            candidate = Path(saved_path).name if isinstance(saved_path, str) and saved_path else (item_id or "generated")
            try:
                staged = _stage_into_generated(cwd_dir, candidate, kind, data)
            except OSError as exc:
                logging.warning("codex image staging failed for %s: %s", candidate, exc)
                return None

        md = format_markdown(sanitize_alt(item.get("revisedPrompt")), staged)
        self.turn.block(md)
        return staged
