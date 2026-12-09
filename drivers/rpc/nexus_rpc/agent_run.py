"""One nexus_agent child run, supervised: its private home and credential placed, the harness CLI run (on the nexus
server or a fleet machine over ssh), its output kept redacted, and the private home removed at the end, whatever the
end was. The lifecycle is models/AgentRun.tla: a run is starting, running, cleaning, then done, its outcome one of
finished, failed, cancelled or timed-out; a run is done only once its credential is gone (the spec's invariant
DoneMeansClean). A cleanup that cannot reach the machine leaves the run in cleaning, never done, and the next status
call tries again (Recover in the spec), as it does for a run whose supervisor died.

The supervisor is a process of its own (`python -I -m nexus_rpc.agent_run launch <run dir>` forks it, detached), so a
run outlives the tool call that started it, the AI's turn and the driver. It reads the run's record.json, written by
agent_tool.spawn, and writes state.json (atomically) as it goes. A cancel is a file, `cancel`, in the run directory: the
supervisor sees it within a second; no signal is ever sent to a recorded pid.

Credentials (agent_tool says which account): the supervisor reads it here, never in the tool call, and it never enters
an argument, a log, the record, the state or the output the AI reads:
- Claude: the account's access token (the credential broker's `access`, as the Claude driver asks it, or a legacy
  account's oauth-token file). The child gets it as CLAUDE_CODE_OAUTH_TOKEN, read from a file in its private home that
  the run script deletes before the CLI starts.
- Codex, Muse, Grok, Antigravity: the account's login file, copied into the private home with every refresh token
  blanked, so no long-lived secret leaves the account's own home and the child can never rotate (and so invalidate)
  the login the AI itself runs on. A run that outlives its access token ends failed, by its own words.
The private home is mode 0700 (a fresh directory under a 0700 base), written with umask 077, on the server under the
server's own agents directory, on a fleet machine under ~/.nexus-agents/<run>. It is removed in a finally that runs on
every end: exit, error, cancel and the run's own timeout; and by `cleanup` from a status call for a run whose
supervisor is gone. Every value of the credential is replaced by "[redacted]" in everything the run writes.

ssh: the same as nexus_ssh (broker_tools.SSH_OPTIONS: BatchMode, no agent forwarding, no forwardings at all) with the
registry's address and user (fleet_walk.ssh_options); the server's own ssh identity, never an agent.

Nothing here reads a clock or starts a process but through the Deps it is given (the unit tests give fakes)."""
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
# A supervisor whose heartbeat is older than this is gone (killed, the machine restarted): the run is recovered.
STALE_SECONDS = 60
OWN_PID_TRUSTED = 3600
CLEAN_TRIES = 3
TRANSCRIPT_LIMIT = 256 * 1024 * 1024

# The names the run script exports, per harness, beside HOME, the XDG directories and TMPDIR (account_runtime's
# process_env, for a private home).
KIND_ENV = {"claude": ("CLAUDE_CODE_OAUTH_TOKEN",), "codex": ("CODEX_HOME",), "muse": ("TBH_CREDENTIAL_BACKEND",),
            "grok": ("GROK_HOME",), "antigravity": ("AGY_CLI_FORCE_FILE_TOKEN_STORAGE",)}
COMMON_ENV = ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "TMPDIR")

# Places the setup step writes the credential, in the private home, per harness (the harness's own store, as its
# account module names it).
CREDENTIAL_PATH = {"claude": "credential", "codex": ".codex/auth.json", "muse": ".config/muse/auth.json",
                   "grok": ".grok/auth.json", "antigravity": ".gemini/antigravity-cli/antigravity-oauth-token"}

# Runs the CLI in the private home: $1 base, $2 run id, $3 working directory, $4 harness kind, $5 "--", then the
# program and its arguments. The program is found before HOME moves (the login's PATH, then the usual install places).
# An argument @PROMPT_FILE@ becomes the prompt's path in the private home, @PROMPT_TEXT@ the prompt itself (for a CLI
# that reads it from neither stdin nor a file); the prompt is also the child's stdin.
# The child is a session of its own (setsid, or perl's on a Mac, as nexus_ssh's jobs), so a cancel ends its whole
# group; its pid is written for the cleanup, and `exited` once it ends, so the cleanup never signals a reused pid.
RUN_SCRIPT = r"""set -u
d="$1/$2"; cwd=$3; kind=$4; shift 5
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
export PATH HOME="$d" XDG_CONFIG_HOME="$d/.config" XDG_DATA_HOME="$d/.local/share" XDG_CACHE_HOME="$d/.cache"
export XDG_STATE_HOME="$d/.local/state" TMPDIR="$d/tmp"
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
echo "$pid" > "$d/pid"
trap 'kill -TERM -- "-$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null' HUP INT TERM
wait "$pid"; code=$?
: > "$d/exited"
exit "$code"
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

# Ends whatever of the run is left and removes its private home: $1 base, $2 run id. Prints nexus-agent-clean once
# the home is gone.
CLEAN_SCRIPT = r"""set -u
d="$1/$2"
if [ -f "$d/pid" ] && [ ! -e "$d/exited" ]; then
  p=$(cat "$d/pid")
  kill -TERM -- "-$p" 2>/dev/null || kill -TERM "$p" 2>/dev/null
  i=0; while [ "$i" -lt 5 ] && kill -0 "$p" 2>/dev/null; do sleep 1; i=$((i + 1)); done
  kill -KILL -- "-$p" 2>/dev/null || kill -KILL "$p" 2>/dev/null
fi
rm -rf "$d"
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


# --- redaction ---------------------------------------------------------------------------------------------------------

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


REFRESH_KEYS = re.compile(r"refresh[_-]?token", re.I)


def without_refresh(raw):
    """The login file `raw` (JSON bytes) with every refresh token blanked; ValueError when it is not JSON."""
    data = json.loads(raw)

    def strip(item):
        if isinstance(item, dict):
            return {k: ("" if REFRESH_KEYS.fullmatch(k) and isinstance(v, str) else strip(v)) for k, v in item.items()}
        if isinstance(item, list):
            return [strip(v) for v in item]
        return item

    return (json.dumps(strip(data)) + "\n").encode()


# --- state -------------------------------------------------------------------------------------------------------------

def read_json(path):
    try:
        return json.loads(Path(path).read_text())
    except (OSError, ValueError):
        return None


def write_json(path, data):
    path = Path(path)
    temp = path.with_name(f".{path.name}.{os.getpid()}.tmp")
    fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as stream:
        json.dump(data, stream)
    os.replace(temp, path)


@dataclass
class Deps:
    """What a run touches outside itself. The defaults are the real ones; the unit tests give fakes."""
    now: object = time.time
    sleep: object = time.sleep
    # start(argv, env, cwd) -> a Popen-like handle (stdout and stderr pipes, poll, wait, pid)
    start: object = None
    # ssh(argv, stdin bytes or None, timeout) -> (exit code or None, output bytes)
    ssh: object = None
    # credential(record) -> bytes
    credential: object = None
    pid: int = field(default_factory=os.getpid)


def base_env(home=None):
    """The environment of every process a run starts on the server (the child's own shell, ssh): a few plain names,
    the server login's HOME (ssh's config and its own key), and never SSH_AUTH_SOCK: no agent is used or forwarded."""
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


class Run:
    """One run's directory: record.json (what was asked and resolved, written once by spawn), state.json (this
    supervisor's), cancel (asked by the AI), transcript.jsonl and stderr.log (the child's output, redacted)."""

    def __init__(self, directory, deps):
        self.dir = Path(directory)
        self.deps = deps
        self.record = read_json(self.dir / "record.json")
        if not isinstance(self.record, dict):
            raise ValueError("The run's record is missing.")
        self.state = read_json(self.dir / "state.json") or {}
        self.secrets = []

    # The state, as the spec's variables: phase (starting, running, cleaning, done), outcome, credential placed.
    def save(self, **changes):
        self.state.update(changes)
        self.state["updated"] = self.deps.now()
        self.state["heartbeat"] = self.deps.now()
        write_json(self.dir / "state.json", self.state)

    @property
    def remote(self):
        return self.record.get("host_kind") == "remote"

    def base(self):
        return self.record["local_base"] if not self.remote else None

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
        """CLEAN_SCRIPT, a few times; True once the private home is gone."""
        for attempt in range(CLEAN_TRIES):
            code, output = self.shell(CLEAN_SCRIPT, self.record["id"], timeout=60)
            if code == 0 and b"nexus-agent-clean" in output:
                return True
            if attempt + 1 < CLEAN_TRIES:
                self.deps.sleep(2)
        return False

    def child_argv(self):
        kind = self.record["harness"]
        inner = ["sh", "-c", RUN_SCRIPT, "nexus-agent"]
        cli = list(self.record["argv"])
        if self.remote:
            words = [shlex.quote(w) for w in inner] + [f'"{REMOTE_BASE}"'] + [
                shlex.quote(w) for w in (self.record["id"], self.record["cwd"], kind, "--", *cli)]
            return [*self.record["ssh_argv"], " ".join(words)]
        wall = self.record.get("wall")
        if wall:
            # A walled AI's child on the server runs in nexus-sandbox: its working folder and private home written,
            # the CLI's own folder read, the names the script exports passed in (KIND_ENV, COMMON_ENV).
            home = str(Path(self.record["local_base"]) / self.record["id"])
            names = [*COMMON_ENV, *KIND_ENV[kind]]
            cli = [wall, *[x for r in self.record.get("wall_reads", ()) for x in ("--read", r)],
                   "--write", self.record["cwd"], "--write", home, "--deny-sockets", "/tmp",
                   *[x for n in names for x in ("--env", n)], "--", *cli]
        return ["/bin/sh", "-c", RUN_SCRIPT, "nexus-agent", self.record["local_base"], self.record["id"],
                self.record["cwd"], kind, "--", *cli]

    def child_env(self):
        return base_env(self.record.get("server_home"))


def _pump(stream, path, values, model_seen):
    """Copy `stream` into `path`, line by line, redacted; note the first model the harness names."""
    written = 0
    with open(path, "ab") as out:
        for raw in iter(stream.readline, b""):
            line = redact(raw.decode(errors="replace"), values)
            if not model_seen and '"model"' in line:
                found = re.search(r'"model"\s*:\s*"([^"]{1,128})"', line)
                if found:
                    model_seen.append(found.group(1))
            if written < TRANSCRIPT_LIMIT:
                data = line.encode()
                out.write(data)
                out.flush()
                written += len(data)


def supervise(directory, deps=None):
    """Run the child of the run in `directory` to its end (models/AgentRun.tla). Returns the final state."""
    deps = deps or Deps()
    deps.start = deps.start or real_start
    deps.ssh = deps.ssh or real_ssh
    run = Run(directory, deps)
    record = run.record
    deadline = record.get("deadline")
    run.save(phase="starting", outcome=None, supervisor=deps.pid, placed=False, cleaned=False, detail="")
    outcome, detail, exit_code = None, "", None
    model_seen = []
    try:
        credential = deps.credential(record)
        run.secrets = secret_values(credential)
        run.save(placed=True)  # from here a credential may be on the machine (the spec's cred)
        prompt = (run.dir / "prompt.txt").read_bytes()
        run.place(credential, prompt)
        del credential
        if (run.dir / "cancel").exists():
            outcome, detail = "cancelled", "cancelled before the child started"
        else:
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
                if deadline is not None and deps.now() >= deadline:
                    outcome = "timed-out"
                    detail = f"timed out after {record.get('timeout_seconds')} s (the limit), killed"
                    break
                if deps.now() - beat >= HEARTBEAT_SECONDS:
                    beat = deps.now()
                    run.save(model_reported=model_seen[0] if model_seen else None)
                deps.sleep(1)
            if child.poll() is None:
                _end(child, deps)
            for pump in pumps:
                pump.join(timeout=10)
    except Exception as error:  # noqa: BLE001 - every error ends the run as failed, and the finally still cleans
        outcome = outcome or "failed"
        detail = detail or redact(f"{type(error).__name__}: {error}", run.secrets)[:500]
    finally:
        # Every end comes here: exit, error, cancel, timeout (models/AgentRun.tla Clean). Done only once clean.
        run.save(phase="cleaning", outcome=outcome or "failed", detail=detail, exit=exit_code,
                 model_reported=model_seen[0] if model_seen else run.state.get("model_reported"))
        finish(run)
    return run.state


def _end(child, deps):
    """End the local child (the ssh, for a remote run) and its group: TERM, then KILL after a few seconds."""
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
        run.save(cleaned=False, detail=(run.state.get("detail") or "") +
                 ("; " if run.state.get("detail") else "") +
                 f"cleanup could not reach {run.record['host']} yet: the next status call tries again")


def recover(directory, deps=None, *, alive=None):
    """For status: a run whose supervisor is gone (no heartbeat for STALE_SECONDS and its pid not alive), or one left
    cleaning, cleaned up now and marked done (models/AgentRun.tla Recover). Returns the state."""
    deps = deps or Deps()
    deps.ssh = deps.ssh or real_ssh
    run = Run(directory, deps)
    state = run.state
    if state.get("phase") == "done":
        return state
    beat = state.get("heartbeat") or 0
    pid = state.get("supervisor")
    alive = alive or _alive
    # Its own supervisor is still at work: alive (a pid seen within the hour, so a reused pid is not trusted for
    # ever), or starting or running with a fresh heartbeat.
    if pid and alive(pid) and deps.now() - beat < OWN_PID_TRUSTED:
        return state
    if state.get("phase") in ("starting", "running") and deps.now() - beat < STALE_SECONDS:
        return state
    if state.get("phase") != "cleaning":
        run.save(phase="cleaning", outcome=state.get("outcome") or "failed",
                 detail=state.get("detail") or "its supervisor stopped (the server restarted or it was killed)")
    if not run.state.get("placed") and state.get("phase") == "starting":
        run.save(placed=True)  # it may have placed it before it stopped: clean to be sure
    finish(run)
    return run.state


def _alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def launch(directory):
    """Start the supervisor detached (a session of its own, its parent gone at once) and return."""
    pid = os.fork()
    if pid:
        os.waitpid(pid, 0)
        return 0
    os.setsid()
    if os.fork():
        os._exit(0)
    with open(os.devnull, "r+b", buffering=0) as null:
        for fd in (0, 1, 2):
            os.dup2(null.fileno(), fd)
    os.chdir("/")
    os.execv(sys.executable, [sys.executable, "-I", "-m", "nexus_rpc.agent_run", "supervise", str(directory)])
    return 0  # not reached


def main(argv):
    if len(argv) == 2 and argv[0] == "launch":
        return launch(argv[1])
    if len(argv) == 2 and argv[0] == "supervise":
        from .agent_tool import read_credential
        home = (read_json(Path(argv[1]) / "record.json") or {}).get("server_home")
        if isinstance(home, str) and os.path.isabs(home):
            os.environ["HOME"] = home  # ssh's config and key are the server login's
        os.environ.pop("SSH_AUTH_SOCK", None)
        supervise(argv[1], Deps(credential=read_credential))
        return 0
    print("usage: python -I -m nexus_rpc.agent_run launch|supervise <run directory>", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
