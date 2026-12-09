"""One nexus_agent child run, supervised: its private home and credential placed, the harness CLI run (on the nexus
server or a fleet machine over ssh), its output kept redacted, and the private home and every process of the run
removed at the end, whatever the end was. The lifecycle is models/AgentRun.tla: a run is starting, running, cleaning,
then done, its outcome one of finished, failed, cancelled or timed-out; a run is done only once its credential and its
processes are gone (DoneMeansClean), and done is final (DoneIsFinal).

The supervisor is a process of its own (`python -I -m nexus_rpc.agent_run launch <run dir>` forks it, detached), so a
run outlives the tool call that started it, the AI's turn and the driver. It holds the run's lock (run.lock, flock) for
its whole life: a run whose lock anyone can take has no supervisor, and recover (from a status call, or the sweeper
every ten minutes in every driver: sweep) cleans it and ends it. No pid is trusted to tell a live supervisor.

Credentials: the supervisor reads it here, never in the tool call, and it never enters an argument, a log, the record,
the state or anything the AI reads.
- Claude: the account's current access token (the credential broker's `access`, or a legacy account's oauth-token),
  written to a file in the private home that the run script deletes before the CLI starts; the CLI gets it as
  CLAUDE_CODE_OAUTH_TOKEN.
- Codex, Muse, Grok, Antigravity: the account's login file, cut to an allowlist of the fields its CLI needs to make a
  request (ALLOWED); every other string, every refresh token and every API key among them, is blanked. No long-lived
  secret leaves the account's home, and a child can never rotate the login the AI itself runs on.
The private home is a fresh 0700 directory under a 0700 base, written with umask 077: on the server under the server's
own agents directory, on a fleet machine under the home of the run's own login there, nxa-<ai>, which nexus_ssh's
login (and every other AI's) cannot read (agent_tool: the login, its key, the fleet play that makes it).

Every process of the run is ended at every end (the spec's proc, part of the credential), and never by a pid taken
on trust: the child's pid and start time are kept in a control directory (on the server the run's own directory,
outside the child's wall, which it cannot write; on a fleet machine beside its private home, where whatever the child
writes there, the cleanup runs as the AI's own login and reaches only that login's processes); a pid that is not a
number above 1, or that is now another process (its start time differs), is not used. From it the cleanup ends the
child's session (Linux) or process group (macOS) and every descendant; on Linux also every process carrying the run's
marker, NEXUS_AGENT_RUN=<id>, in its environment, wherever it went (macOS shows no other process's environment); on a
fleet machine the last run of an AI there also ends every process left under its login.

Nothing here reads a clock or starts a process but through the Deps it is given (the unit tests give fakes)."""
import fcntl
import json
import os
import re
import shlex
import signal
import subprocess
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

TERMINAL = ("finished", "failed", "cancelled", "timed-out")
REDACTED = "[redacted]"
REMOTE_BASE = "$HOME/.nexus-agents"
HEARTBEAT_SECONDS = 5
# A run spawned but whose supervisor never took its lock within this long is taken as never started.
LAUNCH_GRACE = 60
SWEEP_SECONDS = 600
CLEAN_TRIES = 3
TRANSCRIPT_LIMIT = 256 * 1024 * 1024

# The names the run script exports, per harness, beside HOME, the XDG directories, TMPDIR and the run's marker
# (account_runtime's process_env, for a private home); a walled child's wall passes exactly these in.
KIND_ENV = {"claude": ("CLAUDE_CODE_OAUTH_TOKEN",), "codex": ("CODEX_HOME",), "muse": ("TBH_CREDENTIAL_BACKEND",),
            "grok": ("GROK_HOME",), "antigravity": ("AGY_CLI_FORCE_FILE_TOKEN_STORAGE",)}
COMMON_ENV = ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "TMPDIR", "NEXUS_AGENT_RUN")

# Where the setup step writes the credential, in the private home, per harness (the harness's own store, as its
# account module names it).
CREDENTIAL_PATH = {"claude": "credential", "codex": ".codex/auth.json", "muse": ".config/muse/auth.json",
                   "grok": ".grok/auth.json", "antigravity": ".gemini/antigravity-cli/antigravity-oauth-token"}

# Runs the CLI in the private home: $1 base, $2 run id, $3 working directory, $4 harness kind, $5 control directory
# (or -), $6 "--", then the program and its arguments. The program is found before HOME moves (the login's PATH, then
# the usual install places). An argument @PROMPT_FILE@ becomes the prompt's path in the private home, @PROMPT_TEXT@ the
# prompt itself (for a CLI that reads it from neither stdin nor a file); the prompt is also the child's stdin. The
# child is a session of its own (setsid, or perl's on a Mac), every process it starts carries NEXUS_AGENT_RUN, and its
# pid and start time go into the control directory, never into the private home the child writes. With
# NEXUS_AGENT_KEEP_HOME=1 (a walled child: its wall sets HOME itself) HOME is left as it is.
RUN_SCRIPT = r"""set -u
id=$2; d="$1/$2"; cwd=$3; kind=$4; ctl=$5; shift 6
[ "$ctl" = beside ] && { ctl="$d.ctl"; mkdir -p "$ctl" && chmod 700 "$ctl"; }
[ -d "$d" ] || { echo "nexus-agent: the run's private home is not there" >&2; exit 125; }
case $cwd in "~") cwd=$HOME ;; "~/"*) cwd="$HOME/${cwd#\~/}" ;; esac
cd "$cwd" 2>/dev/null || { echo "nexus-agent: no folder $cwd on this machine" >&2; exit 125; }
prog=$1; shift
case $prog in
/*) path=$prog ;;
*) path=$(command -v "$prog" 2>/dev/null || true)
   for p in "$HOME/.local/bin" /opt/homebrew/bin /usr/local/bin "$HOME/sdk/bin"; do
     [ -n "$path" ] || { [ -x "$p/$prog" ] && path="$p/$prog"; }
   done ;;
esac
[ -n "$path" ] || { echo "nexus-agent: $prog is not installed on this machine" >&2; exit 127; }
for a do
  shift
  case $a in @PROMPT_FILE@) a="$d/prompt" ;; @PROMPT_TEXT@) a=$(cat "$d/prompt") ;; esac
  set -- "$@" "$a"
done
PATH="$(dirname "$path"):$PATH"
export PATH NEXUS_AGENT_RUN="$id" XDG_CONFIG_HOME="$d/.config" XDG_DATA_HOME="$d/.local/share"
export XDG_CACHE_HOME="$d/.cache" XDG_STATE_HOME="$d/.local/state" TMPDIR="$d/tmp"
[ "${NEXUS_AGENT_KEEP_HOME-}" = 1 ] || export HOME="$d"
unset NEXUS_AGENT_KEEP_HOME
umask 077
mkdir -p "$TMPDIR"
case $kind in
claude) CLAUDE_CODE_OAUTH_TOKEN=$(cat "$d/credential"); rm -f "$d/credential"; export CLAUDE_CODE_OAUTH_TOKEN ;;
codex) export CODEX_HOME="$d/.codex" ;;
muse) export TBH_CREDENTIAL_BACKEND=file ;;
grok) export GROK_HOME="$d/.grok" ;;
antigravity) export AGY_CLI_FORCE_FILE_TOKEN_STORAGE=1 ;;
esac
if command -v setsid >/dev/null 2>&1; then setsid "$path" "$@" < "$d/prompt" &
elif command -v perl >/dev/null 2>&1; then perl -MPOSIX -e 'POSIX::setsid(); exec(@ARGV) or exit 127' "$path" "$@" < "$d/prompt" &
else "$path" "$@" < "$d/prompt" & fi
pid=$!
if [ "$ctl" != - ]; then
  ps -o lstart= -p "$pid" > "$ctl/child.start" 2>/dev/null
  echo "$pid" > "$ctl/child.pid"
fi
trap 'kill -TERM "$pid" 2>/dev/null' HUP INT TERM
wait "$pid"
"""

# Makes the private home and writes one file into it from stdin: $1 base, $2 run id, $3 the file's path in the home.
PLACE_SCRIPT = r"""set -u
umask 077
b=$1; d="$1/$2"; f="$d/$3"
mkdir -p "$b" && chmod 700 "$b" || { echo "nexus-agent-refused could not make $b"; exit 0; }
[ -d "$d" ] || mkdir "$d" || { echo "nexus-agent-refused could not make the private home"; exit 0; }
chmod 700 "$d"
mkdir -p "$(dirname "$f")" && cat > "$f" && chmod 600 "$f" && echo nexus-agent-placed
"""

# Ends every process of the run and removes its private home: $1 base, $2 run id, $3 control directory (or -), $4 mode
# (user: this login is the run's own, nxa-<ai>, and the last run of the AI here also ends every other process of it).
# Prints nexus-agent-clean once the home is gone.
CLEAN_SCRIPT = r"""set -u
d="$1/$2"; id=$2; ctl=$3; mode=$4
[ "$ctl" = beside ] && ctl="$d.ctl"
linux=; [ -r /proc/self/environ ] && linux=1
marked() {
  [ -n "$linux" ] || return 0
  for e in /proc/[0-9]*/environ; do
    p=${e#/proc/}; p=${p%/environ}
    [ "$p" = "$$" ] && continue
    tr '\0' '\n' < "$e" 2>/dev/null | grep -qx "NEXUS_AGENT_RUN=$id" && echo "$p"
  done
}
family() {
  if [ -n "$linux" ]; then ps -e -o pid= -o ppid= -o sid= 2>/dev/null
  else ps -A -o pid= -o ppid= -o pgid= 2>/dev/null; fi |
    awk -v r="$1" '{ pp[$1] = $2; g[$1] = $3 } END {
      in_[r] = 1; more = 1
      while (more) { more = 0; for (p in pp) if (!(p in in_) && ((pp[p] in in_) || g[p] == r)) { in_[p] = 1; more = 1 } }
      for (p in in_) if (p in pp) print p }'
}
leader=
if [ "$ctl" != - ] && [ -f "$ctl/child.pid" ]; then
  p=$(cat "$ctl/child.pid" 2>/dev/null)
  case $p in ''|*[!0-9]*) p= ;; esac
  if [ -n "$p" ] && [ "$p" -gt 1 ]; then
    now=$(ps -o lstart= -p "$p" 2>/dev/null)
    if [ -z "$now" ] || [ "$now" = "$(cat "$ctl/child.start" 2>/dev/null)" ]; then leader=$p; fi
  fi
fi
procs() { marked; [ -z "$leader" ] || family "$leader"; }
for sig in TERM KILL; do
  for p in $(procs | sort -u); do
    [ "$p" -gt 1 ] 2>/dev/null && [ "$p" != "$$" ] && kill "-$sig" "$p" 2>/dev/null
  done
  i=0; while [ "$i" -lt 5 ] && [ -n "$(procs)" ]; do sleep 1; i=$((i + 1)); done
done
rm -rf "$d"
if [ "$ctl" != - ]; then rm -f "$ctl/child.pid" "$ctl/child.start"; [ "$ctl" = "$d.ctl" ] && rmdir "$ctl" 2>/dev/null; fi
if [ "$mode" = user ] && [ -z "$(ls -A "$1" 2>/dev/null)" ]; then
  keep=" $$ "; p=$$
  while [ -n "$p" ] && [ "$p" -gt 1 ]; do p=$(ps -o ppid= -p "$p" 2>/dev/null | tr -d ' '); keep="$keep$p "; done
  for p in $(ps -U "$(id -u)" -o pid= 2>/dev/null); do
    case $keep in *" $p "*) ;; *) kill -KILL "$p" 2>/dev/null ;; esac
  done
fi
if [ -e "$d" ]; then echo nexus-agent-dirty; else echo nexus-agent-clean; fi
"""


def sh_line(script, *args, base_expr=None):
    """A command line for a remote login shell: `sh -c <script> nexus-agent <args>`, the first argument (the base)
    given as a shell expression (REMOTE_BASE) when `base_expr` is set, so $HOME is the remote one."""
    words = [shlex.quote(w) for w in ("sh", "-c", script, "nexus-agent")]
    rest = [shlex.quote(a) for a in args]
    if base_expr is not None:
        rest = [f'"{base_expr}"', *rest]
    return " ".join(words + rest)


# --- redaction and the credential's allowlist -------------------------------------------------------------------------

def secret_values(credential):
    """Every value in `credential` (bytes) worth redacting: the whole of it, and each string in it of 16 or more
    characters when it is JSON (tokens, ids)."""
    text = credential.decode(errors="replace").strip()
    values = {text} if len(text) >= 16 else set()
    try:
        data = json.loads(text)
    except ValueError:
        return sorted(values, key=len, reverse=True)
    stack = [data]
    while stack:
        item = stack.pop()
        if isinstance(item, dict):
            stack.extend(item.values())
        elif isinstance(item, list):
            stack.extend(item)
        elif isinstance(item, str) and len(item) >= 16:
            values.add(item)
    return sorted(values, key=len, reverse=True)


def redact(text, values):
    for value in values:
        if value:
            text = text.replace(value, REDACTED)
    return text


# The fields of each login file a child keeps, as dotted paths ("*" any one key): what the CLI needs to make a request
# on the access token. Every other string is blanked, so a field this list does not know (a new refresh token, an API
# key) never leaves the server; a name that looks like a refresh token is blanked even if listed.
ALLOWED = {
    "codex": {"auth_mode", "OPENAI_API_KEY", "last_refresh", "tokens.id_token", "tokens.access_token",
              "tokens.account_id", "tokens.login_owner_id", "tokens.oauth_provenance.issuer",
              "tokens.oauth_provenance.client_id"},
    "muse": {"schema_version", "providers.meta.access_token", "providers.meta.obtained_via", "providers.meta.mechanism",
             "providers.meta.api_base_url", "providers.meta.subs_active", "providers.meta.user_full_name",
             "providers.meta.user_email", "providers.meta.expires_at"},
    "grok": {"*.key", "*.auth_mode", "*.create_time", "*.user_id", "*.email", "*.principal_type", "*.principal_id",
             "*.team_id", "*.expires_at", "*.oidc_issuer", "*.oidc_client_id"},
    "antigravity": {"token.access_token", "token.token_type", "token.expiry", "token.expires_in", "auth_method",
                    "id_token_email"},
}
REFRESHISH = re.compile(r"refresh|(^|[_.-])rt($|[_.-])", re.I)


def _allowed(path, allowed):
    parts = path.split(".")
    for pattern in allowed:
        wanted = pattern.split(".")
        if len(wanted) == len(parts) and all(w in ("*", p) for w, p in zip(wanted, parts)):
            return True
    return False


def without_refresh(raw, provider=None):
    """The login file `raw` (JSON bytes) as a child gets it: every string not in the provider's ALLOWED, and every
    refresh-like one, blanked; ValueError when it is not JSON."""
    data = json.loads(raw)
    allowed = ALLOWED.get(provider)

    def strip(item, path):
        if isinstance(item, dict):
            return {k: strip(v, f"{path}.{k}" if path else k) for k, v in item.items()}
        if isinstance(item, list):
            return [strip(v, path) for v in item]
        if isinstance(item, str):
            name = path.rsplit(".", 1)[-1]
            if REFRESHISH.search(name) or (allowed is not None and not _allowed(path, allowed)):
                return ""
        return item

    return (json.dumps(strip(data, "")) + "\n").encode()


# --- files in the server's run directory: never through a link ----------------------------------------------------------

DIR_FLAGS = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW


def open_dir(path):
    """A descriptor of the directory `path`: its real path now (the system's own links, /tmp and /var on a Mac,
    resolved), then every component opened with O_NOFOLLOW (openat), so a link put anywhere on it after that is never
    followed."""
    path = Path(os.path.realpath(path))
    fd = os.open("/", DIR_FLAGS)
    try:
        for part in path.parts[1:]:
            child = os.open(part, DIR_FLAGS, dir_fd=fd)
            os.close(fd)
            fd = child
        return fd
    except BaseException:
        os.close(fd)
        raise


def read_json(path):
    try:
        path = Path(path)
        fd = open_dir(path.parent)
        try:
            data = os.open(path.name, os.O_RDONLY | os.O_NOFOLLOW, dir_fd=fd)
        finally:
            os.close(fd)
        with os.fdopen(data, "r") as stream:
            return json.loads(stream.read())
    except (OSError, ValueError):
        return None


def write_json(path, data):
    """Replace `path` with `data`: a new file made with O_EXCL|O_NOFOLLOW beside it, renamed over it."""
    path = Path(path)
    fd = open_dir(path.parent)
    try:
        temp = f".{path.name}.{os.getpid()}.{threading.get_ident()}.tmp"
        try:
            os.unlink(temp, dir_fd=fd)
        except FileNotFoundError:
            pass
        out = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600, dir_fd=fd)
        with os.fdopen(out, "w") as stream:
            json.dump(data, stream)
        os.replace(temp, path.name, src_dir_fd=fd, dst_dir_fd=fd)
    finally:
        os.close(fd)


def write_new(path, data, mode=0o600):
    """Make `path` (O_EXCL|O_NOFOLLOW) holding `data` (bytes)."""
    path = Path(path)
    fd = open_dir(path.parent)
    try:
        out = os.open(path.name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, mode, dir_fd=fd)
    finally:
        os.close(fd)
    with os.fdopen(out, "wb") as stream:
        stream.write(data)


def append_open(path):
    """`path` opened to append, made if missing, never through a link."""
    path = Path(path)
    fd = open_dir(path.parent)
    try:
        out = os.open(path.name, os.O_WRONLY | os.O_CREAT | os.O_APPEND | os.O_NOFOLLOW, 0o600, dir_fd=fd)
    finally:
        os.close(fd)
    return os.fdopen(out, "ab")


def try_lock(run_dir, blocking=False):
    """The run's lock (run.lock), or None when another process holds it (its supervisor, or a recoverer)."""
    fd = open_dir(run_dir)
    try:
        lock = os.open("run.lock", os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600, dir_fd=fd)
    finally:
        os.close(fd)
    try:
        fcntl.flock(lock, fcntl.LOCK_EX if blocking else fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        os.close(lock)
        return None
    return lock


def unlock(lock):
    if lock is not None:
        os.close(lock)


@dataclass
class Deps:
    """What a run touches outside itself. The defaults are the real ones; the unit tests give fakes."""
    now: object = time.time
    sleep: object = time.sleep
    # start(argv, env, cwd) -> a Popen-like handle (stdout and stderr pipes, poll, wait, pid)
    start: object = None
    # ssh(argv, stdin bytes or None, timeout) -> (exit code or None, output bytes): a short command
    ssh: object = None
    # credential(record) -> bytes
    credential: object = None
    pid: int = field(default_factory=os.getpid)


def base_env(home=None):
    """The environment of every process a run starts on the server (the child's own shell, ssh): a few plain names,
    the server login's HOME, and never SSH_AUTH_SOCK: no agent is used or forwarded (ssh's -F config also says
    IdentityAgent none)."""
    keep = ("PATH", "LANG", "TERM", "HOME", "USER", "LOGNAME", "SHELL")
    env = {k: v for k, v in os.environ.items() if k in keep}
    if home:
        env["HOME"] = home
    env.setdefault("PATH", "/usr/bin:/bin:/usr/sbin:/sbin")
    return env


def real_start(argv, env, cwd):
    return subprocess.Popen(argv, env=env, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, start_new_session=True)


def real_ssh(argv, data, timeout, env=None):
    try:
        done = subprocess.run(argv, input=data if data is not None else b"", capture_output=True, timeout=timeout,
                              check=False, env=env or base_env())
    except subprocess.TimeoutExpired:
        return None, b""
    except OSError as error:
        return 255, str(error).encode()
    return done.returncode, done.stdout + done.stderr


class Done(Exception):
    """The run is done: no later write may change it (DoneIsFinal)."""


class Run:
    """One run's directory (the server's, never the child's): record.json (what was asked and resolved, written once by
    spawn), state.json (the lock holder's), run.lock, cancel (asked by the AI), transcript.jsonl and stderr.log (the
    child's output, redacted), and for a run on the server child.pid and child.start (the run script's)."""

    def __init__(self, directory, deps):
        self.dir = Path(directory)
        self.deps = deps
        self.record = read_json(self.dir / "record.json")
        if not isinstance(self.record, dict):
            raise ValueError("The run's record is missing.")
        self.state = read_json(self.dir / "state.json") or {}
        self.secrets = []

    def save(self, **changes):
        """Merge `changes` into the state on disk; a done run is never written again (raises Done)."""
        current = read_json(self.dir / "state.json") or {}
        if current.get("phase") == "done":
            self.state = current
            raise Done()
        current.update(changes)
        current["updated"] = self.deps.now()
        current["heartbeat"] = self.deps.now()
        write_json(self.dir / "state.json", current)
        self.state = current

    @property
    def remote(self):
        return self.record.get("host_kind") == "remote"

    def ctl(self):
        """Where the run script keeps the child's pid and start time: on the server the run's own directory, which
        the child cannot write; on a fleet machine beside its private home, under the AI's own login, whose kill
        reaches only that login's processes."""
        return "beside" if self.remote else str(self.dir)

    def ssh(self, script, *args, data=None, timeout=60):
        argv = [*self.record["ssh_argv"], sh_line(script, *args, base_expr=REMOTE_BASE)]
        return self.deps.ssh(argv, data, timeout)

    def local_sh(self, script, *args, data=None, timeout=60):
        argv = ["/bin/sh", "-c", script, "nexus-agent", self.record["local_base"], *args]
        return self.deps.ssh(argv, data, timeout)

    def shell(self, script, *args, data=None, timeout=60):
        return (self.ssh if self.remote else self.local_sh)(script, *args, data=data, timeout=timeout)

    def place(self, credential, prompt):
        """The private home made and the credential and prompt written into it (PLACE_SCRIPT); ValueError if not."""
        kind = self.record["harness"]
        for name, data in ((CREDENTIAL_PATH[kind], credential), ("prompt", prompt)):
            code, output = self.shell(PLACE_SCRIPT, self.record["id"], name, data=data)
            if code != 0 or b"nexus-agent-placed" not in output:
                said = redact(output.decode(errors="replace").strip(), self.secrets)[:300]
                raise ValueError(f"the private home could not be made on {self.record['host']}: "
                                 f"{said or 'exit ' + str(code)}")

    def clean(self):
        """CLEAN_SCRIPT, a few times; True once every process of the run is ended and its private home is gone."""
        mode = "user" if self.remote else "-"
        for attempt in range(CLEAN_TRIES):
            code, output = self.shell(CLEAN_SCRIPT, self.record["id"], self.ctl(), mode, timeout=90)
            if code == 0 and b"nexus-agent-clean" in output:
                return True
            if attempt + 1 < CLEAN_TRIES:
                self.deps.sleep(2)
        return False

    def private_home(self):
        return str(Path(self.record["local_base"]) / self.record["id"])

    def child_argv(self):
        kind = self.record["harness"]
        cli = list(self.record["argv"])
        if self.remote:
            words = [shlex.quote(w) for w in ("sh", "-c", RUN_SCRIPT, "nexus-agent")] + [f'"{REMOTE_BASE}"'] + [
                shlex.quote(w) for w in (self.record["id"], self.record["cwd"], kind, "beside", "--", *cli)]
            return [*self.record["ssh_argv"], " ".join(words)]
        wall = self.record.get("wall")
        if wall:
            # A walled AI's child on the server runs in nexus-sandbox: its working folder and private home written,
            # the CLI's own folder read, the names the script exports passed in (KIND_ENV, COMMON_ENV), HOME set
            # inside the wall (env), and the outer wall (child_env: NEXUS_WALL_WRITE and NEXUS_WALL_READ) holding
            # every grant to the AI's own places as the wall resolves them, so a link swapped in after spawn's
            # check is refused there.
            home = self.private_home()
            names = [*COMMON_ENV, *KIND_ENV[kind]]
            cli = [wall, *[x for r in self.record.get("wall_reads", ()) for x in ("--read", r)],
                   "--write", self.record["cwd"], "--write", home, "--deny-sockets", "/tmp",
                   *[x for n in names for x in ("--env", n)], "--", "/usr/bin/env", f"HOME={home}", *cli]
        return ["/bin/sh", "-c", RUN_SCRIPT, "nexus-agent", self.record["local_base"], self.record["id"],
                self.record["cwd"], kind, self.ctl(), "--", *cli]

    def child_env(self):
        env = base_env(self.record.get("server_home"))
        if self.record.get("wall"):
            writes = [*self.record.get("wall_roots", ()), self.private_home()]
            env.update(NEXUS_AGENT_KEEP_HOME="1", NEXUS_WALL_WRITE=":".join(writes),
                       NEXUS_WALL_READ=":".join([*writes, *self.record.get("wall_reads", ())]))
        return env

    def cwd_still_inside(self):
        """For a walled child: its working folder, resolved now, right before the start, is still inside the AI's own
        places (a link swapped in after spawn's check is caught here, and by the outer wall again)."""
        if not self.record.get("wall"):
            return True
        real = os.path.realpath(self.record["cwd"])
        return any(real == r or real.startswith(r.rstrip("/") + "/")
                   for r in (os.path.realpath(x) for x in self.record.get("wall_roots", ())))


def _pump(stream, path, values, model_seen):
    """Copy `stream` into `path`, line by line, redacted; note the first model the harness names."""
    written = 0
    with append_open(path) as out:
        for raw in iter(stream.readline, b""):
            line = redact(raw.decode(errors="replace"), values)
            if not model_seen and '"model' in line:
                found = re.search(r'"model(?:_id)?"\s*:\s*"([^"]{1,128})"', line)
                if found:
                    model_seen.append(found.group(1))
            if written < TRANSCRIPT_LIMIT:
                data = line.encode()
                out.write(data)
                out.flush()
                written += len(data)


def _past(deadline, deps):
    return deadline is not None and deps.now() >= deadline


def supervise(directory, deps=None):
    """Run the child of the run in `directory` to its end (models/AgentRun.tla). Returns the final state."""
    deps = deps or Deps()
    deps.start = deps.start or real_start
    deps.ssh = deps.ssh or real_ssh
    run = Run(directory, deps)
    lock = try_lock(run.dir)
    if lock is None:
        return run.state  # a recoverer has it: the run was given up before its supervisor came
    try:
        try:
            run.save(phase="starting", supervisor=deps.pid, placed=False, cleaned=False)
        except Done:
            return run.state
        _supervise(run, deps)
        return run.state
    finally:
        unlock(lock)


def _supervise(run, deps):
    record = run.record
    deadline = record.get("deadline")  # from spawn's time: the limit counts the starting phase too
    limit_words = f"timed out after {record.get('timeout_seconds')} s (the limit, from spawn), killed"
    outcome, detail, exit_code = None, "", None
    model_seen = []
    try:
        if _past(deadline, deps):
            outcome, detail = "timed-out", limit_words
            return
        credential = deps.credential(record)
        run.secrets = secret_values(credential)
        run.save(placed=True)  # from here a credential may be on the machine (the spec's cred)
        prompt = (run.dir / "prompt.txt").read_bytes()
        run.place(credential, prompt)
        del credential
        if (run.dir / "cancel").exists():
            outcome, detail = "cancelled", "cancelled before the child started"
            return
        if _past(deadline, deps):
            outcome, detail = "timed-out", limit_words
            return
        if not run.cwd_still_inside():
            outcome, detail = "failed", "its working folder no longer resolves inside your own places"
            return
        child = deps.start(run.child_argv(), run.child_env(), "/")
        run.save(phase="running", child=child.pid, started=deps.now())
        pumps = [threading.Thread(target=_pump, args=(child.stdout, run.dir / "transcript.jsonl", run.secrets,
                                                      model_seen), daemon=True),
                 threading.Thread(target=_pump, args=(child.stderr, run.dir / "stderr.log", run.secrets, []),
                                  daemon=True)]
        for pump in pumps:
            pump.start()
        beat = deps.now()
        while True:
            code = child.poll()
            if code is not None:
                exit_code = code
                outcome = "finished" if code == 0 else "failed"
                detail = "" if code == 0 else f"the child exited {code}"
                break
            if (run.dir / "cancel").exists():
                outcome, detail = "cancelled", "cancelled by its AI"
                break
            if _past(deadline, deps):
                outcome, detail = "timed-out", limit_words
                break
            if deps.now() - beat >= HEARTBEAT_SECONDS:
                beat = deps.now()
                run.save(model_reported=model_seen[0] if model_seen else None)
            deps.sleep(1)
        if child.poll() is None:
            _end(child, deps)
        for pump in pumps:
            pump.join(timeout=10)
    except Done:
        return
    except Exception as error:  # noqa: BLE001 - every error ends the run as failed, and the finally still cleans
        outcome = outcome or "failed"
        detail = detail or redact(f"{type(error).__name__}: {error}", run.secrets)[:500]
    finally:
        # Every end comes here: exit, error, cancel, its limit (models/AgentRun.tla End). Done only once clean.
        try:
            run.save(phase="cleaning", outcome=outcome or "failed", detail=detail, exit=exit_code,
                     model_reported=model_seen[0] if model_seen else run.state.get("model_reported"))
            finish(run)
        except Done:
            pass


def _end(child, deps):
    """End the local child (the run script, or the ssh of a remote run) and its group: TERM, then KILL. The cleanup
    ends every other process of the run, by its marker."""
    for sig, wait in ((signal.SIGTERM, 5), (signal.SIGKILL, 5)):
        try:
            os.killpg(child.pid, sig)
        except (ProcessLookupError, PermissionError, OSError):
            return
        for _ in range(wait):
            if child.poll() is not None:
                return
            deps.sleep(1)


def finish(run):
    """The cleanup and, once it worked, done (DoneMeansClean); otherwise the run stays cleaning, for Recover."""
    if not run.state.get("placed"):
        run.save(phase="done", cleaned=True, ended=run.deps.now())
        return
    if run.clean():
        run.save(phase="done", cleaned=True, ended=run.deps.now())
    else:
        detail = run.state.get("detail") or ""
        run.save(cleaned=False, detail=detail + ("; " if detail else "") +
                 f"cleanup could not reach {run.record['host']} yet: the sweeper tries again")


def orphaned(run_dir, now):
    """True when the run at `run_dir` is not done and no supervisor or recoverer holds its lock (and it is not a run
    just spawned whose supervisor has yet to take it). Takes and releases the lock; never blocks."""
    state = read_json(Path(run_dir) / "state.json") or {}
    if state.get("phase") == "done":
        return False
    record = read_json(Path(run_dir) / "record.json") or {}
    if not state.get("supervisor") and now - (record.get("created") or 0) < LAUNCH_GRACE:
        return False
    lock = try_lock(run_dir)
    if lock is None:
        return False
    unlock(lock)
    return True


def recover(directory, deps=None):
    """A run with no supervisor (its lock free: killed, the server restarted), or one left cleaning: its processes
    ended, its private home removed, then done (models/AgentRun.tla Recover). The sweeper and status call it; it never
    blocks on a run someone else holds. Returns the state."""
    deps = deps or Deps()
    deps.ssh = deps.ssh or real_ssh
    run = Run(directory, deps)
    if run.state.get("phase") == "done":
        return run.state
    record = run.record
    if not run.state.get("supervisor") and deps.now() - (record.get("created") or 0) < LAUNCH_GRACE:
        return run.state
    lock = try_lock(run.dir)
    if lock is None:
        return run.state
    try:
        run.state = read_json(run.dir / "state.json") or {}
        state = run.state
        if state.get("phase") == "done":
            return state
        if state.get("phase") != "cleaning":
            run.save(phase="cleaning", outcome=state.get("outcome") or "failed",
                     detail=state.get("detail") or "its supervisor stopped (the server restarted or it was killed)",
                     placed=True)  # it may have placed it before it stopped: clean to be sure
        finish(run)
    except Done:
        pass
    finally:
        unlock(lock)
    return run.state


def sweep(root, deps=None):
    """Every AI's runs under `root` (~/.nexus/server/agents): each one not done and held by no one, recovered.
    Returns the ids recovered. Run by every driver at its start and every SWEEP_SECONDS."""
    recovered = []
    base = Path(root)
    if not base.is_dir():
        return recovered
    deps = deps or Deps()
    for ai_dir in sorted(base.iterdir()):
        if not ai_dir.is_dir() or ai_dir.is_symlink():
            continue
        for run_dir in sorted(ai_dir.iterdir()):
            if run_dir.name == "homes" or run_dir.is_symlink() or not (run_dir / "record.json").is_file():
                continue
            try:
                if orphaned(run_dir, deps.now()):
                    recover(run_dir, deps)
                    recovered.append(run_dir.name)
            except (OSError, ValueError):
                continue
    return recovered


def launch(directory, mode="supervise"):
    """Start the supervisor (or a recoverer) detached: a session of its own, its parent gone at once."""
    pid = os.fork()
    if pid:
        _, status = os.waitpid(pid, 0)
        return 0 if os.waitstatus_to_exitcode(status) == 0 else 1
    try:
        os.setsid()
        if os.fork():
            os._exit(0)
        with open(os.devnull, "r+b", buffering=0) as null:
            for fd in (0, 1, 2):
                os.dup2(null.fileno(), fd)
        os.chdir("/")
        os.execv(sys.executable, [sys.executable, "-I", "-m", "nexus_rpc.agent_run", mode, str(directory)])
    finally:
        os._exit(1)


def _server_env(directory):
    home = (read_json(Path(directory) / "record.json") or {}).get("server_home")
    if isinstance(home, str) and os.path.isabs(home):
        os.environ["HOME"] = home  # the server login's own (ssh's known hosts)
    os.environ.pop("SSH_AUTH_SOCK", None)


def main(argv):
    if len(argv) == 2 and argv[0] in ("launch", "launch-recover"):
        return launch(argv[1], "supervise" if argv[0] == "launch" else "recover")
    if len(argv) == 2 and argv[0] == "supervise":
        from .agent_tool import read_credential
        _server_env(argv[1])
        supervise(argv[1], Deps(credential=read_credential))
        return 0
    if len(argv) == 2 and argv[0] == "recover":
        _server_env(argv[1])
        recover(argv[1])
        return 0
    if len(argv) == 2 and argv[0] == "sweep":
        os.environ.pop("SSH_AUTH_SOCK", None)
        sweep(argv[1])
        return 0
    print("usage: python -I -m nexus_rpc.agent_run launch|launch-recover|supervise|recover|sweep <directory>",
          file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
