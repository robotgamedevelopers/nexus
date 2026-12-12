"""Golden outputs from the db87c4c8 launcher, without running a shell or an installed command."""
import hashlib
from pathlib import Path
import unittest

import nova_steer


def digest(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


class SteeringPort(unittest.TestCase):
    def test_session_prefix_and_cache_key(self):
        # Including row order and tuple type: the installed directory name depends on both.
        self.assertEqual(digest(repr(nova_steer.STEER))[:16], "03d39eacd1dff572")
        self.assertEqual(digest(nova_steer.instructions()),
                         "a9c661fa8cb73a21eef53f9b210551e98591123b05e727cb7d340268feb49016")

    def test_every_stand_in_is_byte_identical(self):
        here = Path("/test path/λ")
        commands = sorted({command for command, _, _ in nova_steer.STEER})
        scripts = {command: nova_steer._script(command, here) for command in commands}
        self.assertEqual(digest("".join(scripts.values())),
                         "67bacbb4b0ed5918e012973f1bb88bdddfbd37d8a5e1a15a67a53a297d506856")
        self.assertIn("  who|pending|show) tool=nexus_bus_status ;;", scripts["nova-bus"])
        self.assertIn("  set) tool=nexus_reserve ;;\n  *) tool= ;;", scripts["nova-reserve"])
        self.assertIn("  *) tool=nexus_roadmap ;;\nesac", scripts["nova-roadmap"])
