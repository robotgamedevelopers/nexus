"""Launch the Studio Antigravity harness with a private, file-backed Google login."""

from datetime import datetime
import errno
import json
import math
import os
import re
import secrets
import stat
import sys
import urllib.error
import urllib.request
from contextlib import contextmanager
from pathlib import Path

from . import tls
from .account_runtime import DIRECTORY, linux_wall, wall_command


_VENDOR_DIR = (".gemini", "antigravity-cli")
_CONFIG_DIR = (".gemini", "config")
_MAX_CONFIG = 65536
_TOKEN = "antigravity-oauth-token"
LINUX = sys.platform.startswith("linux")
SUPPORTS_LIMIT = (sys.platform == "darwin" and Path("/usr/bin/sandbox-exec").is_file()) or (LINUX and linux_wall() is not None)
# A conversation starts only inside its wall, limited or not (_command): the macOS sandbox, or on Linux nexus-sandbox.
NEEDS_SANDBOX = True
LINUX_WALL = True


# The harness needs its own state; its dialogue agent gets no filesystem, shell, or MCP tools.
_AGENT = """---
name: nexus-dialogue
description: nexus text conversation
mainAgent: true
subagent: false
commandExecutionPolicy: "off"
inheritMcp: false
inheritCustomizations: false
tools:
  - send_message
---
Reply to the conversation using the AI's supplied standing instructions.
"""

# The agent of a room with the served tools, and the one sub-agent type it may start. agy finds both among the room's
# agents (.agents/agents/<name>/agent.md) and lists a sub-agent type only to an agent with inheritCustomizations: the
# room holds nothing else of the kind but the driver's MCP config. invoke_subagent starts a sub-agent of a listed type
# only (agy 1.5.16 refuses its built-in self and research types here: "not found or not allowed to be invoked"), and
# agy asks nothing first; define_subagent would make a type with agy's read tools, so it is never offered. The worker
# has the parent's served tools and send_message, no command, file or sub-agent tool; its served calls are asked for
# on the parent's session (project_tools.permission). agy keeps the prompt open while a sub-agent runs.
WORKER = "nexus-worker"
_PROJECT_AGENT = (_AGENT.replace("nexus-dialogue", "nexus-project").replace("inheritMcp: false", "inheritMcp: true")
                  .replace("inheritCustomizations: false", "inheritCustomizations: true")
                  .replace("  - send_message\n", "  - send_message\n  - invoke_subagent\n  - manage_subagents\n"))
_WORKER_AGENT = f"""---
name: {WORKER}
description: A sub-agent with the same nexus tools as you, for work you hand it
mainAgent: false
subagent: true
commandExecutionPolicy: "off"
inheritMcp: true
inheritCustomizations: false
tools:
  - send_message
---
Do the work you are given with your nexus tools, then report what you found. Your project shell starts in the AI's
work directory, whatever folder you start in: that folder is only the harness's private chat folder.
"""


# A worker type per model the account offers, and per effort it offers that model at (Glenn, 2026-12-18: "we should let
# AIs launch child agents in any of their models, and at any effort level they want (default medium)"). agy's own
# invoke_subagent takes only the tiers inherit, flash_lite, flash and pro as its Model, and resolves the tiers itself;
# a definition's `model` front matter field runs its sub-agent on a concrete model id, so the AI picks a model and an
# effort by the TypeName: nexus-worker-<model>-<effort>, or nexus-worker-<model> at medium (else the model's default
# effort, else its first). The types are generated from the account's model catalog (catalog.account_path), never a
# hand list, and those of models no longer offered are removed. nexus-worker itself stays the inherit type.
DEFAULT_WORKER_EFFORT = "medium"
_MODEL_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}\Z")
_EFFORT = re.compile(r"[a-z]{1,16}\Z")
# agy's agent names are lowercase letters, digits and hyphens.
_TYPE_NAME = re.compile(r"[a-z][a-z0-9-]{0,127}\Z")


def worker_types(catalog):
    """{TypeName: concrete agy model id} for the worker types of `catalog` (a catalog.model_catalog dict, or None)."""
    types = {}
    if not isinstance(catalog, dict) or not isinstance(catalog.get("models"), dict):
        return types
    models = catalog["models"]
    order = catalog.get("order") if isinstance(catalog.get("order"), list) else list(models)
    defaults = catalog.get("default_efforts") if isinstance(catalog.get("default_efforts"), dict) else {}
    for model in order:
        levels = models.get(model)
        if not isinstance(model, str) or not _MODEL_ID.fullmatch(model) or not isinstance(levels, list):
            continue
        base = WORKER + "-" + re.sub(r"[^a-z0-9]+", "-", model.lower()).strip("-")
        efforts = [level for level in levels if isinstance(level, str) and _EFFORT.fullmatch(level)]
        for effort in efforts:
            types.setdefault(f"{base}-{effort}", f"{model}-{effort}")
        default = (DEFAULT_WORKER_EFFORT if DEFAULT_WORKER_EFFORT in efforts
                   else defaults.get(model) if defaults.get(model) in efforts else efforts[0] if efforts else "")
        types.setdefault(base, f"{model}-{default}" if default else model)
    return {name: model for name, model in types.items() if _TYPE_NAME.fullmatch(name)}


def _typed_worker(worker_agent, name, model):
    """The worker's definition as the type `name`, which runs on `model`."""
    front, sep, body = worker_agent[len("---\n"):].partition("\n---\n")
    lines = []
    for line in front.split("\n"):
        if line.startswith("name: "):
            line = "name: " + name
        elif line.startswith("description: "):
            line = f"description: A sub-agent with the same nexus tools as you, on {model}"
        lines.append(line)
        if line.startswith("inheritCustomizations: "):
            lines.append("model: " + model)
    return "---\n" + "\n".join(lines) + sep + body


def project_lines(project):
    """What the room's agents are told of the folder they run in. agy runs in the room (its agents are found there), so
    it names the room as the workspace and working directory; the AI's work is in its project, through project_shell,
    and the room is outside the shell's wall (Emma, 2026-12-02: a sub-agent wrote to room/project-... and was refused)."""
    if not project:
        return ""
    return (f"\n\nYour assigned project is {project}: use the nexus_project project_shell tool there for files, Git, "
            "builds and tests. The workspace and command directory Antigravity names (a room/project-... folder) is "
            "nexus's configuration room, not your project: never read or write files there.")


def write_project_agents(config, mcp=None, *, instructions=None, project=None, models=None):
    """Writes the agents of a room with the served tools, and its MCP configuration `mcp` when given, into its .agents
    directory `config`, each file replaced whole: a kept room's are written again at each turn's start.

    `instructions` are the AI's standing instructions (its home files, AGENTS.md and README.md among them), and
    `project` its project directory. The main agent has the instructions appended to its system prompt (backends.acp);
    a nexus-worker sub-agent inherits no customization and had none of them, so its definition carries them whole
    (Emma, 2026-12-02). The main agent's definition is its prompt's base, kept through a compaction: it says where its
    instructions come from, to read them again if a compaction dropped them.

    `models`: the account's model catalog, for a worker type per model and effort (worker_types); the types of a model
    no longer offered are removed. With none, the typed workers already there are kept as they are."""
    project_agent, worker_agent = _PROJECT_AGENT, _WORKER_AGENT
    where = project_lines(project)
    if instructions:
        home = re.search(r"^Home checkout: (/[^\n]+)$", instructions, re.MULTILINE)
        project_agent += where + (
            "\n\nYour standing instructions are appended to this prompt"
            + (f" from the files of your home checkout, {home.group(1)}" if home else "")
            + ". If they are no longer in your context (after a compaction), read those files again before you act.")
        worker_agent += where + "\n\nThe standing instructions of the AI you work for, which hold for you too:\n\n" + instructions
    elif where:
        project_agent += where
        worker_agent += where
    for name, text in (("nexus-project", project_agent), (WORKER, worker_agent)):
        with _directory(config.parent, (config.name, "agents", name)) as fd:
            _write_config(fd, "agent.md", text)
    if models is not None:
        typed = worker_types(models)
        for name, model in typed.items():
            with _directory(config.parent, (config.name, "agents", name)) as fd:
                _write_config(fd, "agent.md", _typed_worker(worker_agent, name, model))
        with _directory(config.parent, (config.name, "agents")) as fd:
            for name in os.listdir(fd):
                if name.startswith(WORKER + "-") and name not in typed:
                    _remove_agent(fd, name)
    if mcp is not None:
        with _directory(config.parent, (config.name,)) as fd:
            _write_config(fd, "mcp_config.json", mcp)


def _remove_agent(fd, name):
    """Remove the agent directory `name` (its agent.md and nothing else) under the directory `fd`."""
    try:
        child = os.open(name, DIRECTORY | os.O_NOFOLLOW, dir_fd=fd)
    except OSError:
        return
    try:
        try:
            os.unlink("agent.md", dir_fd=child)
        except FileNotFoundError:
            pass
    finally:
        os.close(child)
    try:
        os.rmdir(name, dir_fd=fd)
    except OSError:
        pass


# This private CLI settings file also guards file access if a saved session used another agent.
# Isolated agy cannot read global ~/.gemini IDE settings, so enable AI credits past the 5-hour window here.
#
# agy's own tools are denied outright. Every MCP call is an ask, never a deny: agy then asks nexus over ACP
# (session/request_permission), and project_tools.permission allows only a tool nexus serves, on nexus_project, on
# the turn's own session; anything else, a second or renamed server included, is refused. Up to agy 1.5.29 a deny of
# mcp(*) was not applied to MCP calls and agy asked nexus anyway (fixtures/antigravity-1.5.16-subagent-spawn.json);
# agy 1.5.30 applies it, before asking, so a deny there refused every nexus tool of a tab it started (Emma's "worker"
# tab, 2026-12-12: "Permission denied for mcp(nexus_project/project_shell). Matches user-configured deny rule.").
_SETTINGS = json.dumps({
    "useG1Credits": True,
    "permissions": {
        "deny": ["read_file(*)", "write_file(*)", "command(*)", "read_url(*)", "execute_url(*)"],
        "ask": ["mcp(*)"],
    },
}) + "\n"

# system.sb supplies dyld, system frameworks and certificate trust. No generic subprocess,
# Keychain service, shared user home, or sibling account is granted. --login prints its URL
# on the inherited tty; the desktop opens it outside this process. ACP uses local TCP IPC.
_PROFILE = """(version 1)
(deny default)
(import "system.sb")
(allow signal (target self))
(allow process-info* (target self))
(allow process-fork)
(allow process-exec file-read* file-map-executable (literal (param "BINARY")))
(allow file-read-metadata (path-ancestors (param "ACCOUNT")) (path-ancestors (param "BINARY")))
(allow file-read* (literal (param "ACCOUNT")) (subpath (param "ROOM"))
    (literal "/private/etc/hosts") (literal "/private/etc/resolv.conf")
    (literal "/private/var/run/resolv.conf"))
(allow file-read* file-write* (subpath (param "DATA")) (subpath (param "TMP")))
(allow file-ioctl)
(allow file-read* file-write-data (literal "/dev/tty"))
(allow mach-lookup (global-name "com.apple.SystemConfiguration.configd")
    (global-name "com.apple.dnssd.service"))
(deny mach-lookup (global-name-prefix "com.apple.securityd")
    (global-name-prefix "com.apple.security.") (global-name-prefix "com.apple.AppSSO"))
(allow network-outbound (literal "/private/var/run/mDNSResponder") (remote tcp "*:443")
    (remote tcp "localhost:*"))
(allow network-inbound network-bind (local tcp "localhost:*"))
"""


@contextmanager
def _directory(home, directories, *, create=True):
    """Pin each directory while replacing driver-owned configuration, including on retries."""
    fd = os.open(home, DIRECTORY)
    try:
        for part in directories:
            if create:
                try:
                    os.mkdir(part, 0o700, dir_fd=fd)
                except FileExistsError:
                    pass
            child = os.open(part, DIRECTORY, dir_fd=fd)
            os.close(fd)
            fd = child
            info = os.fstat(fd)
            if info.st_uid != os.getuid() or info.st_mode & 0o022:
                raise ValueError("Antigravity account directory has unsafe ownership or permissions.")
        yield fd
    finally:
        os.close(fd)


def _write_config(fd, name, content):
    tmp = ".nexus-" + secrets.token_hex(12)
    writer = os.open(tmp, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600, dir_fd=fd)
    try:
        with os.fdopen(writer, "w") as f:
            f.write(content)
        os.replace(tmp, name, src_dir_fd=fd, dst_dir_fd=fd)
    finally:
        try:
            os.unlink(tmp, dir_fd=fd)
        except FileNotFoundError:
            pass


@contextmanager
def _open_config_dir(home: Path, *, create: bool):
    """Open <home>/.gemini/config safely, tightening vendor-created 0755 permissions when writing."""
    with _directory(home, (".gemini",), create=create) as gemini_fd:
        if create:
            try:
                os.mkdir(_CONFIG_DIR[1], 0o700, dir_fd=gemini_fd)
            except FileExistsError:
                pass
        config_fd = os.open(_CONFIG_DIR[1], DIRECTORY, dir_fd=gemini_fd)
        try:
            info = os.fstat(config_fd)
            if info.st_uid != os.getuid():
                raise ValueError("Antigravity account directory has unsafe ownership or permissions.")
            if info.st_mode & 0o077:
                if not create:
                    # Read-only quota probes tolerate vendor-created 0755 inside 0700 .gemini before next launch heals it.
                    pass
                else:
                    os.fchmod(config_fd, 0o700)
            yield config_fd
        finally:
            os.close(config_fd)


def _read_json_dict_at(dir_fd: int, name: str) -> dict | None:
    reader = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=dir_fd)
    with os.fdopen(reader, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_nlink != 1:
            raise ValueError("Antigravity config file has unsafe ownership or type.")
        if info.st_size > _MAX_CONFIG:
            raise ValueError("Antigravity config file exceeds maximum size.")
        raw = stream.read(_MAX_CONFIG + 1)
    if len(raw) > _MAX_CONFIG:
        raise ValueError("Antigravity config file exceeds maximum size.")
    try:
        parsed = json.loads(raw.decode("utf-8"))
    except (UnicodeError, ValueError, RecursionError):
        return None
    return parsed if isinstance(parsed, dict) else None


def _ensure_user_config(home: Path) -> None:
    """Seed userSettings.useAiCredits in .gemini/config/config.json while preserving existing vendor keys.

    In agy 1.5.25 ACP mode, ServerBackend wraps the language server in sharedServerLanguageServer, which omits
    SetUseAICredits(bool), so useG1Credits in antigravity-cli/settings.json is ignored by ACP applySettings.
    The language server's useAICredits() resolver instead reads UserConfig.userSettings.useAiCredits from
    <gemini-dir>/config/config.json via protojson.
    """
    with _open_config_dir(home, create=True) as fd:
        config = {}
        try:
            loaded = _read_json_dict_at(fd, "config.json")
            if loaded is not None:
                config = dict(loaded)
        except FileNotFoundError:
            pass
        legacy = config.pop("user_settings", None)
        current = config.get("userSettings")
        merged = {}
        if isinstance(legacy, dict):
            merged.update(legacy)
        if isinstance(current, dict):
            merged.update(current)
        merged.pop("use_ai_credits", None)
        merged["useAiCredits"] = True
        config["userSettings"] = merged
        _write_config(fd, "config.json", json.dumps(config, indent=2) + "\n")


def _command(binary, home: Path, *, login, project_socket=None, cwd=None, dial_fd=None):
    wall = linux_wall() if LINUX else None
    if LINUX and wall is None:
        raise ValueError("Isolated Antigravity accounts on Linux need this build's nexus-sandbox (NEXUS_SANDBOX_BIN).")
    if not LINUX and not SUPPORTS_LIMIT:
        raise ValueError("Isolated Antigravity accounts require the macOS sandbox, or nexus-sandbox on Linux.")
    if wall is not None and project_socket and dial_fd is None:
        raise ValueError("Antigravity's project tools on Linux need the driver's dial descriptor.")
    executable = Path(binary).resolve(strict=True)
    with _directory(home, ("tmp",)):
        pass
    with _directory(home, ("room", ".agents", "agents", "nexus-dialogue")) as fd:
        _write_config(fd, "agent.md", _AGENT)
    with _directory(home, _VENDOR_DIR) as fd:
        _write_config(fd, "settings.json", _SETTINGS)
    _ensure_user_config(home)
    home = home.resolve(strict=True)
    data = home / ".gemini"
    paths = {"ACCOUNT": home, "BINARY": executable, "DATA": data, "ROOM": home / "room",
             "TMP": home / "tmp"}
    if wall is not None:
        # The profile below, as Linux says it (nexus-sandbox): agy alone runs, and nexus-sandbox dial for the project
        # tools (the profile's /usr/bin/nc); it reads its account (the room, a project's room too, is in it) and
        # writes its data and temporary directory; TCP to port 443 on any host, and its language server's own
        # listener on an ephemeral port of the loopback, which agy connects to (the profile's localhost:*). The kernel
        # filters TCP by port only, so the ephemeral range is reachable on any host; the ports below it are not.
        reads = [home]
        if project_socket and not Path(cwd).resolve().is_relative_to(home):
            reads.append(Path(cwd).resolve(strict=True))
        command = wall_command(wall, executable, reads=reads, writes=[data, home / "tmp"], net=["443", "ephemeral"],
                               dial_fd=dial_fd if project_socket else None)
        command.extend(["acp", "--disable-telemetry", "--gemini-dir", str(data), "--cli_dir_name=."])
        if login:
            return [*command, "--login"]
        return [*command, "--agent", "nexus-project" if project_socket else "nexus-dialogue", "--sandbox"]
    profile = _PROFILE
    if project_socket:
        paths["ROOM"] = Path(cwd)
        paths["SOCKET"] = project_socket
        profile += '\n(allow process-exec file-read* file-map-executable (literal "/usr/bin/nc"))\n'
        profile += '(allow network-outbound (literal (param "SOCKET")))\n'
    command = ["/usr/bin/sandbox-exec"]
    for key, path in paths.items():
        command.extend(["-D", f"{key}={path}"])
    command.extend(["-p", profile, str(executable), "acp", "--disable-telemetry",
                    "--gemini-dir", str(data), "--cli_dir_name=."])
    if login:
        return [*command, "--login"]
    return [*command, "--agent", "nexus-project" if project_socket else "nexus-dialogue", "--sandbox"]


def login_command(binary, home: Path) -> list[str]:
    return _command(binary, home, login=True)


def chat_command(binary, home: Path, cwd: str, *, project_socket=None, dial_fd=None) -> list[str]:
    return _command(binary, home, login=False, project_socket=project_socket, cwd=cwd, dial_fd=dial_fd)


_MAX_GRANT = 1024 * 1024


def _grant(directory, *, seal=False):
    fd = os.open(_TOKEN, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(fd)
        if (
            not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
            or info.st_nlink != 1 or info.st_mode & 0o022 or not 0 < info.st_size <= _MAX_GRANT
        ):
            raise ValueError("Antigravity did not persist a private Google login.")
        raw = stream.read(_MAX_GRANT + 1)
        if len(raw) != info.st_size:
            raise ValueError("Antigravity did not finish writing the Google login.")
        try:
            record = json.loads(raw)
        except (ValueError, UnicodeError, RecursionError):
            raise ValueError("Antigravity did not finish writing the Google login.") from None
        # Current agy stores the OAuth token inside an envelope. Older versions wrote it directly.
        if isinstance(record, dict) and "token" in record:
            record = record["token"]
        token = record.get("access_token") if isinstance(record, dict) else None
        if not isinstance(token, str) or not token:
            raise ValueError("Antigravity did not finish writing the Google login.")
        if seal:
            os.fchmod(fd, 0o600)
        os.fsync(fd)
        return f"{info.st_dev}:{info.st_ino}:{info.st_size}:{info.st_mtime_ns}"


def _parse_iso_ts(value) -> int | None:
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        ts = value / 1000.0 if value > 1e11 else float(value)
        return int(ts) if 0 < ts <= 2**53 else None
    if isinstance(value, str) and value.strip():
        try:
            ts = datetime.fromisoformat(value.strip().replace("Z", "+00:00")).timestamp()
            return int(ts) if 0 < ts <= 2**53 else None
        except ValueError:
            return None
    return None


def _read_grant_record(directory):
    fd = os.open(_TOKEN, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(fd)
        if (
            not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
            or info.st_nlink != 1 or info.st_mode & 0o022 or not 0 < info.st_size <= _MAX_GRANT
        ):
            raise ValueError("Antigravity did not persist a private Google login.")
        raw = stream.read(_MAX_GRANT + 1)
        if len(raw) != info.st_size:
            raise ValueError("Antigravity did not finish writing the Google login.")
        record = json.loads(raw)
        if isinstance(record, dict) and "token" in record:
            record = record["token"]
        if not isinstance(record, dict):
            raise ValueError("Antigravity did not finish writing the Google login.")
        token = record.get("access_token")
        if not isinstance(token, str) or not token:
            raise ValueError("Antigravity did not finish writing the Google login.")
        return record


def read_oauth_token(home: Path, *, now: float | None = None):
    """Return (access_token, expired) from `home`/.gemini/antigravity-cli/antigravity-oauth-token, or (None, True)."""
    try:
        with _directory(Path(home), _VENDOR_DIR, create=False) as directory:
            record = _read_grant_record(directory)
    except (ValueError, UnicodeError, RecursionError, OSError):
        return None, True
    token = record["access_token"]
    now_s = __import__("time").time() if now is None else now
    expired = False
    for key in ("expiry", "expires_at", "expiry_date"):
        ts = _parse_iso_ts(record.get(key))
        if ts is not None and ts <= now_s + 30:
            expired = True
            break
    return token, expired


class QuotaUnauthorized(Exception):
    """Cloud Code rejected the Antigravity OAuth access token (expired or revoked)."""


class ValidationRequired(QuotaUnauthorized):
    """Cloud Code answered 403 PERMISSION_DENIED, reason VALIDATION_REQUIRED: Google wants the account verified in a
    browser before it serves it ("Verify your account to continue."). `details` is validation_details' answer. The
    verification link carries a one-time sign-in token, so it is never in this exception's text, which reaches logs."""

    def __init__(self, details):
        super().__init__("HTTP 403: Google requires this account to be verified (VALIDATION_REQUIRED)")
        self.details = details


# Where Google's verification and help links may point: a link anywhere else is never shown as one.
_GOOGLE_HOST = re.compile(r"(?:[a-z0-9-]+\.)*google\.com", re.I)
_URL_SAFE = re.compile(r"[A-Za-z0-9\-._~:/?#\[\]@!$&'*+,;=%]+")


def _google_link(value):
    """`value` when it is an https link to a google.com host that Markdown can carry whole, else None."""
    if not isinstance(value, str):
        return None
    value = value.replace("(", "%28").replace(")", "%29")
    if len(value) > 4096 or not _URL_SAFE.fullmatch(value):
        return None
    m = re.match(r"https://([^/?#:@]+)(?:[/?#]|$)", value)
    return value if m and _GOOGLE_HOST.fullmatch(m.group(1)) else None


def _plain_words(value, default, limit=80):
    words = " ".join(value.split()) if isinstance(value, str) else ""
    words = re.sub(r"[\[\]()<>`*_\\]", "", words)[:limit].strip()
    return words or default


def validation_details(error):
    """Google's VALIDATION_REQUIRED details from an error body (its JSON text, or the parsed object, with or without
    the outer "error"), or None: {"url", "link_text", "message", "learn_more_url", "learn_more_text"}, the links
    google.com https links only (None when it gave none). Its ErrorInfo metadata (validation_url,
    validation_url_link_text, validation_error_message, validation_learn_more_url) comes first, then its Help links
    (fixtures/antigravity-validation-required.json, agy 1.5.x's log of the 403, redacted)."""
    if isinstance(error, (bytes, str)):
        try:
            error = json.loads(error)
        except (ValueError, UnicodeError, RecursionError):
            return None
    if isinstance(error, dict) and isinstance(error.get("error"), dict):
        error = error["error"]
    if not isinstance(error, dict) or not isinstance(error.get("details"), list):
        return None
    info = next((d for d in error["details"] if isinstance(d, dict) and d.get("reason") == "VALIDATION_REQUIRED"), None)
    if info is None:
        return None
    meta = info.get("metadata") if isinstance(info.get("metadata"), dict) else {}
    url = _google_link(meta.get("validation_url"))
    learn = _google_link(meta.get("validation_learn_more_url"))
    help_links = [link for d in error["details"] if isinstance(d, dict) and isinstance(d.get("links"), list)
                  for link in d["links"] if isinstance(link, dict)]
    if url is None:
        url = next((_google_link(link.get("url")) for link in help_links
                    if _google_link(link.get("url")) and "learn more" not in str(link.get("description", "")).lower()),
                   None)
    if learn is None:
        learn = next((_google_link(link.get("url")) for link in help_links
                      if "learn more" in str(link.get("description", "")).lower()), None)
    return {
        "url": url,
        "link_text": _plain_words(meta.get("validation_url_link_text"), "Verify your account"),
        "message": _plain_words(meta.get("validation_error_message") or error.get("message"),
                                "Verify your account to continue.", 200),
        "learn_more_url": learn,
        "learn_more_text": _plain_words(meta.get("validation_learn_more_link_text"), "Learn more"),
    }


_CLOUDCODE_BASE = "https://cloudcode-pa.googleapis.com"


def _cloudcode_post(path: str, token: str, payload: dict, *, timeout: float = 4.0) -> dict:
    url = _CLOUDCODE_BASE + path
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        url,
        data=body,
        method="POST",
        headers={
            "Authorization": f"Bearer {token}",
            "Content-Type": "application/json",
            "User-Agent": "antigravity",
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout, context=tls.context()) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as err:
        if err.code == 403:
            try:
                details = validation_details(err.read(1 << 16))
            except (OSError, ValueError):
                details = None
            if details is not None:
                raise ValidationRequired(details) from None
        if err.code in (401, 403):
            raise QuotaUnauthorized(f"HTTP {err.code}") from None
        raise ValueError(f"Cloud Code request failed: HTTP {err.code}") from None


def _credit_amount(value) -> float | None:
    if isinstance(value, bool):
        return None
    if isinstance(value, (int, float)):
        num = float(value)
        return num if math.isfinite(num) else None
    if isinstance(value, str) and value.strip():
        try:
            num = float(value.strip())
        except ValueError:
            return None
        return num if math.isfinite(num) else None
    return None


def _positive_amount(value) -> bool:
    amt = _credit_amount(value)
    return amt is not None and amt > 0


def _has_available_credits(load: dict, quota: dict | None = None) -> bool:
    """True only when Cloud Code reports a spendable positive overage credit balance (e.g. GOOGLE_ONE_AI)."""
    containers = [load]
    for key in ("paidTier", "currentTier"):
        tier = load.get(key)
        if isinstance(tier, dict):
            containers.append(tier)
    if isinstance(quota, dict):
        containers.append(quota)
    for obj in containers:
        credits = obj.get("availableCredits")
        if _positive_amount(credits):
            return True
        if isinstance(credits, list):
            for item in credits:
                if not isinstance(item, dict) or item.get("disabled") is True:
                    continue
                min_usable = 0.0
                for min_field in ("minimumCreditAmountForUsage", "minimumUsableCreditAmount"):
                    parsed_min = _credit_amount(item.get(min_field))
                    if parsed_min is not None and parsed_min > min_usable:
                        min_usable = parsed_min
                for field in ("creditAmount", "remainingAmount", "availableAmount", "amount", "balance"):
                    amt = _credit_amount(item.get(field))
                    if amt is not None and amt > 0 and amt >= min_usable:
                        return True
    return False


def use_g1_credits_enabled(home: Path | None) -> bool:
    """Whether isolated Antigravity config/settings enable G1 AI overage credits (default True)."""
    if home is None:
        return True
    root = Path(home)
    try:
        with _open_config_dir(root, create=False) as directory:
            data = _read_json_dict_at(directory, "config.json")
            if isinstance(data, dict):
                for section_key in ("userSettings", "user_settings"):
                    section = data.get(section_key)
                    if isinstance(section, dict):
                        for flag_key in ("useAiCredits", "use_ai_credits"):
                            if flag_key in section and not bool(section[flag_key]):
                                return False
    except (OSError, ValueError):
        pass
    try:
        with _directory(root, _VENDOR_DIR, create=False) as directory:
            data = _read_json_dict_at(directory, "settings.json")
            if isinstance(data, dict) and "useG1Credits" in data:
                return bool(data["useG1Credits"])
    except (OSError, ValueError):
        pass
    return True


def fetch_cloud_code_quota(access_token: str, *, post=None, timeout: float = 4.0, use_g1_credits: bool = True) -> dict:
    """Query Cloud Code loadCodeAssist + retrieveUserQuota using `access_token`."""
    call = post or (lambda path, body: _cloudcode_post(path, access_token, body, timeout=timeout))
    load = call(
        "/v1internal:loadCodeAssist",
        {"metadata": {"ideType": "IDE_UNSPECIFIED", "platform": "PLATFORM_UNSPECIFIED", "pluginType": "GEMINI"}},
    )
    if not isinstance(load, dict):
        load = {}
    project = load.get("cloudaicompanionProject")
    if isinstance(project, dict):
        project = project.get("id")
    if not isinstance(project, str):
        project = ""
    tier = load.get("currentTier")
    tier_id = tier.get("id") if isinstance(tier, dict) and isinstance(tier.get("id"), str) else ""
    req_body = {"project": project} if project else {}
    quota = call("/v1internal:retrieveUserQuota", req_body)
    beyond = bool(use_g1_credits and tier_id and tier_id != "free-tier" and _has_available_credits(load, quota))
    raw_buckets = quota.get("buckets") if isinstance(quota, dict) else None
    if not isinstance(raw_buckets, list):
        return {"tier": tier_id, "beyond": beyond, "reset_at": 0, "buckets": []}
    by_model = {}
    for entry in raw_buckets:
        if not isinstance(entry, dict) or entry.get("disabled") is True:
            continue
        rem = entry.get("remainingFraction")
        if type(rem) not in (int, float) or isinstance(rem, bool):
            continue
        frac = max(0.0, min(1.0, float(rem)))
        used = max(0, min(100, round((1.0 - frac) * 100.0)))
        model_id = entry.get("modelId")
        model = model_id.strip() if isinstance(model_id, str) else ""
        if " " in model or "\t" in model or "\n" in model:
            model = "-".join(model.split())
        reset_at = _parse_iso_ts(entry.get("resetTime")) or 0
        prev = by_model.get(model)
        if prev is None or (used, reset_at) > (prev["used_percent"], prev["reset_at"]):
            by_model[model] = {
                "minutes": 300,
                "used_percent": used,
                "reset_at": reset_at,
                "model": model,
            }
    buckets = sorted(by_model.values(), key=lambda b: (-b["used_percent"], b["model"]))[:12]
    max_reset = max((b["reset_at"] for b in buckets if b["used_percent"] >= 100 and b["reset_at"] > 0), default=0)
    return {"tier": tier_id, "beyond": beyond, "reset_at": max_reset, "buckets": buckets}


def _sync_grant_directories(home, directory):
    os.fsync(directory)
    # A first login may have created both levels of .gemini/antigravity-cli.
    for parts in ((".gemini",), ()):
        with _directory(home, parts, create=False) as parent:
            os.fsync(parent)


def grant_stamp(home) -> str | None:
    """Validate and sync the grant through read-only descriptors; identify it by file metadata."""
    try:
        with _directory(home, _VENDOR_DIR, create=False) as directory:
            stamp = _grant(directory)
            _sync_grant_directories(home, directory)
            return stamp
    except ValueError:
        return None
    except OSError as error:
        if error.errno in (errno.ENOENT, errno.ELOOP, errno.ENOTDIR, errno.ENXIO, errno.ENODEV):
            return None
        raise


@contextmanager
def staged_login(home, *, resume=None):
    """Keep the existing login until agy has exited and persisted its new OAuth grant."""
    from .enroll import staging_directory

    with staging_directory(home, resume) as staging:
        expected = None

        def promote():
            nonlocal expected
            with _directory(staging, _VENDOR_DIR, create=False) as source, _directory(home, _VENDOR_DIR) as dest:
                try:
                    current = _grant(source, seal=True)
                except FileNotFoundError:
                    # rename may have completed immediately before the directory sync failed.
                    if expected is None or _grant(dest) != expected:
                        raise
                else:
                    if expected is not None and expected != current:
                        raise ValueError("The staged Google login changed during promotion.")
                    expected = current
                    os.replace(_TOKEN, _TOKEN, src_dir_fd=source, dst_dir_fd=dest)
                _sync_grant_directories(home, dest)

        yield staging, promote
