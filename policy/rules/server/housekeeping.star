"""What nexus cleans by itself, where and when (docs/housekeeping.md).

The owner, 2026-12-01: "No AI should ever need to do that manually....", "both locally, and across the fleet."

The answer is the run's settings. The roots are the directories the process wall lets the AIs write (config
process_wall.work_roots, and each AI's own directory on this machine) and config housekeeping.roots; in them, only
what can be made again (build output, node_modules, caches past their size, TLC states, the drivers' spilled tool answers, nexus's own temporary
directories, ssh jobs whose exit came home) goes, and whole clones are listed only. The server drops any root that is
the root, the home directory or above it, or in ~/.nexus, ~/.ssh, ~/.config, ~/Library or a person's own folders
(housekeeping.cpp kPersonal), whatever this returns
(src/server/housekeeping.cpp rootFloor).
"""

DEFAULTS = {
    "enabled": True,
    "dry_run": False,
    "every_hours": 6,
    "first_minutes": 10,
    "pressure_check_minutes": 5,
    "pressure_repeat_minutes": 60,
    "low_free_percent": 10,
    "low_free_gib": 50,
    "quiet_hours": 24,
    "clone_quiet_days": 7,
    "cache_max_gib": 20,
    "job_keep_hours": 24,
    "remove": {
        "build": True,
        "node_modules": True,
        "cache": True,
        "temp": True,
        "tlc": True,
        "spill": True,
        "jobs": True,
        "clones": False,
    },
    "temp_prefixes": ["nx-work-", "nexus-bus-", "nexus-discovery-", "nexus-module."],
}

def _home_base(home):
    return home.rstrip("/") if len(home) > 1 else home

def _expand(path, home):
    base = _home_base(home)
    if path == "~":
        return base
    if path.startswith("~/"):
        return ("" if base == "/" else base) + path[1:]
    return path

def _unique(paths):
    seen = {}
    out = []
    for path in paths:
        if path and path not in seen:
            seen[path] = True
            out.append(path)
    return out

def housekeeping(context, config):
    """context: home, ai_dirs, temp. config: housekeeping.*, process_wall.work_roots."""
    home = _home_base(context["home"])
    raw_settings = config.get("housekeeping")
    settings = raw_settings if type(raw_settings) == "dict" else {}
    out = {}
    for key, value in DEFAULTS.items():
        val = settings.get(key)
        out[key] = value if val == None else val
    remove = dict(DEFAULTS["remove"])
    raw_remove = settings.get("remove")
    if type(raw_remove) == "dict":
        remove.update(raw_remove)
    out["remove"] = remove
    raw_wall = config.get("process_wall")
    wall_cfg = raw_wall if type(raw_wall) == "dict" else {}
    raw_work = wall_cfg.get("work_roots")
    work_roots = raw_work if type(raw_work) == "list" else ["~/NexusWorkspaces"]
    work = [_expand(root, home) for root in work_roots]
    raw_extra = settings.get("roots")
    extra = [_expand(path, home) for path in (raw_extra if type(raw_extra) == "list" else [])]
    ai_dirs = context.get("ai_dirs")
    temps = context.get("temp")
    raw_keep = settings.get("keep")
    out["roots"] = _unique(work + (ai_dirs if type(ai_dirs) == "list" else []) + extra)
    out["temps"] = _unique(temps if type(temps) == "list" else [])
    out["jobs"] = ("" if home == "/" else home) + "/.nexus-jobs"
    out["keep"] = _unique([_expand(path, home) for path in (raw_keep if type(raw_keep) == "list" else [])])
    return out
