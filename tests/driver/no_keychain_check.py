#!/usr/bin/env python3
"""A functional check of no keychain for an AI's git (tests/driver/no_keychain_cases.json), on a real git, run by hand:

    python3 -I tests/driver/no_keychain_check.py

Under the environment every AI's git gets (drivers/rpc/nexus_rpc/git_grant.py no_keychain_env), with a global config
that names a credential helper for every URL and one for the server's own URL (a stand-in that writes a mark and
answers a credential, never the real osxkeychain), it proves:
  (a) an anonymous clone still works: over http (git's dumb protocol, from a local server), git:// (a local
      git daemon) and file://;
  (b) a credentialed clone, fetch and push over http (a local server that answers 401 to everything under
      /private.git) fail at once, with git's "terminal prompts disabled", even with a terminal present, and no helper
      of the config is asked; the same without the guard asks the helper (so the check would see a lookup), and a
      deliberate `git -c credential.helper=...` (nova-secrets exec's clone recipe) is still asked;
  (c) ssh remotes are unaffected: a clone and a push over ssh:// (GIT_SSH_COMMAND a stand-in that runs the git
      service locally, as sshd would) work under the guard.
Everything is local: 127.0.0.1 servers on ports the kernel picks, files in one temporary directory; no github.com, no
real credential helper, no keychain. The system git config is skipped (GIT_CONFIG_NOSYSTEM): a Mac's may name
osxkeychain, and the control run asks every helper it can see. Exits 0 when every check passes, 1 otherwise."""
import http.server
import os
import pty
import select
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "drivers" / "rpc"))
from nexus_rpc.git_grant import no_keychain_env  # noqa: E402

FAST = 15.0  # seconds: a credential lookup that fails "at once" ends well inside this; a prompt waits forever
failures = []


def check(ok, what, detail=""):
    print(("PASS " if ok else "FAIL ") + what + (f"\n     {detail}" if detail and not ok else ""))
    if not ok:
        failures.append(what)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Handler(http.server.SimpleHTTPRequestHandler):
    """Files under the served directory (git's dumb http protocol); 401 with a Basic challenge under /private.git."""

    def do_GET(self):
        if self.path.startswith("/private.git"):
            self.send_response(401)
            self.send_header("WWW-Authenticate", 'Basic realm="nexus-check"')
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        super().do_GET()

    do_POST = do_GET

    def log_message(self, *args):
        pass


def run(argv, env, cwd=None, tty=False, timeout=FAST * 2):
    """(exit, output, seconds). With tty, git runs on a pseudo-terminal of its own (its stdin, stdout, stderr and
    controlling terminal), so a prompt would be shown and wait: the run is ended at `timeout` and reported so."""
    began = time.monotonic()
    if not tty:
        p = subprocess.run(argv, env=env, cwd=cwd, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           timeout=timeout)
        return p.returncode, p.stdout + p.stderr, time.monotonic() - began
    pid, fd = pty.fork()
    if pid == 0:
        if cwd:
            os.chdir(cwd)
        os.execvpe(argv[0], argv, env)
    out = b""
    while True:
        left = timeout - (time.monotonic() - began)
        if left <= 0:
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)
            os.close(fd)
            return None, out.decode(errors="replace"), time.monotonic() - began
        ready, _, _ = select.select([fd], [], [], min(left, 0.5))
        if ready:
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                chunk = b""
            if not chunk:
                break
            out += chunk
    _, status = os.waitpid(pid, 0)
    os.close(fd)
    return os.waitstatus_to_exitcode(status), out.decode(errors="replace"), time.monotonic() - began


def main():
    git = shutil.which("git")
    if not git:
        sys.exit("no git on the PATH")
    print(subprocess.run([git, "--version"], capture_output=True, text=True).stdout.strip())
    tmp = Path(tempfile.mkdtemp(prefix="nexus-no-keychain-"))
    servers = []
    try:
        mark = tmp / "helper-asked"
        helper = tmp / "stand-in-helper"
        helper.write_text(f"#!/bin/sh\necho \"$0 $*\" >> '{mark}'\n"
                          "test \"$1\" = get && echo username=someone && echo password=not-a-secret\nexit 0\n")
        helper.chmod(0o700)
        port = free_port()
        gitconfig = tmp / "gitconfig"
        # What the person's global config does on a Mac (credential.helper=osxkeychain), with the stand-in in its
        # place, for every URL and for this server's own: a reset must clear both.
        gitconfig.write_text(f"[credential]\n\thelper = {helper}\n"
                             f"[credential \"http://127.0.0.1:{port}\"]\n\thelper = {helper}\n"
                             "[user]\n\tname = Check\n\temail = check@example.invalid\n")
        home = tmp / "home"
        home.mkdir()
        base = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": str(home), "LANG": "C",
                "GIT_CONFIG_GLOBAL": str(gitconfig), "GIT_CONFIG_NOSYSTEM": "1", "TMPDIR": str(tmp)}
        guarded = no_keychain_env(base)

        # The guard as git reads it: the config's helpers, then the empty one from the environment, last.
        listing = run([git, "config", "--show-origin", "--get-all", "credential.helper"], guarded)[1]
        print("git config --show-origin --get-all credential.helper, guarded:\n" +
              "".join("     " + line + "\n" for line in listing.splitlines()))
        last = listing.rstrip("\n").splitlines()[-1] if listing.strip() else ""
        check(last.startswith("command line:") and last.split("\t", 1)[-1] == "",
              "the last credential.helper git reads is the empty one, from the environment", repr(listing))
        # (`git config --get-urlmatch` answers the one best match, which is not how git's credential code reads the
        # helpers: it takes every matching entry in order, the URL-specific one too, and an empty one clears the list.
        # That the URL-specific stand-in is cleared is what (b) shows: it is never asked.)
        # A config that names osxkeychain itself, as the person's on a Mac does, read only (listing runs no helper).
        mac = tmp / "gitconfig-mac"
        mac.write_text("[credential]\n\thelper = osxkeychain\n")
        mac_listing = run([git, "config", "--show-origin", "--get-all", "credential.helper"],
                          {**guarded, "GIT_CONFIG_GLOBAL": str(mac)})[1]
        print("the same over a config naming osxkeychain:\n" +
              "".join("     " + line + "\n" for line in mac_listing.splitlines()))
        mac_last = mac_listing.rstrip("\n").splitlines()[-1] if mac_listing.strip() else ""
        check("osxkeychain" in mac_listing and mac_last.startswith("command line:")
              and mac_last.split("\t", 1)[-1] == "", "over osxkeychain too, the empty helper is last", repr(mac_listing))

        # A public repository and a writable one, bare, under the served directory.
        served = tmp / "served"
        served.mkdir()
        work = tmp / "work"
        run([git, "init", "-q", "-b", "main", str(work)], base)
        (work / "README").write_text("public\n")
        run([git, "-C", str(work), "add", "README"], base)
        run([git, "-C", str(work), "commit", "-q", "-m", "one"], base)
        for name in ("pub.git", "push.git"):
            run([git, "clone", "-q", "--bare", str(work), str(served / name)], base)
            run([git, "-C", str(served / name), "update-server-info"], base)
        run([git, "-C", str(served / "push.git"), "config", "receive.denyCurrentBranch", "ignore"], base)

        httpd = http.server.ThreadingHTTPServer(
            ("127.0.0.1", port), lambda *a, **k: Handler(*a, directory=str(served), **k))
        servers.append(httpd)
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        dport = free_port()
        daemon = subprocess.Popen([git, "daemon", "--reuseaddr", "--export-all", "--listen=127.0.0.1",
                                   f"--port={dport}", f"--base-path={served}", str(served)],
                                  env=base, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        servers.append(daemon)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", dport), timeout=0.1).close()
                break
            except OSError:
                time.sleep(0.05)

        # (a) anonymous clones work under the guard, and ask no helper.
        for label, url in (("http", f"http://127.0.0.1:{port}/pub.git"), ("git://", f"git://127.0.0.1:{dport}/pub.git"),
                           ("file://", (served / "pub.git").as_uri())):
            dest = tmp / ("a-" + label.strip(":/"))
            code, out, took = run([git, "clone", "-q", url, str(dest)], guarded)
            check(code == 0 and (dest / "README").read_text() == "public\n",
                  f"(a) anonymous {label} clone works under the guard ({took:.2f}s)", out)
        check(not mark.exists(), "(a) no helper was asked for an anonymous clone")

        # (b) a credential is needed: it fails at once with no prompt, with a terminal present, and asks no helper.
        private = f"http://127.0.0.1:{port}/private.git"
        clone_dest = tmp / "b-clone"
        for label, argv, cwd in (("clone", [git, "clone", private, str(clone_dest)], None),
                                 ("fetch", [git, "fetch", private], str(tmp / "a-http")),
                                 ("push", [git, "push", private, "HEAD:main"], str(tmp / "a-http"))):
            for tty in (False, True):
                code, out, took = run(argv, guarded, cwd=cwd, tty=tty)
                where = "on a terminal" if tty else "with no terminal"
                prompted = [line for line in out.splitlines() if line.startswith(("Username for", "Password for"))]
                check(code not in (0, None) and took < FAST and "terminal prompts disabled" in out and not prompted,
                      f"(b) credentialed {label} {where} fails at once with no prompt "
                      f"(exit {code}, {took:.2f}s, limit {FAST:.0f}s)", out)
        check(not mark.exists(), "(b) no helper of the config was asked", mark.read_text() if mark.exists() else "")

        # The control: without the guard the same fetch asks the config's helper (so (b) would have seen a lookup).
        code, out, took = run([git, "fetch", private], base, cwd=str(tmp / "a-http"))
        asked = mark.exists() and "get" in mark.read_text()
        check(asked and code != 0, f"control: without the guard the config's helper is asked (exit {code}, {took:.2f}s)",
              out)
        if mark.exists():
            mark.unlink()
        # A deliberate -c after the guard is still asked (nova-secrets exec's recipe: -c credential.helper= -c ...).
        code, out, took = run([git, "-c", "credential.helper=", "-c", f"credential.helper={helper}", "fetch", private],
                              guarded, cwd=str(tmp / "a-http"))
        check(mark.exists() and "get" in mark.read_text(),
              f"a deliberate git -c credential.helper=... under the guard is still asked (exit {code})", out)
        if mark.exists():
            mark.unlink()

        # (c) ssh remotes: git's ssh transport runs as it did (the stand-in runs the service sshd would).
        fake_ssh = tmp / "fake-ssh"
        fake_ssh.write_text("#!/bin/sh\n# fake-ssh [options] host command: run the command here, as sshd would.\n"
                            "while [ $# -gt 1 ]; do case \"$1\" in -o|-p|-i|-l) shift 2;; -*) shift;; *) shift; break;; "
                            "esac; done\nexec /bin/sh -c \"$*\"\n")
        fake_ssh.chmod(0o700)
        ssh_env = {**guarded, "GIT_SSH_COMMAND": str(fake_ssh)}
        dest = tmp / "c-ssh"
        code, out, took = run([git, "clone", "-q", f"ssh://git@example.invalid{served / 'pub.git'}", str(dest)], ssh_env)
        check(code == 0 and (dest / "README").exists(), f"(c) ssh:// clone works under the guard ({took:.2f}s)", out)
        (dest / "README").write_text("pushed over ssh\n")
        run([git, "-C", str(dest), "commit", "-q", "-am", "two"], ssh_env)
        code, out, took = run([git, "-C", str(dest), "push", "-q", f"ssh://git@example.invalid{served / 'push.git'}",
                               "HEAD:main"], ssh_env)
        pushed = run([git, "-C", str(served / "push.git"), "log", "-1", "--format=%s", "main"], base)[1].strip()
        check(code == 0 and pushed == "two", f"(c) ssh:// push works under the guard ({took:.2f}s)", out)
        code, out, took = run([git, "clone", "-q", f"git@example.invalid:{served / 'pub.git'}", str(tmp / "c-scp")],
                              ssh_env)
        check(code == 0, f"(c) scp-style ssh clone works under the guard ({took:.2f}s)", out)
        check(not mark.exists(), "(c) no helper was asked over ssh")
    finally:
        for server in servers:
            if isinstance(server, subprocess.Popen):
                server.terminate()
                server.wait(timeout=5)
            else:
                server.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"{'FAILED' if failures else 'OK'}: {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
