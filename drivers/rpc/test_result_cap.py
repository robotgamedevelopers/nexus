"""How every nexus_* tool's answer is given (nexus_rpc/result_cap.py; docs/policy.md, "A tool answer too large for one
turn"): an answer that fits is unchanged; a larger one is its head, the path of a file in the AI's work dir holding the
whole, and how to read it; the driver keeps its newest files only; a file that cannot be written is said, never
silent. Files only inside this test's own temporary tree: no clock, no sockets, no network."""
import os
import stat
import tempfile
import unittest
from pathlib import Path

from nexus_rpc import result_cap
from nexus_rpc.result_cap import (CAP, DEFAULT_LIMITS, GENERAL_HINT, NARROWING_HINTS, SPILL_PREFIX, Spill, cap,
                                  limits_from, notice, spilled_notice, utf8_prefix)


def text(t):
    return {"content": [{"type": "text", "text": t}]}


def size(t):
    return len(t.encode())


def counter():
    n = iter(range(1000))
    return lambda: f"t{next(n)}"


class Case(unittest.TestCase):
    def setUp(self):
        self._tree = tempfile.TemporaryDirectory(dir=os.getcwd(), prefix=".result-cap-test-")
        self.work = Path(self._tree.name).resolve()
        self.suffix = counter()

    def tearDown(self):
        for folder in self.work.iterdir():
            folder.chmod(0o700)
        self._tree.cleanup()

    def spill(self, **limits):
        return Spill(self.work, {**DEFAULT_LIMITS, **limits}, suffix=self.suffix, say=self.said.append)

    said = []


class Limits(Case):
    def test_the_defaults_are_the_servers(self):
        # src/policy/limits.h ServerLimits tool_*: 64 KiB answers, 8 KiB heads, 64 MiB files, 32 kept.
        self.assertEqual(DEFAULT_LIMITS, {"answer": 65536, "head": 8192, "file": 67108864, "keep": 32})
        self.assertEqual(CAP, 65536)
        self.assertEqual(limits_from(None), DEFAULT_LIMITS)

    def test_the_servers_line_is_read(self):
        self.assertEqual(limits_from("answer=4096,head=512,file=65536,keep=2"),
                         {"answer": 4096, "head": 512, "file": 65536, "keep": 2})

    def test_a_line_that_cannot_be_read_is_said_and_the_defaults_used(self):
        for bad in ("answer=x", "nope=1", "answer=100,head=200", "keep=0", "answer"):
            said = []
            self.assertEqual(limits_from(bad, said.append), DEFAULT_LIMITS, bad)
            self.assertEqual(len(said), 1, bad)
            self.assertIn("NEXUS_TOOL_ANSWER", said[0])


class Answers(Case):
    def test_an_answer_under_or_at_the_limit_is_unchanged_and_nothing_is_written(self):
        spill = self.spill()
        for t in ("", "ok", "x" * CAP):
            result = {"isError": False, **text(t)}
            self.assertIs(cap("nexus_sprint", result, spill), result)
        for odd in (None, {"content": "x"}, {}):
            self.assertIs(cap("nexus_sprint", odd, spill), odd)
        self.assertEqual(list(self.work.iterdir()), [])

    def test_a_large_answer_is_its_head_and_the_path_of_the_whole_in_the_work_dir(self):
        full = "".join(f"line {i}\n" for i in range(200000))
        spill = self.spill()
        out = cap("nexus_sprint", {"isError": False, **text(full)}, spill)
        path = self.work / f"{SPILL_PREFIX}t0" / "1-nexus_sprint.txt"
        self.assertEqual(path.read_text(), full, "the file holds the whole answer")
        got = out["content"][0]["text"]
        end = spilled_notice("nexus_sprint", size(full), 8192, str(path), DEFAULT_LIMITS["file"])
        self.assertEqual(got, full[:8192] + end)
        self.assertEqual(end, f"\n\n[Output too large for one answer: {size(full)} bytes, of which the first 8192 are "
                              f"above. The whole output is in {path}. Read it with your file-reading tool, or in your "
                              f"shell with sed -n '1,200p' '{path}' or grep. {NARROWING_HINTS['nexus_sprint']}]")
        self.assertLessEqual(size(got), CAP)
        self.assertFalse(out["isError"])
        # Private to the login, and never shown by git.
        self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(path.parent.stat().st_mode), 0o700)
        self.assertEqual((path.parent / ".gitignore").read_text(), "*\n")

    def test_the_file_holds_at_most_its_limit_and_says_so(self):
        full = "z" * 300000
        out = cap("nexus_cairn", text(full), self.spill(file=100000))
        path = self.work / f"{SPILL_PREFIX}t0" / "1-nexus_cairn.txt"
        self.assertEqual(path.read_text(), "z" * 100000)
        self.assertIn(f"The whole output is in {path} (its first 100000 bytes: the file holds no more).",
                      out["content"][0]["text"])

    def test_the_driver_keeps_its_newest_files_only(self):
        spill = self.spill(keep=2)
        for _ in range(4):
            cap("nexus_fleet", text("q" * (CAP + 1)), spill)
        folder = self.work / f"{SPILL_PREFIX}t0"
        self.assertEqual(sorted(p.name for p in folder.iterdir()), [".gitignore", "3-nexus_fleet.txt",
                                                                    "4-nexus_fleet.txt"])

    def test_a_folder_housekeeping_took_is_made_again(self):
        spill = self.spill()
        cap("nexus_fleet", text("q" * (CAP + 1)), spill)
        first = self.work / f"{SPILL_PREFIX}t0"
        for p in first.iterdir():
            p.unlink()
        first.rmdir()
        out = cap("nexus_fleet", text("r" * (CAP + 1)), spill)
        second = self.work / f"{SPILL_PREFIX}t1" / "2-nexus_fleet.txt"
        self.assertEqual(second.read_text(), "r" * (CAP + 1))
        self.assertIn(str(second), out["content"][0]["text"])

    def test_a_file_that_cannot_be_written_is_said_and_the_answer_cut_as_before(self):
        os.chmod(self.work, 0o500)
        try:
            full = "a" * (1024 * 1024)
            out = cap("nexus_sprint", {"isError": False, **text(full)}, self.spill())
        finally:
            os.chmod(self.work, 0o700)
        got = out["content"][0]["text"]
        self.assertEqual(size(got), CAP)
        self.assertIn("The whole output could not be kept in a file for you: PermissionError", got)
        self.assertTrue(got.startswith("a" * 1000))
        # No work dir at all: said too.
        got = cap("nexus_sprint", text(full))["content"][0]["text"]
        end = notice("nexus_sprint", size(full), "this driver has no work dir to keep it in")
        self.assertEqual(got, "a" * (CAP - size(end)) + end)
        self.assertIn("no work dir", cap("nexus_sprint", text(full), Spill(""))["content"][0]["text"])

    def test_each_tool_has_its_hint_and_any_other_the_general_one(self):
        self.assertTrue(notice("nexus_registry", 9, "w").endswith(f" {NARROWING_HINTS['nexus_registry']}]"))
        self.assertTrue(spilled_notice("nexus_fleet", 9, 1, "/p", 5).endswith(f" {GENERAL_HINT}]"))

    def test_multibyte_text_is_cut_between_characters(self):
        for ch in ("é", "€", "😀"):  # two, three and four bytes
            for shift in range(4):
                full = "x" * shift + ch * CAP
                spill = self.spill()
                got = cap("nexus_cairn", text(full), spill)["content"][0]["text"]
                self.assertLessEqual(size(got), CAP, (ch, shift))
                self.assertNotIn("�", got)
                self.assertEqual(Path(spill.files[0]).read_text(), full)
        self.assertEqual(utf8_prefix("a€b", 2), "a")
        self.assertEqual(utf8_prefix("a€b", 4), "a€")
        self.assertEqual(utf8_prefix("a€b", 0), "")

    def test_text_parts_share_the_head_the_file_holds_them_all_and_other_parts_are_kept(self):
        image = {"type": "image", "data": "AAAA", "mimeType": "image/png"}
        half = "b" * 40000
        spill = self.spill()
        out = cap("nexus_tools", {"content": [{"type": "text", "text": half}, image, {"type": "text", "text": half},
                                              {"type": "text", "text": "tail"}]}, spill)
        self.assertEqual(len(out["content"]), 2)
        self.assertEqual(out["content"][1], image)
        self.assertTrue(out["content"][0]["text"].startswith("b" * 8192 + "\n\n[Output too large"))
        self.assertEqual(Path(spill.files[0]).read_text(), f"{half}\n{half}\ntail")

    def test_the_claude_driver_holds_the_same_limits_and_words(self):
        # The twin (drivers/claude/src/result-cap.ts) states the same numbers and words.
        twin = (Path(__file__).resolve().parent.parent / "claude/src/result-cap.ts").read_text()
        for line in ("answer: 64 * 1024", "head: 8 * 1024", "file: 64 * 1024 * 1024", "keep: 32",
                     f"'{SPILL_PREFIX}'", "'NEXUS_TOOL_ANSWER'", "Output too large for one answer",
                     "The whole output could not be kept in a file for you", "Read it with your file-reading tool",
                     "the file holds no more"):
            self.assertIn(line, twin)
        for hint in (*NARROWING_HINTS.values(), GENERAL_HINT):
            words = hint.replace("'", "\\'").split()
            self.assertTrue(all(w in twin for w in words), hint)
        self.assertEqual(result_cap.SPILL_PREFIX, ".nexus-spill-")
        # The server's housekeeping knows the folder by the same name.
        house = (Path(__file__).resolve().parent.parent.parent / "src/server/housekeeping.h").read_text()
        self.assertIn(f'kSpillPrefix = "{SPILL_PREFIX}"', house)


if __name__ == "__main__":
    unittest.main()
