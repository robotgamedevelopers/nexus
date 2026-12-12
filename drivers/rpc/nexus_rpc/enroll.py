"""Human-only browser handoff for an account's local, unmodified login command."""

import argparse
import errno
import fcntl
import html
import importlib
import json
import os
import pty
import re
import secrets
import select
import shutil
import signal
import socket
import socketserver
import stat
import struct
import subprocess
import tempfile
import termios
import time
from contextlib import contextmanager, nullcontext
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from typing import NamedTuple
from urllib.parse import parse_qs, parse_qsl, urlencode, urlsplit, urlunsplit

from .account_runtime import (
    EnrollmentRefused,
    PENDING,
    enrolled,
    home_for,
    locked_directory,
    process_env,
    read_pending,
    store_receipt,
    walled,
    without_browser,
)

# Only these HTTPS destinations become clickable, regardless of terminal output.
PROVIDERS = {
    "codex": ("Codex", {"auth.openai.com"}),
    "antigravity": ("Antigravity", {"accounts.google.com"}),
    "grok": ("Grok", {"accounts.x.ai"}),
    "muse": ("Muse", {"auth.meta.com"}),
}
ANSI = re.compile(r"\x1b(?:\[[0-?]*[ -/]*[@-~]|\][^\x07\x1b]*(?:\x07|\x1b\\))")
URL = re.compile(r"https://[^\s<>\"'\x00-\x1f\x7f]+")
DEVICE_CODE = re.compile(r"(?<![A-Za-z0-9-])[A-Z0-9]{4}-[A-Z0-9]{4}(?![A-Za-z0-9-])")
MAX_FORM = 8192
# These vendors end their browser sign-in on a page that shows a code to paste back into the application. Their
# enrollment needs no page on the server: the window holding the flow opens the vendor's own URL wherever it runs, and
# the code the person pastes there comes back over the server's link (src/sync/signin.h signsInByPastedCode,
# models/SignInPaste.tla). The server writes it to this process's terminal, once, as one line.
PASTE_CODE = {"antigravity"}
MAX_CODE = 2048
CODE_ASK = "?code"
# These vendors run a device flow: their CLI prints the vendor's page and a code to enter there, and finishes by
# itself once the person approves. Beside the private page (for a window on the server's machine), the runner is given
# the vendor's page with the code as its user_code, which a window on another machine opens instead (an iPhone, an
# Android tablet, a window over the tailnet: src/sync/signin.h devicePage, models/SignInPaste.tla Device).
DEVICE_PAGE = {"grok", "muse"}
# Codex's one-time code in its device flow (--device): the first word on the line after "Enter this one-time code".
# Its format is OpenAI's to choose; capital letters, digits and dashes are taken (src/sync/signin.h deviceCode).
CODEX_CODE = re.compile(r"one-time code[^\r\n]*[\r\n]+\s*([A-Z0-9]{2,16}(?:-[A-Z0-9]{2,16}){0,3})(?![A-Za-z0-9-])")
# Codex refuses its device flow where its server has it off; the helper then ends with its own status (the server's
# notice names it: SignInDesk::exited), and its page says so.
CODEX_NO_DEVICE = b"device code login is not enabled"
CODEX_NO_DEVICE_STATUS = 24
MUSE_UNAVAILABLE = 25
MUSE_START_FRESH = 26
PAGE_SAY = "?page "


def device_page(url, code):
    """The vendor's page `url` with `code` as its user_code (src/sync/signin.h devicePage); "" without both."""
    if not url or not code:
        return ""
    parts = urlsplit(url)
    query = [(k, v) for k, v in parse_qsl(parts.query, keep_blank_values=True) if k != "user_code"]
    query.append(("user_code", code))
    return urlunsplit((parts.scheme, parts.netloc, parts.path, urlencode(query), ""))


def notify_runner(url):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(3)
        sock.connect(os.environ["NEXUS_SIGNIN_SOCKET"])
        sock.sendall(
            (os.environ["NEXUS_SIGNIN_FLOW"] + " " + url + "\n").encode("ascii")
        )


def link_from(text, provider, device=False):
    for match in URL.finditer(text):
        candidate = match.group().rstrip(".,;)")
        if "\\" in candidate or len(candidate) > 4096 or not candidate.isascii():
            continue
        try:
            url = urlsplit(candidate)
        except ValueError:
            continue
        if provider == "codex" and url.path != ("/codex/device" if device else "/oauth/authorize"):
            continue
        if url.netloc in PROVIDERS[provider][1] and url.path.startswith("/"):
            return candidate
    return ""


@contextmanager
def enrollment_lock(home):
    # Receipt updates take a separate, short-lived directory lock shared with chat.
    fd = os.open(
        home / ".nexus-enrollment.lock",
        os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK,
        0o600,
    )
    try:
        info = os.fstat(fd)
        if (
            not stat.S_ISREG(info.st_mode)
            or stat.S_IMODE(info.st_mode) != 0o600
            or info.st_uid != os.getuid()
            or info.st_nlink != 1
        ):
            raise ValueError("Unsafe enrollment lock")
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        os.close(fd)


RETRY_DELAYS = (0.1, 0.25, 0.5, 1, 2, 4)
STAGE_NAME = re.compile(r"\.signin-[a-zA-Z0-9_-]{6,64}")
STAMP = re.compile(r"[a-zA-Z0-9._:-]{1,192}")


def _publish(home, encoded, *, replaces=None):
    with locked_directory(home, exclusive=True) as fd:
        old = read_pending(fd)
        if old != encoded:
            if old != replaces:
                raise ValueError("A different enrollment is pending")
            name = ".enroll-" + secrets.token_hex(12)
            file = os.open(name, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600, dir_fd=fd)
            try:
                with os.fdopen(file, "wb") as f:
                    f.write(encoded)
                    f.flush()
                    os.fsync(f.fileno())
                os.replace(name, PENDING, src_dir_fd=fd, dst_dir_fd=fd)
            finally:
                try:
                    os.unlink(name, dir_fd=fd)
                except FileNotFoundError:
                    pass
        os.fsync(fd)


def _forget(home, encoded):
    with locked_directory(home, exclusive=True) as fd:
        if read_pending(fd) == encoded:
            os.unlink(PENDING, dir_fd=fd)
            os.fsync(fd)


class Pending(NamedTuple):
    provider: str
    prior: str | None
    stamp: str | None
    stage: str | None
    stage_id: str | None
    phase: str

    def encode(self):
        saving = self.phase == "saving" and self.provider == "antigravity" and self.stage is not None
        if self.provider not in PROVIDERS or (not saving and self.phase not in ("approved", "checking")):
            raise ValueError("Invalid pending provider or phase")
        if saving and self.stamp is not None:
            raise ValueError("Unexpected stamp before qualification")
        values = [] if saving else [self.stamp]
        if self.prior is not None:
            values.append(self.prior)
        for value in values:
            if not isinstance(value, str) or not STAMP.fullmatch(value):
                raise ValueError("Invalid provider grant stamp")
        if self.stage is None:
            if self.stage_id is not None or self.phase == "checking":
                raise ValueError("Missing enrollment stage")
        elif (
            not isinstance(self.stage, str)
            or not STAGE_NAME.fullmatch(self.stage)
            or not isinstance(self.stage_id, str)
            or not re.fullmatch(r"[0-9]+:[0-9]+", self.stage_id)
        ):
            raise ValueError("Invalid enrollment stage")
        return json.dumps(self, separators=(",", ":")).encode("ascii")

    @classmethod
    def decode(cls, encoded):
        data = json.loads(encoded)
        if not isinstance(data, list) or len(data) != 6:
            raise ValueError("Invalid pending enrollment")
        record = cls(*data)
        if record.encode() != encoded:
            raise ValueError("Invalid pending enrollment")
        return record


def _identity(path):
    info = path.lstat()
    return f"{info.st_dev}:{info.st_ino}"


def _stage_exists(home, path):
    if path.parent != home or not STAGE_NAME.fullmatch(path.name):
        raise ValueError("Invalid enrollment staging directory")
    try:
        info = path.lstat()
    except FileNotFoundError:
        return False
    if (
        not stat.S_ISDIR(info.st_mode)
        or info.st_uid != os.getuid()
        or stat.S_IMODE(info.st_mode) != 0o700
    ):
        raise ValueError("Unsafe enrollment staging directory")
    return True


@contextmanager
def staging_directory(home, resume=None):
    """Preserve an approved grant across an interrupted commit; discard ordinary canceled logins."""
    path = (
        Path(tempfile.mkdtemp(prefix=".signin-", dir=home))
        if resume is None
        else resume
    )
    if not _stage_exists(home, path):
        raise FileNotFoundError("No staging directory")
    try:
        yield path
    finally:
        with locked_directory(home) as fd:
            pending = read_pending(fd)
        if (
            pending is None or Pending.decode(pending).stage != path.name
        ) and _stage_exists(home, path):
            shutil.rmtree(path)


class GrantCheckAttempted(OSError):
    """Another recovery attempt could mint a second Muse key."""

    status = 1


def muse_outage(stage):
    """Count failed checks on this stage only. Older helpers can still read its journal."""
    failure = GrantCheckAttempted(errno.EAGAIN, "Muse unavailable")
    with locked_directory(stage, exclusive=True) as fd:
        try:
            os.mkdir(".nexus-muse-retry", 0o700, dir_fd=fd)
            failure.status = MUSE_UNAVAILABLE
        except FileExistsError:
            try:
                os.mkdir(".nexus-muse-fresh", 0o700, dir_fd=fd)
            except FileExistsError:
                pass
            failure.status = MUSE_START_FRESH
        os.fsync(fd)
    return failure


def muse_replacement(home):
    """A new sign-in may supersede this exact failed check. Keep it if the person cancels."""
    with locked_directory(home) as fd:
        encoded = read_pending(fd)
    if encoded is None:
        return None
    record = Pending.decode(encoded)
    if record.provider != "muse" or record.phase != "checking":
        return None
    stage = home / record.stage
    if not _stage_exists(home, stage) or _identity(stage) != record.stage_id:
        return None
    try:
        marker = (stage / ".nexus-muse-fresh").lstat()
    except FileNotFoundError:
        return None
    return encoded if stat.S_ISDIR(marker.st_mode) else None


def _retryable(error):
    if isinstance(error, GrantCheckAttempted):
        return False
    return error.errno in {
        errno.EAGAIN,
        errno.EBUSY,
        errno.EDQUOT,
        errno.EINTR,
        errno.EIO,
        errno.EMFILE,
        errno.ENFILE,
        errno.ENOSPC,
        errno.ESTALE,
        errno.ETIMEDOUT,
        errno.EROFS,
    }


def recover(home, provider, module, binary, *, promote=None, expected_pending=None):
    """Commit a grant only when the journal and the provider's private state agree."""
    with locked_directory(home) as fd:
        encoded = read_pending(fd)
    if encoded is None:
        if expected_pending is not None and enrolled(home, provider):
            store_receipt(home, provider, pending=expected_pending)
            return True
        return False
    record = Pending.decode(encoded)
    if record.provider != provider:
        raise ValueError("Different provider in pending enrollment")
    stage = home / record.stage if record.stage else None
    staged = (
        stage is not None
        and _stage_exists(home, stage)
        and _identity(stage) == record.stage_id
    )

    def abandon():
        _forget(home, encoded)
        if staged:
            shutil.rmtree(stage)
        return False

    current = module.grant_stamp(home)
    if record.phase == "saving":
        if not staged or current != record.prior:
            return abandon()
        stamp = module.grant_stamp(stage)
        if stamp is None:
            raise ValueError("Antigravity finished but its private grant is not ready")
        approved = record._replace(stamp=stamp, phase="approved")
        _publish(home, approved.encode(), replaces=encoded)
        record, encoded = approved, approved.encode()
    if record.phase == "checking":
        # Native Muse can obtain a browser grant before its subscription mint returns. A positive
        # mint rotates its private auth file. Resume that check only inside the *same* staging directory.
        if not staged or current != record.prior or module.grant_stamp(stage) is None:
            return abandon()
        # Both prepare and Login.poll retry local I/O. Until the new phase is durable
        # that retry would also repeat the provider call. Leave recovery to the next sign-in.
        try:
            try:
                active = module.check_grant(binary, stage)
            except OSError as error:
                if error.errno == errno.EAGAIN:
                    raise muse_outage(stage) from error
                raise
            if not active:
                return abandon()
            approved = record._replace(stamp=module.grant_stamp(stage), phase="approved")
            _publish(home, approved.encode(), replaces=encoded)
        except GrantCheckAttempted:
            raise
        except OSError as error:
            raise GrantCheckAttempted(error.errno, "Could not finish the Muse grant check") from error
        record, encoded = approved, approved.encode()
    if current != record.stamp:
        if (
            not staged
            or current != record.prior
            or module.grant_stamp(stage) != record.stamp
        ):
            return abandon()
        try:
            if promote is None:
                with module.staged_login(home, resume=stage) as (_, recovered_promote):
                    recovered_promote()
            else:
                promote()
        except EnrollmentRefused:
            abandon()
            raise
        except (ValueError, FileNotFoundError):
            return abandon()
    if module.grant_stamp(home) != record.stamp:
        return abandon()
    store_receipt(home, provider, pending=encoded)
    if staged and _stage_exists(home, stage):
        shutil.rmtree(stage)
    return True


def sweep_stages(home):
    """Remove what a helper that never ran its own cleanup left (SIGKILL after the runner's grace, a crash, a power
    loss): every staging directory the journal does not name, with whatever login a vendor wrote into it, and every
    bin directory of browser stand-ins. Run under the enrollment lock, after recover() (models/EnrollJournal.tla
    NoStageLeak): no other helper of this account runs, so nothing swept is in use. An entry that is not one a helper
    made (another owner, a link, open permissions) is left as it is."""
    with locked_directory(home) as fd:
        encoded = read_pending(fd)
    keep = Pending.decode(encoded).stage if encoded is not None else None
    for path in sorted(home.iterdir()):
        if path.name == keep:
            continue
        if STAGE_NAME.fullmatch(path.name) or path.name.startswith(".login-bin-"):
            info = path.lstat()
            if (
                stat.S_ISDIR(info.st_mode)
                and info.st_uid == os.getuid()
                and stat.S_IMODE(info.st_mode) == 0o700
            ):
                shutil.rmtree(path)


def prepare(home, provider, module, binary, *, sleep=time.sleep):
    """What a helper does under the enrollment lock before its login: finish or abandon what a helper before it left
    (recover), then sweep what that helper's own cleanup never removed (sweep_stages). (True, None) when the account is
    enrolled; else (False, the provider's grant stamp before this login)."""
    for attempt in range(len(RETRY_DELAYS) + 1):
        try:
            fresh = provider == "muse" and muse_replacement(home) is not None
            if not fresh and (recover(home, provider, module, binary) or enrolled(home, provider)):
                return True, None
            prior = module.grant_stamp(home)
            break
        except OSError as error:
            if not _retryable(error) or attempt == len(RETRY_DELAYS):
                raise
            sleep(RETRY_DELAYS[attempt])
    sweep_stages(home)
    return False, prior


class Login:
    def __init__(
        self,
        provider,
        account,
        home,
        command,
        env,
        *,
        login_home=None,
        promote=None,
        module=None,
        binary=None,
        prior=None,
        device=False,
    ):
        self.provider = provider
        self.device = device
        self.refused = False
        self.account = account
        self.home = home
        self.login_home = login_home or home
        self.promote = promote
        self.module = module or importlib.import_module(
            f".{provider}_account", __package__
        )
        self.binary = binary
        self.prior = prior
        self.pending = None
        self.replaces = muse_replacement(home) if provider == "muse" else None
        self.published = False
        self.retry_at = 0
        self.retries = 0
        self.command = without_browser(command)
        self.env = env
        self.process = None
        self.master = None
        self.tail = bytearray()
        self.url = ""
        self.code = ""
        self.prompt = False
        self.finished = None
        self.result = 1
        self.last_seen = False

    def start(self):
        if self.process is not None or self.finished is not None:
            return
        master, slave = pty.openpty()
        try:
            tty = termios.tcgetattr(slave)
            tty[3] &= ~termios.ECHO
            termios.tcsetattr(slave, termios.TCSANOW, tty)
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 512, 0, 0))
            os.set_blocking(master, False)
            # Keep the vendor in the runner's process group, including on an abrupt server shutdown.
            self.process = subprocess.Popen(
                self.command,
                stdin=slave,
                stdout=slave,
                stderr=slave,
                cwd=self.login_home,
                env=self.env,
                close_fds=True,
                umask=0o077,
            )
            self.master = master
        except OSError:
            os.close(master)
            self.finished = time.monotonic()
        finally:
            os.close(slave)

    def drain(self):
        if self.master is None:
            return
        changed = False
        for _ in range(16):
            try:
                chunk = os.read(self.master, 8192)
            except BlockingIOError:
                break
            except OSError as err:
                if err.errno != errno.EIO:
                    raise
                chunk = b""
            if not chunk:
                os.close(self.master)
                self.master = None
                break
            changed = True
            self.tail.extend(chunk)
            del self.tail[:-32768]
        if not changed:
            return
        # Keep partial lines private until a delimiter proves the URL complete.
        terminal = ANSI.sub("", self.tail.decode("utf-8", "replace"))
        complete = re.sub(r"\S+$", "", terminal)
        self.url = link_from(complete, self.provider, self.device) or self.url
        if self.provider == "antigravity":
            self.prompt |= bool(
                re.search(
                    r"(?i)(?:paste|enter)[^\r\n]{0,100}(?:auth(?:orization)? )?code",
                    terminal,
                )
            )
        elif self.provider == "codex" and self.device:
            code = CODEX_CODE.search(complete)
            if code:
                self.code = code[1]
        else:
            code = DEVICE_CODE.search(complete)
            if code:
                self.code = code[0]

    def input(self, value):
        if (
            self.master is None
            or not self.prompt
            or not re.fullmatch(r"[!-~]{1,2048}", value)
        ):
            return False
        # The PTY is not a shell. Only one printable authorization code and its newline may be submitted.
        data = (value + "\n").encode("ascii")
        if os.write(self.master, data) != len(data):
            raise OSError("incomplete terminal input")
        self.prompt = False
        self.tail.clear()
        return True

    def commit(self):
        if not self.published:
            if self.pending is None:
                stage = self.login_home if self.login_home != self.home else None
                checking = hasattr(self.module, "check_grant")
                saving = self.provider == "antigravity" and stage is not None
                self.pending = Pending(
                    self.provider,
                    self.prior,
                    None if saving else self.module.grant_stamp(self.login_home),
                    stage.name if stage else None,
                    _identity(stage) if stage else None,
                    "saving" if saving else ("checking" if checking else "approved"),
                ).encode()
            _publish(self.home, self.pending, replaces=self.replaces)
            self.published = True
            if self.replaces is not None:
                old = Pending.decode(self.replaces)
                stage = self.home / old.stage
                if _stage_exists(self.home, stage) and _identity(stage) == old.stage_id:
                    shutil.rmtree(stage)
        if not recover(
            self.home,
            self.provider,
            self.module,
            self.binary,
            promote=self.promote,
            expected_pending=self.pending,
        ):
            raise ValueError("The provider grant did not qualify for enrollment")

    def poll(self):
        if (
            self.process is None
            or self.finished is not None
            or time.monotonic() < self.retry_at
        ):
            return
        self.drain()
        status = self.process.poll()
        if status is None:
            return
        self.drain()
        self.url = self.code = ""
        self.prompt = False
        if self.provider == "antigravity":
            # Only a fixed exit status leaves the helper. Vendor output can contain credentials.
            if status == 0:
                self.result = 23  # Vendor finished but Nexus could not commit its private grant.
            elif b"invalid_grant" in self.tail:
                self.result = 21  # Google rejected the authorization code.
            else:
                self.result = 22  # Vendor login failed.
        elif self.provider == "codex" and self.device and CODEX_NO_DEVICE in self.tail:
            self.result = CODEX_NO_DEVICE_STATUS
            self.refused = True
        self.tail.clear()
        if not self.refused and (status == 0 or (
            self.login_home != self.home and hasattr(self.module, "check_grant")
        )):
            try:
                self.commit()
                self.result = 0
            except OSError as error:
                if _retryable(error) and self.retries < len(RETRY_DELAYS):
                    self.retry_at = time.monotonic() + RETRY_DELAYS[self.retries]
                    self.retries += 1
                    return
                if isinstance(error, GrantCheckAttempted):
                    self.result = error.status
            except EnrollmentRefused as error:
                self.result = error.code
            except (ValueError, RuntimeError):
                pass
        self.finished = time.monotonic()

    def close(self):
        if self.master is not None:
            os.close(self.master)
            self.master = None
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.url = self.code = ""
        self.tail.clear()

    def state(self):
        self.poll()
        phase = (
            ("saving" if self.retries else "pending")
            if self.finished is None
            else ("signed-in" if self.result == 0 else "failed")
        )
        return {
            "phase": phase,
            "url": self.url,
            "code": self.code,
            "input": self.prompt,
            **({"refused": True} if self.refused else {}),
        }


class Portal(HTTPServer):
    allow_reuse_address = False

    def __init__(self, login):
        super().__init__(("127.0.0.1", 0), Handler)
        self.login = login
        self.authority = "127.0.0.1:" + str(self.server_port)
        self.route = "/nexus-signin/" + secrets.token_hex(32)
        self.session = None
        self.csrf = secrets.token_hex(32)
        self.csp_nonce = secrets.token_hex(16)

    def server_bind(self):
        # HTTPServer.server_bind names the server by socket.getfqdn(host), a reverse DNS lookup of 127.0.0.1 that
        # takes the resolver's whole timeout on a machine whose DNS does not answer it (35 s on the macbook,
        # 2026-11-25), and the page's URL reaches the runner only after it. The portal is loopback alone and its
        # name is never used: bind without the lookup.
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = host
        self.server_port = port

    def get_request(self):
        sock, addr = super().get_request()
        sock.settimeout(2)
        return sock, addr

    def handle_error(self, request, client_address):
        # Browser disconnects and malformed input must never put a request line into a log.
        pass


PAGE = """<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>Sign in to {provider} · nexus</title>
<style nonce="{nonce}">:root{{color-scheme:light dark;font:17px Inter,Roboto,system-ui}}
body{{max-width:32rem;margin:12vh auto;padding:0 1rem}}code{{font-size:1.4em}}input,button{{font:inherit}}
[hidden]{{display:none}}</style><h1>Sign in to {provider}</h1>
<p>nexus account <strong>{account}</strong></p><p id="status" role="status">Waiting for {provider}…</p>
<p id="verify" hidden>Verification code <code id="code"></code></p>
<p><a id="link" target="_blank" rel="noreferrer noopener" hidden>Open {provider} sign-in</a></p>
<form id="reply" hidden><label>Authorization code <input id="input" type="password" maxlength="2048"
 autocomplete="off" spellcheck="false"></label> <button>Continue</button></form>
<script nonce="{nonce}">
const find = id => document.getElementById(id);
let complete = false;
let offeredLink = false;
function status(message) {{
 const output = find('status');
 if (output.textContent !== message) output.textContent = message;
}}
async function refresh() {{
 try {{
  const r = await fetch(location.pathname + '/status', {{cache:'no-store'}});
  if (!r.ok) throw Error();
  const s = await r.json();
  find('link').hidden = !s.url;
  if (s.url) {{
   find('link').href = s.url;
   if ('{provider}' === 'Codex' && !s.code && !{device} && !offeredLink) {{
    location.replace(s.url);
    return;
   }}
   if (!offeredLink && document.activeElement === document.body) find('link').focus();
   offeredLink = true;
  }}
  find('verify').hidden = !s.code;
  find('code').textContent = s.code;
  find('reply').hidden = !s.input;
  complete = s.phase === 'signed-in' || s.phase === 'failed';
  status(s.phase === 'signed-in' ? 'Signed in. Return to nexus.' :
    s.refused ? 'Codex refused: device code login is not enabled for its server. Sign in from nexus on the server machine.' :
    s.phase === 'failed' ? 'Sign-in ended. Return to nexus to try again.' :
    s.phase === 'saving' ? 'Finishing sign-in…' :
    s.url ? 'Complete sign-in with {provider}.' : 'Waiting for {provider}…');
 }} catch {{ complete = true; status('Sign-in closed. Return to nexus.'); }}
 if (!complete) setTimeout(refresh, 600);
}}
find('reply').addEventListener('submit', async e => {{
 e.preventDefault();
 const value = find('input').value; find('input').value='';
 const result = await fetch(location.pathname, {{method:'POST',body:new URLSearchParams({{csrf:'{csrf}',code:value}})}});
 if (!result.ok) status('The code could not be submitted.');
}});
refresh();</script></html>"""


class Handler(BaseHTTPRequestHandler):
    server: Portal

    def log_message(self, *args):
        pass

    def reply(self, status, body=b"", mime="text/plain; charset=utf-8", *, claim=False):
        self.send_response_only(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        if claim:
            self.send_header(
                "Set-Cookie",
                f"nexus_signin={self.server.session}; Path={self.server.route}; HttpOnly; SameSite=Strict",
            )
        self.send_header("Cache-Control", "no-store")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        nonce = self.server.csp_nonce
        self.send_header(
            "Content-Security-Policy",
            "default-src 'none'; frame-ancestors 'none'; base-uri 'none'; "
            f"connect-src 'self'; script-src 'nonce-{nonce}'; style-src 'nonce-{nonce}'; form-action 'none'",
        )
        self.end_headers()
        self.wfile.write(body)

    def send_error(self, code, *args):
        self.reply(code)

    def authorized(self):
        return (
            self.headers.get_all("Host") == [self.server.authority]
            and self.headers.get_all("Origin", [])
            in ([], ["http://" + self.server.authority])
            and self.headers.get("Sec-Fetch-Site", "") != "cross-site"
        )

    def claimed(self):
        tokens = [
            part.strip()[len("nexus_signin=") :]
            for header in self.headers.get_all("Cookie", [])
            for part in header.split(";")
            if part.strip().startswith("nexus_signin=")
        ]
        return self.server.session is not None and tokens == [self.server.session]

    def do_GET(self):
        app = self.server
        if not self.authorized() or self.path not in (app.route, app.route + "/status"):
            return self.reply(404)
        claim = self.path == app.route and app.session is None
        if not claim and not self.claimed():
            return self.reply(403)
        if self.path.endswith("/status"):
            state = app.login.state()
            self.reply(200, json.dumps(state).encode(), "application/json")
            app.login.last_seen = state["phase"] in {"signed-in", "failed"}
            return
        if claim:
            app.session = secrets.token_hex(32)
        app.login.start()
        page = PAGE.format(
            provider=PROVIDERS[app.login.provider][0],
            account=html.escape(app.login.account),
            csrf=app.csrf,
            nonce=app.csp_nonce,
            device="true" if app.login.device else "false",
        )
        self.reply(200, page.encode(), "text/html; charset=utf-8", claim=claim)

    def do_POST(self):
        app = self.server
        if (
            not self.authorized()
            or not self.claimed()
            or self.path != app.route
            or self.headers.get_all("Origin") != ["http://" + app.authority]
        ):
            return self.reply(403)
        length = self.headers.get("Content-Length", "")
        if (
            self.headers.get("Transfer-Encoding")
            or len(self.headers.get_all("Content-Length", [])) != 1
            or not re.fullmatch(r"[0-9]{1,4}", length)
            or int(length) > MAX_FORM
            or self.headers.get_content_type() != "application/x-www-form-urlencoded"
        ):
            return self.reply(400)
        try:
            fields = parse_qs(
                self.rfile.read(int(length)).decode("ascii"),
                strict_parsing=True,
                max_num_fields=2,
                errors="strict",
            )
        except (UnicodeError, ValueError):
            return self.reply(400)
        if fields.get("csrf") != [app.csrf] or len(fields.get("code", [])) != 1:
            return self.reply(403)
        self.reply(204 if app.login.input(fields["code"][0]) else 400)


def quiet_input(fd):
    """Echo and line editing off on the runner's terminal: a pasted code is never echoed, and any length is taken."""
    if os.isatty(fd):
        attrs = termios.tcgetattr(fd)
        attrs[3] &= ~(termios.ECHO | termios.ICANON)
        attrs[6][termios.VMIN] = 1
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
    os.set_blocking(fd, False)


def _wipe(buffer):
    buffer[:] = b"\0" * len(buffer)
    del buffer[:]


def run_paste(login, stdin=0, *, notify=None, deadline_s=600, clock=time.monotonic, wait=None):
    """Enroll a provider whose sign-in ends in a pasted code (PASTE_CODE), with no page on the server.

    The vendor's URL goes to the runner as soon as its CLI prints it; once the CLI asks for the code, `?code` follows.
    The one line the runner then writes to `stdin` is handed to the CLI, once. A second request for a code (the CLI
    refused the first) ends the enrollment: the person starts again from the window. Nothing read here is logged.
    """
    notify = notify or notify_runner
    wait = wait or (lambda: select.select([stdin], [], [], 0.1))
    quiet_input(stdin)
    login.start()
    url_sent = asked = code_sent = False
    line = bytearray()
    deadline = clock() + deadline_s
    try:
        while clock() < deadline:
            login.poll()
            if login.finished is not None:
                return login.result
            if login.url and not url_sent:
                notify(login.url)
                url_sent = True
            if login.prompt and code_sent:
                return 24  # Vendor asked again after receiving the code.
            if url_sent and login.prompt and not asked:
                notify(CODE_ASK)
                asked = True
            try:
                chunk = os.read(stdin, 4096)
            except BlockingIOError:
                chunk = None
            if chunk == b"":
                return 1
            if chunk and asked and not code_sent:
                line.extend(chunk)
                end = line.find(b"\n")
                if end < 0 and len(line) > MAX_CODE:
                    return 1
                if end >= 0:
                    raw = bytes(line[:end]).rstrip(b"\r")
                    _wipe(line)
                    try:
                        value = raw.decode("ascii")
                    except UnicodeDecodeError:
                        return 1
                    if not login.input(value):
                        return 1
                    code_sent = True
            elif chunk:
                # Nothing is asked for: whatever came is dropped unread.
                chunk = None
            if chunk is None:
                wait()
        return 1
    finally:
        _wipe(line)


def run(login):
    with Portal(login) as portal:
        notify_runner("http://" + portal.authority + portal.route)
        portal.timeout = 0.1
        deadline = time.monotonic() + 600
        page_sent = login.provider not in DEVICE_PAGE and not login.device
        if not page_sent:
            # A device flow's vendor page and code come from its CLI, which must run before any page is visited: a
            # window off the server's machine opens the vendor's page and never this private one, so a CLI started
            # only by its visit (Handler.do_GET) never printed the code, and the window waited for a page that never
            # came (found on captain, 2026-12-04, with codex 0.174.0 --device-auth). start() is once only.
            login.start()
        while time.monotonic() < deadline:
            portal.handle_request()
            login.poll()
            if not page_sent:
                page = device_page(login.url, login.code)
                if page:
                    notify_runner(PAGE_SAY + page)
                    page_sent = True
            if login.finished is not None and (
                login.last_seen or time.monotonic() - login.finished > 3
            ):
                return login.result
    return 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("provider", choices=PROVIDERS)
    parser.add_argument("--binary", required=True, type=Path)
    parser.add_argument("--account", required=True)
    # A Codex flow started by a window off the server's machine (src/server/server.cpp, SignInDesk::claim): its device
    # flow, whose page any browser reaches.
    parser.add_argument("--device", action="store_true")
    args = parser.parse_args()
    if not args.binary.is_absolute() or (args.device and args.provider != "codex"):
        return 1
    os.umask(0o077)
    home = home_for(args.provider, args.account, create=True)
    module = importlib.import_module(f".{args.provider}_account", __package__)
    # The device flows print their verification page. A CLI opening the OS browser directly
    # would send it to whichever desktop happens to host the server. Keep that command local.
    with enrollment_lock(home):
        try:
            done, prior = prepare(home, args.provider, module, str(args.binary))
        except GrantCheckAttempted as error:
            return error.status
        if done:
            return 0
        staging = (
            module.staged_login(home)
            if hasattr(module, "staged_login")
            else nullcontext((home, None))
        )
        with (
            staging as (login_home, promote),
            tempfile.TemporaryDirectory(prefix=".login-bin-", dir=home) as directory,
        ):
            command = (
                module.login_command(str(args.binary), login_home, device=True)
                if args.device
                else module.login_command(str(args.binary), login_home)
            )
            env = process_env(args.provider, login_home)
            for binary in ("open", "xdg-open", "sensible-browser", "wslview"):
                (Path(directory) / binary).symlink_to("/usr/bin/false")
            env.update(PATH=directory + ":" + os.defpath, BROWSER="/usr/bin/false")
            # A login walled by nexus-sandbox on Linux (Grok, Antigravity) gets this env by name (--env).
            command = walled(command, env)
            login = Login(
                args.provider,
                args.account,
                home,
                command,
                env,
                login_home=login_home,
                promote=promote,
                module=module,
                binary=str(args.binary),
                prior=prior,
                device=args.device,
            )
            try:
                result = run_paste(login) if args.provider in PASTE_CODE else run(login)
                if result == 0:
                    from .refresh_catalog import after_login
                    after_login(args.provider, args.binary, home)
                return result
            finally:
                login.close()


def terminate(signum, frame):
    # The runner cancels the entire process group. Unwind staged files and reap the vendor.
    raise SystemExit(1)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, terminate)
    try:
        raise SystemExit(main())
    except Exception:  # noqa: BLE001 -- this process is the private transport boundary.
        # Nothing from an exception raised while handling credentials belongs in a terminal or log.
        raise SystemExit(1) from None
