"""Rules shipped with the launcher. A profile may choose only model and effort."""

LOWER = "abcdefghijklmnopqrstuvwxyz0123456789"
ALNUM = LOWER + "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
EFFORTS = ("low", "medium", "high", "xhigh", "max")

def settings(answer):
    if type(answer) != "dict" or any([k not in ("model", "effort") for k in answer]):
        fail("driver_start must return a dictionary with only model and effort")
    model = answer.get("model")
    if "model" in answer and (type(model) != "string" or not model or len(model) > 64 or
                              model[0] not in ALNUM or model.lstrip(ALNUM + "._:/-")):
        fail("model must be a model identifier of 1 to 64 characters")
    if "effort" in answer and answer["effort"] not in EFFORTS:
        fail("effort must be one of " + ", ".join(EFFORTS))
    return answer

def check_descriptor(args):
    for arg in args:
        if arg.split("=", 1)[0] in ("--primary-context-fd", "--startup-context-fd"):
            fail("the nexus launcher supplies the startup descriptor")

def primary(absolute, harness, args):
    if not absolute:
        fail("the primary driver program must have an absolute path")
    if harness in ("claude", "codex") and "--limit" not in args and "--no-sandbox" not in args:
        args = args + ["--limit", "cwd"]
    return args, "You are chatting with the user in nexus. Help with the requests they make in this conversation."

def guard(path, directory, owner, writable):
    if not directory or not owner or writable:
        fail("the push guard {} must be a directory of this user's that no one else can change".format(path))

def guard_settings(count, hooks):
    if not count or len(count) > 4 or count.lstrip("0123456789"):
        fail("GIT_CONFIG_COUNT is not a number: " + count[:40])
    i = int(count, 10)
    return {"GIT_CONFIG_KEY_" + str(i): "core.hooksPath", "GIT_CONFIG_VALUE_" + str(i): hooks,
            "GIT_CONFIG_COUNT": str(i + 1)}

def ai_info(identity, cwd, model, effort):
    dirs = {path: True for path in [cwd] + list(identity["writable_dirs"]) if path}
    return {"pronouns": identity.get("pronouns", ""), "repository": identity["repository"],
            "directories": dirs.keys(), "model": model, "effort": effort}

def options(args):
    # Programs can have leading arguments. Last complete occurrence wins.
    return {args[i]: args[i+1] for i in range(len(args)-1)}

def _github(remote):
    prefix = "https://github.com/"
    if not remote.startswith(prefix):
        return None
    name = remote[len(prefix):]
    parts = name.split("/")
    if (len(parts) != 2 or not parts[0] or not parts[1] or
        parts[0].lstrip(ALNUM + "_-") or parts[1].lstrip(ALNUM + "_.-")):
        return None
    return name

def _defaults(defaults, flags, paired):
    extra = []
    for k, value in defaults.items():
        flag = "--" + k
        if not (flag in flags if paired else flags.get(flag)):
            extra.extend([flag, value])
    return extra

def legacy(defaults, flags):
    return _defaults(defaults, flags, True)

def launch(harness, ai, args, flags, identity, answer):
    defaults = dict(answer)
    if identity["model"] and identity["model"] != identity["harness"]:
        defaults.setdefault("model", identity["model"])
    extra = _defaults(defaults, flags, False)

    # Only a server argument makes an admin. The registry's old startup.no_sandbox grants nothing.
    admin = "--no-sandbox" in args
    limit = flags.get("--limit")
    if admin and limit:
        fail("--no-sandbox conflicts with the instance directory limit")
    if not admin and harness == "claude" and not limit:
        extra.extend(["--limit", "cwd"])
    if not admin:
        for path in identity["writable_dirs"]:
            extra.extend(["--write-dir", path])
    # Existing registry rows keep their driver listener until the inbox owner transfers it.
    if identity["bus_listener"] and not identity["bus_owner"]:
        if harness != "claude":
            fail("a driver-owned bus_listener requires a Claude AI")
        extra.extend(["--bus-listener", ai + "@" + identity["bus_listener"]])
    project_bus = (harness == "antigravity" and limit == "cwd" and flags.get("--project-root") and
                   flags["--project-root"] == flags.get("--cwd"))
    if identity["bus_owner"] == "nexus-server" and (harness in ("claude", "codex") or project_bus):
        extra.extend(["--bus-sender", ai + "@" + identity["bus_listener"]])
    if not admin:
        for path in identity["readable_dirs"]:
            extra.extend(["--read-dir", path])

    repo = _github(identity.get("repository") or "")
    walled = not admin and (harness != "claude" or limit == "cwd" or "--limit" in extra)
    if walled and repo:
        alias = identity["github_ssh_alias"] or "github.com"
        if alias[0] not in LOWER or alias.lstrip(LOWER + ".-") or ".." in alias:
            fail("invalid GitHub SSH grant")
        if harness == "claude":
            stem = repo[:-4] if repo.endswith(".git") else repo
            extra.extend(["--git-remote", "git@" + alias + ":" + stem + ".git"])
        elif identity["github_ssh_alias"]:
            extra.extend(["--git-alias", alias])
    return extra, defaults, walled
