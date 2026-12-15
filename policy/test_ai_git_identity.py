"""Each AI's own git identity (ai_identity.git_identity, check_git_identity; docs/accounts.md, "An AI's git identity"):
the registry row's startup.git_name and startup.git_email, or <Name> <name@robotgamedevelopers.ai>; refused when the
address is malformed, another AI's, or a person's the commit guard names. The launcher gives the four GIT_AUTHOR_* and
GIT_COMMITTER_* variables to every harness's driver. No network and no clock: the registry is a stand-in program, the
guard's rules files are written in the test's own home."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from ai_identity import check_git_identity, git_identity, guarded_people

HARNESSES = ("claude", "codex", "grok", "muse", "antigravity")


def row(name, **startup):
    return {"kind": "friend", "fields": {"name": name, "harness": "claude", "enabled": True, "startup": startup}}


class GitIdentity(unittest.TestCase):
    def test_default_is_the_capitalised_name_at_the_default_domain(self):
        self.assertEqual(git_identity("rowan", {}), ("Rowan", "rowan@robotgamedevelopers.ai"))
        self.assertEqual(git_identity("johnny", None), ("Johnny", "johnny@robotgamedevelopers.ai"))
        self.assertEqual(git_identity("a-1", {"home": "/x"}), ("A-1", "a-1@robotgamedevelopers.ai"))

    def test_startup_overrides_either_part(self):
        self.assertEqual(git_identity("rowan", {"git_name": "Rowan", "git_email": "rowan@example.net"}),
                         ("Rowan", "rowan@example.net"))
        self.assertEqual(git_identity("emma", {"git_email": "emma@example.org"}), ("Emma", "emma@example.org"))
        self.assertEqual(git_identity("emma", {"git_name": "Emma Bot"}), ("Emma Bot", "emma@robotgamedevelopers.ai"))

    def test_a_malformed_address_or_name_is_refused_naming_it(self):
        for email in ("", "rowan", "rowan@", "@example.net", "rowan@localhost", "Rowan <rowan@x.com>",
                      "rowan @x.com", "rowan@x..com", ".rowan@x.com", "rowan.@x.com", "rowan@-x.com", "a\n@x.com",
                      "rowan@x.com\n", 7, None, "a" * 250 + "@x.com"):
            with self.subTest(email=email), self.assertRaisesRegex(ValueError, "rowan: startup.git_email"):
                git_identity("rowan", {"git_email": email})
        for name in ("", " ", " Rowan", "Rowan ", "Ro<wan", "Ro>wan", "Row\nan", "Row\tan", "R" * 129, 3, None):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "rowan: startup.git_name"):
                git_identity("rowan", {"git_name": name})

    def test_an_address_another_ai_has_is_refused_whatever_its_case(self):
        rows = [row("rowan", git_email="Rowan@example.net"), row("emma")]
        with self.assertRaisesRegex(ValueError, "rowan@example.net is also rowan's"):
            check_git_identity({}, "stella", {"git_email": "rowan@example.net"}, rows=rows, guarded=set())
        with self.assertRaisesRegex(ValueError, "is also emma's"):
            check_git_identity({}, "stella", {"git_email": "emma@robotgamedevelopers.ai"}, rows=rows, guarded=set())
        # A disabled AI keeps its address: it is still its commits' author.
        rows[1]["fields"]["enabled"] = False
        with self.assertRaisesRegex(ValueError, "is also emma's"):
            check_git_identity({}, "stella", {"git_email": "emma@robotgamedevelopers.ai"}, rows=rows, guarded=set())
        # Its own row is not another's; another's malformed row is its own start's to refuse.
        rows.append(row("bad", git_email="not an address"))
        self.assertEqual(check_git_identity({}, "rowan", rows[0]["fields"]["startup"], rows=rows, guarded=set()),
                         ("Rowan", "Rowan@example.net"))

    def test_a_guarded_person_address_is_refused(self):
        guarded = {"person@example.com"}
        with self.assertRaisesRegex(ValueError, "a person's address the commit guard protects"):
            check_git_identity({}, "rowan", {"git_email": "Person@Example.com"}, rows=[], guarded=guarded)
        self.assertEqual(check_git_identity({}, "rowan", {}, rows=[], guarded=guarded),
                         ("Rowan", "rowan@robotgamedevelopers.ai"))


class GuardedPeople(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)

    def rules(self, relative, text, mode=0o600):
        path = self.home / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        path.chmod(mode)
        return path

    def test_none_installed_is_none_guarded(self):
        self.assertEqual(guarded_people(self.home), set())

    def test_person_lines_of_both_places_as_the_guard_compares_them(self):
        self.rules(".config/nova-fleet/commit-guard", "# rules\nperson  A.Person@Example.com \nmarker co-authored-by\n")
        self.rules(".nexus/server/fleet-config/commit-guard", "person b@example.org\nmarker x\nperson\n")
        self.assertEqual(guarded_people(self.home), {"a.person@example.com", "b@example.org"})

    def test_rules_another_user_could_change_refuse(self):
        self.rules(".config/nova-fleet/commit-guard", "person a@example.com\n", mode=0o666)
        with self.assertRaisesRegex(ValueError, "no one else can change"):
            guarded_people(self.home)

    def test_rules_through_a_link_refuse(self):
        real = self.rules("real-rules", "person a@example.com\n")
        (self.home / ".config/nova-fleet").mkdir(parents=True)
        (self.home / ".config/nova-fleet/commit-guard").symlink_to(real)
        with self.assertRaisesRegex(ValueError, "could not be opened"):
            guarded_people(self.home)


class Launcher(unittest.TestCase):
    """The launcher (nexus_policy ai-driver) gives every harness's driver the four variables, over any the server's
    environment had, and refuses the start, saying why, when the identity is refused."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.root = root
        self.profile = root / "profile"
        self.profile.mkdir()
        (self.profile / "policy.star").write_text("def driver_start(context, config):\n    return {}\n")
        (self.profile / "config.json").write_text("{}")
        checkout = root / "home"
        checkout.mkdir()
        (checkout / "standing.md").write_text("standing instructions")
        for git in (["init"], ["add", "standing.md"],
                    ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home"]):
            subprocess.run(["git", "-C", str(checkout), *git], check=True, capture_output=True)
        self.startup = {"home": str(checkout), "prefix": "open the home", "files": ["standing.md"]}
        self.registry = root / "registry"
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(self.registry)]}))
        self.capture = root / "driver.py"
        self.capture.write_text("import json,os\nprint(json.dumps({k: v for k, v in os.environ.items() "
                                "if k.startswith(('GIT_AUTHOR', 'GIT_COMMITTER'))}))\n")
        self.login = root / "login"
        self.login.mkdir()

    def launch(self, harness, startup, others=()):
        fields = {"name": "review", "harness": harness, "enabled": True, "startup": startup}
        # nova-config answers show and list alike here: this AI's row, then the others'.
        items = [{"kind": "friend", "fields": fields}, *others]
        self.registry.write_text("#!" + sys.executable + "\nimport json, sys\nitems = " + repr(items) + "\n"
                                 "print(json.dumps({'result': {'status': 'ok'}, "
                                 "'items': items[:1] if 'show' in sys.argv else items}))\n")
        self.registry.chmod(0o700)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("GIT_AUTHOR", "GIT_COMMITTER"))}
        # The server's environment had the person's identity: the launcher's wins.
        env.update({"HOME": str(self.login), "GIT_AUTHOR_NAME": "Person", "GIT_AUTHOR_EMAIL": "person@example.com",
                    "GIT_COMMITTER_EMAIL": "person@example.com"})
        return subprocess.run([sys.executable, "-I", "-m", "nexus_policy", "ai-driver", str(self.profile), "review",
                               harness, sys.executable, str(self.capture), "--cwd", str(self.root)],
                              env=env, text=True, capture_output=True)

    def test_every_harness_gets_the_ai_identity(self):
        for harness in HARNESSES:
            for startup, (name, email) in (({}, ("Review", "review@robotgamedevelopers.ai")),
                                           ({"git_name": "Review Bot", "git_email": "review@example.org"},
                                            ("Review Bot", "review@example.org"))):
                with self.subTest(harness=harness, startup=startup):
                    run = self.launch(harness, {**self.startup, **startup})
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                    self.assertEqual(json.loads(run.stdout.splitlines()[-1]), {
                        "GIT_AUTHOR_NAME": name, "GIT_AUTHOR_EMAIL": email,
                        "GIT_COMMITTER_NAME": name, "GIT_COMMITTER_EMAIL": email})

    def test_a_refused_identity_refuses_the_start_with_its_reason(self):
        guard = self.login / ".config/nova-fleet/commit-guard"
        guard.parent.mkdir(parents=True)
        guard.write_text("person person@example.com\nmarker co-authored-by: claude\n")
        guard.chmod(0o600)
        cases = (({"git_email": "person@example.com"}, (), "commit guard protects"),
                 ({"git_email": "nobody"}, (), "startup.git_email must be a plain address"),
                 ({"git_email": "other@example.org"}, (row("other", git_email="Other@example.org"),), "also other's"),
                 ({}, (row("other", git_email="review@robotgamedevelopers.ai"),), "also other's"))
        for startup, others, reason in cases:
            with self.subTest(reason=reason):
                run = self.launch("codex", {**self.startup, **startup}, others)
                self.assertNotEqual(run.returncode, 0)
                error = json.loads(run.stdout.splitlines()[-1])
                self.assertEqual(error["kind"], "error")
                self.assertIn(reason, error["cause"])

    def test_identity_command_shows_it(self):
        fields = {"name": "review", "harness": "codex", "enabled": True,
                  "startup": {**self.startup, "git_email": "review@example.org"}}
        self.registry.write_text("#!" + sys.executable + "\nimport json\nprint(json.dumps(" + repr(
            {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": fields}]}) + "))\n")
        self.registry.chmod(0o700)
        run = subprocess.run([sys.executable, "-I", "-m", "nexus_policy", "identity", str(self.profile), "review"],
                             env={**os.environ, "HOME": str(self.login)}, text=True, capture_output=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        shown = json.loads(run.stdout)
        self.assertEqual((shown["git_name"], shown["git_email"]), ("Review", "review@example.org"))


if __name__ == "__main__":
    unittest.main()
