"""What nexus-server and everything it starts may reach (docs/policy.md, "The process wall").

Glenn, 2026-11-30: "by default it accesses the one work directory where the AIs are under, and tmp dirs and that's
it". The answer is two lists of absolute directories:

  write  the AIs' work directories (config process_wall.work_roots, and each AI's own directory on this machine)
         and the temporary directories
  read   everything in write, the system's read-only roots, this build's own directory, and config
         process_wall.reads

Nothing else in the home directory is in either: not Music, Pictures, Documents, Desktop, Downloads or Library.
Each harness's own state (sign-in) is in `harness`, given to that harness's process only, never to a command an AI
runs. The server drops any path that is the root, the home directory or above it, or holds a colon, whatever this
returns (src/policy/host.cpp wallFloor).
"""

# Read-only system roots a program needs to run: an allow-list, never /System, /Library or /Applications whole
# (/System/Volumes/Data is every home directory by firmlink; /Library holds the TCC database; an owner's report,
# 2026-11-30: an AI's find / put up macOS's Apple Music prompt). The same list as tools/sandbox darwinRoots, the Claude
# driver's kSystemReads and MCSystemRoots in models/MCProcessWall.tla (tests/policy/wall.cpp).
SYSTEM_READS = [
    "/usr",
    "/bin",
    "/sbin",
    "/opt/homebrew",
    "/opt/local",
    "/System/Library",
    "/System/Cryptexes",
    "/System/Volumes/Preboot/Cryptexes",
    "/System/iOSSupport",
    "/System/DriverKit",
    "/Library/Developer",
    "/Library/Frameworks",
    "/Library/Apple",
    "/Library/Java",
    "/Library/Preferences/com.apple.dt.Xcode.plist",
    "/private/etc",
    "/private/var/select",
    "/private/var/db/timezone",
    "/dev",
    # xcrun metal: the Metal Toolchain is a cryptex cryptexd mounts here (com.apple.MobileAsset.MetalToolchain-*)
    "/private/var/run/com.apple.security.cryptexd/mnt",
]

def _expand(path, home):
    if path == "~":
        return home
    if path.startswith("~/"):
        return home + path[1:]
    return path

def _unique(paths):
    seen = {}
    out = []
    for path in paths:
        if path and path not in seen:
            seen[path] = True
            out.append(path)
    return out

def process_wall(context, config):
    """context: home, ai_dirs, temp, install, harness_state. config: process_wall.{work_roots, reads}."""
    settings = config.get("process_wall", {})
    home = context["home"]
    work = [_expand(root, home) for root in settings.get("work_roots", ["~/NexusWorkspaces"])]
    write = _unique(work + context.get("ai_dirs", []) + context.get("temp", []))
    extra = [_expand(path, home) for path in settings.get("reads", [])]
    read = _unique(SYSTEM_READS + context.get("install", []) + extra + write)
    return {"read": read, "write": write, "harness": _unique(context.get("harness_state", []))}
