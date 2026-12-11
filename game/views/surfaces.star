"""Game Layer S3 (t-v2-one-surfaces): One named style per surface (card, bubble, menu, pill, chip) instead of per-feature radii."""

SURFACE_NAMES = ["card", "bubble", "menu", "pill", "chip"]

DEFAULT_SURFACES = {
    "card": {
        "radius": 12,
        "padding": 16,
        "fill": "#181C22",
        "outline": "#2A313C",
        "ink": "#E6EDF3",
        "border_width": 1,
    },
    "bubble": {
        "radius": 14,
        "padding": 12,
        "fill": "#1F2630",
        "outline": "#303947",
        "ink": "#F0F6FC",
        "border_width": 1,
    },
    "menu": {
        "radius": 10,
        "padding": 6,
        "fill": "#14181E",
        "outline": "#2E3642",
        "ink": "#E6EDF3",
        "border_width": 1,
    },
    "pill": {
        "radius": 999,
        "padding": 8,
        "fill": "#222933",
        "outline": "#36404F",
        "ink": "#E6EDF3",
        "border_width": 1,
    },
    "chip": {
        "radius": 6,
        "padding": 4,
        "fill": "#202630",
        "outline": "#323B48",
        "ink": "#C9D1D9",
        "border_width": 1,
    },
}

# Every UI component names one canonical surface rather than carrying its own per-feature radius.
COMPONENT_SURFACE_MAP = {
    "message_card": "card",
    "archive_modal": "card",
    "secret_modal": "card",
    "disconnected_card": "card",
    "person_bubble": "bubble",
    "out_of_credits_bubble": "bubble",
    "session_menu": "menu",
    "account_menu": "menu",
    "phone_list": "menu",
    "tab_pill": "pill",
    "overflow_pill": "pill",
    "status_pill": "pill",
    "agent_chip": "chip",
    "badge_chip": "chip",
    "filter_chip": "chip",
}

def _clamp_non_neg(v, fallback):
    if type(v) == "int":
        return v if v >= 0 else 0
    return fallback

def resolve_surface(name, overrides = {}):
    """Resolve one canonical named surface (card, bubble, menu, pill, chip) with optional overrides."""
    if name not in DEFAULT_SURFACES:
        return {"ok": False, "surface": str(name)}
    base = DEFAULT_SURFACES[name]
    ov = overrides.get(name, {}) if overrides else {}
    return {
        "ok": True,
        "surface": name,
        "radius": _clamp_non_neg(ov.get("radius", base["radius"]), base["radius"]),
        "padding": _clamp_non_neg(ov.get("padding", base["padding"]), base["padding"]),
        "fill": str(ov.get("fill", base["fill"])),
        "outline": str(ov.get("outline", base["outline"])),
        "ink": str(ov.get("ink", base["ink"])),
        "border_width": _clamp_non_neg(ov.get("border_width", base["border_width"]), base["border_width"]),
    }

def resolve_component_surface(component, overrides = {}):
    """Resolve the canonical named surface for a component (zero per-feature radii)."""
    sname = COMPONENT_SURFACE_MAP.get(component, "")
    if not sname:
        return {"ok": False, "component": str(component), "surface": ""}
    res = resolve_surface(sname, overrides)
    res["component"] = component
    return res

def list_surfaces(overrides = {}):
    """Return all canonical named surfaces in deterministic order."""
    return [resolve_surface(name, overrides) for name in SURFACE_NAMES]

def test_surfaces_table():
    c = resolve_surface("card")
    if not c["ok"] or c["radius"] != 12 or c["padding"] != 16:
        fail("unexpected card surface")
    p = resolve_component_surface("tab_pill")
    if not p["ok"] or p["surface"] != "pill" or p["radius"] != 999:
        fail("tab_pill must resolve to pill surface")
    ov = resolve_component_surface("archive_modal", {"card": {"radius": 8, "padding": -5}})
    if not ov["ok"] or ov["radius"] != 8 or ov["padding"] != 0:
        fail("surface override or non-negative clamp failed")
    bad = resolve_surface("square_legacy")
    if bad["ok"]:
        fail("unknown surface name must fail closed")
