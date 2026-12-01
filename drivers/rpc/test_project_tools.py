import os
import os
import tempfile
import unittest
from pathlib import Path

from unittest import mock

from nexus_rpc.project_tools import (COMMAND, SYSTEM_PATH, github_route, login_path, permission, room_setup,
                                     shell_command, ssh_hosts, ssh_view, toolchain_reads, workspace_root)


def _layout(tmp):
    """A login with an SDK whose bin links into its toolchains, and a private folder with a toolchain of its own."""
    home = Path(tmp).resolve() / "home"
    sdk = home / "sdk"
    for folder in ("sdk/bin", "sdk/go1/bin", "sdk/go1/pkg/tool", "sdk/dotnet1", ".config/tool/bin", "go/bin"):
        (home / folder).mkdir(parents=True)
    (sdk / "go1/bin/go").write_text(f"#!/bin/sh\ncat {sdk}/go1/pkg/tool/marker\n")
    (sdk / "go1/bin/go").chmod(0o755)
    (sdk / "go1/pkg/tool/marker").write_text("toolchain root read\n")
    (sdk / "dotnet1/dotnet").write_text("")
    (home / ".config/tool/bin/private").write_text("")
    (sdk / "bin/go").symlink_to("../go1/bin/go")
    (sdk / "bin/dotnet").symlink_to(sdk / "dotnet1/dotnet")
    (sdk / "bin/private").symlink_to(home / ".config/tool/bin/private")
    (sdk / "bin/dangling").symlink_to(sdk / "missing/bin/x")
    (home / "go/bin/go").symlink_to(sdk / "go1/bin/go")
    return home, sdk


class RoomEnvironment(unittest.TestCase):
    def test_path_is_the_login_shell_startup_path_with_only_absolute_folders(self):
        with tempfile.TemporaryDirectory() as tmp:
            shell = Path(tmp) / "shell"
            # Startup files may print; only the PATH after the marker counts, and "." never does.
            shell.write_text("#!/bin/sh\necho startup noise\nPATH=/sdk/bin:.:/home/.local/bin:$PATH\n"
                             "export PATH\nexec /bin/sh \"$@\"\n")
            shell.chmod(0o755)
            path = login_path(str(shell), tmp).split(":")
            self.assertEqual(path[:2], ["/sdk/bin", "/home/.local/bin"])
            self.assertNotIn(".", path)
            self.assertEqual(path[2:], SYSTEM_PATH.split(":"))
            failing = Path(tmp) / "failing"
            failing.write_text("#!/bin/sh\nexit 1\n")
            failing.chmod(0o755)
            self.assertEqual(login_path(str(failing), tmp), SYSTEM_PATH)
            self.assertEqual(login_path(str(Path(tmp) / "missing"), tmp), SYSTEM_PATH)
            self.assertEqual(login_path("relative/sh", tmp), SYSTEM_PATH)

    def test_reads_are_each_path_folder_and_the_toolchains_its_links_lead_to(self):
        with tempfile.TemporaryDirectory() as tmp:
            home, sdk = _layout(tmp)
            path = ":".join([str(sdk / "bin"), str(home / "go/bin"), str(home), "relative", "/usr/bin",
                             str(home / "absent")])
            reads = toolchain_reads(path, [home / ".config"], home)
            self.assertEqual(reads, [sdk / "bin", sdk / "dotnet1", sdk / "go1", home / "go/bin"])
            # Never the protected folder a link leads into, the home itself, or a folder the wall already reads.
            for refused in (home / ".config/tool", home / ".config", home, Path("/usr/bin")):
                self.assertNotIn(refused, reads)
            # A keep-out over the toolchain takes it out too.
            self.assertNotIn(sdk / "go1", toolchain_reads(path, [home / ".config", sdk / "go1"], home))

    def test_room_setup_uses_real_folders_and_adds_the_github_route(self):
        with tempfile.TemporaryDirectory() as tmp:
            home, sdk = _layout(tmp)
            (home / "link").symlink_to(sdk)
            gh = home / "gh-review"
            gh.mkdir()
            route = '{"repository": "org/project", "ghConfig": "%s"}' % gh
            with mock.patch.dict(os.environ, {"HOME": str(home)}):
                setup = room_setup([], home / ".nexus/account", route, path=f"{home}/link/bin:/usr/bin")
                plain = room_setup([], None, None, path="/usr/bin", reserve=lambda: None)
            self.assertEqual(setup["path"], f"{sdk}/bin:/usr/bin")
            self.assertEqual(setup["reads"], [sdk / "bin", sdk / "dotnet1", sdk / "go1", gh])
            self.assertEqual(setup["env"]["GH_CONFIG_DIR"], str(gh))
            self.assertEqual(plain, {"path": "/usr/bin", "reads": [], "env": {}, "reserve": None})

    def test_nova_stand_ins_go_first_on_the_room_and_harness_path(self):
        from nexus_rpc.account_runtime import process_env
        with tempfile.TemporaryDirectory() as tmp:
            here = Path(tmp).resolve() / "stand-ins"
            here.mkdir()
            with mock.patch.dict(os.environ, {"NEXUS_NOVA_STAND_INS": str(here)}):
                setup = room_setup([], None, None, path="/usr/bin")
                harness = process_env("codex", Path(tmp))
            self.assertEqual(setup["path"], f"{here}:/usr/bin")
            self.assertIn(here, setup["reads"])
            self.assertEqual(harness["PATH"], f"{here}:{os.defpath}")
            with mock.patch.dict(os.environ, {"NEXUS_NOVA_STAND_INS": "relative"}):
                self.assertEqual(room_setup([], None, None, path="/usr/bin")["path"], "/usr/bin")
                self.assertEqual(process_env("codex", Path(tmp))["PATH"], os.defpath)

    def test_github_route_is_the_ai_gh_login_and_its_repository_over_https(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp).resolve()
            gh = home / ".config/gh-review"
            gh.mkdir(parents=True)
            (home / ".ssh").mkdir()
            with mock.patch.dict(os.environ, {"HOME": str(home)}):
                self.assertIsNone(github_route(None))
                route = github_route('{"repository": "org/project", "ghConfig": "%s", "bench": "b"}' % gh)
                self.assertEqual(route["reads"], [gh])
                env = route["env"]
                self.assertEqual(env["GH_CONFIG_DIR"], str(gh))
                self.assertEqual(env["GH_PROMPT_DISABLED"], "1")
                self.assertEqual(env["GIT_CONFIG_COUNT"], "2")
                self.assertEqual((env["GIT_CONFIG_KEY_0"], env["GIT_CONFIG_VALUE_0"]),
                                 ("credential.https://github.com.helper", "!gh auth git-credential"))
                self.assertEqual((env["GIT_CONFIG_KEY_1"], env["GIT_CONFIG_VALUE_1"]),
                                 ("url.https://github.com/org/project.git.insteadOf", "git@github.com:org/project.git"))
                for bad in ('{"repository": "org/../x", "ghConfig": "%s"}' % gh,
                            '{"repository": "org/project", "ghConfig": "relative"}',
                            '{"repository": "org/project"}',
                            '{"repository": "org/project", "ghConfig": "%s"}' % home,
                            '{"repository": "org/project", "ghConfig": "%s"}' % (home / ".ssh"),
                            '{"repository": "org/project", "ghConfig": "%s"}' % (home / "absent")):
                    with self.subTest(route=bad), self.assertRaises((ValueError, OSError)):
                        github_route(bad)

    def test_shell_command_grants_reads_and_passes_the_route_environment(self):
        setup = {"path": "/sdk/bin:/usr/bin", "reads": [Path("/sdk/bin"), Path("/sdk/go1")],
                 "env": {"GH_CONFIG_DIR": "/gh", "GIT_CONFIG_COUNT": "0"}}
        argv, env = shell_command("/wall", "/root", "/scratch", "go version", setup)
        self.assertEqual(argv, ["/wall", "--read", "/sdk/bin", "--read", "/sdk/go1", "--write", "/root",
                                "--write", "/scratch", "--env", "TMPDIR", "--env", "TMPPREFIX", "--env", "GH_CONFIG_DIR",
                                "--env", "GIT_CONFIG_COUNT", "--", "/bin/sh", "-c", "go version"])
        self.assertEqual(env, {"PATH": "/sdk/bin:/usr/bin", "HOME": "/scratch", "TMPDIR": "/scratch",
                               "TMPPREFIX": "/scratch/zsh", "LANG": "en_US.UTF-8", "GH_CONFIG_DIR": "/gh",
                               "GIT_CONFIG_COUNT": "0"})
        # The driver's own environment (the server's) never reaches a walled command, whatever it holds.
        with mock.patch.dict(os.environ, {"GH_TOKEN": "x", "AWS_SECRET_ACCESS_KEY": "x", "SSH_AUTH_SOCK": "/agent"}):
            argv, env = shell_command("/wall", "/root", "/scratch", "pwd")
        self.assertEqual(set(env), {"PATH", "HOME", "TMPDIR", "TMPPREFIX", "LANG"})
        self.assertEqual(env["PATH"], SYSTEM_PATH)
        self.assertNotIn("--read", argv)

    def test_shell_command_writes_the_github_grant_directory(self):
        # The wall reaches a unix socket only inside a --write: the grant's sockets (git_grant.py).
        setup = {"path": "/usr/bin", "reads": [], "env": {"GIT_CONFIG_COUNT": "1"}, "writes": [Path("/private/var/tmp/nexus-git-x")]}
        argv, env = shell_command("/wall", "/root", "/scratch", "git push", setup)
        self.assertEqual(argv[argv.index("/scratch") + 1:argv.index("/scratch") + 3], ["--write", "/private/var/tmp/nexus-git-x"])
        self.assertEqual(env["GIT_CONFIG_COUNT"], "1")

    def test_shell_command_writes_nova_reserve_dir_and_nothing_else_of_var_tmp(self):
        # Johnny, 2026-11-30: nova-reserve in the project shell failed "open /var/tmp/nova-reserve/gate: operation not
        # permitted" (exit 2): the wall granted the project, the scratch and the GitHub grant, never this directory.
        with tempfile.TemporaryDirectory() as tmp:
            reserve = Path(tmp).resolve() / "nova-reserve"
            reserve.mkdir()
            setup = room_setup([], None, None, path="/usr/bin", reserve=lambda: reserve)
            self.assertEqual(setup["reserve"], reserve)
            argv, _ = shell_command("/wall", "/root", "/scratch", "nova-reserve status", setup)
            self.assertEqual(argv[argv.index("/scratch") + 1:argv.index("/scratch") + 3], ["--write", str(reserve)])
            writes = [argv[i + 1] for i, a in enumerate(argv) if a == "--write"]
            self.assertEqual(writes, ["/root", "/scratch", str(reserve)])
        # A machine with none: nothing more is written.
        argv, _ = shell_command("/wall", "/root", "/scratch", "pwd",
                                room_setup([], None, None, path="/usr/bin", reserve=lambda: None))
        self.assertEqual([argv[i + 1] for i, a in enumerate(argv) if a == "--write"], ["/root", "/scratch"])

    def test_nova_reserve_dir_is_its_real_path_and_never_a_link(self):
        from nexus_rpc.account_runtime import NOVA_RESERVE_DIR, nova_reserve_dir
        self.assertEqual(NOVA_RESERVE_DIR, "/var/tmp/nova-reserve")
        with tempfile.TemporaryDirectory() as tmp:
            real = Path(tmp).resolve()
            (real / "var").mkdir()
            (real / "link").symlink_to(real / "var")
            # By its real path: the wall matches real paths (macOS: /var is /private/var).
            (real / "var/nova-reserve").mkdir()
            self.assertEqual(nova_reserve_dir(str(real / "link/nova-reserve")), real / "var/nova-reserve")
            # A link in its place could point the grant anywhere (the home directory): never granted.
            (real / "var/nova-reserve").rmdir()
            (real / "var/nova-reserve").symlink_to(real)
            self.assertIsNone(nova_reserve_dir(str(real / "var/nova-reserve")))
            (real / "var/nova-reserve").unlink()
            (real / "var/nova-reserve").write_text("")
            self.assertIsNone(nova_reserve_dir(str(real / "var/nova-reserve")))
            self.assertIsNone(nova_reserve_dir(str(real / "var/absent")))
            self.assertIsNone(nova_reserve_dir(str(real / "absent/nova-reserve")))

    def test_admin_shell_runs_with_no_wall_in_the_login_home(self):
        # ais.json's admin (--no-sandbox): the command runs as itself, with the login's HOME, never the wall.
        argv, env = shell_command(None, "/root", "/scratch", "pwd", {"path": "/usr/bin", "reads": [], "env": {}})
        self.assertEqual(argv, ["/bin/sh", "-c", "pwd"])
        self.assertEqual(env["HOME"], os.environ["HOME"])
        self.assertEqual((env["PATH"], env["TMPDIR"]), ("/usr/bin", "/scratch"))


class RealWall(unittest.IsolatedAsyncioTestCase):
    async def test_linked_toolchain_on_the_path_runs_inside_the_wall(self):
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = Path.home() / ".local/bin/nova-sandbox"
        with tempfile.TemporaryDirectory() as tmp:
            home, sdk = _layout(tmp)
            root, scratch = Path(tmp).resolve() / "project", Path(tmp).resolve() / "scratch"
            root.mkdir()
            scratch.mkdir()
            setup = room_setup([], None, None, path=f"{sdk}/bin:{SYSTEM_PATH}")
            result = await asyncio.wait_for(shell(wall, root, scratch, "go", setup), 60)
            self.assertFalse(result["isError"], result)
            self.assertIn("toolchain root read", result["content"][0]["text"])
            # Without the grants the same link is outside the wall.
            refused = await asyncio.wait_for(shell(wall, root, scratch, f"{sdk}/bin/go"), 60)
            self.assertTrue(refused["isError"])

    async def test_ssh_view_reads_its_links_and_never_the_ssh_directory(self):
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = Path.home() / ".local/bin/nova-sandbox"
        with tempfile.TemporaryDirectory() as tmp:
            ssh_dir, view, root, scratch = (Path(tmp).resolve() / name for name in ("ssh", "view", "project", "s"))
            for folder in (ssh_dir, view, root, scratch):
                folder.mkdir()
            (ssh_dir / "config").write_text("Host fleet\n")
            (ssh_dir / "key").write_text("private key text\n")
            (ssh_dir / "key.pub").write_text("public key text\n")
            (ssh_dir / "unnamed").write_text("not linked\n")
            ssh_view(view, ssh_dir, lambda host: {"identityfile": [str(ssh_dir / "key")]})
            setup = {"path": f"{view}/bin:{SYSTEM_PATH}", "reads": [view], "env": {}}
            result = await asyncio.wait_for(shell(wall, root, scratch, f"cat {view}/key.pub && command -v ssh", setup), 60)
            self.assertFalse(result["isError"], result)
            self.assertIn("public key text", result["content"][0]["text"])
            self.assertIn(f"{view}/bin/ssh", result["content"][0]["text"])
            self.assertFalse((view / "key").exists())
            for path in (ssh_dir / "key", ssh_dir / "unnamed", ssh_dir / "config"):
                refused = await asyncio.wait_for(shell(wall, root, scratch, f"cat {path}", setup), 60)
                self.assertTrue(refused["isError"], path)


    async def test_nova_reserve_dir_is_written_and_nothing_beside_it(self):
        # The reservation's gate and slot locks are written inside the wall; a file beside the directory is not.
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = Path.home() / ".local/bin/nova-sandbox"
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            root, scratch, machine = base / "project", base / "scratch", base / "var-tmp"
            reserve = machine / "nova-reserve"
            for folder in (root, scratch, reserve):
                folder.mkdir(parents=True)
            setup = {"path": SYSTEM_PATH, "reads": [], "env": {}, "reserve": reserve}
            result = await asyncio.wait_for(shell(wall, root, scratch, f": > {reserve}/gate", setup), 60)
            self.assertFalse(result["isError"], result)
            self.assertTrue((reserve / "gate").exists())
            beside = await asyncio.wait_for(shell(wall, root, scratch, f": > {machine}/other", setup), 60)
            self.assertTrue(beside["isError"], beside)
            self.assertFalse((machine / "other").exists())
            # Without the grant the gate is refused, as nova-reserve's was (operation not permitted).
            (reserve / "gate").unlink()
            refused = await asyncio.wait_for(shell(wall, root, scratch, f": > {reserve}/gate", {**setup, "reserve": None}), 60)
            self.assertTrue(refused["isError"], refused)


class SshView(unittest.TestCase):
    def test_hosts_are_the_concrete_aliases_of_the_config_and_its_includes(self):
        with tempfile.TemporaryDirectory() as tmp:
            ssh_dir = Path(tmp).resolve()
            (ssh_dir / "config.d").mkdir()
            (ssh_dir / "config.d/fleet").write_text("Host macbook studio\n  HostName macbook.example\n")
            (ssh_dir / "config").write_text("Include config.d/*\nInclude ~/absent-file\nHost space space-root\n"
                                            "Host * !bad\n  User x\nHost=b?\nMatch host other\nHost studio\n")
            self.assertEqual(ssh_hosts(ssh_dir), ["macbook", "studio", "space", "space-root"])
            self.assertEqual(ssh_hosts(ssh_dir / "absent"), [])

    def test_view_links_each_named_file_and_flattens_each_host(self):
        with tempfile.TemporaryDirectory() as tmp:
            ssh_dir, view = Path(tmp).resolve() / "ssh", Path(tmp).resolve() / "view"
            ssh_dir.mkdir()
            view.mkdir()
            (ssh_dir / "config").write_text("Host macbook\nHost bare\n")
            for name in ("rowan", "rowan.pub", "known_hosts", "fleet.known_hosts", "unnamed"):
                (ssh_dir / name).write_text(name)
            settings = {
                "macbook": {"hostname": ["macbook.example"], "user": ["glenn"], "port": ["22"],
                            "proxyjump": ["none"], "identityfile": [str(ssh_dir / "rowan"), str(ssh_dir / "id_absent")],
                            "userknownhostsfile": [str(ssh_dir / "known_hosts"), str(ssh_dir / "fleet.known_hosts")],
                            "controlmaster": ["auto"]},
                "bare": {"hostname": ["bare.example"], "identityfile": [str(ssh_dir / "rowan")]}}
            linked = ssh_view(view, ssh_dir, settings.get)
            # A private key is never linked, only its public half (Glenn, 2026-11-29).
            self.assertEqual(linked, [ssh_dir / "rowan.pub", ssh_dir / "known_hosts", ssh_dir / "fleet.known_hosts"])
            for source in linked:
                self.assertTrue((view / source.name).samefile(source))
            self.assertFalse((view / "unnamed").exists())
            self.assertFalse((view / "rowan").exists())
            self.assertEqual((view / "config").read_text(), (
                f'Host macbook\n  hostname "macbook.example"\n  user "glenn"\n  port "22"\n'
                f'  identityfile "{view}/rowan.pub"\n'
                f'  userknownhostsfile "{view}/known_hosts" "{view}/fleet.known_hosts"\n'
                '  controlmaster no\n  controlpath none\n  updatehostkeys no\n\n'
                f'Host bare\n  hostname "bare.example"\n  identityfile "{view}/rowan.pub"\n'
                '  userknownhostsfile "/dev/null"\n  controlmaster no\n  controlpath none\n  updatehostkeys no\n'))
            for program in ("ssh", "scp", "sftp"):
                self.assertEqual((view / "bin" / program).read_text(),
                                 f"#!/bin/sh\nexec /usr/bin/{program} -F '{view}/config' \"$@\"\n")
            empty = Path(tmp) / "empty"
            empty.mkdir()
            self.assertIsNone(ssh_view(view, empty, settings.get))


class ProjectTests(unittest.TestCase):
    def test_only_the_registered_session_and_tool_get_one_time_permission(self):
        args = {"ServerName": "nexus_project", "ToolName": COMMAND, "Arguments": {"command": "pwd"}}
        call = {"name": "call_mcp_tool", "args": args, "rawInput": args.copy()}
        params = {"sessionId": "one", "toolCall": call, "options": [
            {"kind": "allow_always", "optionId": "always"}, {"kind": "allow_once", "optionId": "once"}]}
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "selected", "optionId": "once"})
        for session, tools in (("two", {COMMAND}), (None, {COMMAND}), ("one", set())):
            self.assertEqual(permission(params, session, tools), {"outcome": "cancelled"})
        call["rawInput"] = {"ServerName": "different"}
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "cancelled"})

        call["name"] = "mcp_nexus_project_project_shell"
        self.assertEqual(permission(params, "one", {COMMAND})["optionId"], "once")
        self.assertEqual(permission(params, "two", {COMMAND}), {"outcome": "cancelled"})
        call["name"] = "mcp_other_project_shell"
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "cancelled"})

    def test_overlapping_keep_out_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            self.assertEqual(workspace_root(str(root), []), root)
            for excluded in (root, root.parent, root / "private"):
                with self.assertRaises(ValueError):
                    workspace_root(str(root), [excluded])


class NativeBus(unittest.IsolatedAsyncioTestCase):
    async def test_a_native_send_takes_every_recipient_its_schema_names(self):
        # The driver's own check (Turn.send_mail) takes the recipients the tool's schema names: an AI of this Nexus,
        # also as nexus/<name>, and an AI outside Nexus, names through 128 bytes; the server decides which it is.
        import re
        from nexus_rpc import bus_tool
        from nexus_rpc.driver import Turn

        sent = []

        class Fake:
            async def mail_request(self, kind, args, result):
                sent.append((kind, args))
                return result("receipt")

        message = {"to": "rowan", "subject": "Review", "body": "Ready?"}
        for to in ("rowan", "nexus/rowan", "a" * 128, "nexus/" + "a" * 128, "Emma.G_2-x"):
            sent.clear()
            answer = await Turn.send_mail(Fake(), {**message, "to": to})
            self.assertFalse(answer["isError"], to)
            self.assertEqual(sent, [("bus-send", {**message, "to": to})])
            self.assertIsNotNone(re.fullmatch(bus_tool.NATIVE_SCHEMA["properties"]["to"]["pattern"], to), to)
        for bad in ({"to": "a/b"}, {"to": "nexus/"}, {"to": "nexus/a/b"}, {"to": "/rowan"}, {"to": "rowan/"},
                    {"to": "a" * 129}, {"to": "-rowan"}, {"to": ""}, {"to": 3}, {"reply_to": "1796003958742-0"},
                    {"subject": "two\nlines"}, {"subject": " "}, {"subject": "x" * 4097}, {"body": None}, {"extra": "x"}):
            sent.clear()
            answer = await Turn.send_mail(Fake(), {**message, **bad})
            self.assertTrue(answer["isError"], bad)
            self.assertEqual(sent, [])
        native = {**message, "reply_to": "nx-2-" + "a" * 32}
        sent.clear()
        self.assertFalse((await Turn.send_mail(Fake(), native))["isError"])
        self.assertEqual(sent, [("bus-send", native)])

    async def test_conversation_mcp_lists_only_its_mail_tool_and_returns_the_receipt(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        calls = []

        async def send(args):
            calls.append(args)
            return {"content": [{"type": "text", "text": "receipt"}]}

        with tempfile.TemporaryDirectory() as tmp:
            async with project_tools(Path(tmp), None, [], native_send=send) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))

                async def request(method, params):
                    writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}).encode() + b"\n")
                    await writer.drain()
                    return json.loads(await asyncio.wait_for(reader.readline(), 3))

                try:
                    init = await request("initialize", {"protocolVersion": "2025-03-26"})
                    self.assertIn("tools", init["result"]["capabilities"])
                    tools = (await request("tools/list", {}))["result"]["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_bus_send"])
                    args = {"to": "emma", "subject": "Review", "body": "Ready?"}
                    answer = await request("tools/call", {"name": "nexus_bus_send", "arguments": args})
                    self.assertEqual(answer["result"]["content"][0]["text"], "receipt")
                    self.assertEqual(calls, [args])
                finally:
                    writer.close()
                    await writer.wait_closed()
            self.assertFalse(socket.exists())

    async def test_a_reply_to_a_bus_message_goes_back_over_the_bus_or_keeps_its_id(self):
        import asyncio
        import json
        from unittest import mock
        from nexus_rpc import bus_tool
        from nexus_rpc.project_tools import project_tools

        calls, bus = [], []

        async def send(args):
            calls.append(args)
            return {"content": [{"type": "text", "text": "receipt"}]}

        def over_bus(grant, args):
            bus.append((grant, args))
            return "rowan 1796003958800-0"

        native = "nx-2-" + "a" * 32
        for sender in ("stella@127.0.0.1:6379", None):
            calls.clear()
            bus.clear()
            with tempfile.TemporaryDirectory() as tmp, mock.patch.object(bus_tool, "send", over_bus):
                async with project_tools(Path(tmp), None, [], sender, native_send=send) as (_, socket):
                    reader, writer = await asyncio.open_unix_connection(str(socket))

                    async def call(args):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                                                 "params": {"name": "nexus_bus_send", "arguments": args}}).encode() + b"\n")
                        await writer.drain()
                        return json.loads(await asyncio.wait_for(reader.readline(), 3))

                    try:
                        reply = {"to": "rowan", "subject": "Re: check", "body": "All pass.", "reply_to": "1796003958742-0"}
                        answer = await call(reply)
                        self.assertNotIn("isError", answer["result"])
                        if sender:
                            self.assertEqual(bus, [(sender, reply)])
                            self.assertEqual(calls, [])
                            self.assertEqual(answer["result"]["content"][0]["text"], "rowan 1796003958800-0")
                        else:
                            self.assertEqual(bus, [])
                            self.assertEqual(calls, [{"to": "rowan", "subject": "Re: check",
                                                      "body": "In reply to message bus id 1796003958742-0\n\nAll pass."}])
                        calls.clear()
                        bus.clear()
                        mine = {"to": "emma", "subject": "Re", "body": "Yes.", "reply_to": native}
                        await call(mine)
                        self.assertEqual((calls, bus), ([mine], []))
                    finally:
                        writer.close()
                        await writer.wait_closed()

    def test_the_native_schema_takes_nexus_and_outside_recipients(self):
        import re
        from nexus_rpc import bus_tool
        pattern = bus_tool.NATIVE_SCHEMA["properties"]["to"]["pattern"]
        for ok in ("rowan", "nexus/rowan", "a" * 128, "nexus/" + "a" * 128):
            self.assertIsNotNone(re.fullmatch(pattern, ok), ok)
        for bad in ("a/b", "nexus/", "nexus/a/b", "/rowan", "rowan/", "a" * 129, "-rowan", ""):
            self.assertIsNone(re.fullmatch(pattern, bad), bad)
        self.assertIn("an AI outside Nexus in your message bus roster", bus_tool.NATIVE_TOOL["description"])
        # The tool that sends as a granted bus name keeps the plain names.
        self.assertIsNone(re.fullmatch(bus_tool.SCHEMA["properties"]["to"]["pattern"], "nexus/rowan"))

    def test_the_native_schema_accepts_both_id_forms(self):
        import re
        from nexus_rpc import bus_tool
        pattern = bus_tool.NATIVE_SCHEMA["properties"]["reply_to"]["pattern"]
        for ok in ("1796003830024-0", "nx-2-" + "f" * 32):
            self.assertIsNotNone(re.fullmatch(pattern, ok), ok)
        for bad in ("", "1796003830024", "nx-0-" + "f" * 32, "-0", "a-1"):
            self.assertIsNone(re.fullmatch(pattern, bad), bad)

class Roadmap(unittest.IsolatedAsyncioTestCase):
    @unittest.skipUnless(os.getenv("NEXUS_TEST_ROADMAP"), "requires built roadmap helper")
    async def test_roadmap_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], roadmap=os.environ["NEXUS_TEST_ROADMAP"]) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_roadmap"])
                    result = await request("tools/call", {"name": "nexus_roadmap", "arguments": {"action": "example"}})
                    self.assertFalse(result["isError"])
                    self.assertIn(":task", result["content"][0]["text"])
                finally:
                    writer.close()
                    await writer.wait_closed()


class HelperLog(unittest.TestCase):
    def test_each_helper_call_logs_its_action_and_exit_never_an_argument(self):
        import io
        import subprocess
        from nexus_rpc import tool_helper
        for code, out, err in ((0, b"done", b""), (3, b"", b"REFUSED reason=x")):
            with self.subTest(code=code):
                ran = subprocess.CompletedProcess([], code, out, err)
                log = io.StringIO()
                with mock.patch.object(tool_helper.subprocess, "run", return_value=ran) as run, \
                        mock.patch.object(tool_helper.sys, "stderr", log):
                    result = tool_helper.call("/srv/nexus-secrets", {"action": "exec", "name": "hunter2-job"}, "/ctx")
                self.assertEqual(run.call_args.args[0], ["/srv/nexus-secrets", "mcp-call", "/ctx"])
                self.assertEqual(run.call_args.kwargs["input"], b'{"action":"exec","name":"hunter2-job"}')
                self.assertEqual(log.getvalue(), f"nexus-mcp: nexus-secrets exec exit {code}\n")
                self.assertEqual(result, {"isError": bool(code), "content": [{"type": "text",
                                          "text": "REFUSED reason=x" if code else "done"}]})
        self.assertEqual(tool_helper.log_line("/x/h", {"action": "rm -rf /; $(x)"}, 1), "nexus-mcp: h - exit 1")

    def test_secrets_exec_maps_its_arguments_and_session_directory_and_waits_for_the_command(self):
        import subprocess
        from nexus_rpc import tool_helper, vault_tool
        props = vault_tool.TOOL["inputSchema"]["properties"]
        self.assertEqual({"only", "command", "cwd", "timeoutSeconds"} - props.keys(), set())
        failed = subprocess.CompletedProcess([], 1, b"", b"SECRETS EXEC STARTING as=s keys=1 cmd=git\nfatal\nSECRETS EXEC EXIT 3")
        with mock.patch.object(tool_helper.subprocess, "run", return_value=failed) as run, \
                mock.patch.object(tool_helper.sys, "stderr"):
            args = {"action": "exec", "only": ["GH_TOKEN"], "command": ["git", "push"]}
            result = vault_tool.call(("/srv/nexus-secrets", "/srv/vault/ai/acct", "/work/project"), args)
        self.assertEqual(run.call_args.args[0], ["/srv/nexus-secrets", "mcp-call", "/srv/vault/ai/acct", "/work/project"])
        self.assertEqual(run.call_args.kwargs["timeout"], 615)
        self.assertEqual(run.call_args.kwargs["env"], {})
        self.assertEqual(result, {"isError": True, "content": [{"type": "text", "text": failed.stderr.decode()}]})
        with mock.patch.object(tool_helper.subprocess, "run", return_value=failed) as run, \
                mock.patch.object(tool_helper.sys, "stderr"):
            vault_tool.call(("/srv/nexus-secrets", "/srv/vault/ai/acct"), {"action": "names"})
        self.assertEqual(run.call_args.kwargs["timeout"], 15)


class Registry(unittest.TestCase):
    def test_registry_is_nova_config_through_the_secrets_helper(self):
        import subprocess
        from nexus_rpc import registry_tool, tool_helper
        ok = subprocess.CompletedProcess([], 0, b"studio\n", b"")
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ok) as run, mock.patch.object(tool_helper.sys, "stderr"):
            result = registry_tool.call(("/srv/nexus-secrets", "/srv/vault/ai/acct", "/work"), {"args": ["machine", "list"]})
        self.assertEqual(run.call_args.args[0], ["/srv/nexus-secrets", "mcp-call", "/srv/vault/ai/acct", "/work"])
        self.assertEqual(run.call_args.kwargs["input"], b'{"args":["machine","list"],"action":"registry"}')
        self.assertEqual(run.call_args.kwargs["timeout"], 615)
        self.assertEqual(result["content"][0]["text"], "studio\n")
        self.assertEqual(registry_tool.TOOL["inputSchema"]["required"], ["args"])


class Cairn(unittest.IsolatedAsyncioTestCase):
    @unittest.skipUnless(os.getenv("NEXUS_TEST_CAIRN"), "requires built Cairn helper")
    async def test_notes_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], cairn=(os.environ["NEXUS_TEST_CAIRN"], str(Path(home) / "notes"))) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_cairn"])
                    async def invoke(**args):
                        result = await request("tools/call", {"name": "nexus_cairn", "arguments": args})
                        self.assertFalse(result["isError"])
                        return result["content"][0]["text"]
                    words = "  Signal from a lantern.\n"
                    await invoke(action="append", entry="sample", text=words)
                    self.assertEqual(await invoke(action="receipt", entry="sample"), words)
                    self.assertIn("sample", await invoke(action="search", query="lantern"))
                finally:
                    writer.close()
                    await writer.wait_closed()


class Reserve(unittest.IsolatedAsyncioTestCase):
    @unittest.skipUnless(os.getenv("NEXUS_TEST_RESERVE"), "requires built reservation helper")
    async def test_reserve_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], reserve=(os.environ["NEXUS_TEST_RESERVE"], str(Path(home) / "1"))) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_reserve"])
                    async def invoke(**args):
                        result = await request("tools/call", {"name": "nexus_reserve", "arguments": args})
                        self.assertFalse(result["isError"])
                        return result["content"][0]["text"]
                    hold = json.loads(await invoke(action="acquire", exclusive=True))
                    self.assertEqual(hold["state"], "held")
                    self.assertEqual(hold["available"], 0)
                    self.assertEqual(json.loads(await invoke(action="status"))["your_lease"], hold["your_lease"])
                    released = json.loads(await invoke(action="release", lease=hold["your_lease"]["token"]))
                    self.assertEqual(released["available"], 1)
                finally:
                    writer.close()
                    await writer.wait_closed()


def _account(base, name, conversations):
    """An Antigravity account home as the driver keeps it: the Google login and the CLI's settings beside the brain,
    and each conversation's spilled step outputs under brain/<id>/.system_generated/steps/<N>/output.txt."""
    from nexus_rpc.antigravity_account import SPILL
    home = base / name
    (home / ".gemini/antigravity-cli").mkdir(parents=True)
    (home / "antigravity-oauth-token").write_text(f"{name} login\n")
    (home / ".gemini/antigravity-cli/settings.json").write_text(f"{name} settings\n")
    for conversation in conversations:
        steps = home / SPILL[0] / conversation / ".system_generated/steps/7"
        steps.mkdir(parents=True)
        (steps / "output.txt").write_text(f"{name} {conversation} spilled output\n")
        (steps.parent.parent / "logs").mkdir()
        (steps.parent.parent / "logs/transcript.jsonl").write_text("{}\n")
    return home


class SpillReads(unittest.TestCase):
    """Emma, 2026-12-01: an output over ~6 KB spills to .system_generated/steps/<N>/output.txt, outside her wall. The
    project shell reads her own conversation's spill folder, read only, and nothing wider."""

    def setUp(self):
        self.base = Path(tempfile.mkdtemp(prefix=".spill-", dir=os.getcwd())).resolve()
        self.addCleanup(lambda: __import__("shutil").rmtree(self.base, ignore_errors=True))

    def test_only_the_current_conversations_steps_folder(self):
        from nexus_rpc.antigravity_account import SPILL
        from nexus_rpc.project_tools import spill_reads
        mine = "1266a784-4848-4d35-946a-9b628bdb6364"
        home = _account(self.base, "emma", [mine, "sibling-conversation"])
        _account(self.base, "other-ai", [mine])
        self.assertEqual(spill_reads(home, SPILL, mine),
                         [home / SPILL[0] / mine / ".system_generated/steps"])
        self.assertEqual(spill_reads(home, SPILL, "sibling-conversation"),
                         [home / SPILL[0] / "sibling-conversation/.system_generated/steps"])
        # No conversation yet (a new one before the harness reports it), or one that has spilled nothing: nothing.
        self.assertEqual(spill_reads(home, SPILL, None), [])
        self.assertEqual(spill_reads(home, SPILL, "fresh"), [])
        # A harness that keeps no spill folder (Codex): nothing.
        self.assertEqual(spill_reads(home, None, mine), [])
        # An id that would reach another folder, or match more than itself, names nothing.
        for bad in ("..", "../other-ai", "a/b", "*", "?" * 36, "[s]ibling-conversation", "-x", "", mine + "/..", 7):
            self.assertEqual(spill_reads(home, SPILL, bad), [], bad)

    def test_a_link_anywhere_on_the_way_is_never_followed(self):
        from nexus_rpc.antigravity_account import SPILL
        from nexus_rpc.project_tools import spill_reads
        home = _account(self.base, "emma", ["sibling"])
        other = _account(self.base, "other-ai", ["theirs"])
        # The conversation's own folder a link to another conversation, or another AI's.
        (home / SPILL[0] / "mine").symlink_to(home / SPILL[0] / "sibling")
        (home / SPILL[0] / "linked").symlink_to(other / SPILL[0] / "theirs")
        self.assertEqual(spill_reads(home, SPILL, "mine"), [])
        self.assertEqual(spill_reads(home, SPILL, "linked"), [])
        # The steps folder a link to the account home (its login beside it).
        own = home / SPILL[0] / "own/.system_generated"
        own.mkdir(parents=True)
        (own / "steps").symlink_to(home)
        self.assertEqual(spill_reads(home, SPILL, "own"), [])
        # The brain itself a link.
        moved = self.base / "elsewhere"
        (home / SPILL[0]).rename(moved)
        (home / SPILL[0]).symlink_to(moved)
        self.assertEqual(spill_reads(home, SPILL, "sibling"), [])

    def test_grok_and_muse_session_folders(self):
        from nexus_rpc import grok_account, muse_account
        from nexus_rpc.project_tools import spill_reads
        home = self.base / "account"
        grok = home / ".grok/sessions/%2Faccount%2Froom"
        for session in ("019a-mine", "019a-sibling"):
            (grok / session / "mcp").mkdir(parents=True)
        (home / ".grok/auth.json").write_text("login\n")
        self.assertEqual(spill_reads(home, grok_account.SPILL, "019a-mine"), [grok / "019a-mine/mcp"])
        muse = home / ".local/share/muse/sessions/2026/12/01"
        for session in ("mine", "sibling"):
            (muse / session / "tool-outputs").mkdir(parents=True)
        self.assertEqual(spill_reads(home, muse_account.SPILL, "mine"), [muse / "mine/tool-outputs"])
        self.assertEqual(spill_reads(home, muse_account.SPILL, "absent"), [])

    def test_each_shell_call_reads_the_spill_of_the_conversation_reported_then(self):
        from nexus_rpc.antigravity_account import SPILL
        from nexus_rpc.project_tools import spill_reads, with_spill
        home = _account(self.base, "emma", ["first", "second"])
        current = {"id": "first"}
        spill = lambda: spill_reads(home, SPILL, current["id"])
        setup = {"path": "/usr/bin", "reads": [Path("/sdk")], "env": {}}
        argv, _ = shell_command("/wall", "/root", "/scratch", "cat x", with_spill(setup, spill, "/wall"))
        reads = [argv[i + 1] for i, a in enumerate(argv) if a == "--read"]
        self.assertEqual(reads, ["/sdk", str(home / SPILL[0] / "first/.system_generated/steps")])
        self.assertEqual(setup["reads"], [Path("/sdk")])
        # A new conversation reads its own, never the one before it; none reported yet, none read.
        current["id"] = "second"
        self.assertEqual(with_spill(setup, spill, "/wall")["reads"],
                         [Path("/sdk"), home / SPILL[0] / "second/.system_generated/steps"])
        current["id"] = None
        self.assertIs(with_spill(setup, spill, "/wall"), setup)
        # Never a write: the grant is a --read only.
        current["id"] = "first"
        argv, _ = shell_command("/wall", "/root", "/scratch", "cat x", with_spill(setup, spill, "/wall"))
        self.assertEqual([argv[i + 1] for i, a in enumerate(argv) if a == "--write"], ["/root", "/scratch"])
        # The admin's shell has no wall, and no setup of its own to widen.
        self.assertIs(with_spill(setup, spill, None), setup)


class SpillWall(unittest.IsolatedAsyncioTestCase):
    """The same grant through the real wall (nova-sandbox, Seatbelt): the spilled output reads, and nothing beside it."""

    async def test_own_spill_reads_and_sibling_other_ai_and_login_do_not(self):
        import asyncio
        import shutil
        from nexus_rpc.antigravity_account import SPILL
        from nexus_rpc.project_tools import shell, spill_reads, with_spill

        wall = Path.home() / ".local/bin/nova-sandbox"
        if not os.access(wall, os.X_OK):
            self.fail(f"the real wall test needs nova-sandbox at {wall}")
        base = Path(tempfile.mkdtemp(prefix=".spill-wall-", dir=os.getcwd())).resolve()
        self.addCleanup(shutil.rmtree, base, True)
        home = _account(base, "emma", ["mine", "sibling"])
        other = _account(base, "other-ai", ["mine"])
        root, scratch = base / "project", base / "scratch"
        root.mkdir()
        scratch.mkdir()
        setup = with_spill({"path": SYSTEM_PATH, "reads": [], "env": {}},
                           lambda: spill_reads(home, SPILL, "mine"), wall)
        brain = home / SPILL[0]
        read = await asyncio.wait_for(shell(wall, root, scratch, f"cat {brain}/mine/.system_generated/steps/7/output.txt",
                                            setup), 60)
        self.assertFalse(read["isError"], read)
        self.assertIn("emma mine spilled output", read["content"][0]["text"])
        # Read only.
        written = await asyncio.wait_for(shell(wall, root, scratch, f": > {brain}/mine/.system_generated/steps/x",
                                               setup), 60)
        self.assertTrue(written["isError"], written)
        self.assertFalse((brain / "mine/.system_generated/steps/x").exists())
        for path in (brain / "sibling/.system_generated/steps/7/output.txt",       # a sibling conversation's
                     brain / "mine/.system_generated/logs/transcript.jsonl",         # beside the steps folder
                     other / SPILL[0] / "mine/.system_generated/steps/7/output.txt",  # another AI's
                     home / "antigravity-oauth-token",                               # the account's login
                     home / ".gemini/antigravity-cli/settings.json"):                # and its settings
            with self.subTest(path=path):
                refused = await asyncio.wait_for(shell(wall, root, scratch, f"cat {path}", setup), 60)
                self.assertTrue(refused["isError"], refused)
                self.assertNotIn("spilled output", refused["content"][0]["text"])
                self.assertNotIn("login", refused["content"][0]["text"].replace("Exit", ""))
        # Without the grant, its own spill is outside the wall too (the bug Emma met).
        before = await asyncio.wait_for(shell(wall, root, scratch,
                                              f"cat {brain}/mine/.system_generated/steps/7/output.txt",
                                              {"path": SYSTEM_PATH, "reads": [], "env": {}}), 60)
        self.assertTrue(before["isError"], before)
