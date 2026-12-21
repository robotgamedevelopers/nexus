load("scripts/views/dashboard_parse.star", "dashboard_problem")

def _admit_dashboard_tabs(dashboards, limit):
    tabs = []
    names = {}
    profile_ids = {}
    for dashboard in dashboards:
        name = dashboard.get("name", "")
        url = dashboard.get("url", "")
        ident = dashboard.get("id", "")
        if dashboard_problem(name, url, ident):
            continue
        profile_id = ident or name
        if name in names or profile_id in profile_ids:
            continue
        names[name] = True
        profile_ids[profile_id] = True
        tabs.append({"name": name, "url": url, "profile_id": profile_id})
        if len(tabs) == limit:
            break
    return tabs

def dashboard_tabs(dashboards):
    return _admit_dashboard_tabs(dashboards, 16)

def board_address(dashboards):
    tabs = _admit_dashboard_tabs(dashboards, 1)
    if not tabs:
        return {"url": "", "profile_id": ""}
    return {"url": tabs[0]["url"], "profile_id": tabs[0]["profile_id"]}

def dashboard_look(profiles, profile_id):
    look = profiles.get(profile_id, {})
    return {
        "style": look.get("style", ""),
        "script": look.get("script", ""),
        "fit_selector": look.get("fit_selector", ""),
        "origin": look.get("origin", ""),
    }

def shipped_dashboard_profiles():
    return {"sprint": {"style": "@sprint", "script": "@sprint", "fit_selector": ".panel.spend"}}
