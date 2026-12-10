"""Tests for Codex generated image staging and Markdown block emission (codex_images + backends.codex_turn)."""

import asyncio
import base64
import json
import os
from pathlib import Path
import stat
import struct
import tempfile
from types import SimpleNamespace
import unittest

from nexus_rpc import backends
from nexus_rpc.codex_images import CodexTurnImages, MAX_GENERATED_IMAGE_BYTES

import test_driver  # helpers only (Protocol)

FIXTURES = test_driver.HERE / "fixtures"

PNG_1X1 = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aW1sAAAAASUVORK5CYII="
)
PNG_1X1_B64 = base64.b64encode(PNG_1X1).decode("ascii")
PNG_ALT_B64 = base64.b64encode(
    b"\x89PNG\r\n\x1a\n"
    + struct.pack(">I", 13) + b"IHDR" + struct.pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0)
    + b"\x00\x00\x00\x00IEND\xaeB`\x82"
).decode("ascii")
GIF_1X1 = b"GIF89a\x01\x00\x01\x00\x80\x00\x00\x00\x00\x00\xff\xff\xff!\xf9\x04\x01\x00\x00\x00\x00,\x00\x00\x00\x00\x01\x00\x01\x00\x00\x02\x02D\x01\x00;"
JPEG_1X1 = b"\xff\xd8\xff\xc0\x00\x0b\x08\x00\x01\x00\x01\x01\x01\x11\x00\xff\xd9"
WEBP_VP8X = b"RIFF\x20\x00\x00\x00WEBPVP8X" + b"\x00\x00\x00\x00" + b"\x00\x00\x00" + b"\x00\x00\x00" + b"\x00" * 8


class FakeRpc:
    def __init__(self, events):
        self.events = list(events)
        self.interrupt = None

    async def event(self):
        return self.events.pop(0)

    async def call(self, method, params):
        raise AssertionError(f"unexpected rpc.call {method}")


class FakeTurn:
    def __init__(self, cwd, account_home, keep_out=()):
        self.sid = "provider-session"
        self.cwd = str(cwd)
        self.account_home = Path(account_home)
        self.keep_out = tuple(keep_out)
        self.args = SimpleNamespace(cwd=str(cwd), account_home=Path(account_home))
        self.agents = backends.CodexAgents(self.sid)
        self.blocks = []
        self.results = {}

    async def steering(self, rpc, method, build):
        return None

    async def steered_end(self, rpc):
        return None

    def block(self, value):
        self.blocks.append(value)

    def child_agents(self, count):
        pass

    def program(self, key, running):
        pass


class CodexGeneratedImageUnit(unittest.TestCase):
    def test_recorded_fixture_replay_preserves_order_and_stages_from_codex_home(self):
        recorded = json.loads((FIXTURES / "codex-0.153.4-image-generation.json").read_text())
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            home = root / ".nexus/server/harness/codex/stella"
            codex_home = home / ".codex"
            gen_file = codex_home / "generated_images/provider-session/exec-9442eb44-65ca-4854-b481-5f13ccc84bb3.png"
            gen_file.parent.mkdir(parents=True)
            gen_file.write_bytes(PNG_1X1)
            cwd = root / "workspace"
            cwd.mkdir()

            events = []
            for method, params in recorded["notifications"]:
                p = json.loads(json.dumps(params).replace("{CODEX_HOME}", str(codex_home)))
                events.append((method, p))

            turn = FakeTurn(cwd, home)
            asyncio.run(backends.codex_turn(FakeRpc(events), turn, "t"))

            expected = str(cwd.resolve() / "incoming/generated/exec-9442eb44-65ca-4854-b481-5f13ccc84bb3.png")
            self.assertEqual(turn.blocks, [f"![a poster]({expected})", "Done."])
            staged = Path(expected)
            self.assertTrue(staged.is_file())
            self.assertEqual(staged.read_bytes(), PNG_1X1)
            st = staged.stat()
            self.assertEqual(stat.S_IMODE(st.st_mode), 0o644)
            self.assertEqual(st.st_nlink, 1)

    def test_dedupes_same_id_and_same_saved_path_within_turn(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            home = root / "acct"
            cwd = root / "work"
            cwd.mkdir()
            gen = home / ".codex/generated_images/s1/exec-1.png"
            gen.parent.mkdir(parents=True)
            gen.write_bytes(PNG_1X1)

            item1 = {"type": "imageGeneration", "id": "exec-1", "status": "completed",
                     "revisedPrompt": "poster", "result": PNG_1X1_B64, "failure": None, "savedPath": str(gen)}
            # Same id via turn/completed items, plus different id pointing at the exact same saved file.
            item_dup_path = {"type": "imageGeneration", "id": "exec-2", "status": "completed",
                             "revisedPrompt": "poster", "result": PNG_1X1_B64, "failure": None, "savedPath": str(gen)}
            events = [
                ("item/completed", {"threadId": "provider-session", "turnId": "t", "item": item1}),
                ("item/completed", {"threadId": "provider-session", "turnId": "t", "item": item1}),
                ("item/completed", {"threadId": "provider-session", "turnId": "t", "item": item_dup_path}),
                ("turn/completed", {"threadId": "provider-session",
                                    "turn": {"id": "t", "status": "completed", "items": [item1]}}),
            ]
            turn = FakeTurn(cwd, home)
            asyncio.run(backends.codex_turn(FakeRpc(events), turn, "t"))
            self.assertEqual(len(turn.blocks), 1)
            self.assertIn("exec-1.png", turn.blocks[0])

    def test_preserves_clean_cwd_file_but_stages_hidden_or_keep_out_safely(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            home = root / "acct"
            home.mkdir()
            cwd = root / "work"
            cwd.mkdir()
            direct = cwd / "outputs/exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83.png"
            direct.parent.mkdir(parents=True)
            direct.write_bytes(PNG_1X1)

            hidden = cwd / ".codex/secret.png"
            hidden.parent.mkdir(parents=True)
            hidden.write_bytes(PNG_1X1)

            kept_out = cwd / "kept-out/x.png"
            kept_out.parent.mkdir(parents=True)
            kept_out.write_bytes(PNG_1X1)

            turn = FakeTurn(cwd, home, keep_out=[cwd / "kept-out"])
            handler = CodexTurnImages(turn)
            out_direct = handler.handle({"type": "imageGeneration", "id": "i1", "status": "completed",
                                         "savedPath": str(direct), "result": "", "failure": None})
            self.assertEqual(out_direct, str(direct.resolve()))

            # Hidden file in .codex cannot be preserved directly; falls back to result and stages to incoming/generated.
            out_hidden = handler.handle({"type": "imageGeneration", "id": "i2", "status": "completed",
                                         "savedPath": str(hidden), "result": PNG_1X1_B64, "failure": None})
            self.assertEqual(out_hidden, str(cwd.resolve() / "incoming/generated/secret.png"))

            # keep_out path cannot be read from disk or preserved; with empty result it is refused.
            self.assertIsNone(handler.handle({"type": "imageGeneration", "id": "i3", "status": "completed",
                                              "savedPath": str(kept_out), "result": "", "failure": None}))

    def test_refuses_symlinks_hardlinks_outside_paths_and_malformed_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            home = root / "acct"
            home.mkdir()
            cwd = root / "work"
            cwd.mkdir()
            outside = root / "outside.png"
            outside.write_bytes(PNG_1X1)

            gen_dir = home / ".codex/generated_images/s1"
            gen_dir.mkdir(parents=True)
            sym = gen_dir / "sym.png"
            sym.symlink_to(outside)
            hard = gen_dir / "hard.png"
            os.link(outside, hard)

            turn = FakeTurn(cwd, home)
            handler = CodexTurnImages(turn)
            # Symlink, hardlink, traversal, and outside paths with no base64 result emit nothing.
            for idx, bad in enumerate((str(outside), str(sym), str(hard), str(gen_dir / "../../outside.png"))):
                self.assertIsNone(handler.handle({"type": "imageGeneration", "id": f"b{idx}", "status": "completed",
                                                  "savedPath": bad, "result": "", "failure": None}))

            # Non-image / SVG / oversize base64 / invalid status / failure != None emit nothing.
            svg_b64 = base64.b64encode(b"<svg xmlns='http://www.w3.org/2000/svg'/>").decode("ascii")
            oversize_b64 = "A" * (((MAX_GENERATED_IMAGE_BYTES + 4) // 3) * 4 + 8)
            for idx, item in enumerate((
                {"type": "imageGeneration", "id": "f1", "status": "in_progress", "result": PNG_1X1_B64, "failure": None},
                {"type": "imageGeneration", "id": "f2", "status": "failed", "result": PNG_1X1_B64, "failure": None},
                {"type": "imageGeneration", "id": "f3", "status": "completed", "result": PNG_1X1_B64,
                 "failure": {"type": "usageLimitExceeded"}},
                {"type": "imageGeneration", "id": "f4", "status": "completed", "result": svg_b64, "failure": None},
                {"type": "imageGeneration", "id": "f5", "status": "completed", "result": "not-base64!!!", "failure": None},
                {"type": "imageGeneration", "id": "f6", "status": "completed", "result": oversize_b64, "failure": None},
            )):
                self.assertIsNone(handler.handle(item), idx)
            self.assertEqual(turn.blocks, [])

            # Symlinked incoming directory inside cwd must refuse staging without writing outside cwd.
            outside_dir = root / "outside_dir"
            outside_dir.mkdir()
            (cwd / "incoming").symlink_to(outside_dir)
            self.assertIsNone(handler.handle({"type": "imageGeneration", "id": "symdir", "status": "completed",
                                              "result": PNG_1X1_B64, "failure": None}))
            self.assertEqual(list(outside_dir.iterdir()), [])

    def test_base64_formats_collision_and_alt_sanitization(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            home = root / "acct"
            home.mkdir()
            cwd = root / "work space"
            cwd.mkdir()
            turn = FakeTurn(cwd, home)
            handler = CodexTurnImages(turn)

            cases = [
                ("j1", f"data:image/jpeg;base64,{base64.b64encode(JPEG_1X1).decode('ascii')}", ".jpg"),
                ("g1", base64.b64encode(GIF_1X1).decode("ascii"), ".gif"),
                ("w1", base64.b64encode(WEBP_VP8X).decode("ascii"), ".webp"),
            ]
            for item_id, res, ext in cases:
                out = handler.handle({"type": "imageGeneration", "id": item_id, "status": "completed",
                                      "revisedPrompt": "line1\nline2 [bad] (paren) " + ("x" * 100),
                                      "result": res, "failure": None})
                self.assertIsNotNone(out)
                self.assertTrue(out.endswith(ext), out)

            # Space in cwd wraps destination in <...> for CommonMark and sanitizes alt to <= 80 chars.
            self.assertTrue(turn.blocks[0].startswith("![line1 line2 bad paren "))
            self.assertIn("](<", turn.blocks[0])
            alt_text = turn.blocks[0][2 : turn.blocks[0].index("]")]
            self.assertLessEqual(len(alt_text), 80)

            # Collision with an existing file holding different bytes preserves existing file and hashes new name.
            first = handler.handle({"type": "imageGeneration", "id": "c1", "status": "completed",
                                    "revisedPrompt": None, "result": PNG_1X1_B64, "failure": None})
            second = handler.handle({"type": "imageGeneration", "id": "c1_second", "status": "completed",
                                     "savedPath": str(home / ".codex/generated_images/s1/c1.png"),
                                     "result": PNG_ALT_B64, "failure": None})
            self.assertEqual(Path(first).name, "c1.png")
            self.assertNotEqual(first, second)
            self.assertEqual(Path(first).read_bytes(), PNG_1X1)
            self.assertEqual(Path(second).read_bytes(), base64.b64decode(PNG_ALT_B64))
            self.assertTrue(turn.blocks[-1].startswith("![Generated image]("))


class CodexGeneratedImageProtocol(unittest.TestCase):
    driver = test_driver.Protocol.driver
    read = staticmethod(test_driver.Protocol.read)
    send = staticmethod(test_driver.Protocol.send)
    reply = test_driver.Protocol.reply

    def test_driver_subprocess_emits_markdown_block_for_codex_image_generation(self):
        with self.driver("codex") as (p, home):
            codex_home = home / ".codex"
            gen = codex_home / "generated_images/provider-session/exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83.png"
            gen.parent.mkdir(parents=True)
            gen.write_bytes(PNG_1X1)
            workspace = home.parents[4] / "workspace"
            script = [
                {"method": "item/started", "params": {"threadId": "provider-session", "turnId": "t",
                    "item": {"type": "imageGeneration", "id": "exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83",
                             "status": "in_progress", "revisedPrompt": None, "result": "", "failure": None}}},
                {"method": "item/completed", "params": {"threadId": "provider-session", "turnId": "t",
                    "item": {"type": "imageGeneration", "id": "exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83",
                             "status": "completed", "revisedPrompt": "a poster", "result": PNG_1X1_B64,
                             "transparentBackground": False, "failure": None, "savedPath": str(gen)}}},
            ]
            (home / "codex-events.json").write_text(json.dumps(script))
            events = self.reply(p, 1)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            expected = str(workspace.resolve() / "incoming/generated/exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83.png")
            deltas = [e["delta"] for e in events if e["kind"] == "text"]
            self.assertIn(f"![a poster]({expected})", deltas)
            self.assertEqual(Path(expected).read_bytes(), PNG_1X1)


if __name__ == "__main__":
    unittest.main()
