import asyncio
import base64
import json
import os
import re
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import time
import urllib.parse
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc.account_runtime import process_env, without_browser
from nexus_rpc.codex_account import (
    PROFILE, chat_command, grant_stamp, login_command, permission_settings, staged_login, user_temp_dir,
)
from nexus_rpc.driver import Rpc

BINARY = shutil.which("codex")


class Accounts(unittest.TestCase):
    def setUp(self):
        # On macOS the tree is in the login's own temporary directory, whatever TMPDIR says: tempfile's default is /tmp
        # when TMPDIR is unset (an ssh session, a service), and Codex's sandbox always writes /tmp, so a path there is
        # never outside every writable directory as test_real_sandbox needs.
        temp = tempfile.TemporaryDirectory(dir=user_temp_dir())
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.operator = self.root / "operator"
        self.home = self.operator / ".nexus/server/harness/codex/one"
        self.home.mkdir(parents=True, mode=0o700)
        self.cwd = self.root / "workspace"
        self.cwd.mkdir()
        env = mock.patch.dict(os.environ, {"HOME": str(self.operator)})
        env.start()
        self.addCleanup(env.stop)

    def write_login(self, home, token="local-only"):
        file = home / ".codex/auth.json"
        record = {
            "auth_mode": "chatgpt",
            "tokens": dict.fromkeys(("id_token", "access_token", "refresh_token"), token),
        }
        file.write_text(json.dumps(record))
        file.chmod(0o600)
        return file

    def test_credential_stores_are_named_none_in_the_profile(self):
        from nexus_rpc.codex_account import CREDENTIAL_STORES, secrets_paths
        self.assertEqual(secrets_paths({"NOVA_SECRETS_STORE": "/srv/s", "NOVA_SECRETS_KEY": "rel", "NOVA_SECRETS_PINS": "/"}),
                         [Path("/srv/s")])
        for store in (".config/gh", ".git-credentials", ".netrc", ".config/nova-secrets"):
            self.assertIn(store, CREDENTIAL_STORES)
        with tempfile.TemporaryDirectory() as tmp, mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                mock.patch.dict(os.environ, {"HOME": tmp, "NOVA_SECRETS_STORE": "/srv/s"}):
            cwd = Path(tmp) / "work"
            cwd.mkdir()
            command = chat_command("/codex", Path(tmp) / "acct", str(cwd))
            profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
            for store in (".config/gh", ".git-credentials", ".config/nova-secrets", ".ssh", "Library/Keychains"):
                self.assertIn(json.dumps(str(Path(tmp).resolve() / store)) + '="none"', profile)
            self.assertIn('"/srv/s"="none"', profile)

    def test_readable_dirs_are_read_and_writable_dirs_written(self):
        # ais.json's readable_dirs reach Codex's profile as reads (the Nexus parity audit, 2026-11-30).
        with mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True):
            cache, docs = self.root / "cache", self.root / "docs"
            cache.mkdir()
            docs.mkdir()
            command = chat_command("/codex", self.home, str(self.cwd), limited=True, write_dirs=[str(cache)],
                                   read_dirs=[str(docs), str(cache)])
            profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
            self.assertIn(json.dumps(str(docs)) + '="read"', profile)
            self.assertIn(json.dumps(str(cache)) + '="write"', profile)
            (self.operator / ".ssh").mkdir()
            with self.assertRaises(ValueError):
                chat_command("/codex", self.home, str(self.cwd), limited=True, read_dirs=[str(self.operator / ".ssh")])

    def test_codex_git_runs_the_push_guard_the_launcher_gave(self):
        # nexus_policy push_guard gives the driver core.hooksPath; Codex's shell gets it after its own git settings,
        # and its profile reads the guard.
        with tempfile.TemporaryDirectory() as tmp, mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                mock.patch.dict(os.environ, {"HOME": tmp, "GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "core.hooksPath",
                                             "GIT_CONFIG_VALUE_0": "/guard/git-hooks"}):
            cwd = Path(tmp) / "work"
            cwd.mkdir()
            command = chat_command("/codex", Path(tmp) / "acct", str(cwd), limited=True)
            profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
            self.assertIn('"/guard"="read"', profile)
            env = next(c for c in command if c.startswith("shell_environment_policy.set="))
            self.assertIn('GIT_CONFIG_GLOBAL="/dev/null"', env)
            self.assertIn('GIT_CONFIG_COUNT="1"', env)
            self.assertIn('GIT_CONFIG_KEY_0="core.hooksPath"', env)
            self.assertIn('GIT_CONFIG_VALUE_0="/guard/git-hooks"', env)

    def test_an_ai_not_limited_reads_the_process_wall_not_the_disk(self):
        # 2026-11-30: a command walking the home directory put up macOS's Music and Photos prompts, charged to
        # nexus-server. Codex's profile named ":root" read for every AI not limited; now the wall's reads only.
        with tempfile.TemporaryDirectory() as tmp, mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True):
            home = Path(tmp).resolve()
            cwd, work, music = home / "NexusWorkspaces/stella", home / "NexusWorkspaces", home / "Music"
            for path in (cwd, music):
                path.mkdir(parents=True)
            (home / ".gitconfig").write_text("[user]\n")
            with mock.patch.dict(os.environ, {"HOME": tmp, "NEXUS_WALL_READ": f"/usr:{work}:{home}:/"}):
                for limited in (False, True):
                    command = chat_command("/codex", home / "acct", str(cwd), limited=limited)
                    profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
                    with self.subTest(limited=limited):
                        self.assertNotIn('":root"', profile)
                        self.assertIn('":minimal"="read"', profile)
                        self.assertNotIn(json.dumps(str(music)), profile)
                        # The home directory and the root are never read whole, whatever the wall says.
                        self.assertNotIn(json.dumps(str(home)) + "=", profile)
                        self.assertNotIn('"/"=', profile)
                        self.assertEqual(json.dumps(str(work)) + '="read"' in profile, not limited)
                        self.assertEqual('"/usr"="read"' in profile, not limited)
                        self.assertEqual(json.dumps(str(home / ".gitconfig")) + '="read"' in profile, not limited)

    def test_shared_temp_dirs_are_denied_whole_and_nothing_there_written(self):
        # Codex's :minimal grants /tmp and /var/tmp read and write whatever a plain "none" says (codex 0.153.4, measured
        # 2026-12-03); a glob "none" is enforced. The AI writes its own work dir, never a shared temporary directory,
        # nova-reserve's included (owner, 2026-12-03: sandboxes write only their own work dir). The roots are stand-ins
        # here (this test runs on Linux too, where the tree itself is in /tmp); the real ones are
        # test_real_sandbox_commits_in_home_with_a_tmpdir_and_no_stray_socket's.
        from nexus_rpc.codex_account import SHARED_TMP_ROOTS
        self.assertEqual(SHARED_TMP_ROOTS, ("/tmp", "/var/tmp"))
        with tempfile.TemporaryDirectory() as tmp, mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                mock.patch.dict(os.environ, {"HOME": tmp}):
            home = Path(tmp).resolve()
            cwd, slash_tmp, var_tmp = home / "work", home / "tmp", home / "var/tmp"
            for path in (cwd, slash_tmp, var_tmp):
                path.mkdir(parents=True)
            with mock.patch("nexus_rpc.codex_account.SHARED_TMP_ROOTS", (str(slash_tmp), str(var_tmp))):
                for limited in (False, True):
                    command = chat_command("/codex", home / "acct", str(cwd), limited=limited, tmp_dir=str(cwd))
                    profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
                    with self.subTest(limited=limited):
                        for root in (slash_tmp, var_tmp):
                            self.assertIn(json.dumps(f"{root}/**") + '="none"', profile)
                            self.assertIn(json.dumps(f"{str(root)[:-1]}[{str(root)[-1]}]") + '="none"', profile)
                        self.assertNotIn("nova-reserve", profile)
                        writes = [p for p in re.findall(r'"([^"]+)"="write"', profile) if not p.startswith(":")]
                        self.assertEqual(writes, [str(cwd)])
                # A tree in a shared root (tempfile's when TMPDIR is unset: an ssh session, a Linux runner) is the AI's
                # own: the glob would deny it too, so that root keeps the plain "none" alone, as before.
                inside = slash_tmp / "work"
                inside.mkdir()
                command = chat_command("/codex", home / "acct", str(inside), limited=True)
                profile = next(c for c in command if c.startswith("permissions.nexus-chat.filesystem="))
                self.assertNotIn(json.dumps(f"{slash_tmp}/**"), profile)
                self.assertIn(json.dumps(f"{var_tmp}/**") + '="none"', profile)

    def test_the_ais_temp_dir_is_made_inside_its_work_dir(self):
        from nexus_rpc.codex_account import work_temp_parent
        self.assertEqual(work_temp_parent(self.cwd), str(self.cwd))
        (self.cwd / ".git").mkdir()
        self.assertEqual(work_temp_parent(self.cwd), str(self.cwd / ".git"))

    def test_admin_has_full_access_and_no_profile(self):
        command = chat_command("/codex", Path("/h"), "/w", admin=True)
        settings = command[command.index("--stdio") + 1:]
        self.assertIn('sandbox_mode="danger-full-access"', settings)
        self.assertFalse(any(s.startswith("default_permissions") or s.startswith("permissions.") for s in settings))

    def test_every_codex_ai_has_sub_agents_with_the_served_tools(self):
        # Codex AIs ran sub-agents while the config said features.multi_agent=false (a v2 model's tools come from its
        # catalog entry): the config now says what runs, for every Codex AI and every model, the admin included.
        with tempfile.TemporaryDirectory() as tmp, mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                mock.patch.dict(os.environ, {"HOME": tmp}):
            cwd = Path(tmp) / "work"
            cwd.mkdir()
            for name, kwargs in (("limited", {"limited": True}), ("unlimited", {}),
                                 ("served tools", {"project_socket": Path(tmp) / "mcp"}), ("admin", {"admin": True})):
                with self.subTest(name):
                    command = chat_command("/codex", Path(tmp) / "acct", str(cwd), **kwargs)
                    features = [c for c in command if c.startswith("features.multi_agent")]
                    self.assertEqual(features, ["features.multi_agent=true"])
        # A sub-agent has the parent's MCP servers: Codex 0.167.2's sub-agent called project_shell on the nexus server
        # the parent was given, and it completed.
        recorded = json.loads((Path(__file__).parent / "fixtures/codex-0.167.2-subagent-after-turn.json").read_text())
        calls = [p["item"] for m, p in recorded["messages"] if m == "item/completed"
                 and p["item"].get("type") == "mcpToolCall" and p["threadId"] != recorded["session"]]
        self.assertEqual([(c["server"], c["tool"], c["status"]) for c in calls], [("nexus", "project_shell", "completed")])

    def test_every_listed_nexus_tool_is_approved(self):
        # approval_policy never refuses an unapproved MCP tool: Stella's nexus_sprint and nexus_registry calls were
        # refused with "MCP tool call requires approval" on Studio, 2026-11-29.
        from nexus_rpc.project_tools import TOOL as SHELL, listed_tools
        listed = {tool["name"] for tool in listed_tools(
            health=True, shell=True, broker={"ai": "a"}, toolkit_path="/t", reserve=("/r",), fleet_config=("/c",), sprint=("/s",),
            vault=("/v",), cairn=("/c",), roadmap="/m", nova="/n", sandbox="/w", query_bus=object(),
            native_send=object(), ask_secret=object(), source={"source": "/s"}, house=object(), bsky=object())} | {tool["name"] for tool in listed_tools(sender="a")}
        listed.discard(SHELL["name"])
        for name in ("nexus_sprint", "nexus_registry", "nexus_fleet", "nexus_github", "nexus_ssh", "nexus_ask_secret", "nexus_bsky"):
            self.assertIn(name, listed)
        with tempfile.TemporaryDirectory() as tmp, mock.patch("nexus_rpc.codex_account.SUPPORTS_LIMIT", True), \
                mock.patch.dict(os.environ, {"HOME": tmp}):
            cwd = Path(tmp) / "work"
            cwd.mkdir()
            command = chat_command("/codex", Path(tmp) / "acct", str(cwd), project_socket=Path(tmp) / "mcp")
        approved = {m.group(1) for c in command if (m := re.fullmatch(r'mcp_servers\.nexus\.tools\.(\w+)\.approval_mode="approve"', c))}
        self.assertEqual(listed - approved, set())

    def test_personal_workspace_and_email_before_promotion(self):
        server = self.operator / ".nexus/server"
        for directory, name, config in [
            ("profile", "config", {"personal_chatgpt_accounts": ["one"]}),
            ("nexus-config", "accounts", {"accounts": [{"provider": "codex", "name": "one", "email": "me@example.com"}]})
        ]:
            (server / directory).mkdir(exist_ok=True)
            (server / directory / (name + ".json")).write_text(json.dumps(config))
        for email, plan, accept in [("me@example.com", "plus", True), ("me@example.com", "promax", True), ("me@example.com", "business", False),
                                    ("someone@example.com", "pro", False), ("me@example.com", "free", False)]:
            with staged_login(self.home) as (stage, promote):
                data = {"https://api.openai.com/profile": {"email": email}, "https://api.openai.com/auth": {"chatgpt_plan_type": plan, "chatgpt_account_id": "example"}}
                token = "x." + base64.urlsafe_b64encode(json.dumps(data).encode()).decode() + ".x"
                file = self.write_login(stage, token)
                record = json.loads(file.read_text())
                record["tokens"]["account_id"] = "example"
                file.write_text(json.dumps(record))
                if accept:
                    promote()
                    before = grant_stamp(self.home)
                else:
                    with self.assertRaisesRegex(ValueError, "Personal workspace"):
                        promote()
                    self.assertEqual(grant_stamp(self.home), before)

    def test_pro_max_qualifies_for_the_first_turn(self):
        from nexus_rpc.backends import subscription
        self.assertEqual(subscription("codex", "promax"), "promax")

    def test_grant_stamp_requires_a_complete_private_chatgpt_login(self):
        self.assertIsNone(grant_stamp(self.home))
        (self.home / ".codex").mkdir(mode=0o700)
        auth = self.write_login(self.home)
        self.assertIsInstance(grant_stamp(self.home), str)
        auth.parent.chmod(0o777)
        self.assertIsNone(grant_stamp(self.home))
        auth.parent.chmod(0o700)
        auth.chmod(0o644)
        self.assertIsNone(grant_stamp(self.home))
        auth.chmod(0o600)
        alias = self.root / "other-name"
        os.link(auth, alias)
        self.assertIsNone(grant_stamp(self.home))
        alias.unlink()
        record = json.loads(auth.read_text())
        record["OPENAI_API_KEY"] = "fixture-key"
        auth.write_text(json.dumps(record))
        self.assertIsNone(grant_stamp(self.home))
        auth.write_text("{")
        self.assertIsNone(grant_stamp(self.home))
        auth.unlink()
        auth.mkdir(mode=0o700)
        self.assertIsNone(grant_stamp(self.home))
        auth.rmdir()
        auth.symlink_to(self.root / "absent")
        self.assertIsNone(grant_stamp(self.home))

    def test_promotion_retries_sync_and_receipt_without_replacing_login(self):
        with staged_login(self.home) as (stage, promote):
            self.write_login(stage)
            expected = grant_stamp(stage)
            sync = os.fsync

            def fail_first_directory(fd):
                if stat.S_ISDIR(os.fstat(fd).st_mode):
                    raise OSError("injected directory sync error")
                sync(fd)

            with mock.patch("os.fsync", side_effect=fail_first_directory):
                with self.assertRaises(OSError):
                    promote()
            self.assertEqual(grant_stamp(self.home), expected)
            self.assertIsNone(grant_stamp(stage))
            promote()  # directory sync retry
            promote()  # receipt write retry
            self.assertEqual(grant_stamp(self.home), expected)
            self.assertNotIn("local-only", expected)
            auth = self.home / ".codex/auth.json"
            auth.rename(auth.with_suffix(".older"))
            self.write_login(self.home, "different-local-grant")
            with self.assertRaisesRegex(ValueError, "differs from"):
                promote()

    def test_cancel_and_incomplete_login_preserve_existing_auth(self):
        dest = self.home / ".codex"
        dest.mkdir(mode=0o700)
        (dest / "auth.json").write_bytes(b"old fixture")
        with staged_login(self.home) as (stage, promote):
            artifact = stage / ".codex/auth.json"
            artifact.write_bytes(b"{}")
            artifact.chmod(0o600)
            with self.assertRaisesRegex(ValueError, "finish writing"):
                promote()
        self.assertFalse(stage.exists())
        self.assertEqual((dest / "auth.json").read_bytes(), b"old fixture")

    def test_login_rejects_credential_symlink(self):
        with staged_login(self.home) as (stage, promote):
            file = self.root / "sibling"
            file.touch(mode=0o600)
            (stage / ".codex/auth.json").symlink_to(file)
            with self.assertRaises(OSError):
                promote()
        self.assertFalse((self.home / ".codex/auth.json").exists())

    @unittest.skipUnless(
        BINARY and sys.platform == "darwin" and os.environ.get("NEXUS_TEST_CODEX_SEATBELT_NESTING") == "1",
        "requires an unsandboxed macOS test bench and NEXUS_TEST_CODEX_SEATBELT_NESTING=1",
    )
    def test_native_seatbelt_nesting(self):
        """Codex reports sandbox_apply EPERM under outer Seatbelt in openai/codex#45657.

        Run the native command path with both layers to check whether this macOS/Codex pair can nest them.
        An app-server integration still needs separate qualification if this probe passes.
        """
        # This compatibility probe uses only fixture files. The outer policy intentionally grants ordinary runtime
        # operations so an outer runtime allowlist omission cannot be mistaken for unsupported nesting.
        (self.home / ".codex").mkdir()
        allowed = self.cwd / "allowed"
        inner_only = self.cwd / "inner-denied"
        outer_only = self.cwd / "outer-denied"
        sibling = self.operator / "sibling-home"
        sibling.mkdir()
        sibling_file = sibling / "synthetic-state"
        for path in (allowed, inner_only, outer_only, sibling_file):
            path.write_text(path.name)
        env = {"HOME": str(self.home), "CODEX_HOME": str(self.home / ".codex"), "PATH": os.defpath}
        _, profile, _ = permission_settings(
            self.home, self.cwd, limited=True, keep_out=[inner_only], read_dirs=[sibling],
        )
        profile = [setting for setting in profile
                   if not setting.startswith((f"permissions.{PROFILE}.network.", "features.network_proxy="))]
        profile.extend((f"permissions.{PROFILE}.network.enabled=false", "features.network_proxy=false"))
        native = [BINARY, "sandbox", *(arg for setting in profile for arg in ("-c", setting)), "-P", PROFILE, "--"]

        def check_read(wrapper, path, permitted):
            result = subprocess.run(
                [*wrapper, "/bin/cat", str(path)], cwd=self.cwd, env=env, capture_output=True, timeout=10,
            )
            if permitted:
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, path.name.encode())
            else:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(os.fsencode(path), result.stderr)
                self.assertIn(b"Operation not permitted", result.stderr)

        for rule, target, outside in (("literal", outer_only, outer_only), ("subpath", sibling, sibling_file)):
            with self.subTest(outer_rule=rule):
                outer = [
                    "/usr/bin/sandbox-exec", "-D", f"FIXTURE={target}", "-p",
                    '(version 1)(allow default)(deny network*)'
                    f'(deny file-read* ({rule} (param "FIXTURE")))',
                ]
                # Each layer must independently run the reader and enforce its own denial.
                check_read(outer, inner_only, True)
                check_read(outer, outside, False)
                check_read(native, outside, True)
                check_read(native, inner_only, False)
                nested = [*outer, *native]
                check_read(nested, allowed, True)
                check_read(nested, inner_only, False)
                check_read(nested, outside, False)

    @unittest.skipUnless(BINARY and sys.platform == "darwin", "requires native Codex on macOS")
    def test_real_sandbox(self):
        private = self.home / "private"
        sibling = self.root / "other"
        keep_out = self.cwd / "excluded"
        keep_out.mkdir()
        denied = keep_out / "private"
        for path in (private, denied, sibling):
            path.touch()
        alias = self.cwd / "alias"
        alias.symlink_to(private)
        (self.home / ".codex").mkdir()
        cache = self.root / "cache"
        cache.mkdir()
        # This test's tree lives in the login's temporary directory, which the profile writes (mktemp needs it):
        # without it here, so "unlisted" is outside every writable directory.
        patch = mock.patch("nexus_rpc.codex_account.user_temp_dir", return_value=None)
        patch.start()
        self.addCleanup(patch.stop)
        # The process wall names the workspace only: a sibling outside it is read by no AI (docs/policy.md).
        wall = mock.patch.dict(os.environ, {"NEXUS_WALL_READ": str(self.cwd)})
        wall.start()
        self.addCleanup(wall.stop)
        for limited in (False, True):
            env = process_env("codex", self.home)
            command = chat_command(BINARY, self.home, self.cwd, keep_out=[keep_out], limited=limited, write_dirs=[str(cache)])
            opts = command[3:]
            for path, success in ((cache / "object", True), (self.root / "unlisted", False)):
                res = subprocess.run([BINARY, "sandbox", *opts, "-P", PROFILE, "--", "/usr/bin/touch", str(path)],
                                     cwd=self.cwd, env=env, capture_output=True, timeout=10)
                self.assertEqual(res.returncode == 0, success, res.stderr)
            for path in (private, denied, alias, sibling):
                with self.subTest(limited=limited, path=path.name):
                    res = subprocess.run(
                        [BINARY, "sandbox", *opts, "-P", PROFILE, "--", "/bin/cat", str(path)],
                        cwd=self.cwd,
                        env=env,
                        check=False,
                        capture_output=True,
                        timeout=10,
                    )
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn(b"Operation not permitted", res.stderr)
            res = subprocess.run(
                [BINARY, "sandbox", *opts, "-P", PROFILE, "--", "/usr/bin/touch", "ok"],
                cwd=self.cwd,
                env=env,
                check=False,
                capture_output=True,
                timeout=10,
            )
            self.assertEqual(res.returncode, 0)
            self.assertTrue((self.cwd / "ok").is_file())

    @unittest.skipUnless(BINARY and sys.platform == "darwin", "requires native Codex on macOS")
    def test_real_sandbox_commits_in_home_with_a_tmpdir_and_no_stray_socket(self):
        # Measured 2026-11-29: before, .git/index.lock and mktemp were refused, and an enabled network reached any
        # unix socket, the server's control socket included.
        (self.home / ".codex").mkdir()
        (self.cwd / ".git/hooks").mkdir(parents=True)
        stray = self.root / "stray.sock"
        listener = socket.socket(socket.AF_UNIX)
        listener.bind(str(stray))
        listener.listen()
        self.addCleanup(listener.close)
        tmp = self.root / "tmp"
        tmp.mkdir()
        # A probe that lands (the wall failing) leaves nothing behind in the shared directories.
        for landed in (Path("/private/tmp/nexus-shared-probe"), Path("/private/var/tmp/nexus-shared-probe"),
                       Path(f"{user_temp_dir()}/nexus-login-tmp-probe")):
            self.addCleanup(landed.unlink, missing_ok=True)
        # No ~/.ssh file is read, host files or a key, nor the GitHub login; the shared temporary directories are
        # neither written nor read, the AI's own is (owner's sweep, 2026-11-30).
        ssh, gh = self.operator / ".ssh", self.operator / ".config/gh"
        ssh.mkdir()
        gh.mkdir(parents=True)
        for path in (ssh / "known_hosts", ssh / "config", ssh / "id_ed25519", gh / "hosts.yml"):
            path.write_text("x\n")
        for limited in (False, True):
            opts = chat_command(BINARY, self.home, self.cwd, limited=limited, tmp_dir=str(tmp))[3:]
            env = process_env("codex", self.home)
            # macOS 27's mktemp makes its file in the login's own temporary directory (confstr) whatever TMPDIR says
            # (measured on mini-m5 and the studio, 2026-12-03: TMPDIR=<dir> mktemp printed /var/folders/.../T/tmp.*), and
            # that directory is none here; so the AI's mktemp names its own with -p, and the login's is not written.
            for script, success in (("touch .git/index.lock && rm .git/index.lock", True),
                                    ("touch .git/hooks/pre-commit", False), (f"mktemp -p {tmp}", True),
                                    (f"touch {user_temp_dir()}/nexus-login-tmp-probe", False),
                                    ("touch /private/tmp/nexus-shared-probe", False),
                                    ("touch /tmp/nexus-shared-probe", False),
                                    ("touch /private/var/tmp/nexus-shared-probe", False),
                                    ("ls /private/tmp/", False),
                                    (f"/usr/bin/nc -U {stray} </dev/null", False),
                                    (f"cat {ssh / 'known_hosts'}", False), (f"cat {ssh / 'config'}", False),
                                    (f"cat {ssh / 'id_ed25519'}", False), (f"cat {gh / 'hosts.yml'}", False)):
                with self.subTest(limited=limited, script=script):
                    res = subprocess.run([BINARY, "sandbox", *opts, "-P", PROFILE, "--", "/bin/sh", "-c", script],
                                         cwd=self.cwd, env=env, capture_output=True, timeout=20)
                    self.assertEqual(res.returncode == 0, success, res.stderr)

    @unittest.skipUnless(BINARY and sys.platform == "darwin", "requires native Codex on macOS")
    def test_real_sandbox_runs_the_system_perl_tools_and_reads_nothing_more(self):
        # Stella, 2026-12-02: `/usr/bin/shasum -a 256 <file in the workspace>` exited 134, dyld naming libperl.dylib
        # "(blocked by sandbox)": a limited AI's profile reads :minimal, which holds /usr/bin/perl but not the system
        # perl runtime it links and loads (/System/Library/Perl). That runtime is read and never written; a sibling
        # of the workspace and the home directory stay unread.
        (self.home / ".codex").mkdir()
        (self.cwd / "report.md").write_text("plateau\n")
        sibling = self.root / "other"
        sibling.write_text("x\n")
        secret = self.operator / "Documents" / "note"
        secret.parent.mkdir()
        secret.write_text("x\n")
        patch = mock.patch("nexus_rpc.codex_account.user_temp_dir", return_value=None)
        patch.start()
        self.addCleanup(patch.stop)
        wall = mock.patch.dict(os.environ, {"NEXUS_WALL_READ": str(self.cwd)})
        wall.start()
        self.addCleanup(wall.stop)
        for limited in (False, True):
            opts = chat_command(BINARY, self.home, self.cwd, limited=limited)[3:]
            env = process_env("codex", self.home)
            for script, success in (("/usr/bin/shasum -a 256 report.md", True),
                                    ("/usr/bin/perl -MDigest::SHA=sha256_hex -e 'print sha256_hex(1)'", True),
                                    (f"/usr/bin/shasum -a 256 {sibling}", False),
                                    (f"/usr/bin/shasum -a 256 {secret}", False),
                                    ("touch /System/Library/Perl/x", False)):
                with self.subTest(limited=limited, script=script):
                    res = subprocess.run([BINARY, "sandbox", *opts, "-P", PROFILE, "--", "/bin/sh", "-c", script],
                                         cwd=self.cwd, env=env, capture_output=True, timeout=20)
                    self.assertEqual(res.returncode == 0, success, res.stderr)
                    self.assertNotIn(b"libperl", res.stderr)

    @unittest.skipUnless(BINARY and sys.platform == "darwin", "requires native Codex on macOS")
    def test_real_sandbox_writes_the_ais_own_memory_and_no_other(self):
        # Johnny, 2026-12-02: memory notes could not be updated from the AI's shell ("Operation not permitted"). The
        # AI's own memory directory (--memory-dir) is written, the more specific entry winning over ~/.nexus's none;
        # another AI's memory, the directory above it and the account's harness state stay unreached.
        from nexus_rpc.memory import open_memory_dir
        (self.home / ".codex").mkdir()
        ais = self.operator / ".nexus/server/ais"
        mine = open_memory_dir(str(ais / "stella/memory"), str(self.operator))
        theirs = ais / "emma/memory"
        theirs.mkdir(parents=True)
        (theirs / "MEMORY.md").write_text("emma's\n")
        patch = mock.patch("nexus_rpc.codex_account.user_temp_dir", return_value=None)
        patch.start()
        self.addCleanup(patch.stop)
        for limited in (False, True):
            for memory, writes in ((mine, True), (None, False)):
                opts = chat_command(BINARY, self.home, self.cwd, limited=limited, memory_dir=memory)[3:]
                env = process_env("codex", self.home)
                cases = ((f"printf 'note\\n' > {mine}/MEMORY.md && mkdir -p {mine}/t && cat {mine}/MEMORY.md", writes),
                         (f"echo x > {theirs}/MEMORY.md", False), (f"cat {theirs}/MEMORY.md", False),
                         (f"echo x > {ais}/stella/beside", False), (f"echo x > {self.home}/note", False),
                         (f"ls {ais}", False))
                for script, success in cases:
                    with self.subTest(limited=limited, memory=bool(memory), script=script):
                        res = subprocess.run([BINARY, "sandbox", *opts, "-P", PROFILE, "--", "/bin/sh", "-c", script],
                                             cwd=self.cwd, env=env, capture_output=True, timeout=20)
                        self.assertEqual(res.returncode == 0, success, res.stderr)
        self.assertEqual((theirs / "MEMORY.md").read_text(), "emma's\n")
        self.assertFalse((ais / "stella/beside").exists())

    @unittest.skipUnless(BINARY and sys.platform == "darwin", "requires native Codex on macOS")
    def test_real_app_server_selects_profile_for_new_and_resumed_threads(self):
        (self.home / ".codex").mkdir(mode=0o700)

        async def run():
            process = await asyncio.create_subprocess_exec(
                *chat_command(BINARY, self.home, self.cwd, limited=True),
                stdin=-1,
                stdout=-1,
                stderr=-3,
                cwd=self.cwd,
                env=process_env("codex", self.home),
            )
            try:
                rpc = Rpc(process)
                await rpc.call(
                    "initialize",
                    {
                        "clientInfo": {"name": "nexus-test", "version": "1"},
                        "capabilities": {"experimentalApi": True},
                    },
                )
                await rpc.notify("initialized", {})
                self.assertIsNone((await rpc.call("account/read", {"refreshToken": False}))["account"])
                options = {
                    "permissions": PROFILE,
                    "approvalPolicy": "never",
                    "cwd": str(self.cwd),
                    "runtimeWorkspaceRoots": [str(self.cwd)],
                }
                for method in ("thread/start", "thread/resume"):
                    out = await rpc.call(method, options)
                    self.assertEqual(out["activePermissionProfile"]["id"], PROFILE)
                    self.assertEqual(out["runtimeWorkspaceRoots"], [str(self.cwd)])
                    self.assertEqual(out["approvalPolicy"], "never")
                    options["threadId"] = out["thread"]["id"]
                    if method == "thread/start":
                        # An entirely empty thread has no rollout to resume.
                        await rpc.call(
                            "thread/shellCommand",
                            {"threadId": options["threadId"], "command": "/usr/bin/true"},
                        )
                        while True:
                            event, _ = await rpc.event()
                            if event == "turn/completed":
                                break
            finally:
                process.stdin.close()
                await process.communicate()

        asyncio.run(asyncio.wait_for(run(), 15))

    @unittest.skipUnless(BINARY, "requires native Codex")
    def test_real_browser_login_advertises_the_forwarded_callback(self):
        with staged_login(self.home) as (stage, _):
            env = process_env("codex", stage)
            (stage / "open").symlink_to("/usr/bin/false")
            env["PATH"] = str(stage) + ":" + os.defpath
            with tempfile.TemporaryFile() as transcript, subprocess.Popen(
                without_browser(login_command(BINARY, stage)), env=env, cwd=stage, stdout=transcript, stderr=transcript
            ) as proc:
                try:
                    deadline = time.monotonic() + 6
                    while time.monotonic() < deadline:
                        output = os.pread(transcript.fileno(), 32768, 0).decode()
                        match = re.search(r"https://auth\.openai\.com/oauth/authorize\?([^\s]+)", output)
                        if match:
                            break
                        time.sleep(0.03)
                    self.assertIsNotNone(match, "Codex did not offer browser login")
                    query = urllib.parse.parse_qs(match[1])
                    self.assertIn(query["redirect_uri"], (["http://127.0.0.1:1455/auth/callback"],
                                                          ["http://localhost:1455/auth/callback"]))
                    self.assertEqual(query["code_challenge_method"], ["S256"])
                    self.assertTrue(query["state"] and query["code_challenge"])
                    self.assertIsNone(grant_stamp(stage))
                finally:
                    proc.kill()
