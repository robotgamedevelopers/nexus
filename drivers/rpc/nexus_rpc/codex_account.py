"""Codex's ChatGPT browser login and named permission profile for nexus turns."""

import base64
import errno
import json
import os
import stat
import sys
from contextlib import contextmanager
from pathlib import Path

from . import served, wall_dirs
from .account_runtime import EnrollmentRefused, cache_env, nova_stand_ins
from .git_grant import git_config_env, git_identity_env, no_keychain_env, push_guard, with_push_guard

PERSONAL_PAID_PLANS = frozenset({"go", "plus", "pro", "prolite", "promax"})
PROFILE = "nexus-chat"
SUPPORTS_LIMIT = sys.platform == "darwin" and Path("/usr/bin/sandbox-exec").is_file()
# Codex runs with approval_policy never, which refuses any MCP tool not approved here ("MCP tool call requires
# approval"): every tool project_tools.listed_tools can list but project_shell (Codex has its own shell).
APPROVED_TOOLS = ("nexus_roadmap", "nexus_cairn", "nexus_secrets", "nexus_registry", "nexus_bus_status", "nexus_config",
                  "nexus_reserve", "nexus_tools", "nexus_bus_send", "nexus_github", "nexus_ssh", "nexus_sprint",
                  "nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean", "nexus_ask_secret", "nexus_health",
                  "nexus_own", "nexus_duty", "nexus_source", "nexus_rough_edge", "nexus_asked", "nexus_ui",
                  "nexus_version", "nexus_discord", "nexus_bsky", "nexus_mail")
# How long Codex waits for a nexus tool's answer: never less than the tool's own timeout, which the AI sets to any length
# (no ceiling, Glenn 2026-12-05: "A tool timeout should be whatever length of time you want to set. There doesn't need
# to be a limit."; roadmap t-fh-own-timeout). One value serves every tool, so it is served.FOREVER (about 68 years):
# each tool's own deadline (tools.json, the helper's, or the AI's timeoutSeconds) always answers first. Codex's default
# is 60 s.
TOOL_TIMEOUT_SECONDS = served.FOREVER
# A local connection and tools/list should finish well before the driver's 45-second RPC deadline.
# Bound startup separately so a stalled server is reported without cutting off long tool calls.
TOOL_STARTUP_SECONDS = 15
# A conversation starts only inside the macOS sandbox, limited or not (chat_command); the admin runs with none.
NEEDS_SANDBOX = True
_AUTH = (
    "-c",
    'forced_login_method="chatgpt"',
    "-c",
    'cli_auth_credentials_store="file"',
)


def user_temp_dir():
    """The login's own temporary directory (confstr _CS_DARWIN_USER_TEMP_DIR, 65537), resolved; None off macOS."""
    try:
        value = os.confstr(65537) if sys.platform == "darwin" else None
    except (ValueError, OSError):
        value = None
    if not value or any(c in value for c in "*?[]"):
        return None
    path = Path(value).resolve()
    return path if path.is_dir() else None


# The person's credential stores under HOME no AI but the admin reads: the Claude driver's kCredentialStores
# (drivers/claude/src/wall.ts) less Library/Keychains, which this profile names already.
CREDENTIAL_STORES = (".config/gh", ".git-credentials", ".netrc", "_netrc", ".config/git/credentials", ".config/nova-secrets")


# The shared temporary directories Codex's :minimal grants (permission_settings): denied whole by a glob.
SHARED_TMP_ROOTS = ("/tmp", "/var/tmp")


def shared_glob(root):
    """A glob that matches `root` alone (its last character as a class), which Codex enforces where it does not a plain
    path: /private/tm[p]."""
    text = str(root)
    return f"{text[:-1]}[{text[-1]}]"


def work_temp_parent(cwd):
    """Where the AI's own temporary directory is made when the server named none of the AI's own (temp_parent): inside
    its work dir, in its .git when that is a directory (git never shows it, and the profile writes it already), else
    the work dir itself."""
    git = Path(cwd) / ".git"
    return str(git) if git.is_dir() and not git.is_symlink() else str(cwd)


# The name the server gives the temporary directory it makes for each AI that is not the admin (src/policy/host.cpp
# aiTemp: <its TMPDIR, resolved>/nexus-ai-<directory's name>-<hash>), which it names as the driver's TMPDIR.
OWN_TEMP_PREFIX = "nexus-ai-"


def temp_parent(cwd, environ=None):
    """Where Codex's temporary directory for this start is made (a fresh one, owner only, removed at the end): inside
    the temporary directory the server made for this AI alone and named as the driver's TMPDIR. Its parent is the
    server's own temporary directory, which no AI's wall writes, and Codex's profile writes only the fresh directory,
    not the one around it: so no command of the AI's moves it or leaves a link at its name, and the check at each start
    (permission_settings, wall_dirs.grant_root) is of a directory only nexus can rename.

    Only where TMPDIR is that directory, as itself, and in no shared temporary root (/tmp, /var/tmp: Codex's :minimal
    writes those whatever a plain "none" says, and the glob that denies them would deny a directory inside them too).
    Else (a driver run by hand, a server whose own TMPDIR is /tmp) inside the AI's work dir, as before
    (work_temp_parent): the workspace is written by the AI, which could then move that directory while it runs, and the
    check at each start is all that holds it at its name. One the server made that is not the directory itself (a
    link, a link in its path, no directory, another user's) refuses the start: the work dir never stands in for it."""
    own = (os.environ if environ is None else environ).get("TMPDIR", "")
    if own and os.path.isabs(own) and Path(own).name.startswith(OWN_TEMP_PREFIX):
        real, why = wall_dirs.grant_root(own)
        if why:
            raise ValueError(f"The AI's own temporary directory {own} {why}: {wall_dirs.ROOT_RULE}; remove what stands "
                             "at that name (nexus-server makes that directory, for the AI alone) and start it again.")
        if not any(Path(real).is_relative_to(Path(root).resolve()) or Path(real).is_relative_to(root)
                   for root in SHARED_TMP_ROOTS):
            return real
    return work_temp_parent(cwd)


# The macOS perl runtime /usr/bin/perl links (CORE/libperl.dylib) and its modules (permission_settings).
SYSTEM_PERL = Path("/System/Library/Perl")


# Under HOME, single files a shell and git read at every start (the Claude driver's kLimitedReadsUnderHome).
HOME_SETTINGS = (".gitconfig", ".config/git/config", ".config/git/ignore", ".config/git/attributes", ".profile",
                 ".bash_profile", ".bashrc", ".zshrc", ".zshenv", ".zprofile", ".inputrc")


def wall_reads(env=None, home=None):
    """The process wall's read list the server gave this driver (NEXUS_WALL_READ, colon-joined), each resolved once and
    read as that look found it; one that leads through a link onto the floor under `home` (the person's:
    wall_dirs.on_floor) is left out. One the server names on the floor as itself (its own build, which every wall
    reads) is its to name."""
    env = os.environ if env is None else env
    home = Path.home() if home is None else Path(home)
    out = []
    for p in env.get("NEXUS_WALL_READ", "").split(":"):
        if not os.path.isabs(p) or p == "/":
            continue
        found = Path(p).resolve()
        through_link = not wall_dirs.is_own_real_path(os.path.normpath(p), str(found))
        if through_link and wall_dirs.on_floor(found, home):
            continue
        out.append(found)
    return out


def secrets_paths(env=None):
    """What nova-secrets' own variables name (a store, key or pins elsewhere): absolute paths only."""
    env = os.environ if env is None else env
    named = (env.get(v) for v in ("NOVA_SECRETS_STORE", "NOVA_SECRETS_KEY", "NOVA_SECRETS_PINS"))
    return [Path(p) for p in named if p and os.path.isabs(p) and p != "/"]


def login_command(binary, home, device=False):
    # The launcher supplies the account's private HOME and CODEX_HOME to both processes. `device`: the flow was started
    # by a window off the server's machine (enroll.py --device), whose browser cannot reach the callback on this
    # machine's loopback: Codex's own device flow, its page https://auth.openai.com/codex/device and a one-time code.
    return [binary, "login", *(["--device-auth"] if device else []), *_AUTH]


# Codex reads no AGENTS.md itself (it would cut it at 32 KiB): the launcher gives every AI its project's AGENTS.md
# whole, in the startup context that is Codex's developer instructions (policy/nexus_policy.py project_agents).
PROJECT_DOC = "project_doc_max_bytes=0"


def admin_settings():
    """ais.json's admin (--no-sandbox): Codex's own full access, no permission profile, nothing asked."""
    return ['sandbox_mode="danger-full-access"', 'approval_policy="never"', MULTI_AGENT, CHILD_EFFORT, PROJECT_DOC]


# Sub-agents, for every Codex AI as for every other harness's (docs/driver-protocol.md). Codex 0.167.2 takes the
# version from each model's catalog entry (multi_agent_version): a v2 model offers its agent tools whatever this
# says, which is how Codex AIs ran sub-agents while it said false; a v1 model offers them only with this on. They run
# in the app server that runs the AI and have its MCP servers, the served nexus tools with their approvals among
# them (fixtures/codex-0.167.2-subagent-after-turn.json: the sub-agent's project_shell call on the nexus server).
MULTI_AGENT = "features.multi_agent=true"

# A child's effort when its spawn_agent names none (the owner, 2026-12-18: children on any of the AI's models, at any
# effort, medium by default). [agents] default_subagent_reasoning_effort, read from Codex 0.167.2 and 0.177.1 (the
# table beside max_concurrent_threads_per_session, max_depth and default_subagent_model). spawn_agent already takes a
# model and a reasoning_effort of the AI's choosing (Codex AIs' rollouts, 2026-12: gpt-6.3-astra at high).
CHILD_EFFORT = 'agents.default_subagent_reasoning_effort="medium"'


def permission_settings(home, cwd, *, keep_out=(), limited=False, write_dirs=(), read_dirs=(), tmp_dir=None,
                        git_grant=None, memory_dir=None, environ=None):
    """The working directory, resolved, the -c settings of the permission profile the AI's commands run under (its
    filesystem: what it reads, writes and never reaches; and its network), and the environment its shell is given.
    tmp_dir: the AI's own temporary directory, writable and its TMPDIR. git_grant: the driver's GitHub grant
    (git_grant.GitGrant) whose sockets the AI's git reaches. memory_dir: the AI's own memory (memory.open_memory_dir),
    read and write; read_dirs: ais.json's readable_dirs, read and never written.

    Codex writes its own sandbox profile from the directories named here, and nexus cannot add a rule to it that keeps
    a directory at its name while the AI runs. So each directory the profile writes (the workspace, the temporary
    directory, the memory directory, each write_dirs) is granted only while it is the directory itself
    (wall_dirs.root_refusal): a link at its name or in its path, something that is no directory, or another user's
    directory refuses the start, and is never resolved and granted as what it names. That check, at every start, is the
    guard for Codex's wall. Each is resolved once, by that check (wall_dirs.grant_root), and the profile names the path
    it checked: the name is never resolved again, which could find another directory there by then."""
    checked = {}
    for what, root in (("working", cwd), ("temporary", tmp_dir), ("memory", memory_dir)):
        if not root:
            continue
        if not os.path.lexists(str(root)):
            raise FileNotFoundError(errno.ENOENT, os.strerror(errno.ENOENT), str(root))
        real, refused = wall_dirs.grant_root(str(root))
        if refused:
            raise ValueError(f"Choose another {what} directory: {root} {refused}: {wall_dirs.ROOT_RULE}.")
        checked[what] = Path(real)
    workspace = checked["working"]
    operator = Path.home()
    protected = [
        Path(home),
        *(
            operator / name
            for name in (
                ".nexus",
                ".codex",
                ".claude",
                ".gemini",
                ".grok",
                ".config/muse",
                ".local/share/muse",
                ".ssh",
                "Library/Keychains",
                # Lockdown step 1 (docs/secrets.md, "Lockdown"): the GitHub CLI's login, git's and curl's credential
                # files, and nova-secrets' store, keys and pins. GitHub and secrets go through the server's tools
                # (git_grant.py, broker_tools.py).
                *CREDENTIAL_STORES,
                # The other logins and secret stores under HOME.
                ".config/sops",
                ".local/share/nova",
                ".aws",
                ".docker",
                ".kube",
            )
        ),
        *secrets_paths(),
    ]
    resolved = {form for path in protected for form in (path.absolute(), path.resolve())}
    if any(workspace.is_relative_to(path) or path.is_relative_to(workspace) for path in resolved):
        raise ValueError("Choose a working directory separate from the credential directories.")
    for extra in keep_out:
        path = Path(extra)
        if not path.is_absolute() or path == Path("/"):
            raise ValueError("Codex requires an absolute keep-out directory below the filesystem root.")
        resolved.add(path.resolve())
    if any(any(c in str(path) for c in "*?[]") for path in resolved):
        raise ValueError("Codex cannot represent wildcard characters in a private directory name.")
    # The process wall (docs/policy.md "The process wall"): an AI that is not limited reads what the server's wall
    # names (the AIs' work directories, the temporary ones, the system's roots and this build), never the whole disk:
    # a command walking the home directory put up macOS's Music and Photos prompts (2026-11-30).
    access = {":minimal": "read", ":workspace_roots": "write"}
    # The system perl runtime, read only, limited or not: :minimal holds /usr/bin/perl but not the libperl.dylib it
    # links or the modules it loads, so shasum, pod2text and every other /usr/bin perl script died in dyld (Stella,
    # 2026-12-02: shasum exited 134, libperl.dylib "(blocked by sandbox)"). It is part of the OS, sealed and
    # read-only, and holds nothing of the person's.
    if SYSTEM_PERL.is_dir():
        access[str(SYSTEM_PERL)] = "read"
    if not limited:
        for path in wall_reads(home=operator):
            if path.is_dir() and not any(c in str(path) for c in "*?[]") and not any(
                    path.is_relative_to(p) or p.is_relative_to(path) for p in resolved):
                access[str(path)] = "read"
        # The nova-* stand-ins first on its PATH (account_runtime.process_env), and the person's git and shell
        # settings, single files, without which git and a shell start differently.
        stand_ins = nova_stand_ins()
        if stand_ins:
            access[str(Path(stand_ins).resolve())] = "read"
        for name in HOME_SETTINGS:
            if (operator / name).is_file():
                access[str((operator / name).resolve())] = "read"
    for item in write_dirs:
        if not Path(item).is_absolute():
            raise ValueError("Choose a writable directory separate from the protected directories.")
        # Resolved once, by the check (wall_dirs.grant_root), and granted as that checked path: a link in it would
        # make the profile grant the link's target, not the directory the launcher checked.
        real, refused = wall_dirs.grant_root(item)
        refused = wall_dirs.refusal(item, home=str(operator)) or refused
        if refused:
            raise ValueError(f"Choose another writable directory: {item} {refused}.")
        path = Path(real)
        if any(c in str(path) for c in "*?[]") or any(
                path.is_relative_to(p) or p.is_relative_to(path) for p in resolved):
            raise ValueError("Choose a writable directory separate from the protected directories.")
        access[str(path)] = "write"
    # ais.json's readable_dirs: read, never written (a writable directory named again stays writable).
    for item in read_dirs:
        if not Path(item).is_absolute():
            raise ValueError("Choose a readable directory separate from the protected directories.")
        refused = wall_dirs.refusal(item, home=str(operator))
        if refused:
            # A link in it would make the profile grant the link's target, not the directory the launcher checked.
            raise ValueError(f"Choose another readable directory: {item} {refused}.")
        # Its own real path, as the check found it (wall_dirs.refusal): granted by that name, never resolved again.
        path = Path(os.path.normpath(item))
        if any(c in str(path) for c in "*?[]") or any(
                path.is_relative_to(p) or p.is_relative_to(path) for p in resolved):
            raise ValueError("Choose a readable directory separate from the protected directories.")
        access.setdefault(str(path), "read")
    if tmp_dir:
        tmp = checked["temporary"]
        if any(c in str(tmp) for c in "*?[]") or any(
            tmp.is_relative_to(p) or p.is_relative_to(tmp) for p in resolved
        ):
            raise ValueError("Choose a temporary directory separate from the protected directories.")
        access[str(tmp)] = "write"
    # Its own temporary directory only (tmp_dir, inside the server's per-AI TMPDIR): never /tmp, /private/tmp or the
    # login's whole temporary directory, where other AIs' and the person's files are (owner's sweep, 2026-11-30: a
    # stale scratchpad there held the person's keys). Codex's own seatbelt grants /tmp whatever a profile names, so
    # those are named "none" below, the more specific rule; the AI's tmp_dir, more specific still, stays writable.
    shared_tmp = [Path(p).resolve() for p in ("/tmp", "/private/tmp")]
    user_tmp = user_temp_dir()
    if user_tmp:
        shared_tmp += [user_tmp, user_tmp.parent] if user_tmp.name == "T" else [user_tmp]
    # The AI commits in its own checkout: Codex keeps a workspace root's .git read-only unless the profile names it, so
    # it is named writable; its hooks, config and commondir, and Claude/MCP settings in the workspace, stay read-only
    # unconditionally so nothing the AI writes there runs outside the sandbox.
    git = workspace / ".git"
    if git.is_dir() and not git.is_symlink():
        access[str(git)] = "write"
    for rel in (".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"):
        access[str(workspace / rel)] = "read"
    access.update({str(path): "none" for path in sorted(resolved)})
    if memory_dir:
        # The AI's own memory directory (memory.open_memory_dir, which refused it on a floor or a keep-out): written,
        # the more specific entry winning over ~/.nexus's none (Johnny, 2026-12-02: memory notes could not be updated
        # from the AI's shell). That one directory, never another AI's or the rest of ~/.nexus.
        access[str(checked["memory"])] = "write"
    if git_grant:
        access[str(Path(git_grant.directory).resolve())] = "read"
        if git_grant.helper:
            access[str(Path(git_grant.helper).resolve())] = "read"
    # The push guard the launcher gave this driver (nexus_policy push_guard): Codex's git runs its hooks, so they and
    # what they run are read (docs/security.md, "The push guard").
    hooks = push_guard(os.environ if environ is None else environ)
    if hooks:
        access[str(Path(hooks).parent)] = "read"
    # The shared temporary directories, none. No ~/.ssh file either (its host aliases and host keys): an AI not
    # configured admin reads its own directory and its tmp, and the GitHub grant reaches GitHub without them (owner,
    # 2026-11-30: "The rest should be sandboxed").
    for path in shared_tmp:
        if str(path) not in access:
            access[str(path)] = "none"
    # Codex's :minimal grants /tmp, /private/tmp, /var/tmp and /private/var/tmp, read and write, whatever the profile
    # names them (its macOS platform defaults, codex 0.153.4: a plain "none" there is not enforced; measured on mini-m5
    # and the studio, 2026-12-03). A glob "none" is: Seatbelt denies what it matches, read and write, after every
    # grant; "<root>/**" for everything under the root and shared_glob for the root itself (its listing). So the AI writes its own directory and what ais.json names, never the shared temporary directories (owner,
    # 2026-12-03: sandboxes write only their own work dir); its TMPDIR is inside the server's own one for it, or else
    # inside its work dir (temp_parent). A
    # directory the AI is given inside one of them (a test's tree when TMPDIR is unset) keeps the plain "none" instead,
    # since the glob would deny that grant too.
    granted = [Path(path) for path, mode in access.items() if mode == "write" and not path.startswith(":")]
    for root in SHARED_TMP_ROOTS:
        real = Path(root).resolve()
        if not any(path.is_relative_to(real) for path in [workspace, *granted]):
            access.setdefault(str(real), "none")
            access[shared_glob(real)] = "none"
            access[f"{real}/**"] = "none"
    filesystem = ", ".join(
        f"{json.dumps(path, ensure_ascii=False)}={json.dumps(mode)}" for path, mode in access.items()
    )
    unix_sockets = ", ".join(f'{json.dumps(str(Path(path).resolve()), ensure_ascii=False)}="allow"'
                             for path in (git_grant.sockets if git_grant else ()))
    shell_env = {}
    if tmp_dir:
        # TMPDIR, zsh's TMPPREFIX (a here-document, /tmp/zsh unless set) and the tools' caches (python3's bytecode,
        # Go's, npm's, XDG_CACHE_HOME): all in the AI's own temporary directory, which the sandbox writes.
        shell_env.update(cache_env(checked["temporary"]))
    if limited:
        # A limited AI cannot read the person's ~/.gitconfig, and git refuses to run when it cannot: none, so git
        # runs on the checkout's own config.
        shell_env["GIT_CONFIG_GLOBAL"] = "/dev/null"
    if git_grant:
        shell_env.update(git_grant.env)
    if hooks:
        shell_env = with_push_guard(shell_env, hooks)
    # No keychain dialog and no prompt (git_grant.no_keychain_env), named whole for the shell: Codex drops the inherited
    # GIT_CONFIG_KEY_n of the harness's own environment (account_runtime.process_env), so every pair is set here.
    shell_env = no_keychain_env(shell_env)
    # The AI's own git identity (git_grant.git_identity_env), named for its shell as the git settings are.
    shell_env.update(git_identity_env(os.environ if environ is None else environ))
    return workspace, [
        f'default_permissions="{PROFILE}"',
        f"permissions.{PROFILE}.filesystem={{{filesystem}}}",
        # The network the AI's work needs (git, GitHub, package registries) through Codex's own proxy: with the proxy
        # the sandbox reaches only the unix sockets named here, never the server's control socket or another AI's
        # tools, which a plain enabled network would reach (measured with codex sandbox, 2026-11-29).
        f"permissions.{PROFILE}.network.enabled=true",
        "features.network_proxy=true",
        "suppress_unstable_features_warning=true",
        f'permissions.{PROFILE}.network.domains={{"*"="allow"}}',
        f"permissions.{PROFILE}.network.enable_socks5=true",
        f"permissions.{PROFILE}.network.unix_sockets={{{unix_sockets}}}",
    ], shell_env


# --no-memory (ais.json's "memory": false, docs/one-home.md "No memory"): Codex's own memories off, neither written
# from its threads nor read into them (MemoriesToml generate_memories and use_memories, booleans Codex checks: a
# string there is refused), and the feature itself.
MEMORY_OFF = ("features.memories=false", "memories.generate_memories=false", "memories.use_memories=false")


def chat_command(binary, home, cwd, *, keep_out=(), limited=False, write_dirs=(), read_dirs=(), bus_sender=None,
                 project_socket=None, tmp_dir=None, git_grant=None, admin=False, memory_dir=None, memory_off=False):
    """The app server under the named permission profile. tmp_dir: the AI's own temporary directory, writable and
    its TMPDIR. git_grant: the driver's GitHub grant (git_grant.GitGrant) whose sockets the AI's git reaches."""
    if admin:
        settings = admin_settings() + (list(MEMORY_OFF) if memory_off else [])
        # The push guard goes to the admin's git as to every AI's (docs/security.md, "The push guard"). Codex's shell drops
        # an inherited variable whose name holds KEY by default (GIT_CONFIG_KEY_0), leaving a count with no pair, so the
        # launcher's git settings are named again, whole, for its shell.
        # The AI's own git identity is named the same way, beside them (git_grant.git_identity_env).
        # And no keychain dialog and no prompt (git_grant.no_keychain_env), over the launcher's settings, always: the
        # harness's own environment carries the pair (account_runtime.process_env), whose KEY the shell would drop.
        shell_env = {**no_keychain_env(git_config_env(os.environ) if push_guard(os.environ) else {}),
                     **git_identity_env(os.environ)}
        if shell_env:
            settings.append("shell_environment_policy.set={" + ", ".join(
                f"{name}={json.dumps(value, ensure_ascii=False)}" for name, value in shell_env.items()) + "}")
        if project_socket:
            settings.extend(['mcp_servers.nexus.command="/usr/bin/nc"',
                             "mcp_servers.nexus.args=" + json.dumps(["-U", str(project_socket)]),
                             f"mcp_servers.nexus.startup_timeout_sec={TOOL_STARTUP_SECONDS}",
                             f"mcp_servers.nexus.tool_timeout_sec={TOOL_TIMEOUT_SECONDS}"])
        return [binary, "app-server", "--stdio", *_AUTH, *(item for setting in settings for item in ("-c", setting))]
    if not SUPPORTS_LIMIT:
        raise ValueError("The Codex permission profile requires a verified macOS sandbox.")
    workspace, profile, shell_env = permission_settings(home, cwd, keep_out=keep_out, limited=limited,
                                                        write_dirs=write_dirs, read_dirs=read_dirs, tmp_dir=tmp_dir,
                                                        git_grant=git_grant, memory_dir=memory_dir)
    operator = Path.home()
    # A fresh private CODEX_HOME has no trusted projects. Pin that decision for
    # each ancestor too, so a checkout cannot introduce an MCP server or hook.
    projects = ", ".join(
        f'{json.dumps(str(path), ensure_ascii=False)}={{trust_level="untrusted"}}'
        for path in (workspace, *workspace.parents)
    )
    settings = [
        *profile,
        'approval_policy="never"',
        "allow_login_shell=false",
        f"projects={{{projects}}}",
        "features.hooks=false",
        "features.plugins=false",
        "features.apps=false",
        MULTI_AGENT,
        CHILD_EFFORT,
        "features.skill_mcp_dependency_install=false",
        PROJECT_DOC,
        *(MEMORY_OFF if memory_off else ()),
    ]
    if shell_env:
        settings.append("shell_environment_policy.set={" + ", ".join(
            f"{name}={json.dumps(value, ensure_ascii=False)}" for name, value in shell_env.items()) + "}")
    if project_socket:
        settings.extend(['mcp_servers.nexus.command="/usr/bin/nc"',
                         "mcp_servers.nexus.args=" + json.dumps(["-U", str(project_socket)]),
                         f"mcp_servers.nexus.startup_timeout_sec={TOOL_STARTUP_SECONDS}",
                         f"mcp_servers.nexus.tool_timeout_sec={TOOL_TIMEOUT_SECONDS}",
                         *(f'mcp_servers.nexus.tools.{name}.approval_mode="approve"' for name in APPROVED_TOOLS)])
    elif bus_sender:
        import sys
        from .bus_tool import validate
        validate(bus_sender)
        args = ["-I", "-B", str(Path(__file__).with_name("bus_tool.py")), bus_sender]
        settings.extend([
            "mcp_servers.nexus.command=" + json.dumps(sys.executable),
            "mcp_servers.nexus.args=" + json.dumps(args),
            f"mcp_servers.nexus.startup_timeout_sec={TOOL_STARTUP_SECONDS}",
            "mcp_servers.nexus.env.HOME=" + json.dumps(str(operator)),
            'mcp_servers.nexus.tools.nexus_bus_send.approval_mode="approve"',
        ])
    return [
        binary,
        "app-server",
        "--stdio",
        *_AUTH,
        *(item for setting in settings for item in ("-c", setting)),
    ]


# What a check runs in the AI's own sandbox to see that it can commit in its checkout: git takes .git/index.lock to
# commit, so a lock file of the check's own is made and removed there.
COMMIT_PROBE = "touch .git/nexus-check.lock && rm .git/nexus-check.lock"


def commit_probe_command(binary, home, cwd, *, keep_out=(), limited=False, write_dirs=(), read_dirs=()):
    """`codex sandbox` under the same permission profile as the AI's conversations, making and removing a lock file in
    the checkout's .git; None when the working directory is no git checkout."""
    if not (Path(cwd) / ".git").is_dir():
        return None
    _, profile, _ = permission_settings(home, cwd, keep_out=keep_out, limited=limited, write_dirs=write_dirs,
                                        read_dirs=read_dirs)
    return [binary, "sandbox", *(item for setting in profile for item in ("-c", setting)), "--", "/bin/sh", "-c",
            COMMIT_PROBE]


_DIRECTORY = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
_MAX_AUTH_BYTES = 1024 * 1024


@contextmanager
def _state_directory(home, *, create=False):
    parent = os.open(home, _DIRECTORY)
    try:
        info = os.fstat(parent)
        if info.st_uid != os.getuid() or info.st_mode & 0o022:
            raise ValueError("Codex account home has unsafe ownership or permissions.")
        if create:
            try:
                os.mkdir(".codex", mode=0o700, dir_fd=parent)
            except FileExistsError:
                pass
        directory = os.open(".codex", _DIRECTORY, dir_fd=parent)
        try:
            info = os.fstat(directory)
            if info.st_uid != os.getuid() or info.st_mode & 0o022:
                raise ValueError("Codex state directory has unsafe ownership or permissions.")
            yield directory, parent
        finally:
            os.close(directory)
    finally:
        os.close(parent)


def _file_stamp(info):
    return f"{info.st_dev}:{info.st_ino}:{info.st_size}:{info.st_mtime_ns}"


def personal_email(account):
    server = Path.home() / ".nexus/server"
    profile = server / "profile/config.json"
    if not profile.exists() or account not in json.loads(profile.read_text()).get("personal_chatgpt_accounts", []):
        return None
    rows = json.loads((server / "nexus-config/accounts.json").read_text())["accounts"]
    for row in rows:
        if row.get("provider") == "codex" and row.get("name") == account and row.get("email"):
            return row["email"]
    raise ValueError("Configure an email for this personal ChatGPT account.")


def matches_personal(expected, email, plan):
    return (isinstance(email, str) and email.casefold() == expected.casefold()
            and isinstance(plan, str) and plan.lower() in PERSONAL_PAID_PLANS)


def _grant(directory, *, sync=False, expected_email=None):
    fd = os.open("auth.json", os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory)
    try:
        info = os.fstat(fd)
        if (
            not stat.S_ISREG(info.st_mode)
            or info.st_uid != os.getuid()
            or info.st_mode & 0o077
            or info.st_nlink != 1
            or not 0 < info.st_size <= _MAX_AUTH_BYTES
        ):
            raise ValueError("Codex did not create a private credential file.")
        with os.fdopen(fd, "rb", closefd=False) as stream:
            raw = stream.read(_MAX_AUTH_BYTES + 1)
        if len(raw) != info.st_size:
            raise ValueError("Codex did not finish writing the ChatGPT login.")
        try:
            record = json.loads(raw)
        except (ValueError, UnicodeError, RecursionError):
            raise ValueError("Codex did not finish writing the ChatGPT login.") from None
        tokens = record.get("tokens") if isinstance(record, dict) else None
        if (
            not isinstance(tokens, dict)
            or record.get("auth_mode") != "chatgpt"
            or record.get("OPENAI_API_KEY")
            or not all(
                isinstance(tokens.get(k), str) and tokens[k]
                for k in ("id_token", "access_token", "refresh_token")
            )
            or _file_stamp(os.fstat(fd)) != _file_stamp(info)
        ):
            raise ValueError("Codex did not finish writing the ChatGPT login.")
        if expected_email:
            # Codex accepts both OIDC email locations when reporting the account.
            try:
                payload = tokens["id_token"].split(".")[1]
                claims = json.loads(base64.urlsafe_b64decode(payload + "=" * (-len(payload) % 4)))
                workspace = claims["https://api.openai.com/auth"]
                email = claims.get("email")
                if email is None:
                    email = claims.get("https://api.openai.com/profile", {}).get("email")
                plan = workspace.get("chatgpt_plan_type")
                if not workspace.get("chatgpt_account_id") or workspace["chatgpt_account_id"] != tokens.get("account_id"):
                    raise ValueError()
            except (ValueError, IndexError, AttributeError, KeyError, TypeError):
                raise EnrollmentRefused(14, "Codex could not confirm the selected workspace identity.") from None
            if not isinstance(email, str) or expected_email.casefold() != email.casefold():
                raise EnrollmentRefused(11, "The browser email differs from the configured Personal workspace email.")
            if not matches_personal(expected_email, email, plan):
                if isinstance(plan, str) and plan.lower() == "free":
                    raise EnrollmentRefused(15, "The Personal workspace reports the Free plan. This slot requires a paid ChatGPT subscription.")
                raise EnrollmentRefused(12, "Choose the paid Personal workspace for this ChatGPT account.")
        if sync:
            os.fsync(fd)
        return _file_stamp(info)
    finally:
        os.close(fd)


def grant_stamp(home):
    """Identify a durable private ChatGPT login without exposing its contents."""
    try:
        with _state_directory(home) as (directory, parent):
            stamp = _grant(directory, sync=True)
            os.fsync(directory)
            os.fsync(parent)
            return stamp
    except ValueError:
        return None
    except OSError as err:
        if err.errno in (errno.ENOENT, errno.ELOOP, errno.ENOTDIR, errno.ENXIO, errno.ENODEV):
            return None
        raise


@contextmanager
def staged_login(home, *, resume=None):
    """Keep the previous login until this account's new grant has been made durable."""
    from .enroll import staging_directory

    home = Path(home)
    with staging_directory(home, resume) as staging:
        if resume is None:
            (staging / ".codex").mkdir(mode=0o700)
        expected = None

        def promote():
            nonlocal expected
            with _state_directory(staging) as (src, _), _state_directory(home, create=True) as (dst, parent):
                try:
                    staged = _grant(src, sync=True, expected_email=personal_email(home.name))
                except FileNotFoundError:
                    # A previous attempt may have renamed the file before a directory sync or receipt write failed.
                    if expected is None:
                        raise
                else:
                    if expected is not None and expected != staged:
                        raise ValueError("The staged Codex login changed during promotion.")
                    expected = staged
                    os.replace("auth.json", "auth.json", src_dir_fd=src, dst_dir_fd=dst)
                if _grant(dst, sync=True) != expected:
                    raise ValueError("The installed Codex login differs from the approved login.")
                os.fsync(dst)
                os.fsync(parent)

        yield staging, promote
