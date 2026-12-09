"""nexus_agent: a child agent on any harness, with an explicit model and effort, on the nexus server or any fleet
machine, for every AI on every harness (Glenn, 2026-12-09: "Make sure that all AIs on all harnesses are able to launch
child agent models via nexus, anywhere on our fleet (via ssh), in addition to their own ways to launch child agents
provided by their harnesses. Make it consistent, an option if AIs choose to use it."). Also the fleet walk, hosts and
host (fleet_walk), so an AI finds the machines it can name.

Why it exists: the AI always knows its child's harness, model, effort, account and host. spawn resolves each against
what nexus knows (ais.json's grants, accounts.json, the account's model catalog that its own sessions keep) and refuses
anything it cannot resolve exactly; the receipt and every status say what was resolved, and status adds the model the
harness itself reported when its output names one (a Muse child that resolved to another model shows it).

Actions: spawn, status, result, cancel, list (this AI's runs), hosts (the walk), host (one machine in full). The
lifecycle is models/AgentRun.tla, run by agent_run (the supervisor, which alone touches the credential).

Where each harness runs, and why:
- claude, codex, muse: the server and fleet machines. Their headless CLIs take the model and effort as flags, and the
  credential the child needs is one file or one token, which agent_run places in a private 0700 home, with every
  refresh token blanked, and removes at every end.
- grok, antigravity: the server only. Their CLIs are not on the fleet's machines, and nexus runs them only in their
  audited launch (grok_account checks the build; both run walled); a remote host is refused with that reason.
A non-admin AI uses only the accounts ais.json grants it; its children on the server run inside nexus-sandbox, writing
only their working folder (inside the AI's own home) and private home. On a fleet machine a child runs as nexus_ssh's
commands do there, under the machine's login.

Every argument comes from the AI; the binding (ai, home, registry, admin) comes from the driver, never the AI."""
import asyncio
import json
import os
import re
import secrets
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

from . import account_runtime, agent_run, broker_tools, fleet_walk, served
from .git_grant import log

NAME = "nexus_agent"
TOOL = served.tool(NAME)
NAMES = {NAME}
RUN_ID = re.compile(r"a-[0-9a-f]{12}")
PROMPT_LIMIT = 1024 * 1024
RESULT_LIMIT = 64 * 1024
TRANSCRIPT_ANSWER = 512 * 1024
STDERR_ANSWER = 16 * 1024
LIST_LIMIT = 50
SERVER_WORDS = fleet_walk.SERVER_WORDS
PROMPT_FILE = "@PROMPT_FILE@"
PROMPT_TEXT = "@PROMPT_TEXT@"


@dataclass(frozen=True)
class Harness:
    kind: str
    provider: str
    program: str
    remote: bool
    server_only_why: str = ""

    def argv(self, model, effort):
        """The CLI's headless command line, with the model and the effort (None: the model has no effort tiers). The
        prompt goes on stdin, or as the run script's PROMPT_FILE or PROMPT_TEXT stand-in, never as a file the AI names."""
        if self.kind == "claude":
            return [self.program, "-p", "--model", model, *(["--effort", effort] if effort else []),
                    "--output-format", "stream-json", "--verbose", "--dangerously-skip-permissions"]
        if self.kind == "codex":
            return [self.program, "exec", "--json", "--skip-git-repo-check",
                    "--dangerously-bypass-approvals-and-sandbox", "-m", model,
                    *(["-c", f'model_reasoning_effort="{effort}"'] if effort else []),
                    "-c", 'forced_login_method="chatgpt"', "-c", 'cli_auth_credentials_store="file"', "-"]
        if self.kind == "muse":
            return [self.program, "exec", "--json", "--model", model, *(["--reasoning-effort", effort] if effort else []),
                    "--yolo", "--prompt-file", PROMPT_FILE]
        if self.kind == "grok":
            return [self.program, "--model", model, *(["--reasoning-effort", effort] if effort else []),
                    "--always-approve", "--output-format", "streaming-json", "--prompt-file", PROMPT_FILE]
        return [self.program, "--print", "--model", model, *(["--effort", effort] if effort else []),
                "--dangerously-skip-permissions", "--output-format", "stream-json", PROMPT_TEXT]


_NOT_ON_FLEET = ("its CLI is not installed on the fleet's machines and nexus runs it only in its audited, walled launch on "
                 "the server")
HARNESSES = {h.kind: h for h in (
    Harness("claude", "claude", "claude", True),
    Harness("codex", "codex", "codex", True),
    Harness("muse", "muse", "muse", True),
    Harness("grok", "grok", "grok", False, _NOT_ON_FLEET),
    Harness("antigravity", "antigravity", "agy", False, _NOT_ON_FLEET),
)}
CLI_PLACES = ("~/.local/bin", "/opt/homebrew/bin", "/usr/local/bin", "~/sdk/bin", "/usr/bin")


def refused(why):
    return {"content": [{"type": "text", "text": why}], "isError": True}


def said(text, error=False):
    return {"content": [{"type": "text", "text": text}], "isError": error}


# --- the binding and the server's own files ---------------------------------------------------------------------------

def server_root_of(registry, home=None):
    """The server's own directory (~/.nexus/server): above the vault binding's slot when there is one
    (<root>/vault/<ai>/<slot>), else the login's."""
    if registry and len(registry) >= 2 and Path(registry[1]).parent.parent.name == "vault":
        return Path(registry[1]).parents[2]
    return Path(home or Path.home()) / ".nexus" / "server"


@dataclass
class Env:
    """Everything a call reaches outside its arguments; the unit tests give their own."""
    server_root: Path
    machines: object = None          # () -> [fleet_walk.Machine]
    online: object = None            # () -> tailscale table or None
    this_machine: object = None      # name -> bool
    which: object = None             # program -> path or None (on the server)
    launch: object = None            # run dir -> None (starts the supervisor; raises if it cannot)
    now: object = None               # () -> seconds
    wall: object = None              # () -> nexus-sandbox path or None
    probe: object = None             # (ssh argv) -> (code, output): a short command on a machine
    recover: object = None           # run dir -> None (starts a recoverer for an orphaned run, detached)
    new_id: object = None
    agent_ssh: object = None         # (machine, ai) -> ssh argv as the AI's own login there, or None (no key)
    cache: object = None             # the walk's cache directory


def default_env(registry, home=None):
    root = server_root_of(registry, home)
    cache = broker_tools.walk_cache(registry) or root / "fleet-walk"
    env = Env(
        server_root=root,
        machines=lambda: broker_tools.fleet_rows(registry),
        online=lambda: broker_tools.online_view(registry),
        this_machine=broker_tools.this_machine,
        which=find_program,
        launch=launch_supervisor,
        now=fleet_walk.now_seconds,
        wall=account_runtime.linux_wall,
        probe=lambda argv: agent_run.real_ssh(argv, None, 20),
        recover=launch_recoverer,
        new_id=lambda: "a-" + secrets.token_hex(6),
        agent_ssh=lambda machine, ai: agent_ssh_argv(root, machine, ai),
        cache=cache,
    )
    return env, cache


# --- the AI's own login on a fleet machine ------------------------------------------------------------------------------
# A child on a fleet machine runs as nxa-<ai>, a login of its own there (home 0700), reached with nexus's own key
# (<root>/fleet-agent/id_ed25519), never as the login nexus_ssh lands in (nova), which every AI's nexus_ssh commands
# share. So no other AI, and no nexus_ssh command, can read a child's private home or its processes' environment.
# tools/fleet/nexus-agent-users.yml makes the logins and installs the key, with Glenn's yes; a machine without one is
# refused, saying so. No sudo: a rule letting nova become nxa-<ai> would let every nexus_ssh command do it too.

AGENT_LOGIN = re.compile(r"[a-z][a-z0-9-]{0,27}")
PROVISION_TTL = 600
PROVISION_PROBE = ('printf "nexus-agent-user %s %s\\n" "$(id -un)" '
                   '"$(stat -c %a "$HOME" 2>/dev/null || stat -f %Lp "$HOME" 2>/dev/null)"')


def agent_login(ai):
    login = "nxa-" + ai.lower()
    if not AGENT_LOGIN.fullmatch(login):
        raise ValueError(f"{ai} has no name a machine login can take.")
    return login


def agent_key(root):
    return Path(root) / "fleet-agent" / "id_ed25519"


def agent_ssh_argv(root, machine, ai):
    """ssh's argv to `machine` as the AI's own login there, with nexus's agent key alone (its own -F config: no agent,
    no other key, no forwarding); None when the server has no agent key yet."""
    key = agent_key(root)
    if not key.is_file():
        return None
    config = fleet_walk.write_ssh_config(Path(root) / "fleet-agent", "config", str(Path(root).parents[1]), str(key))
    return ["/usr/bin/ssh", "-F", config, "-T", "-oConnectTimeout=10", "-oServerAliveInterval=30",
            "-oServerAliveCountMax=4", *([f"-oHostName={machine.address}"] if machine.address else []),
            f"-oUser={agent_login(ai)}", "--", machine.name]


def provisioned(machine, ai, env):
    """(True, "") when `machine` has the AI's own login, reached with nexus's agent key, its home 0700; else (False,
    why). Asked over ssh as that login, cached PROVISION_TTL seconds."""
    login = agent_login(ai)
    cache = Path(env.cache) / f"agent-login-{machine.name}-{login}.json" if env.cache else None
    now = env.now()
    if cache is not None:
        held = agent_run.read_json(cache)
        if isinstance(held, dict) and 0 <= now - held.get("at", -1) < PROVISION_TTL:
            return held["ok"], held["why"]
    argv = env.agent_ssh(machine, ai)
    if argv is None:
        ok, why = False, ("the server has no nexus_agent key yet (tools/fleet/nexus-agent-users.yml makes it and the "
                          "logins, with Glenn's yes)")
    else:
        code, output = env.probe([*argv, PROVISION_PROBE])
        words = output.decode(errors="replace").split()
        if code == 0 and words[:2] == ["nexus-agent-user", login] and words[2:3] == ["700"]:
            ok, why = True, ""
        elif code == 0 and words[:2] == ["nexus-agent-user", login]:
            ok, why = False, f"{login}'s home on {machine.name} is not private (mode {''.join(words[2:3]) or '?'})"
        else:
            ok, why = False, (f"{machine.name} has no nexus_agent login {login} reachable with nexus's key "
                              f"(tools/fleet/nexus-agent-users.yml provisions it, with Glenn's yes)")
    if cache is not None:
        fleet_walk._write_private(cache, json.dumps({"at": now, "ok": ok, "why": why}))
    return ok, why


def find_program(program):
    found = shutil.which(program)
    if found:
        return found
    for place in CLI_PLACES:
        candidate = Path(os.path.expanduser(place)) / program
        if os.access(candidate, os.X_OK):
            return str(candidate)
    return None


def launch_supervisor(run_dir, verb="launch"):
    """Start agent_run's supervisor for `run_dir` (or, with launch-recover, a recoverer), detached; it outlives this
    call, the turn and the driver. ValueError when it cannot start."""
    try:
        done = subprocess.run([sys.executable, "-I", "-m", "nexus_rpc.agent_run", verb, str(run_dir)],
                              stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                              timeout=30, check=False, cwd="/")
    except (OSError, subprocess.TimeoutExpired):
        raise ValueError("The child's supervisor could not start.") from None
    if done.returncode:
        raise ValueError("The child's supervisor could not start.")


def launch_recoverer(run_dir):
    try:
        launch_supervisor(run_dir, "launch-recover")
    except ValueError:
        pass  # the sweeper tries again


def read_config(root):
    """(ais rows, account rows) from the server's nexus-config, or ValueError."""
    try:
        ais = json.loads((root / "nexus-config" / "ais.json").read_text())["ais"]
        accounts = json.loads((root / "nexus-config" / "accounts.json").read_text())["accounts"]
    except (OSError, ValueError, KeyError, TypeError):
        raise ValueError("The server's ais.json and accounts.json could not be read.") from None
    return [a for a in ais if isinstance(a, dict)], [a for a in accounts if isinstance(a, dict)]


def accounts_for(root, ai, provider, admin):
    """This AI's accounts of `provider`, its default first: the ones ais.json grants it, or, for the admin, every
    account of the provider (its granted ones first). [(name, why)]."""
    ais, accounts = read_config(root)
    row = next((a for a in ais if a.get("name") == ai), {})
    granted = [g for g in row.get("accounts", []) if isinstance(g, str)]
    default = row.get("default")
    of_provider = [a["name"] for a in accounts if a.get("provider") == provider and isinstance(a.get("name"), str)]
    out = []
    for name in ([default] if default in of_provider and default in granted else []) + granted + of_provider:
        if name in of_provider and name not in [n for n, _ in out]:
            if name in granted:
                out.append((name, "ais.json default for " + ai if name == default else "granted to " + ai + " in ais.json"))
            elif admin:
                out.append((name, "a server account; " + ai + " is the admin"))
    return out


def catalog_of(root, provider, account):
    try:
        data = json.loads((root / "catalogs" / "accounts" / account / f"{provider}.json").read_text())
        models = data["models"]
        if not isinstance(models, dict) or not models:
            raise ValueError
        return data
    except (OSError, ValueError, KeyError, TypeError):
        raise ValueError(f"nexus has no model catalog for the account {account} yet, so no model can be resolved "
                         f"exactly: open a conversation on that account once (its session writes the catalog), or "
                         f"name another account.") from None


def resolve_model(catalog, provider, model, effort):
    """(catalog name, the value the CLI is given, what it resolves to, effort or None), or ValueError naming the
    choices. The model is the catalog's name, or the id it resolves to; the effort one of that model's tiers, or none
    for a model without tiers."""
    models, resolved, values = catalog["models"], catalog.get("resolved") or {}, catalog.get("values") or {}
    key = model if model in models else next((k for k in models if model in (resolved.get(k), values.get(k))), None)
    if key is None:
        raise ValueError(f"{model!r} is not a {provider} model of this account. Its models: "
                         + "; ".join(f"{k}" + (f" ({resolved[k]})" if k in resolved else "") for k in models) + ".")
    tiers = [t for t in models[key] if isinstance(t, str)]
    if tiers:
        if effort not in tiers:
            raise ValueError(f"effort {effort!r} is not one of {key}'s: {', '.join(tiers)}.")
    elif effort not in ("none", None):
        raise ValueError(f"{key} has no effort tiers: give effort \"none\".")
    value = (values.get(key) or resolved.get(key) or key) if provider == "claude" else key
    return key, value, resolved.get(key, key), effort if tiers else None


# --- spawn -------------------------------------------------------------------------------------------------------------

@dataclass
class Binding:
    ai: str
    home: str | None
    registry: tuple | None = None
    admin: bool = False
    tmp: tuple = ()


def runs_root(env, ai):
    return env.server_root / "agents" / ai


def _private_dir(path):
    os.makedirs(path, mode=0o700, exist_ok=True)
    os.chmod(path, 0o700)


def _inside(path, roots):
    real = os.path.realpath(path)
    return any(real == r or real.startswith(r.rstrip("/") + "/") for r in (os.path.realpath(x) for x in roots if x))


# A working folder: an absolute path (or, on a fleet machine, ~ and below) of plain characters, no shell's.
SERVER_CWD = re.compile(r"/[A-Za-z0-9._/+@,:-]*")
REMOTE_CWD = re.compile(r"~|~/[A-Za-z0-9._/+@,:-]*|/[A-Za-z0-9._/+@,:-]*")
HOST_WORD = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,253}")


def plan(arguments, binding, env):
    """The run's record from the AI's spawn arguments, everything resolved, or ValueError saying what to give."""
    kind = arguments.get("harness")
    if kind not in HARNESSES:
        raise ValueError(f"Give harness, one of {', '.join(HARNESSES)}.")
    harness = HARNESSES[kind]
    model, effort, prompt = arguments.get("model"), arguments.get("effort"), arguments.get("prompt")
    if not isinstance(model, str) or not model:
        raise ValueError("Give model: the exact model (nexus_agent says which on a wrong one).")
    if not isinstance(effort, str) or not effort:
        raise ValueError("Give effort: one of the model's tiers (none for a model without tiers).")
    if not isinstance(prompt, str) or not prompt.strip():
        raise ValueError("Give prompt: the child's whole task.")
    if len(prompt.encode()) > PROMPT_LIMIT:
        raise ValueError(f"The prompt is over {PROMPT_LIMIT} bytes: put the detail in a file the child reads.")
    host = arguments.get("host", "server")
    cwd = arguments.get("cwd")
    if not isinstance(host, str) or not HOST_WORD.fullmatch(host):
        raise ValueError(f"Give host: server, or a fleet machine's name ({fleet_walk.WALK_HINT}).")
    machine = None
    if host.lower() not in SERVER_WORDS:
        machines = env.machines()
        machine = fleet_walk.find(machines, host)
        if machine is None:
            raise ValueError(f"{host} is not a fleet machine. {fleet_walk.WALK_HINT}.")
        if env.this_machine(machine.name):
            machine = None  # the server, by its fleet name
    if machine is not None:
        refusal = machine.agent_refusal()
        if refusal:
            raise ValueError(f"nexus_agent refuses {machine.name}: {refusal}. {fleet_walk.WALK_HINT}.")
        if not harness.remote:
            raise ValueError(f"{kind} runs on the server only: {harness.server_only_why}. Give host server.")
        offline = fleet_walk.offline_refusal(machine, env.online(), "nexus_agent")
        if offline:
            raise ValueError(offline)
        ok, why = provisioned(machine, binding.ai, env)
        if not ok:
            raise ValueError(f"nexus_agent cannot run your child on {machine.name}: {why}. {fleet_walk.WALK_HINT}.")
    accounts = accounts_for(env.server_root, binding.ai, harness.provider, binding.admin)
    asked = arguments.get("account")
    if asked is not None:
        match = [a for a in accounts if a[0] == asked]
        if not match:
            raise ValueError(f"You may not use the account {asked!r} for {kind}: "
                             + (f"yours are {', '.join(n for n, _ in accounts)}." if accounts else
                                f"ais.json grants you no {kind} account."))
        account, account_why = match[0]
    elif accounts:
        account, account_why = accounts[0]
    else:
        raise ValueError(f"ais.json grants you no {kind} account, so you cannot run a {kind} child.")
    key, value, resolved, effort = resolve_model(catalog_of(env.server_root, harness.provider, account),
                                                 harness.provider, model, effort)
    timeout = arguments.get("limitSeconds")
    if timeout is not None and (isinstance(timeout, bool) or not isinstance(timeout, int) or timeout < 1):
        raise ValueError(f"limitSeconds is a whole number of seconds, 1 or more (any length; leave it out for no "
                         f"limit). It was {timeout!r}.")
    record = {"ai": binding.ai, "harness": kind, "provider": harness.provider, "account": account,
              "account_why": account_why, "model_asked": model, "model": key, "model_value": value,
              "model_resolved": resolved, "effort": effort, "timeout_seconds": timeout,
              "server_home": str(env.server_root.parents[1]) if len(env.server_root.parents) > 1 else None}
    if machine is None:
        if not isinstance(cwd, str) or not SERVER_CWD.fullmatch(cwd) or not os.path.isdir(cwd):
            raise ValueError("Give cwd: an existing folder on the server, by its absolute path, of letters, digits "
                             "and . _ / + @ , : - only.")
        program = env.which(harness.program)
        if not program:
            raise ValueError(f"The {kind} CLI ({harness.program}) is not installed on the server.")
        record.update(host="server", host_kind="server", host_address="", host_user="", cwd=os.path.realpath(cwd))
        argv = harness.argv(value, effort)
        if binding.admin:
            argv[0] = program
        else:
            # A walled AI's child stays inside the AI's own walls: its working folder in the AI's home (or tmp),
            # the child itself inside nexus-sandbox.
            if not _inside(cwd, [binding.home, *binding.tmp]):
                raise ValueError("A child on the server works inside your own work directory or tmp: give cwd there.")
            wall = env.wall()
            if wall is None:
                raise ValueError("This server's build has no nexus-sandbox, and a walled AI's child runs on the server "
                                 "only inside it: give host, a fleet machine, instead "
                                 f"({fleet_walk.WALK_HINT}).")
            real = os.path.realpath(program)
            argv[0] = real
            record.update(wall=str(wall), wall_reads=sorted({os.path.dirname(real), os.path.dirname(program)}),
                          wall_roots=[os.path.realpath(r) for r in (binding.home, *binding.tmp) if r])
        record["argv"] = argv
        return record, prompt
    cwd = "~" if cwd is None else cwd
    if not isinstance(cwd, str) or not REMOTE_CWD.fullmatch(cwd):
        raise ValueError("Give cwd: the folder on the machine, an absolute path or ~ and below (~ when left out), "
                         "of letters, digits and . _ / + @ , : - only; it must exist there.")
    ssh_argv = env.agent_ssh(machine, binding.ai)
    if ssh_argv is None:
        raise ValueError(f"nexus_agent cannot run your child on {machine.name}: the server has no nexus_agent key.")
    record.update(host=machine.name, host_kind="remote", host_address=machine.address,
                  host_user=agent_login(binding.ai), cwd=cwd, argv=harness.argv(value, effort), ssh_argv=ssh_argv)
    return record, prompt


def describe(record, state=None):
    """The resolved facts of a run, the same lines in the receipt and in every status."""
    model = record["model"]
    if record["model_resolved"] != model:
        model += f" -> {record['model_resolved']}"
    if record["model_asked"] not in (record["model"], record["model_resolved"]):
        model += f" (asked: {record['model_asked']})"
    host = ("the nexus server" if record["host_kind"] == "server" else
            f"{record['host']} ({record['host_address'] or 'ssh config'}, user {record['host_user'] or 'ssh config'})")
    lines = [f"  harness: {record['harness']}",
             f"  model: {model}",
             f"  effort: {record['effort'] or 'none (the model has no effort tiers)'}",
             f"  account: {record['account']} ({record['account_why']})",
             f"  host: {host}" + (" inside nexus-sandbox" if record.get("wall") else ""),
             f"  cwd: {record['cwd']}",
             f"  time limit: {str(record['timeout_seconds']) + ' s' if record.get('timeout_seconds') else 'none'}"]
    reported = (state or {}).get("model_reported")
    if reported:
        same = reported in (record["model"], record["model_resolved"], record["model_value"]) or \
            reported.split("[")[0] == str(record["model_resolved"]).split("[")[0]
        lines.append(f"  model the harness reported: {reported}"
                     + ("" if same else f"  WARNING: not the model asked ({record['model_resolved']})"))
    return "\n".join(lines)


def spawn(arguments, binding, env):
    record, prompt = plan(arguments, binding, env)
    run_id = env.new_id()
    root = runs_root(env, binding.ai)
    _private_dir(root)
    _private_dir(root / "homes")
    run_dir = root / run_id
    os.mkdir(run_dir, 0o700)
    now = env.now()
    record.update(id=run_id, created=now, local_base=str(root / "homes"),
                  deadline=now + record["timeout_seconds"] if record.get("timeout_seconds") else None)
    agent_run.write_new(run_dir / "prompt.txt", prompt.encode())
    agent_run.write_json(run_dir / "record.json", record)
    agent_run.write_json(run_dir / "state.json", {"phase": "starting", "outcome": None, "placed": False,
                                                  "heartbeat": now, "updated": now})
    try:
        env.launch(run_dir)
    except (ValueError, OSError) as error:
        # Nothing was placed: the run is ended failed and clean at once, never listed as live (AgentRun LaunchFails).
        agent_run.write_json(run_dir / "state.json", {"phase": "done", "outcome": "failed", "placed": False,
                                                      "cleaned": True, "detail": f"not started: {error}",
                                                      "heartbeat": now, "updated": now, "ended": now})
        raise ValueError(f"Child {run_id} could not start: {error} It is recorded failed; nothing was placed.")
    return record, (f"Spawned child {run_id}.\n{describe(record)}\n"
                    f"Next: nexus_agent {{\"action\":\"status\",\"id\":\"{run_id}\"}}; result once it is done; cancel "
                    f"stops it and removes its credential.")


# --- status, result, cancel, list -------------------------------------------------------------------------------------

def _run_dir(arguments, binding, env):
    run_id = arguments.get("id")
    if not isinstance(run_id, str) or not RUN_ID.fullmatch(run_id):
        raise ValueError("Give id: the child's id, as spawn gave it (a- and 12 hex digits); list shows yours.")
    run_dir = runs_root(env, binding.ai) / run_id
    if not (run_dir / "record.json").is_file():
        raise ValueError(f"You have no child {run_id}: list shows yours.")
    return run_dir


def _state(run_dir, env):
    """The run's state as it is now. A run no supervisor holds is handed to a recoverer of its own, in the
    background, so a status or list call never waits on a cleanup over ssh (the sweeper does the same every ten
    minutes, whatever the AI does)."""
    state = agent_run.read_json(run_dir / "state.json") or {}
    if state.get("phase") != "done":
        try:
            if agent_run.orphaned(run_dir, env.now()):
                env.recover(run_dir)
                state = {**state, "recovering": True}
        except (OSError, ValueError):
            pass
    return state


def state_word(state):
    if state.get("recovering"):
        return f"{state.get('phase') or 'starting'}, with no supervisor: being cleaned up now"
    phase = state.get("phase")
    if phase == "done":
        return state.get("outcome") or "failed"
    if phase == "cleaning":
        return f"cleaning up (ended {state.get('outcome') or 'failed'}; its private home is being removed)"
    return phase or "starting"


def status(arguments, binding, env):
    run_dir = _run_dir(arguments, binding, env)
    record = agent_run.read_json(run_dir / "record.json")
    state = _state(run_dir, env)
    now = env.now()
    started = state.get("started") or record.get("created")
    ended = state.get("ended")
    took = int((ended or now) - started) if started else 0
    size = (run_dir / "transcript.jsonl").stat().st_size if (run_dir / "transcript.jsonl").exists() else 0
    lines = [f"Child {record['id']}: {state_word(state)}" + (f" ({state['detail']})" if state.get("detail") else ""),
             describe(record, state),
             f"  {'ran' if ended else 'running for'} {took} s; output {size} bytes"
             + (f"; exit {state['exit']}" if state.get("exit") is not None else "")]
    if state.get("phase") == "done":
        lines.append("  its private home and credential: removed")
        lines.append(f"Read it: nexus_agent {{\"action\":\"result\",\"id\":\"{record['id']}\"}}.")
    return "\n".join(lines)


def final_text(kind, transcript):
    """The child's last answer from its output: each harness's own final event, else the output's end."""
    lines = transcript.splitlines()
    events = []
    for line in lines:
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if isinstance(event, dict):
            events.append(event)
    if kind in ("claude", "antigravity"):
        for event in reversed(events):
            if event.get("type") == "result" and isinstance(event.get("result"), str):
                return event["result"]
    if kind == "codex":
        for event in reversed(events):
            item = event.get("item")
            if isinstance(item, dict) and item.get("type") == "agent_message" and isinstance(item.get("text"), str):
                return item["text"]
    if kind == "muse":
        texts = [e["payload"]["text"] for e in events if isinstance(e.get("payload"), dict)
                 and e["payload"].get("kind") == "run_output_delta" and isinstance(e["payload"].get("text"), str)]
        if texts:
            return "".join(texts)
    if events:
        return None  # structured output with no final answer in it: result shows the end of stderr instead
    return transcript[-RESULT_LIMIT:] if transcript.strip() else None


def _read_tail(path, limit):
    """The last `limit` bytes of `path` in the server's run directory, never through a link."""
    try:
        fd = agent_run.open_dir(path.parent)
        try:
            data = os.open(path.name, os.O_RDONLY | os.O_NOFOLLOW, dir_fd=fd)
        finally:
            os.close(fd)
    except OSError:
        return "", 0
    with os.fdopen(data, "rb") as stream:
        size = os.fstat(stream.fileno()).st_size
        stream.seek(max(0, size - limit))
        return stream.read().decode(errors="replace"), size


def result(arguments, binding, env):
    """Its final answer and its output, in the answer itself (already redacted, cut to TRANSCRIPT_ANSWER): nothing is
    written into the AI's home, where a link the AI made could turn a copy into a write anywhere."""
    run_dir = _run_dir(arguments, binding, env)
    record = agent_run.read_json(run_dir / "record.json")
    state = _state(run_dir, env)
    if state.get("phase") != "done":
        return said(f"Child {record['id']} is {state_word(state)}: no result yet. status shows how it goes.")
    transcript, size = _read_tail(run_dir / "transcript.jsonl", TRANSCRIPT_ANSWER)
    err, err_size = _read_tail(run_dir / "stderr.log", STDERR_ANSWER)
    text = final_text(record["harness"], transcript)
    if text is None:
        text = "(no final answer in its output; see its stderr below)"
    text = text.encode()[:RESULT_LIMIT].decode(errors="ignore")
    outcome = state.get("outcome")
    head = f"Child {record['id']} {outcome}" + (f" ({state['detail']})" if state.get("detail") else "") + "."
    parts = [head, describe(record, state), "", "Final answer:", text, "",
             f"Output ({size} bytes" + (f"; its last {TRANSCRIPT_ANSWER} bytes" if size > TRANSCRIPT_ANSWER else "")
             + "):", transcript or "(none)", "",
             f"Stderr ({err_size} bytes" + (f"; its last {STDERR_ANSWER} bytes" if err_size > STDERR_ANSWER else "")
             + "):", err or "(none)"]
    return said("\n".join(parts), outcome == "failed")


def cancel(arguments, binding, env):
    run_dir = _run_dir(arguments, binding, env)
    state = agent_run.read_json(run_dir / "state.json") or {}
    if state.get("phase") == "done":
        return f"Child {run_dir.name} has already ended: {state_word(state)}."
    try:
        agent_run.write_new(run_dir / "cancel", b"")
    except FileExistsError:
        pass
    return (f"Cancel asked for child {run_dir.name}: its supervisor ends it within a few seconds and removes its private "
            f"home and credential; status says cancelled once that is done.")


def list_runs(binding, env):
    root = runs_root(env, binding.ai)
    rows = []
    for run_dir in (root.iterdir() if root.is_dir() and not root.is_symlink() else ()):
        record = (agent_run.read_json(run_dir / "record.json")
                  if RUN_ID.fullmatch(run_dir.name) and not run_dir.is_symlink() else None)
        if record:
            rows.append((record.get("created") or 0, run_dir, record))
    rows.sort(key=lambda r: r[0], reverse=True)
    if not rows:
        return "You have no nexus_agent children."
    lines = [f"Your nexus_agent children, newest first ({min(len(rows), LIST_LIMIT)} of {len(rows)}):"]
    for _, run_dir, record in rows[:LIST_LIMIT]:
        state = _state(run_dir, env)
        lines.append(f"  {record['id']}  {state_word(state)}  {record['harness']} {record['model_resolved']} "
                     f"effort {record['effort'] or 'none'}  on {record['host']}  account {record['account']}")
    return "\n".join(lines)


# --- the walk ----------------------------------------------------------------------------------------------------------

def harnesses_for(binding, env):
    """(machine, is_server) -> the harnesses this AI may run there by nexus_agent, or a refusal."""
    def available(machine, is_server):
        mine = []
        for kind, harness in HARNESSES.items():
            try:
                has_account = bool(accounts_for(env.server_root, binding.ai, harness.provider, binding.admin))
            except ValueError:
                has_account = False
            if not has_account:
                continue
            if is_server or harness.remote:
                mine.append(kind)
        if is_server:
            if not binding.admin and env.wall() is None:
                return "this server's build has no nexus-sandbox for a walled AI's child"
            return mine
        refusal = machine.agent_refusal()
        if refusal:
            return refusal
        ok, why = provisioned(machine, binding.ai, env)
        return mine if ok else why
    return available


def server_name(machines, env):
    for machine in machines:
        try:
            if env.this_machine(machine.name):
                return machine.name
        except ValueError:
            continue
    return None


def hosts(binding, env):
    machines = env.machines()
    table = env.online()
    # Each machine that may take a child is asked, at once, whether it has this AI's own login (cached ten minutes).
    asked = [m for m in machines if not m.agent_refusal() and fleet_walk.online_of(m, table)[0] in ("online", "unknown")]
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(lambda m: provisioned(m, binding.ai, env), asked))
    return fleet_walk.render_hosts(machines, env.online(), agent_harnesses=harnesses_for(binding, env),
                                   server_name=server_name(machines, env))


def host(arguments, binding, env, cache_dir):
    name = arguments.get("host")
    machines = env.machines()
    machine = fleet_walk.find(machines, name) if isinstance(name, str) else None
    if machine is None:
        raise ValueError(f"Give host, a machine's name. {fleet_walk.WALK_HINT}.")
    table = env.online()
    state, _ = fleet_walk.online_of(machine, table)
    try:
        is_server = state == "server" or env.this_machine(machine.name)
    except ValueError:
        is_server = False
    clis, note = None, ""
    now = env.now()
    if is_server:
        clis = {p: env.which(p) for p in fleet_walk.CLI_PROGRAMS}
    elif machine.ssh_refusal():
        note = " not asked (the machine never takes work)"
    elif state == "offline":
        note = " not asked (offline)"
    elif not provisioned(machine, binding.ai, env)[0]:
        note = " not asked (no nexus_agent login for you here)"
    else:
        # Asked as the AI's own login there: the CLIs its children would find.
        clis = fleet_walk.clis_cached(f"{machine.name}-{agent_login(binding.ai)}", now, cache_dir)
        if clis is None:
            code, output = env.probe([*env.agent_ssh(machine, binding.ai), fleet_walk.CLI_PROBE])
            if code == 0:
                clis = fleet_walk.parse_clis(output.decode(errors="replace"))
                fleet_walk.remember_clis(f"{machine.name}-{agent_login(binding.ai)}", now, cache_dir, clis)
            else:
                note = f" not known (ssh did not answer: exit {code})"
    return fleet_walk.render_host(machine, table, agent_harnesses=harnesses_for(binding, env), clis=clis,
                                  clis_note=note, server_name=machine.name if is_server else None)


# --- the call ----------------------------------------------------------------------------------------------------------

def call_sync(arguments, binding, env=None, cache_dir=None):
    arguments = arguments if isinstance(arguments, dict) else {}
    if env is None:
        env, cache_dir = default_env(binding.registry, None)
    unknown = sorted(set(arguments) - set(TOOL["inputSchema"]["properties"]))
    if unknown:
        log(binding.ai, NAME, "-", "-", "refused")
        return refused(f"{NAME} takes {', '.join(TOOL['inputSchema']['properties'])}; not {', '.join(unknown)}.")
    action = arguments.get("action")
    raw = arguments.get("host")
    # The log is one line: a host that is not a plain name goes in as its repr, so no newline or control character
    # the AI wrote can start another line (tools.json's pattern refuses it before this on every harness).
    target = raw if isinstance(raw, str) and HOST_WORD.fullmatch(raw) else ("-" if raw is None else repr(raw)[:80])
    try:
        if action == "spawn":
            record, text = spawn(arguments, binding, env)
            log(binding.ai, NAME, record["host"], "spawn", repr(f"{record['harness']} {record['model_resolved']}"))
            return said(text)
        if action == "status":
            answer = status(arguments, binding, env)
        elif action == "result":
            answer = result(arguments, binding, env)
            log(binding.ai, NAME, "-", action, "ok")
            return answer
        elif action == "cancel":
            answer = cancel(arguments, binding, env)
        elif action == "list":
            answer = list_runs(binding, env)
        elif action == "hosts":
            answer = hosts(binding, env)
        elif action == "host":
            answer = host(arguments, binding, env, cache_dir)
        else:
            raise ValueError("The action is spawn, status, result, cancel, list, hosts or host.")
    except (ValueError, OSError) as error:
        log(binding.ai, NAME, target, str(action) if action in ("spawn", "status", "result", "cancel", "list", "hosts",
                                                                 "host") else "-", "refused")
        return refused(str(error))
    log(binding.ai, NAME, target, action, "ok")
    return said(answer)


async def call(arguments, *, ai, home, registry=None, admin=False, tmp=(), env=None, cache_dir=None):
    binding = Binding(ai=ai, home=home, registry=tuple(registry) if registry else None, admin=bool(admin),
                      tmp=tuple(tmp or ()))
    return await asyncio.to_thread(call_sync, arguments, binding, env, cache_dir)


# --- credentials (agent_run's supervisor calls this, never the tool call) ---------------------------------------------

# The broker's exits that mean "ask again shortly" (verified.ts verifiedAccessWaiting): 14, the stored token has ended
# and the server's renewer is due to renew it; 15, the account's lock was held past the helper's wait.
ACCESS_WAIT = (14, 15)
ACCESS_TRIES = 60
ACCESS_PAUSE = 5


def claude_access(root, account, email, helper=None, claude=None, run=subprocess.run, sleep=None):
    """The Claude account's access token, as the Claude driver gets it: a legacy account's oauth-token file, or the
    credential broker's `access` for a verified one (it never renews; the server's renewer does), asked again while
    the renewer is due, as the driver asks."""
    directory = root / "accounts" / account
    legacy = directory / "oauth-token"
    if legacy.is_file():
        token = legacy.read_text().strip()
        if token:
            return token.encode()
    helper = helper or _claude_auth_helper(root)
    claude = claude or find_program("claude")
    if not helper or not claude or not email:
        raise ValueError(f"The Claude account {account} has no token nexus can hand a child.")
    import time
    sleep = sleep or time.sleep
    for attempt in range(ACCESS_TRIES):
        done = run([helper, "access", "--account-dir", str(directory), "--email", email, "--claude", claude],
                   capture_output=True, timeout=90, cwd="/", env={"PATH": "/usr/bin:/bin", "LANG": "C"},
                   stdin=subprocess.DEVNULL, check=False)
        if done.returncode not in ACCESS_WAIT:
            break
        if attempt + 1 < ACCESS_TRIES:
            sleep(ACCESS_PAUSE)
    token = done.stdout.decode(errors="replace").strip()
    if done.returncode or not token or re.search(r"[^!-~]", token):
        raise ValueError(f"The Claude account {account} gave no access token (the broker's exit {done.returncode}): "
                         f"sign in to it in nexus, or wait for its renewal.")
    return token.encode()


def _claude_auth_helper(root):
    sandbox = os.environ.get(account_runtime.SANDBOX_BIN, "")
    for candidate in ((Path(sandbox).parent / "nexus-claude-auth") if os.path.isabs(sandbox) else None,
                      root / "current" / "nexus-claude-auth"):
        if candidate is not None and os.access(candidate, os.X_OK):
            return str(candidate)
    return None


def read_credential(record, root=None):
    """The bytes the child's private home gets (agent_run.CREDENTIAL_PATH), for the run's account."""
    root = Path(root) if root else Path(record["local_base"]).parents[2]
    provider, account = record["provider"], record["account"]
    if provider == "claude":
        _, accounts = read_config(root)
        email = next((a.get("email") for a in accounts if a.get("name") == account), None)
        return claude_access(root, account, email)
    home = root / "harness" / provider / account
    path = home / agent_run.CREDENTIAL_PATH[provider]
    try:
        raw = path.read_bytes()
    except OSError:
        raise ValueError(f"The {provider} account {account} has no login nexus can hand a child: sign in to it.") from None
    return agent_run.without_refresh(raw, provider)


# --- the Claude driver's way in (drivers/claude/src/broker.ts agentTools): one call per process ----------------------

def mcp_call(stdin=None, stdout=None):
    stdin, stdout = stdin or sys.stdin.buffer, stdout or sys.stdout
    data = stdin.read(broker_tools.CALL_LIMIT + 1)
    try:
        if len(data) > broker_tools.CALL_LIMIT:
            raise ValueError("The tool request exceeds 1 MiB.")
        request = json.loads(data)
        if not isinstance(request, dict) or request.get("name") != NAME:
            raise ValueError("Name nexus_agent.")
        ai, home, registry, admin = request.get("ai"), request.get("home"), request.get("registry"), request.get("admin")
        tmp = request.get("tmp") or []
        if not isinstance(ai, str) or not ai or not isinstance(home, str) or not (home == "" or os.path.isabs(home)):
            raise ValueError("The call's AI and home are invalid.")
        if registry is not None and (not isinstance(registry, list)
                                     or not all(isinstance(p, str) and os.path.isabs(p) for p in registry)):
            raise ValueError("The call's registry binding is invalid.")
        if not isinstance(tmp, list) or not all(isinstance(p, str) and os.path.isabs(p) for p in tmp):
            raise ValueError("The call's tmp directories are invalid.")
    except ValueError as error:
        answer = refused(str(error))
    else:
        answer = asyncio.run(call(request.get("arguments"), ai=ai, home=home or None, registry=registry,
                                  admin=admin is True, tmp=tmp))
    json.dump(answer, stdout)
    stdout.flush()
    return 0


if __name__ == "__main__":
    if sys.argv[1:] != ["mcp-call"]:
        print("usage: python -I -m nexus_rpc.agent_tool mcp-call < request.json", file=sys.stderr)
        sys.exit(2)
    sys.exit(mcp_call())
