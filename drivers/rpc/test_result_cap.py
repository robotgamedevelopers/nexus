"""The size guard on every nexus_* tool's result (nexus_rpc/result_cap.py): a result that fits is unchanged; one past
the cap is cut on a character boundary and ends with the notice that names the full size and how to get the rest."""
import unittest

from nexus_rpc import result_cap
from nexus_rpc.result_cap import CAP, GENERAL_HINT, NARROWING_HINTS, cap, notice, utf8_prefix


def text(t):
    return {"content": [{"type": "text", "text": t}]}


def size(t):
    return len(t.encode())


class ResultCap(unittest.TestCase):
    def test_the_cap_is_64_kib_the_same_as_the_claude_drivers(self):
        self.assertEqual(CAP, 65536)

    def test_a_result_under_or_at_the_cap_is_unchanged(self):
        for t in ("", "ok", "x" * CAP):
            result = {"isError": False, **text(t)}
            self.assertIs(cap("nexus_sprint", result), result)
        for odd in (None, {"content": "x"}, {}):
            self.assertIs(cap("nexus_sprint", odd), odd)

    def test_a_result_over_the_cap_has_the_exact_notice_and_full_size(self):
        full = "a" * (1024 * 1024)
        out = cap("nexus_sprint", {"isError": False, **text(full)})
        end = notice("nexus_sprint", 1024 * 1024)
        self.assertEqual(end, "\n\n[Result truncated: the full result is 1048576 bytes; only its start is shown, 64 KiB "
                              "with this note. Name one record: action show with args [<name>]; for the queue, action "
                              "queue with args [\"--state\", <state>] or [\"--json\"] (nova-sprint help show, help queue).]")
        got = out["content"][0]["text"]
        self.assertEqual(size(got), CAP)
        self.assertEqual(got, "a" * (CAP - size(end)) + end)
        self.assertFalse(out["isError"])

    def test_each_tool_has_its_hint_and_any_other_the_general_one(self):
        self.assertTrue(notice("nexus_registry", 9).endswith(f" {NARROWING_HINTS['nexus_registry']}]"))
        self.assertTrue(notice("nexus_fleet", 9).endswith(f" {GENERAL_HINT}]"))

    def test_multibyte_text_is_cut_between_characters(self):
        for ch in ("é", "€", "😀"):  # two, three and four bytes
            for shift in range(4):
                full = "x" * shift + ch * CAP
                got = cap("nexus_cairn", text(full))["content"][0]["text"]
                self.assertLessEqual(size(got), CAP, (ch, shift))
                self.assertNotIn("�", got)
                self.assertTrue(got.endswith(notice("nexus_cairn", size(full))))
                body = got[:-len(notice("nexus_cairn", size(full)))]
                self.assertEqual(body.strip("x"), ch * (len(body) - shift), (ch, shift))
        self.assertEqual(utf8_prefix("a€b", 2), "a")
        self.assertEqual(utf8_prefix("a€b", 4), "a€")
        self.assertEqual(utf8_prefix("a€b", 0), "")

    def test_text_parts_share_the_cap_and_other_parts_are_kept(self):
        image = {"type": "image", "data": "AAAA", "mimeType": "image/png"}
        half = "b" * 40000
        out = cap("nexus_tools", {"content": [{"type": "text", "text": half}, image, {"type": "text", "text": half},
                                              {"type": "text", "text": "tail"}]})
        self.assertEqual(len(out["content"]), 3)
        self.assertEqual(out["content"][1], image)
        texts = [p["text"] for p in out["content"] if p["type"] == "text"]
        self.assertEqual(texts[0], half)
        self.assertEqual(sum(size(t) for t in texts), CAP)
        self.assertTrue(texts[1].endswith(notice("nexus_tools", 80004)))

    def test_the_claude_driver_holds_the_same_cap_and_notice(self):
        # The twin (drivers/claude/src/result-cap.ts) states the same numbers and words.
        from pathlib import Path
        twin = (Path(__file__).resolve().parent.parent / "claude/src/result-cap.ts").read_text()
        self.assertIn("export const kToolResultCap = 64 * 1024;", twin)
        self.assertIn("only its start is shown", twin)
        for hint in (*NARROWING_HINTS.values(), GENERAL_HINT):
            words = hint.replace("'", "\\'").split()
            self.assertTrue(all(w in twin for w in words), hint)
        self.assertEqual(result_cap.CAP, CAP)


if __name__ == "__main__":
    unittest.main()
