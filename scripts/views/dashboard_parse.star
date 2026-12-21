# ViewsHost passes Unicode strings. The server bounds names and URLs in UTF-8 bytes.
def _dashboard_bytes(value):
    size = 0
    for c in value.elems():
        size += 1 if c <= "\x7f" else 2 if c <= "߿" else 3 if c < "𐀀" else 4
    return size

def valid_dashboard_tab(name):
    if type(name) != "string" or not name or len(name) > 64:
        return False
    return _dashboard_bytes(name) <= 64 and not any([c < " " or c == "\x7f" for c in name.elems()])

def dashboard_problem(name, url, id):
    allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-"
    if len(id) > 64 or any([c not in allowed for c in id.elems()]):
        return "a dashboard id has at most 64 ASCII letters, digits, dots, underscores or hyphens"
    if not name or len(name) > 64 or _dashboard_bytes(name) > 64:
        return "a dashboard's name is 1 to 64 bytes"
    for c in name.elems():
        if c < " " or c == "\x7f":
            return 'the dashboard name "' + name + '" holds a control character'
    address = "the dashboard " + name + "'s address"
    if url.startswith("http://"):
        rest = url[7:]
    elif url.startswith("https://"):
        rest = url[8:]
    else:
        return address + " " + url + " is not http:// or https://"
    if not rest or rest[0] in "/:":
        return address + " " + url + " has no host"
    if len(url) > 2048 or _dashboard_bytes(url) > 2048:
        return address + " is longer than 2048 bytes"
    for c in url.elems():
        if c <= " " or c >= "\x7f":
            return address + " holds a space, a control character or a non-ASCII byte"
    return ""

def _dashboard_field(value):
    # Split only the prefix, retaining spacing inside the label.
    end = value.replace("\t", " ").find(" ")
    if end < 0:
        return value, None
    return value[:end], value[end:].lstrip(" \t")

def parse_dashboard_lines(path, lines):
    dashboards = []
    errors = []
    names = {}
    profiles = {}
    for i, value in enumerate(lines):
        where = path + " line " + str(i + 1) + ": "
        id = ""
        if value.startswith("id="):
            prefix, value = _dashboard_field(value)
            id = prefix[3:]
            if not id or value == None:
                errors.append(where + "dashboard id=<id> needs a non-empty id, an address and a tab name")
                continue
        url, name = _dashboard_field(value)
        if not name:
            errors.append(where + "a dashboard is `dashboard <url> <name>`: optionally put id=<id> before the address")
            continue
        problem = dashboard_problem(name, url, id)
        profile = id or name
        if problem:
            errors.append(where + problem)
        elif name in names:
            errors.append(where + 'the dashboard name "' + name + '" is given twice; give each tab its own')
        elif profile in profiles:
            errors.append(where + "the dashboard id " + profile + " is given twice; give each tab its own")
        elif len(dashboards) == 16:
            errors.append(where + "more than 16 dashboards")
        else:
            names[name] = True
            profiles[profile] = True
            dashboards.append({"name": name, "url": url, "id": id, "profile_id": profile})
    return {"dashboards": dashboards, "errors": errors}
