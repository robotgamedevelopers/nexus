"""Why an AI's start is refused when the nova-config registry or a home's git cannot be read (ai_identity.
registry_refusal, output, redacted): the cause is named, and no credential a command printed is repeated. The registry
is a stand-in program; no network, no database and no clock."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import ai_identity
from ai_identity import output, redacted, registry_items

# As nova-config prints them.
HINT = "; check NOVA_PG_DSN or run: PGPASSWORD=\"$NOVA_PG_PASSWORD\" psql \"$NOVA_PG_DSN\" -c 'select 1'"
REFUSED = "nova-config friend show: cannot reach postgres at 127.0.0.1:5432 (NOVA_PG_DSN): connection refused" + HINT
NO_HOST = "nova-config friend show: cannot reach postgres at store.example:5432 (--pg): no such host" + HINT
LOGIN = "nova-config friend show: postgres refused the login for nova_read: check NOVA_PG_PASSWORD; run: psql"
STARTED = "the nova-config registry at 127.0.0.1:5432 refused the connection: start PostgreSQL"


class RegistryRefusal(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.registry = self.root / "nova-config"

    def says(self, stderr, status=2):
        self.registry.write_text(f"#!{sys.executable}\nimport sys\nsys.stderr.write({stderr!r})\nsys.exit({status})\n")
        self.registry.chmod(0o700)

    def refusal(self, stderr):
        self.says(stderr)
        with self.assertRaises(ValueError) as caught:
            registry_items({"nova_config": [str(self.registry)]}, "show", "review")
        return str(caught.exception)

    def test_a_database_that_is_down_is_named_with_what_mends_it(self):
        self.assertEqual(self.refusal(REFUSED + "\n"), STARTED)

    def test_another_reason_it_cannot_be_reached_is_named(self):
        self.assertEqual(self.refusal(NO_HOST), "the nova-config registry at store.example:5432 cannot be reached "
                         "(no such host): check that its machine is up and PostgreSQL runs there")

    def test_a_refused_login_names_the_role(self):
        self.assertEqual(self.refusal(LOGIN), "the nova-config registry refused the login of nova_read: check the "
                         "password nova-config is given")

    def test_any_other_failure_keeps_its_first_line_redacted(self):
        said = self.refusal("\nnova-config: bad store postgres://me:hunter2@db:5432/nova password=hunter2\nsecond line\n")
        self.assertEqual(said, "nova-config could not read the AI registry: nova-config: bad store "
                         "postgres://[redacted]@db:5432/nova password=[redacted]")
        self.assertEqual(self.refusal(""), "nova-config could not read the AI registry")

    def test_a_command_that_does_not_answer_is_said_without_its_arguments(self):
        with mock.patch.object(ai_identity.subprocess, "run", side_effect=subprocess.TimeoutExpired(["x"], 10)):
            with self.assertRaises(ValueError) as caught:
                registry_items({"nova_config": ["/bin/nova-config", "--pg", "postgres://me:hunter2@db/nova"]}, "list")
        self.assertEqual(str(caught.exception), "nova-config did not answer within 10 s")

    def test_git_says_why_too(self):
        with self.assertRaisesRegex(ValueError, "^git could not read the configured AI definition or home revision: "
                                    "fatal: "):
            output(["git", "-C", str(self.root / "gone"), "rev-parse", "HEAD"])

    def test_the_launcher_gives_the_cause_to_the_server(self):
        self.says(REFUSED)
        (self.root / "policy.star").write_text("def driver_start(context, config):\n    return {}\n")
        (self.root / "config.json").write_text("{}")
        (self.root / "identities.json").write_text(json.dumps({"nova_config": [str(self.registry)]}))
        run = subprocess.run([sys.executable, "-I", "-m", "nexus_policy", "ai-driver", str(self.root), "review", "codex",
                              sys.executable, "driver.py", "--cwd", str(self.root)], text=True, capture_output=True)
        self.assertNotEqual(run.returncode, 0)
        error = json.loads(run.stdout.splitlines()[-1])
        self.assertEqual((error["kind"], error["cause"]), ("error", "nexus driver policy: " + STARTED))


class Redacted(unittest.TestCase):
    def test_no_credential_is_repeated(self):
        for text in ("postgres://me:hunter2@db/nova", "postgres://me:hun/ter2@db/nova", "postgres://me:hu@nter2@db/nova",
                     "NOVA_PG_PASSWORD=hunter2", "password: hunter2", "password='hunter2 more'", "api_key=hunter2",
                     "token hunter2hunter2hunter2hunter2", "PGPASSWORD=\"a hunter2\" psql"):
            with self.subTest(text=text):
                self.assertNotRegex(redacted(text), "hun|ter2")

    def test_a_path_and_a_plain_reason_stay_readable(self):
        text = "fatal: cannot change to '/srv/homes/review/checkout': No such file or directory"
        self.assertEqual(redacted(text), text)
        self.assertEqual(len(redacted("word " * 200)), 200)


if __name__ == "__main__":
    unittest.main()
