"""Match a configured dashboard to an already serialized main document URL."""

def _without_fragment(url):
    end = url.find("#")
    return url if end < 0 else url[:end]

def dashboard_look_applies(look, configured_url, document_url):
    if len(configured_url) > 2048:
        return False
    for c in configured_url.elems():
        if c <= " " or c >= "\x7f" or c in '"\\<>':
            return False

    separator = configured_url.find("://")
    scheme = configured_url[:separator].lower()
    if separator < 0 or scheme not in ("http", "https"):
        return False

    rest = _without_fragment(configured_url[separator + 3:])
    query_mark = rest.find("?")
    query = rest[query_mark:] if query_mark >= 0 else ""
    location = rest[:query_mark] if query_mark >= 0 else rest
    slash = location.find("/")
    authority = (location[:slash] if slash >= 0 else location).lower()
    path = location[slash:] if slash >= 0 else "/"
    if not authority or "@" in authority:
        return False

    # The last colon in a bracketed IPv6 literal belongs to the host.
    colon = authority.rfind(":")
    has_port = colon >= 0 and "]" not in authority[colon:]
    host = authority[:colon] if has_port else authority
    port = authority[colon + 1:] if has_port else ""
    if not host or (":" in host and not (host.startswith("[") and host.endswith("]"))):
        return False
    origin = scheme + "://" + host
    if port:
        for c in port.elems():
            if c not in "0123456789":
                return False
        port = port.lstrip("0") or "0"
        if len(port) > 5 or int(port) > 65535:
            return False
        if port != ("443" if scheme == "https" else "80"):
            origin += ":" + port
    pin = look.get("origin", "")
    return (not pin or pin == origin) and _without_fragment(document_url) == origin + path + query
