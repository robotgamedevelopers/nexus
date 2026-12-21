load("scripts/views/dashboard_parse.star", "valid_dashboard_tab")

def read_dashboard_profiles(text):
    profile = decode_dashboard_profile(text)
    if not profile["ok"]:
        return profile
    return validate_dashboard_profiles(profile)

def _valid_dashboard_origin(value):
    if not (value.startswith("http://") or value.startswith("https://")):
        return False
    host = value[value.find("://") + 3:]
    for forbidden in ["/", "?", "#", "@", " ", "\t", "\r", "\n"]:
        if forbidden in host:
            return False
    return bool(host)

def validate_dashboard_profiles(profile):
    entries = profile.get("dashboards", {})
    if type(entries) != "dict":
        return {"ok": False, "error": "dashboards must map tab names to objects"}
    dashboards = {}
    for name, entry in entries.items():
        if not valid_dashboard_tab(name) or type(entry) != "dict":
            return {"ok": False, "error": "dashboards needs a valid tab name and an object for each dashboard"}
        look = {"style": "", "script": "", "fit_selector": "", "origin": ""}
        for key, value in entry.items():
            path = "dashboards." + name + "." + key
            if key not in look or type(value) != "string":
                return {"ok": False, "error": path + " must be style, script, fit_selector or origin (strings)"}
            if key == "origin" and not _valid_dashboard_origin(value):
                return {"ok": False, "error": path + " needs an HTTP(S) origin without a path"}
            look[key] = value
        dashboards[name] = look
    return {"ok": True, "dashboards": dashboards}
