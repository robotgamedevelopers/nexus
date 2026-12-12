"""Golden outcomes of the db87c4c8 launcher. No registry, checkout or account is accessed."""
import errno
import hashlib
import json
from pathlib import Path
import subprocess
import unittest
from unittest.mock import patch

import ai_identity as identity


def friend(**fields):
    return {"kind": "friend", "fields": {"name": "nova", "enabled": True, "harness": "codex", **fields}}


class IdentityPort(unittest.TestCase):
    def setUp(self):
        self.startup = {"prefix": "Hello", "home": "/example", "files": ["docs/café.md"]}
        self.fields = friend(startup=self.startup)["fields"]
        self.response = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": self.fields}]}
        self.top, self.entry, self.body = b"/example", b"100644 blob id", b"Text"
        self.output = self.enterContext(patch.object(identity, "output", side_effect=self.read))
        self.listdir = self.enterContext(patch.object(identity.os, "listdir", return_value=[]))
        self.enterContext(patch.object(Path, "resolve", lambda p: p))

    def read(self, command):
        if command[:2] == ["nova-config", "friend"]:
            return json.dumps(self.response).encode()
        self.assertEqual(command[:3], ["git", "-C", "/example"])
        return {"--show-toplevel": self.top, "--verify": b"abc123", "-z": self.entry,
                "-s": str(len(self.body)).encode(), "blob": self.body}[command[4]]

    def resolve(self):
        return identity.resolve({}, "nova", "codex")

    def refused(self, expected, fn, *args):
        with self.assertRaises(ValueError) as error:
            fn(*args)
        self.assertEqual(str(error.exception), expected)

    def test_bytes_and_commands(self):
        self.fields.update(note="Voilà", pronouns="she", model="ai/v2:3")
        self.startup.update(writable_dirs=["/build"], readable_dirs=["/docs"], no_sandbox=True,
                            bus_owner="nexus-server", bus_listener="127.0.0.1:65535", files=["docs/café.md", "T"])
        self.entry = b"100755 blob id"
        prompt, metadata = self.resolve()
        expected = ('Hello\n\nHome checkout: /example\n\nnova-config friend: {"name": "nova", "harness": "codex", '
                    '"model": "ai/v2:3", "pronouns": "she", "note": "Voilà"}\n\n# docs/café.md\n\nText\n\n# T\n\nText')
        self.assertEqual(prompt, expected)
        self.assertEqual(metadata, {
            "ai": "nova", "harness": "codex", "model": "ai/v2:3", "no_sandbox": True, "home": "/example",
            "repository": "", "pronouns": "she", "revision": "abc123", "github_ssh_alias": "",
            "writable_dirs": ["/build"], "readable_dirs": ["/docs"], "bus_listener": "127.0.0.1:65535",
            "bus_owner": "nexus-server", "files": ["docs/café.md", "T"],
            "sha256": hashlib.sha256(expected.encode()).hexdigest(),
        })
        args = [c.args[0] for c in self.output.call_args_list]
        self.assertEqual(args[0], ["nova-config", "friend", "show", "nova", "--json"])
        self.assertEqual(args[-1], ["git", "-C", "/example", "cat-file", "blob", "abc123:T"])

    def test_registry_refusals(self):
        self.refused("identities.json must be an object", identity.bus_roster, [])
        for bad in ("x", [], [""], ["x", 2]):
            self.refused("nova_config must be a program and its arguments", identity.bus_roster, {"nova_config": bad})
        self.output.assert_not_called()
        for self.response in ([], {}, {"result": {"status": "bad"}, "items": []},
                              {"result": {"status": "ok"}, "items": "x"}):
            self.refused("nova-config could not read the AI registry", identity.bus_roster, {})

    def test_host_command_failure(self):
        self.output.side_effect = None
        with patch.object(identity.subprocess, "run", return_value=subprocess.CompletedProcess([], 1)):
            # Call the original host function without touching any installed program.
            self.refused("git could not read the configured AI definition or home revision",
                         self.original_output, ["git"])

    original_output = staticmethod(identity.output)

    def test_roster(self):
        native = friend(startup={"bus_owner": "nexus-server", "bus_listener": "127.0.0.1:1"})
        long_name = "r" * 128
        self.response["items"] = [friend(enabled=False), {"kind": "other"}, native,
                                  friend(name=long_name, harness="x/y:z", startup={
                                      "bus_owner": "peer", "bus_listener": "remote", "no_sandbox": True})]
        self.assertEqual(identity.bus_roster({}, True), [("nova", "codex", "127.0.0.1:1", "sandbox"),
                                                         (long_name, "x/y:z", "", "no-sandbox")])
        self.assertEqual(identity.bus_grants({}), [("nova", "codex", "127.0.0.1:1")])
        for rows, message in [
            ([None], "nova-config returned an invalid AI registry item"),
            ([friend(enabled=1)], "nova-config returned invalid AI registry fields"),
            ([friend(name="é")], "invalid AI name or harness in the message bus roster"),
            ([friend(name=long_name+"r")], "invalid AI name or harness in the message bus roster"),
            ([friend(harness="x y")], "invalid AI name or harness in the message bus roster"),
            ([native, native], "nova-config returned duplicate enabled rows for one AI"),
            ([friend(startup=[])], "the AI registry startup field must be an object"),
            ([friend(startup={"no_sandbox": 1})], "invalid no_sandbox registry setting"),
        ]:
            self.response["items"] = rows
            self.refused(message, identity.bus_roster, {}, True)

    def test_definition_refusals(self):
        for name in ("", "x" * 65, "a/b", "a:b", "x\n", "é"):
            self.refused("invalid AI name", identity.resolve, {}, name)
        self.output.assert_not_called()
        for rows in ([], [friend(), friend()], [{"kind": "machine"}]):
            self.response["items"] = rows
            self.refused("nova-config returned no unique definition for nova", self.resolve)
        for fields, message in [
            ({"enabled": 1}, "nova is missing or disabled in nova-config"),
            ({"name": "other"}, "nova is missing or disabled in nova-config"),
            ({"harness": "-x"}, "invalid harness or model in the nova-config definition for nova"),
            ({"model": False}, "invalid harness or model in the nova-config definition for nova"),
            ({"model": "x"*129}, "invalid harness or model in the nova-config definition for nova"),
            ({"harness": "muse"}, "nova uses the muse harness in nova-config; the configured driver is codex"),
            ({"startup": {}}, "no startup definition for nova in nova-config"),
        ]:
            self.response["items"] = [friend(**fields)]
            self.refused(message, self.resolve)
        self.listdir.assert_not_called()

    def test_startup_refusals(self):
        for key, value, message in [
            ("no_sandbox", 0, "no_sandbox must be boolean"),
            ("home", "a", "nova needs an absolute home checkout and startup prefix"),
            ("prefix", "  ", "nova needs an absolute home checkout and startup prefix"),
            ("files", [], "nova needs an ordered list of home files"),
            ("files", ["a"]*33, "nova needs an ordered list of home files"),
            ("bus_owner", "remote", "startup.bus_owner must be nexus-server or omitted"),
            ("bus_owner", "nexus-server", "startup.bus_owner requires startup.bus_listener for that AI"),
        ]:
            self.fields["startup"] = {**self.startup, key: value}
            self.refused(message, self.resolve)
        for address in (None, "127.0.0.1:0", "127.0.0.1:01", "127.0.0.1:65536", "127.0.0.1:１", "remote:1"):
            self.fields["startup"] = {**self.startup, "bus_listener": address}
            self.refused("startup.bus_listener must be 127.0.0.1:<port> with port 1 through 65535", self.resolve)
        for key in ("readable_dirs", "writable_dirs"):
            for bad in ("/x", [1], ["/"], ["x"], ["/a//b"], ["/a/."], ["/a/../b"], ["/a/"], ["///x"],
                        *[["/a" + c] for c in "\x00\r\n*?[]"]):
                self.fields["startup"] = {**self.startup, key: bad}
                self.refused(f"nova: {key} must be a list of absolute directories", self.resolve)

    def test_home_errors(self):
        for platform, code, words in [
            ("darwin", errno.EPERM, "nova's home folder (/example) can't be read: macOS hasn't given nexus-server "
             "access to that drive or folder. Grant Full Disk Access to nexus-server in System Settings, Privacy & "
             "Security, or move nova's home to a folder nexus-server can read."),
            ("linux", errno.EACCES, "nova's home folder (/example) can't be read: its permissions keep out the user "
             "nexus-server runs as. Give that user read access to it, or move nova's home to a folder that user can read."),
            ("linux", errno.ENOENT, "nova's home folder (/example) does not exist. Check the drive it is on is "
             "mounted, or correct nova's home in nova-config."),
            ("linux", errno.ENOTDIR, "nova's home (/example) is not a folder. Correct nova's home in nova-config."),
            ("linux", errno.EIO, "nova's home folder (/example) can't be read"),
        ]:
            self.listdir.side_effect = OSError(code, "fixture")
            with patch.object(identity.sys, "platform", platform), self.assertRaises(identity.HomeUnreadable) as caught:
                self.resolve()
            self.assertEqual((caught.exception.path, caught.exception.errno), ("/example", code))
            self.assertEqual(str(caught.exception), words + " (fixture)")

    def test_committed_documents(self):
        self.top = b"/elsewhere"
        self.refused("nova's home must be the root of its checkout", self.resolve)
        self.top = b"/example"
        for filename in ("", "/x", "..", "a/../b", "./x", "a//b", "a b", "a*", "a\n", 5):
            self.startup["files"] = [filename]
            self.refused("home files must be relative paths inside the checkout", self.resolve)
        self.startup["files"] = ["T"]
        self.entry = b"120000 blob id"
        self.refused("nova: T is not a committed regular file", self.resolve)
        self.entry = b"100644 blob id"
        for self.body in (b"", b"\n ", b"abc\0"):
            self.refused("nova: T must contain UTF-8 text", self.resolve)
        self.body = b"x"*262145
        self.refused("T exceeds the startup context limit", self.resolve)
        self.body = "é".encode()*131072
        self.refused("nova's startup context exceeds 262144 bytes", self.resolve)
