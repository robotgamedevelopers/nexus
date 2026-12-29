"""The wall's floor is one list, wall_floor.txt: every layer's copy (src/policy/wall_floor.h, tools/nova and
tools/sandbox floor_gen.go, wall_floor.py here and in drivers/rpc, drivers/claude/src/wall-floor.ts) is what
wall_floor_gen.py writes from it, and the ones named in the review that found the floor short are in it."""
from pathlib import Path
import subprocess
import sys
import unittest

import wall_floor

HERE = Path(__file__).resolve().parent


class OneFloor(unittest.TestCase):
    def test_every_copy_is_generated_from_the_one_list(self):
        run = subprocess.run([sys.executable, "-I", str(HERE / "wall_floor_gen.py"), "--check"],
                             capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_the_list_holds_the_logins_and_stores(self):
        for place in (".ssh", ".nexus", ".nexus-v2", ".nexus-vault-wrap", ".nexus-v2-vault-wrap", ".config/nova-bus", ".config/nova-secrets", "Library/Keychains", ".config/gh",
                      ".git-credentials", ".netrc", ".aws", ".docker", ".kube", ".gnupg", ".codex", ".claude",
                      ".gemini", ".grok", ".config/sops", ".local/share/nova", ".config/muse"):
            self.assertIn(place, wall_floor.FLOOR)


if __name__ == "__main__":
    unittest.main()
