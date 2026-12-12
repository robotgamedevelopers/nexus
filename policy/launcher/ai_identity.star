"""Decide startup and bus policy from registry data and host observations."""

_MAX_CONTEXT = 256 * 1024
_ALNUM = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"

def _identifier(value, limit, extra):
    chars = _ALNUM + extra
    return (type(value) == "string" and 0 < len(value) and len(value) <= limit and value[0] in _ALNUM and
            all([c in chars for c in value.elems()]))

def registry_command(config, arguments):
    if type(config) != "dict":
        fail("identities.json must be an object")
    command = config.get("nova_config", ["nova-config"])
    if type(command) != "list" or not command or not all([type(v) == "string" and v for v in command]):
        fail("nova_config must be a program and its arguments")
    # These are the names of the registry's own records.
    return [command[0], "friend"] + list(arguments) + ["--json"] + command[1:]

def registry_items(response):
    if (type(response) != "dict" or type(response.get("result")) != "dict" or
        response["result"].get("status") != "ok" or type(response.get("items")) != "list"):
        fail("nova-config could not read the AI registry")
    return response["items"]

def _bus_endpoint(startup):
    address = startup.get("bus_listener", "")
    if address == "":
        return ""
    prefix = "127.0.0.1:"
    if type(address) == "string" and address.startswith(prefix):
        port = address[len(prefix):]
        if (port and len(port) <= 5 and port[0] != "0" and
            all([c in "0123456789" for c in port.elems()]) and int(port) <= 65535):
            return address
    fail("startup.bus_listener must be 127.0.0.1:<port> with port 1 through 65535")

def _native_endpoint(address):
    if not address:
        fail("startup.bus_owner requires startup.bus_listener for that AI")
    return address

def roster(items, include_policy, grants_only):
    rows = []
    names = {}
    for item in items:
        if type(item) != "dict" or type(item.get("kind")) != "string":
            fail("nova-config returned an invalid AI registry item")
        if item["kind"] != "friend":
            continue
        row = item.get("fields")
        if type(row) != "dict" or type(row.get("enabled")) != "bool":
            fail("nova-config returned invalid AI registry fields")
        if not row["enabled"]:
            continue
        name, harness = row.get("name"), row.get("harness")
        if not _identifier(name, 128, "._-") or not _identifier(harness, 128, "._:/-"):
            fail("invalid AI name or harness in the message bus roster")
        if name in names:
            fail("nova-config returned duplicate enabled rows for one AI")
        names[name] = True
        startup = row.get("startup")
        if startup == None:
            startup = {}
        if type(startup) != "dict":
            fail("the AI registry startup field must be an object")
        # A peer's remote listener is not a local grant.
        address = _native_endpoint(_bus_endpoint(startup)) if startup.get("bus_owner") == "nexus-server" else ""
        if grants_only and not address:
            continue
        entry = (name, harness, address)
        if include_policy:
            mode = startup.get("no_sandbox", False)
            if type(mode) != "bool":
                fail("invalid no_sandbox registry setting")
            entry += ("no-sandbox" if mode else "sandbox",)
        rows.append(entry)
    return rows

def check_name(name):
    if not _identifier(name, 64, "._-"):
        fail("invalid AI name")

def select_row(items, name, harness):
    if len(items) != 1 or type(items[0]) != "dict" or items[0].get("kind") != "friend":
        fail("nova-config returned no unique definition for {}".format(name))
    row = items[0].get("fields")
    if type(row) != "dict" or row.get("name") != name or type(row.get("enabled")) != "bool" or not row["enabled"]:
        fail("{} is missing or disabled in nova-config".format(name))
    route, model = row.get("harness"), row.get("model", "")
    if not _identifier(route, 128, "._:/-") or (model != "" and not _identifier(model, 128, "._:/-")):
        fail("invalid harness or model in the nova-config definition for {}".format(name))
    if harness != None and harness != route:
        fail("{} uses the {} harness in nova-config; the configured driver is {}".format(name, route, harness))
    spec = row.get("startup")
    if type(spec) != "dict" or not spec:
        fail("no startup definition for {} in nova-config".format(name))
    if type(spec.get("no_sandbox", False)) != "bool":
        fail("no_sandbox must be boolean")
    home, prefix, files = spec.get("home"), spec.get("prefix"), spec.get("files")
    if type(home) != "string" or not home.startswith("/") or type(prefix) != "string" or not prefix.strip():
        fail("{} needs an absolute home checkout and startup prefix".format(name))
    if type(files) != "list" or not files or len(files) > 32:
        fail("{} needs an ordered list of home files".format(name))
    return row

def checkout(name, real, top):
    if real != top:
        fail("{}'s home must be the root of its checkout".format(name))

def heading(row, real):
    spec = row["startup"]
    home = spec["home"]
    named = "Home checkout: " + real
    if real != home.rstrip("/"):
        named += " (the same folder as {}, a link to it)".format(home)
    definition = {k: row[k] for k in ("name", "harness", "model", "pronouns", "note") if k in row}
    return spec["prefix"], named, definition

def _component(part):
    return part not in ("", ".", "..") and all([c.isalnum() or c in "_.-" for c in part.elems()])

def check_file(filename):
    if type(filename) != "string" or not all([_component(p) for p in filename.split("/")]):
        fail("home files must be relative paths inside the checkout")

def check_entry(name, filename, regular):
    if not regular:
        fail("{}: {} is not a committed regular file".format(name, filename))

def check_size(filename, size):
    if size > _MAX_CONTEXT:
        fail("{} exceeds the startup context limit".format(filename))

def document(name, filename, contents):
    if not contents.strip() or "\x00" in contents:
        fail("{}: {} must contain UTF-8 text".format(name, filename))
    return "# {}\n\n{}".format(filename, contents)

def check_context(name, size):
    if size > _MAX_CONTEXT:
        fail("{}'s startup context exceeds {} bytes".format(name, _MAX_CONTEXT))

def _directory(d):
    if type(d) != "string" or not d.startswith("/") or d == "/":
        return False
    if any([c in d for c in ("\x00", "\r", "\n", "*", "?", "[", "]")]):
        return False
    # POSIX normpath retains exactly two initial slashes.
    tail = d[2:] if d.startswith("//") else d[1:]
    return not tail or all([p not in ("", ".", "..") for p in tail.split("/")])

def _directories(name, spec, key):
    roots = spec.get(key, [])
    if type(roots) != "list" or not all([_directory(d) for d in roots]):
        fail("{}: {} must be a list of absolute directories".format(name, key))
    return roots

def identity(row, revision, digest):
    spec, name = row["startup"], row["name"]
    writable = _directories(name, spec, "writable_dirs")
    readable = _directories(name, spec, "readable_dirs")
    address = _bus_endpoint(spec)
    owner = spec.get("bus_owner", "")
    if owner not in ("", "nexus-server"):
        fail("startup.bus_owner must be nexus-server or omitted")
    if owner:
        _native_endpoint(address)
    # Legacy no_sandbox is metadata only. The server supplies the actual authority.
    return {
        "no_sandbox": spec.get("no_sandbox", False), "ai": name, "harness": row["harness"],
        "model": row.get("model", ""), "home": spec["home"], "repository": spec.get("repository", ""),
        "pronouns": row.get("pronouns", ""), "writable_dirs": writable, "readable_dirs": readable,
        "bus_listener": address, "bus_owner": owner, "github_ssh_alias": spec.get("github_ssh_alias", ""),
        "revision": revision, "files": spec["files"], "sha256": digest,
    }

def home_error(name, home, kind, mac_denied):
    if kind == "PermissionError":
        if mac_denied:
            return ("{}'s home folder ({}) can't be read: macOS hasn't given nexus-server access to that " +
                    "drive or folder. Grant Full Disk Access to nexus-server in System Settings, Privacy & Security, " +
                    "or move {}'s home to a folder nexus-server can read.").format(name, home, name)
        return ("{}'s home folder ({}) can't be read: its permissions keep out the user nexus-server runs as. " +
                "Give that user read access to it, or move {}'s home to a folder that user can read.").format(name, home, name)
    if kind == "FileNotFoundError":
        return ("{}'s home folder ({}) does not exist. Check the drive it is on " +
                "is mounted, or correct {}'s home in nova-config.").format(name, home, name)
    if kind == "NotADirectoryError":
        return "{}'s home ({}) is not a folder. Correct {}'s home in nova-config.".format(name, home, name)
    return "{}'s home folder ({}) can't be read".format(name, home)
