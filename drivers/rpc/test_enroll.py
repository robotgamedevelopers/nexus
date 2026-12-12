"""Exercise the actual private HTTP, Unix socket and terminal with synthetic sign-in programs."""

import errno
import http.client
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import Mock, patch
from urllib.parse import urlencode, urlsplit

from nexus_rpc import antigravity_account, codex_account, muse_account
from nexus_rpc.account_runtime import (
    PENDING,
    enrolled,
    process_env,
    remove_receipt_if_current,
)
from nexus_rpc.enroll import (
    CODE_ASK,
    DEVICE_PAGE,
    PASTE_CODE,
    Login,
    Portal,
    enrollment_lock,
    link_from,
    prepare,
    recover,
    run,
    quiet_input,
    run_paste,
    device_page,
)

GOOGLE = "https://accounts.google.com/o/oauth2/auth?test=one&scope=two"


class DevicePageFromAnotherMachine(unittest.TestCase):
    """A device flow's vendor page, with its code, handed to the runner beside the private page (src/sync/signin.h
    devicePage): no socket, no process, no time."""

    def test_the_page_carries_the_code_as_its_user_code(self):
        self.assertEqual(DEVICE_PAGE, {"grok", "muse"})
        self.assertEqual(
            device_page("https://accounts.x.ai/device", "FXTR-0001"),
            "https://accounts.x.ai/device?user_code=FXTR-0001",
        )
        self.assertEqual(
            device_page("https://auth.meta.com/oauth/device/?a=b", "WXYZ-7890"),
            "https://auth.meta.com/oauth/device/?a=b&user_code=WXYZ-7890",
        )
        self.assertEqual(
            device_page("https://accounts.x.ai/device?user_code=OLD1-0000", "NEW1-0001"),
            "https://accounts.x.ai/device?user_code=NEW1-0001",
        )
        self.assertEqual(device_page("https://accounts.x.ai/device", ""), "")
        self.assertEqual(device_page("", "FXTR-0001"), "")

    def run_once(self, provider, url, code, device=False, visit=False):
        """run() over a fake CLI. `visit`: a browser opens the private page (a window on the server's machine);
        without it, as from a window off the server's machine, nothing ever does."""
        said = []

        class FakeLogin:
            def __init__(self):
                self.provider = provider
                self.device = device
                self.url = ""
                self.code = ""
                self.finished = None
                self.last_seen = True
                self.result = 0
                self.polls = 0
                self.started = False

            def start(self):
                self.started = True

            def poll(self):
                # As Login: nothing is read before its CLI is started, and only start() starts it. A CLI never started
                # ends the run here as the helper's 600 s deadline would, with no login (the test, at once).
                if not self.started:
                    self.idle = getattr(self, "idle", 0) + 1
                    if self.idle > 50:
                        self.finished, self.result = 1.0, 1
                    return
                self.polls += 1
                if self.polls == 2:
                    self.url, self.code = url, code
                if self.polls == 4:
                    self.finished = 1.0

        class FakePortal:
            authority = "127.0.0.1:1"
            route = "/nexus-signin/" + "a" * 64
            timeout = None

            def __init__(self, login):
                pass

            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

            def handle_request(self):
                if visit:
                    login.start()   # Handler.do_GET of the private page starts the CLI

        login = FakeLogin()
        with (
            patch("nexus_rpc.enroll.Portal", FakePortal),
            patch("nexus_rpc.enroll.notify_runner", said.append),
        ):
            self.assertEqual(run(login), 0)
        return said

    def test_grok_and_muse_hand_over_the_vendor_page_once(self):
        for provider, url in [
            ("grok", "https://accounts.x.ai/device"),
            ("muse", "https://auth.meta.com/oauth/device/"),
        ]:
            with self.subTest(provider=provider):
                said = self.run_once(provider, url, "FXTR-0001")
                self.assertEqual(said[0], "http://127.0.0.1:1/nexus-signin/" + "a" * 64)
                self.assertEqual(said[1:], ["?page " + url + "?user_code=FXTR-0001"])

    def test_other_providers_hand_over_the_private_page_alone(self):
        said = self.run_once("codex", "https://auth.openai.com/oauth/authorize?x=1", "FXTR-0001", visit=True)
        self.assertEqual(said, ["http://127.0.0.1:1/nexus-signin/" + "a" * 64])


# Codex from a window off the server's machine (enroll.py --device, SignInDesk::claim's offMachine): Codex's own device
# flow, its page and one-time code handed over as Grok's are. Without --device, f484b8b8's browser flow, unchanged.
CODEX_DEVICE_OUTPUT = (
    "Follow these steps to sign in with ChatGPT using device code authorization:\r\n\r\n"
    "1. Open this link in your browser and sign in\r\n   \x1b[94mhttps://auth.openai.com/codex/device\x1b[0m\r\n\r\n"
    "2. Enter this one-time code after you are signed in (expires in 15 minutes)\r\n   \x1b[94mQX7P-4JK2N\x1b[0m\r\n"
)


class CodexDeviceFromAnotherMachine(unittest.TestCase):
    def test_device_auth_only_when_asked(self):
        self.assertEqual(codex_account.login_command("/c", "/h")[:2], ["/c", "login"])
        self.assertNotIn("--device-auth", codex_account.login_command("/c", "/h"))
        self.assertEqual(codex_account.login_command("/c", "/h", device=True)[:3], ["/c", "login", "--device-auth"])

    def test_the_browser_flow_takes_only_its_authorize_page(self):
        page = "https://auth.openai.com/codex/device\n"
        self.assertEqual(link_from(page, "codex"), "")
        self.assertEqual(link_from(page, "codex", True), "https://auth.openai.com/codex/device")
        authorize = "https://auth.openai.com/oauth/authorize?x=1\n"
        self.assertEqual(link_from(authorize, "codex"), authorize.strip())
        self.assertEqual(link_from(authorize, "codex", True), "")

    def run_cli(self, output, status, device=True):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            cmd = [sys.executable, "-c", "import sys,time; sys.stdout.write(sys.argv[1]); sys.stdout.flush(); "
                   "time.sleep(0.3); sys.exit(int(sys.argv[2]))", output, str(status)]
            login = Login("codex", "test", home, cmd, process_env("codex", home), device=device)
            try:
                login.start()
                seen = {}
                deadline = time.monotonic() + 5
                while login.finished is None and time.monotonic() < deadline:
                    state = login.state()
                    if state["code"]:
                        seen = dict(state)
                    time.sleep(0.02)
                return login, seen
            finally:
                login.close()

    def test_device_flow_publishes_the_page_and_code(self):
        _, seen = self.run_cli(CODEX_DEVICE_OUTPUT, 1)
        self.assertEqual(seen.get("url"), "https://auth.openai.com/codex/device")
        self.assertEqual(seen.get("code"), "QX7P-4JK2N")
        self.assertEqual(device_page(seen["url"], seen["code"]),
                         "https://auth.openai.com/codex/device?user_code=QX7P-4JK2N")

    def test_device_flow_hands_over_the_page_once(self):
        said = self.run_once_codex()
        self.assertEqual(said[1:], ["?page https://auth.openai.com/codex/device?user_code=QX7P-4JK2N"])

    def run_once_codex(self):
        return DevicePageFromAnotherMachine.run_once(
            self, "codex", "https://auth.openai.com/codex/device", "QX7P-4JK2N", device=True)

    def test_refused_device_flow_says_so(self):
        login, _ = self.run_cli(
            "Error logging in with device code: device code login is not enabled for this Codex server. Use the "
            "browser login or verify the server URL.\r\n", 1)
        self.assertEqual(login.result, 24)
        self.assertTrue(login.state().get("refused"))
        self.assertEqual(login.state()["phase"], "failed")

    def test_a_browser_flow_is_never_taken_for_a_refusal(self):
        login, _ = self.run_cli("device code login is not enabled\r\n", 1, device=False)
        self.assertNotEqual(login.result, 24)
        self.assertNotIn("refused", login.state())

    def test_device_is_codex_only(self):
        # Refused before anything is made: no account home, no login started.
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.run(
                [sys.executable, "-m", "nexus_rpc.enroll", "grok", "--binary", "/bin/false", "--account", "x",
                 "--device"],
                cwd=Path(__file__).resolve().parent, env={"PATH": os.defpath, "HOME": directory},
                capture_output=True, timeout=20)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(list(Path(directory).iterdir()), [])


class BrowserFlow(unittest.TestCase):
    def test_portal_binds_without_a_reverse_lookup(self):
        # HTTPServer names itself by socket.getfqdn, a reverse DNS lookup that waited out the resolver (35 s on the
        # macbook) before the page URL reached the runner, past link_e2e_private_signin's wait. The portal never
        # asks: a lookup here fails the test.
        def lookup(*args):
            raise AssertionError("the portal looked up its own name")

        with patch("socket.getfqdn", lookup), Portal(object()) as portal:
            self.assertEqual(portal.server_address[0], "127.0.0.1")
            self.assertTrue(portal.authority.startswith("127.0.0.1:"))

    def test_private_authorization_code_handoff(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            program = """
import os, sys
from pathlib import Path
assert os.isatty(0) and os.isatty(1)
assert os.environ['HOME'] == os.getcwd()
assert 'NEXUS_SIGNIN_FLOW' not in os.environ
assert 'NEXUS_SIGNIN_SOCKET' not in os.environ
print('private terminal transcript')
print('https://accounts.google.com.evil.invalid/path')
print('https://accounts.google.com/o/oauth2/auth?test=one&scope=two')
print('Paste the authorization code:', end='', flush=True)
if input() != 'synthetic-answer': sys.exit(1)
store = Path.home() / '.gemini/antigravity-cli'
store.mkdir(parents=True)
(store / 'antigravity-oauth-token').write_text('{"access_token":"test-fixture"}')
"""
            login = Login(
                "antigravity",
                "local-fixture",
                home,
                [sys.executable, "-c", program],
                process_env("antigravity", home),
            )
            result = []
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as unix:
                path = str(home / "flow")
                unix.bind(path)
                unix.listen(1)
                unix.settimeout(4)
                with patch.dict(
                    os.environ, NEXUS_SIGNIN_SOCKET=path, NEXUS_SIGNIN_FLOW="42-test"
                ):
                    worker = threading.Thread(
                        target=lambda: result.append(run(login)), daemon=True
                    )
                    worker.start()
                    self.addCleanup(login.close)
                    with unix.accept()[0] as connection:
                        notice = connection.makefile("rb").readline().decode().rstrip()
            nonce, url = notice.split()
            self.assertEqual(nonce, "42-test")
            dest = urlsplit(url)
            self.assertEqual(dest.hostname, "127.0.0.1")
            self.assertRegex(dest.path, r"^/nexus-signin/[0-9a-f]{64}$")
            origin = "http://" + dest.netloc

            def request(method, suffix="", body=None, **headers):
                conn = http.client.HTTPConnection(dest.hostname, dest.port, timeout=3)
                try:
                    conn.request(method, dest.path + suffix, body, headers)
                    res = conn.getresponse()
                    return res.status, dict(res.getheaders()), res.read().decode()
                finally:
                    conn.close()

            self.assertEqual(request("GET", "/bad")[0], 404)
            self.assertEqual(request("GET", Host="example.invalid")[0], 404)
            self.assertEqual(request("GET", Origin="https://example.invalid")[0], 404)
            self.assertEqual(request("GET", **{"Sec-Fetch-Site": "cross-site"})[0], 404)
            self.assertEqual(request("GET", "/status")[0], 403)
            self.assertIsNone(login.process)
            status, headers, page = request("GET")
            self.assertEqual(status, 200)
            self.assertIn("local-fixture", page)
            self.assertIn("frame-ancestors 'none'", headers["Content-Security-Policy"])
            self.assertEqual(headers["Cache-Control"], "no-store")
            self.assertEqual(headers["Referrer-Policy"], "no-referrer")
            self.assertIn("HttpOnly", headers["Set-Cookie"])
            cookie = headers["Set-Cookie"].split(";")[0]
            csrf = re.search(r"csrf:'([0-9a-f]{64})'", page)[1]
            self.assertEqual(request("GET")[0], 403)
            self.assertEqual(
                request("GET", "/status", Cookie="nexus_signin=wrong")[0], 403
            )

            def state():
                status, _, body = request("GET", "/status", Cookie=cookie)
                self.assertEqual(status, 200)
                self.assertNotIn("private terminal transcript", body)
                self.assertNotIn("evil.invalid", body)
                self.assertNotIn("synthetic-answer", body)
                return json.loads(body)

            def until(predicate):
                deadline = time.monotonic() + 4
                while time.monotonic() < deadline:
                    status = state()
                    if predicate(status):
                        return status
                    time.sleep(0.03)
                self.fail("The fixture sign-in did not reach its expected state")

            current = until(lambda s: s["input"])
            self.assertEqual(current["url"], GOOGLE)
            self.assertEqual(current["code"], "")
            form_headers = {
                "Origin": origin,
                "Cookie": cookie,
                "Content-Type": "application/x-www-form-urlencoded",
            }
            form = urlencode({"csrf": csrf, "code": "synthetic-answer"})
            self.assertEqual(
                request(
                    "POST",
                    body=form,
                    **{**form_headers, "Origin": "http://example.invalid"},
                )[0],
                403,
            )
            self.assertEqual(
                request("POST", body=form, **{**form_headers, "Cookie": ""})[0], 403
            )
            self.assertEqual(
                request("POST", body=form.replace(csrf, "invalid"), **form_headers)[0],
                403,
            )
            self.assertEqual(request("POST", body=form + "%0A", **form_headers)[0], 400)
            self.assertEqual(request("POST", body=form, **form_headers)[0], 204)
            current = until(lambda s: s["phase"] == "signed-in")
            self.assertEqual(
                current, {"phase": "signed-in", "url": "", "code": "", "input": False}
            )
            worker.join(4)
            self.assertEqual(result, [0])
            self.assertIsNotNone(enrolled(home, "antigravity"))

    def test_device_prompts_publish_only_the_provider_url_and_code(self):
        for provider, url in [
            ("muse", "https://auth.meta.com/fixture/link?code=WXYZ-7890"),
            ("grok", "https://accounts.x.ai/device?user_code=WXYZ-7890"),
        ]:
            with (
                self.subTest(provider=provider),
                tempfile.TemporaryDirectory() as directory,
            ):
                home = Path(directory)
                text = f"CLI details\n\x1b[92m{url}\x1b[0m\nEnter this one-time code:\n\x1b[91mWXYZ-7890\x1b[0m\n"
                cmd = [
                    sys.executable,
                    "-c",
                    "import sys,time; print(sys.argv[1],flush=True); time.sleep(10)",
                    text,
                ]
                login = Login(provider, "test", home, cmd, process_env(provider, home))
                try:
                    login.start()
                    deadline = time.monotonic() + 3
                    while not login.state()["code"] and time.monotonic() < deadline:
                        time.sleep(0.02)
                    self.assertEqual(
                        login.state(),
                        {
                            "phase": "pending",
                            "input": False,
                            "code": "WXYZ-7890",
                            "url": url,
                        },
                    )
                    self.assertFalse(login.input("value"))
                finally:
                    login.close()
                self.assertIsNone(enrolled(home, provider))
                self.assertIsNotNone(login.process.returncode)

    def test_codex_entry_point_promotes_private_login_and_preserves_it_on_repeat(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            binary = root / "vendor"
            binary.write_text(
                "#!"
                + sys.executable
                + """
import json, os, sys
from pathlib import Path
assert sys.argv[1] == 'login' and '--device-auth' not in sys.argv
assert 'OPENAI_API_KEY' not in os.environ
assert 'NEXUS_SIGNIN_FLOW' not in os.environ
assert Path.cwd() == Path.home()
target = Path(os.environ['CODEX_HOME']) / 'auth.json'
target.write_text(json.dumps({'auth_mode':'chatgpt','tokens':dict.fromkeys(
    ['id_token','access_token','refresh_token'],'synthetic')}))
print('private-native-transcript', flush=True)
"""
            )
            binary.chmod(0o700)
            env = {
                "HOME": str(root),
                "PATH": os.defpath,
                "NEXUS_SIGNIN_SOCKET": str(root / "socket"),
                "NEXUS_SIGNIN_FLOW": "test",
                "OPENAI_API_KEY": "fixture",
            }
            args = [
                sys.executable,
                "-m",
                "nexus_rpc.enroll",
                "codex",
                "--binary",
                str(binary),
                "--account",
                "local",
            ]
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
                listener.bind(env["NEXUS_SIGNIN_SOCKET"])
                listener.listen(1)
                listener.settimeout(4)
                cwd = Path(__file__).resolve().parent
                with subprocess.Popen(
                    args,
                    cwd=cwd,
                    env=env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                ) as proc:
                    try:
                        with (
                            listener.accept()[0] as channel,
                            channel.makefile("rb") as notice,
                        ):
                            url = urlsplit(
                                notice.readline().decode().strip().split()[1]
                            )

                        def fetch(suffix, headers):
                            conn = http.client.HTTPConnection(
                                url.hostname, url.port, timeout=3
                            )
                            try:
                                conn.request("GET", url.path + suffix, headers=headers)
                                response = conn.getresponse()
                                self.assertEqual(response.status, 200)
                                return response.read(), response.getheader("Set-Cookie")
                            finally:
                                conn.close()

                        page, cookie = fetch("", {})
                        self.assertNotIn(b"private-native-transcript", page)
                        deadline = time.monotonic() + 3
                        while time.monotonic() < deadline:
                            body, _ = fetch("/status", {"Cookie": cookie.split(";")[0]})
                            phase = json.loads(body)["phase"]
                            if phase != "pending":
                                break
                            time.sleep(0.02)
                        self.assertEqual(phase, "signed-in")
                        self.assertEqual(proc.communicate(timeout=3), (b"", b""))
                        self.assertEqual(proc.returncode, 0)
                    finally:
                        if proc.poll() is None:
                            proc.kill()
            home = root / ".nexus/server/harness/codex/local"
            self.assertIsNotNone(enrolled(home, "codex"))
            credential = home / ".codex/auth.json"
            stamp = credential.stat().st_mtime_ns
            binary.unlink()
            repeated = subprocess.run(
                args, cwd=cwd, env=env, capture_output=True, timeout=3, check=False
            )
            self.assertEqual(
                (repeated.returncode, repeated.stdout, repeated.stderr), (0, b"", b"")
            )
            self.assertEqual(credential.stat().st_mtime_ns, stamp)

    def test_cancel_unwinds_staging_without_enrolling(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
                sock = str(root / "flow")
                listener.bind(sock)
                listener.listen(1)
                listener.settimeout(4)
                cmd = [
                    sys.executable,
                    "-m",
                    "nexus_rpc.enroll",
                    "codex",
                    "--binary",
                    sys.executable,
                    "--account",
                    "fixture",
                ]
                env = {
                    "HOME": str(root),
                    "NEXUS_SIGNIN_SOCKET": sock,
                    "NEXUS_SIGNIN_FLOW": "test",
                    "PATH": os.defpath,
                }
                with subprocess.Popen(
                    cmd,
                    cwd=Path(__file__).resolve().parent,
                    env=env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                ) as proc:
                    try:
                        with listener.accept()[0]:
                            pass
                        proc.terminate()
                        self.assertEqual(proc.communicate(timeout=3), (b"", b""))
                        self.assertNotEqual(proc.returncode, 0)
                    finally:
                        if proc.poll() is None:
                            proc.kill()
            home = root / ".nexus/server/harness/codex/fixture"
            self.assertIsNone(enrolled(home, "codex"))
            self.assertFalse(list(home.glob(".signin-*")))
            self.assertFalse(list(home.glob(".login-bin-*")))

    def test_a_killed_helpers_stage_is_swept_by_the_next(self):
        # A helper killed before its cleanup (SIGKILL after the runner's grace, a crash) left its stage, with the
        # login its vendor wrote, and its bin directory. Nothing removed them, and every abandoned try added more
        # (models/EnrollJournal.tla NoStageLeak, witness WEnrollNoSweep). The next helper sweeps them under its lock.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            home = root / ".nexus/server/harness/codex/fixture"
            home.mkdir(mode=0o700, parents=True)
            for part in (root / ".nexus", root / ".nexus/server", root / ".nexus/server/harness", home.parent):
                part.chmod(0o700)
            stale = home / ".signin-killed1"
            (stale / ".codex").mkdir(mode=0o700, parents=True)
            stale.chmod(0o700)
            (stale / ".codex/auth.json").write_text("{}")
            (home / ".login-bin-killed1").mkdir(mode=0o700)
            foreign = home / ".signin-notours"
            foreign.mkdir(mode=0o755)
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
                sock = str(root / "flow")
                listener.bind(sock)
                listener.listen(1)
                listener.settimeout(4)
                cmd = [sys.executable, "-m", "nexus_rpc.enroll", "codex", "--binary", sys.executable,
                       "--account", "fixture"]
                env = {"HOME": str(root), "NEXUS_SIGNIN_SOCKET": sock, "NEXUS_SIGNIN_FLOW": "test",
                       "PATH": os.defpath}
                with subprocess.Popen(cmd, cwd=Path(__file__).resolve().parent, env=env,
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
                    try:
                        with listener.accept()[0]:
                            pass
                        proc.terminate()
                        self.assertEqual(proc.communicate(timeout=3), (b"", b""))
                    finally:
                        if proc.poll() is None:
                            proc.kill()
            self.assertFalse(stale.exists())
            self.assertFalse((home / ".login-bin-killed1").exists())
            self.assertTrue(foreign.exists())
            self.assertFalse([p for p in home.glob(".signin-*") if p != foreign])

    def test_unsafe_links_never_enter_browser_state(self):
        for candidate in [
            "http://accounts.google.com/auth",
            "https://accounts.google.com.example.invalid/auth",
            "https://accounts.google.com@other.invalid/auth",
            "https://other.invalid@accounts.google.com/auth",
            "https://accounts.google.com:443/auth",
            "https://accounts.google.com\\@other.invalid/auth",
            "https://auth.openai.com/device",
        ]:
            self.assertEqual(link_from(candidate + "\n", "antigravity"), "")

    def test_enrollment_lock_excludes_other_helpers_and_releases_on_exit(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            with (
                enrollment_lock(home),
                self.assertRaises(BlockingIOError),
                enrollment_lock(home),
            ):
                self.fail("Overlapping sign-in unexpectedly acquired an account")
            with enrollment_lock(home):
                pass


# A scripted Antigravity CLI: its terminal prompt is the one the real `agy acp --login` prints (2026-11 tracer), and
# it takes the code on its terminal. A second prompt after a wrong code is what a vendor that refuses it does.
PASTE_PEER = """
import os, sys
from pathlib import Path
assert os.isatty(0) and os.isatty(1)
print('Open this link in a browser to log in with Google:')
print()
print('  https://accounts.google.com/o/oauth2/auth?test=one&scope=two')
print()
while True:
    print('Then paste the authorization code, or the full URL of the page you land on, and press Enter:', end='',
          flush=True)
    if input() == 'synthetic-answer':
        break
    print('That code was not accepted.')
store = Path.home() / '.gemini/antigravity-cli'
store.mkdir(parents=True)
(store / 'antigravity-oauth-token').write_text('{"access_token":"test-fixture"}')
"""


class PastedCodeFlow(unittest.TestCase):
    """run_paste: the vendor's URL and the ask for its code go to the runner; the runner's one line is the code."""

    def start(self, home, peer=PASTE_PEER):
        login = Login(
            "antigravity",
            "remote-fixture",
            home,
            [sys.executable, "-c", peer],
            process_env("antigravity", home),
        )
        self.addCleanup(login.close)
        notes, result = [], []
        noted = threading.Condition()

        def notify(text):
            with noted:
                notes.append(text)
                noted.notify_all()

        reader, writer = os.pipe()
        self.addCleanup(os.close, reader)
        self.addCleanup(os.close, writer)
        worker = threading.Thread(
            target=lambda: result.append(run_paste(login, reader, notify=notify)), daemon=True
        )
        worker.start()

        def until(count):
            with noted:
                self.assertTrue(noted.wait_for(lambda: len(notes) >= count, timeout=4), notes)
            return list(notes)

        return login, writer, worker, result, until

    def test_antigravity_signs_in_by_a_pasted_code(self):
        self.assertIn("antigravity", PASTE_CODE)
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            login, writer, worker, result, until = self.start(home)
            # The vendor's own URL, then the ask: nothing of the terminal besides.
            self.assertEqual(until(2), [GOOGLE, CODE_ASK])
            os.write(writer, b"synthetic-answer\r\n")
            worker.join(4)
            self.assertEqual(result, [0])
            self.assertIsNotNone(enrolled(home, "antigravity"))
            self.assertNotIn(b"synthetic-answer", bytes(login.tail))

    def test_a_refused_code_ends_the_enrollment_and_no_second_is_taken(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            _, writer, worker, result, until = self.start(home)
            self.assertEqual(until(2), [GOOGLE, CODE_ASK])
            os.write(writer, b"wrong-answer\n")
            worker.join(4)
            self.assertEqual(result, [24])
            self.assertEqual(until(2), [GOOGLE, CODE_ASK])
            self.assertIsNone(enrolled(home, "antigravity"))

    def test_completed_vendor_stage_can_be_recovered_without_another_code(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            with antigravity_account.staged_login(home) as (stage, promote):
                login = Login("antigravity", "fixture", home, [], {}, login_home=stage, promote=promote)
                with self.assertRaisesRegex(ValueError, "not ready"):
                    login.commit()
            self.assertTrue(stage.is_dir())
            self.assertIsNone(enrolled(home, "antigravity"))
            private = stage / ".gemini/antigravity-cli"
            private.mkdir(parents=True, mode=0o700)
            (stage / ".gemini").chmod(0o700)
            (private / "antigravity-oauth-token").write_text('{"access_token":"fixture"}')
            self.assertTrue(recover(home, "antigravity", antigravity_account, None))
            self.assertTrue(enrolled(home, "antigravity"))
            self.assertFalse(stage.exists())

    def test_rejected_exchange_has_a_safe_exit_status(self):
        peer = PASTE_PEER.replace("print('That code was not accepted.')",
                                  "print('oauth2: invalid_grant'); sys.exit(1)")
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            _, writer, worker, result, until = self.start(home, peer)
            until(2)
            os.write(writer, b"fixture\n")
            worker.join(4)
            self.assertEqual(result, [21])
            self.assertIsNone(enrolled(home, "antigravity"))

    def test_the_runner_ending_its_terminal_ends_the_enrollment(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            _, writer, worker, result, until = self.start(home)
            until(2)
            os.dup2(os.open(os.devnull, os.O_RDONLY), writer)  # the write end gone: end of input
            worker.join(4)
            self.assertEqual(result, [1])
            self.assertIsNone(enrolled(home, "antigravity"))


class QuietInput(unittest.TestCase):
    """quiet_input on a real terminal (a pty, as the runner's): what is pasted is never echoed back."""

    def test_a_terminal_echoes_nothing_and_takes_any_length(self):
        import pty
        import termios

        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        quiet_input(slave)
        attrs = termios.tcgetattr(slave)
        self.assertEqual(attrs[3] & termios.ECHO, 0)
        self.assertEqual(attrs[3] & termios.ICANON, 0)
        self.assertEqual(attrs[6][termios.VMIN], 1)
        self.assertFalse(os.get_blocking(slave))
        os.write(master, b"synthetic-answer\n")
        self.assertEqual(os.read(slave, 64), b"synthetic-answer\n")
        # Nothing comes back to the runner's side: no echo of the code.
        os.set_blocking(master, False)
        with self.assertRaises(OSError):
            os.read(master, 64)

    def test_a_pipe_is_only_made_non_blocking(self):
        reader, writer = os.pipe()
        self.addCleanup(os.close, reader)
        self.addCleanup(os.close, writer)
        quiet_input(reader)
        self.assertFalse(os.get_blocking(reader))


class EnrollmentRecovery(unittest.TestCase):
    def write_grant(self, home, provider, value):
        if provider == "codex":
            dest = home / ".codex/auth.json"
            record = {
                "auth_mode": "chatgpt",
                "tokens": dict.fromkeys(
                    ("id_token", "access_token", "refresh_token"), value
                ),
            }
        else:
            dest = home / ".config/muse/auth.json"
            record = {
                "providers": {"meta": {"mechanism": "oauth", "access_token": value}}
            }
        dest.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        fd, name = tempfile.mkstemp(dir=dest.parent)
        with os.fdopen(fd, "w") as f:
            json.dump(record, f)
        os.replace(name, dest)

    def finished_login(self, home, provider, stage, promote, status=0):
        module = {"codex": codex_account, "muse": muse_account}[provider]
        login = Login(
            provider,
            "fixture",
            home,
            [sys.executable, "-c", f"raise SystemExit({status})"],
            process_env(provider, stage),
            login_home=stage,
            module=module,
            binary="/fixture",
            prior=module.grant_stamp(home),
            promote=promote,
        )
        login.start()
        self.addCleanup(login.close)
        login.process.wait(timeout=4)
        return login

    def test_invalid_staged_promotion_can_be_retried_with_a_fresh_login(self):
        def failed():
            raise ValueError("invalid fixture")

        with tempfile.TemporaryDirectory() as root:
            home = Path(root)
            with codex_account.staged_login(home) as (stage, _):
                self.write_grant(stage, "codex", "new-fixture")
                login = self.finished_login(home, "codex", stage, failed)
                self.assertEqual(login.state()["phase"], "failed")
            self.assertIsNone(enrolled(home, "codex"))
            self.assertIsNone(codex_account.grant_stamp(home))
            self.assertFalse((home / PENDING).exists())

    def test_transient_receipt_error_retries_without_repeating_promotion(self):
        with tempfile.TemporaryDirectory() as root:
            home = Path(root)
            with codex_account.staged_login(home) as (stage, promote):
                self.write_grant(stage, "codex", "new-fixture")
                login = self.finished_login(home, "codex", stage, promote)
                with patch(
                    "nexus_rpc.enroll.store_receipt",
                    side_effect=OSError(errno.ENOSPC, "fixture"),
                ) as install:
                    login.poll()
                    self.assertEqual(login.state()["phase"], "saving")
                    self.assertEqual(install.call_count, 1)
                self.assertIsNone(enrolled(home, "codex"))
                self.assertIsNotNone(codex_account.grant_stamp(home))
                self.assertNotIn(b"new-fixture", (home / PENDING).read_bytes())
                login.retry_at = 0
                login.poll()
                self.assertEqual(login.state()["phase"], "signed-in")
                self.assertIsNotNone(enrolled(home, "codex"))
                self.assertFalse((home / PENDING).exists())

    def test_final_directory_sync_retries_without_reviving_a_revoked_receipt(self):
        for revoked in (False, True):
            with self.subTest(revoked=revoked), tempfile.TemporaryDirectory() as root:
                home = Path(root)
                account_stat = home.stat()
                fsync = os.fsync

                def interrupt_final_sync(
                    fd, account_stat=account_stat, home=home, fsync=fsync
                ):
                    if (
                        os.path.samestat(account_stat, os.fstat(fd))
                        and (home / ".nexus-enrolled").exists()
                        and not (home / PENDING).exists()
                    ):
                        raise OSError(errno.EIO, "simulated directory sync failure")
                    fsync(fd)

                with codex_account.staged_login(home) as (stage, promote):
                    self.write_grant(stage, "codex", "new-fixture")
                    login = self.finished_login(home, "codex", stage, promote)
                    with patch("os.fsync", side_effect=interrupt_final_sync):
                        login.poll()
                    self.assertEqual(login.state()["phase"], "saving")
                    receipt = enrolled(home, "codex")
                    self.assertIsNotNone(receipt)
                    self.assertFalse((home / PENDING).exists())
                    if revoked:
                        self.assertTrue(
                            remove_receipt_if_current(home, "codex", receipt)
                        )
                    login.retry_at = 0
                    self.assertEqual(
                        login.state()["phase"], "failed" if revoked else "signed-in"
                    )
                self.assertEqual(enrolled(home, "codex") is None, revoked)

    def test_helper_restart_resumes_on_either_side_of_credential_rename(self):
        for rename_completed in (False, True):
            with (
                self.subTest(rename_completed=rename_completed),
                tempfile.TemporaryDirectory() as root,
            ):
                home = Path(root)
                self.write_grant(home, "codex", "old-fixture")
                previous = codex_account.grant_stamp(home)
                with codex_account.staged_login(home) as (stage, promote):
                    self.write_grant(stage, "codex", "new-fixture")
                    expected = codex_account.grant_stamp(stage)

                    def interrupted(rename_completed=rename_completed):
                        if rename_completed:
                            promote()
                        raise OSError(errno.EIO, "fixture")

                    login = self.finished_login(home, "codex", stage, interrupted)
                    login.poll()
                    self.assertEqual(login.state()["phase"], "saving")
                self.assertTrue(stage.exists())
                self.assertIsNone(enrolled(home, "codex"))
                self.assertEqual(
                    codex_account.grant_stamp(home),
                    expected if rename_completed else previous,
                )
                self.assertTrue(
                    recover(home, "codex", codex_account, "/no-vendor-needed")
                )
                self.assertEqual(codex_account.grant_stamp(home), expected)
                self.assertFalse(stage.exists())
                self.assertIsNotNone(enrolled(home, "codex"))

    @patch("nexus_rpc.enroll.time.monotonic", return_value=10)
    def test_muse_rechecks_rotated_staged_grant_without_overwriting_an_active_grant(
        self, clock,
    ):
        for active in (False, True):
            with self.subTest(active=active), tempfile.TemporaryDirectory() as root:
                home = Path(root)
                self.write_grant(home, "muse", "old-fixture")
                old = muse_account.grant_stamp(home)
                with muse_account.staged_login(home) as (stage, promote):
                    self.write_grant(stage, "muse", "new-fixture")
                    login = self.muse_login(home, stage, promote)

                    def transient(binary, stage):
                        self.write_grant(stage, "muse", "rotated-fixture")
                        raise OSError(errno.EAGAIN, "temporary mint failure")

                    with patch.object(
                        muse_account, "check_grant", side_effect=transient
                    ) as check:
                        login.poll()
                        clock.return_value += 60
                        self.assertEqual(login.state()["phase"], "failed")
                        self.assertEqual(login.result, 25)
                        check.assert_called_once_with("/fixture", stage)
                self.assertEqual(muse_account.grant_stamp(home), old)

                def recheck(binary, stage, active=active):
                    if active:
                        self.write_grant(stage, "muse", "checked-fixture")
                    return active

                with patch.object(muse_account, "check_grant", side_effect=recheck):
                    self.assertEqual(
                        recover(home, "muse", muse_account, "/fixture"), active
                    )
                self.assertEqual(enrolled(home, "muse") is not None, active)
                self.assertEqual(muse_account.grant_stamp(home) == old, not active)
                self.assertFalse(stage.exists())

    def muse_login(self, home, stage, promote):
        login = Login(
            "muse", "fixture", home, ["/fixture"], {}, login_home=stage,
            module=muse_account, binary="/fixture", prior=muse_account.grant_stamp(home),
            promote=promote,
        )
        login.process = Mock()
        login.process.poll.return_value = 1
        return login

    @patch("nexus_rpc.enroll.time.monotonic", return_value=10)
    def test_muse_second_outage_offers_fresh_sign_in_and_keeps_cancelled_stage(self, clock):
        with tempfile.TemporaryDirectory() as root:
            home = Path(root)
            self.write_grant(home, "muse", "old-fixture")
            old = muse_account.grant_stamp(home)
            sleep = Mock()

            def begin():
                return prepare(home, "muse", muse_account, "/fixture", sleep=sleep)

            with patch.object(muse_account, "check_grant", side_effect=OSError(errno.EAGAIN, "fixture")) as check:
                with muse_account.staged_login(home) as (stage, promote):
                    self.write_grant(stage, "muse", "pending-fixture")
                    login = self.muse_login(home, stage, promote)
                    login.poll()
                    self.assertEqual(login.result, 25)
                    pending = (home / PENDING).read_bytes()
                with self.assertRaises(OSError) as unavailable:
                    begin()
                self.assertEqual(unavailable.exception.errno, errno.EAGAIN)
                self.assertEqual(unavailable.exception.status, 26)
                self.assertEqual(begin(), (False, old))
                with muse_account.staged_login(home) as (cancelled, _):
                    pass
                self.assertFalse(cancelled.exists())
                self.assertTrue(stage.exists())
                self.assertEqual((home / PENDING).read_bytes(), pending)
                self.assertEqual(begin(), (False, old))
                self.assertEqual(check.call_count, 2)
                sleep.assert_not_called()
            with muse_account.staged_login(home) as (fresh, promote):
                self.write_grant(fresh, "muse", "replacement-fixture")
                login = self.muse_login(home, fresh, promote)
                self.assertEqual(muse_account.grant_stamp(home), old)
                with patch.object(muse_account, "check_grant", return_value=True) as check:
                    login.poll()
                    check.assert_called_once_with("/fixture", fresh)
                self.assertEqual(login.result, 0)
            self.assertFalse(stage.exists())
            self.assertFalse((home / PENDING).exists())
            self.assertIsNotNone(enrolled(home, "muse"))
            self.assertNotEqual(muse_account.grant_stamp(home), old)

    @patch("nexus_rpc.enroll.time.monotonic", return_value=10)
    def test_muse_disk_retries_never_repeat_subscription_check(self, clock):
        from nexus_rpc import enroll

        for approved in (False, True):
            with self.subTest(approved=approved), tempfile.TemporaryDirectory() as root:
                home = Path(root)
                with muse_account.staged_login(home) as (stage, promote):
                    self.write_grant(stage, "muse", "new-fixture")
                    login = self.muse_login(home, stage, promote)
                    # Lose the approval write, or the later receipt write.
                    publish = enroll._publish

                    def interrupt(*args, **kwargs):
                        if kwargs.get("replaces") is not None:
                            raise OSError(errno.ENOSPC, "fixture")
                        return publish(*args, **kwargs)

                    fault = (
                        patch.object(enroll, "store_receipt", side_effect=OSError(errno.ENOSPC, "fixture"))
                        if approved else patch.object(enroll, "_publish", side_effect=interrupt)
                    )
                    with patch.object(muse_account, "check_grant", return_value=True) as check:
                        with fault:
                            login.poll()
                        clock.return_value += 60
                        self.assertEqual(login.state()["phase"], "signed-in" if approved else "failed")
                        check.assert_called_once_with("/fixture", stage)
                    self.assertEqual(enrolled(home, "muse") is not None, approved)
                    self.assertEqual((home / PENDING).exists(), not approved)

    def test_fresh_or_revoked_account_does_not_infer_a_receipt_from_provider_files(
        self,
    ):
        with tempfile.TemporaryDirectory() as root:
            home = Path(root)
            self.write_grant(home, "codex", "previous-fixture")
            self.assertFalse(recover(home, "codex", codex_account, "/no-vendor-needed"))
            self.assertIsNone(enrolled(home, "codex"))


if __name__ == "__main__":
    unittest.main()


# A fake vendor login that does what Codex's does on macOS (the webbrowser crate: LaunchServices, not PATH's `open`
# or BROWSER): it asks whether this process may open an application through LaunchServices. It asks the sandbox
# (sandbox_check, operation "lsopen") rather than opening one, so a broken guard fails the test without putting a
# browser in front of anyone.
BROWSER_PEER = """
import ctypes, os, sys
from pathlib import Path
libsystem = ctypes.CDLL('/usr/lib/libSystem.B.dylib')
libsystem.sandbox_check.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int]
denied = libsystem.sandbox_check(os.getpid(), b'lsopen', 0)
Path(sys.argv[1]).write_text('refused' if denied else 'allowed')
"""


class NoBrowserFromALogin(unittest.TestCase):
    """A vendor login never opens a browser itself: on macOS it runs where LaunchServices opens are refused."""

    def test_a_login_is_wrapped_on_macos_and_left_alone_elsewhere(self):
        from nexus_rpc.account_runtime import NO_BROWSER_PROFILE, SANDBOX_EXEC, without_browser

        command = ["/opt/codex", "login", "-c", "x=1"]
        self.assertEqual(without_browser(command, platform="linux"), command)
        with patch("nexus_rpc.account_runtime.os.access", return_value=True):
            wrapped = without_browser(command, platform="darwin")
            self.assertEqual(wrapped, [SANDBOX_EXEC, "-p", NO_BROWSER_PROFILE, *command])
            self.assertEqual(without_browser(wrapped, platform="darwin"), wrapped)
        self.assertIn("(deny lsopen)", NO_BROWSER_PROFILE)
        with patch("nexus_rpc.account_runtime.os.access", return_value=False):
            with self.assertRaisesRegex(ValueError, "cannot open a browser"):
                without_browser(command, platform="darwin")

    def test_every_login_the_runner_starts_is_wrapped(self):
        from nexus_rpc.account_runtime import without_browser

        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            command = [sys.executable, "-c", "pass"]
            login = Login("codex", "fixture", home, command, process_env("codex", home))
            self.addCleanup(login.close)
            self.assertEqual(login.command, without_browser(command))

    @unittest.skipUnless(sys.platform == "darwin", "LaunchServices is macOS's")
    def test_a_fake_codex_cannot_open_a_browser(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory).resolve()
            said = home / "lsopen"
            login = Login("codex", "fixture", home, [sys.executable, "-I", "-c", BROWSER_PEER, str(said)],
                          process_env("codex", home))
            self.addCleanup(login.close)
            login.start()
            self.assertIsNotNone(login.process, "the fake login did not start")
            self.assertEqual(login.process.wait(timeout=30), 0)
            self.assertEqual(said.read_text(), "refused")
            # The control: the same peer outside the runner's wrapper is allowed, so "refused" above is the wrapper's.
            unwrapped = home / "unwrapped"
            subprocess.run([sys.executable, "-I", "-c", BROWSER_PEER, str(unwrapped)], check=True, timeout=30)
            self.assertEqual(unwrapped.read_text(), "allowed")
