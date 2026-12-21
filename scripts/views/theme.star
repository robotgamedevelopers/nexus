"""Game Layer S3: Design Tokens, Dark/High-Contrast Palettes, and nexus_ui Live Overlay Validator."""

FIXED_CHROME = {
    "tab_style": {
        "fill": "#000000",
        "height": 52,
        "tab_height": 42,
        "ink": "#999999",
        "opacity": 1.0,
        "reserve_width": True,
        "selected_fill": "#86c5ff",
        "selected_ink": "#ffffff",
        "selected_opacity": 0.5,
        "selected_radius": 8,
        "selected_weight": 700,
        "weight": 400,
        "gap": 8,
        "leading": 22.4,
        "divider": "#686868",
    },
    "strip_border_height": 1,
    "tab_divider_height": 2,
    "overlay_opacity": 1,
    "overlay_hotkey": {"code": "Backquote", "modifiers": "Command"},
    "scanner_share_percent": 66.666667,
    "knight_rider_max_width_fraction": 2.0 / 3.0,
    "hide_mode": {"enabled": True, "kinds": ["tool", "bus"], "notice_fragments": [], "peer_talk": "show"},
}

SPACING = {
    "xs": 4,
    "sm": 8,
    "md": 14,
    "lg": 22.4,
    "xl": 28,
    "tablet_edge": 20,
    "column_inset": 16.8,
}

RADII = {
    "pip": 3.36,
    "code": 7,
    "tab": 8,
    "card": 12,
    "modal": 20,
}

TYPOGRAPHY = {
    "body_size": 28,
    "label_size": 24,
    "meta_size": 21,
    "terminal_size": 21,
    "line_pitch": 39.76,
    "entry_gap": 44.8,
    "zoom_step": 0.1,
    "zoom_min": 0.5,
    "zoom_max": 2.0,
}

PALETTES = {
    "dark": {
        "bg0": "#0c0f13",
        "bg1": "#000000",
        "bg2": "#303030",
        "bg3": "#1b1f26",
        "bg4": "#282a2e",
        "bgViewport": "#0c0f13",
        "line1": "#282a2e",
        "line2": "#373737",
        "line3": "#686868",
        "text1": "#f3f3f3",
        "text2": "#e0e4ea",
        "text3": "#9e9e9e",
        "text4": "#8c8c8c",
        "textInverse": "#0c0f13",
        "textSelection": "#264f78",
        "accent": "#86c5ff",
        "accentWeak": "#1f3a52",
        "accentText": "#0c0f13",
        "accentHover": "#9dd0ff",
        "accentPress": "#6eb6f8",
        "success": "#4ade80",
        "warning": "#f59e0b",
        "danger": "#ea3d38",
        "creditsFill": "#831a18",
        "creditsOutline": "#ea3d38",
        "switchFill": "#1479b0",
        "switchOutline": "#5cb4ef",
        "switchInk": "#ffffff",
        "hudFill": "#1b1f26",
        "hudBorder": "#373737",
        "axisX": "#f3f3f3",
        "axisY": "#86c5ff",
        "axisZ": "#9e9e9e",
        "axisW": "#86c5ff",
        "cursorPulseDim": "oklch(0.66 0.10 235)",
        "cursorPulseBright": "oklch(0.86 0.10 235)",
        "cursorRed": "oklch(0.62 0.21 27)",
        "cursorIdle": "oklch(0.50 0.15 262)",
    },
    "high_contrast": {
        "bg0": "#000000",
        "bg1": "#000000",
        "bg2": "#1c1c1c",
        "bg3": "#262626",
        "bg4": "#383838",
        "bgViewport": "#000000",
        "line1": "#707070",
        "line2": "#a0a0a0",
        "line3": "#d4d4d4",
        "text1": "#ffffff",
        "text2": "#ffffff",
        "text3": "#e5e5e5",
        "text4": "#cccccc",
        "textInverse": "#000000",
        "textSelection": "#1d5fa7",
        "accent": "#7cc4ff",
        "accentWeak": "#15406b",
        "accentText": "#000000",
        "accentHover": "#a8d8ff",
        "accentPress": "#58b0ff",
        "success": "#5cf294",
        "warning": "#ffbe3b",
        "danger": "#ff6b66",
        "creditsFill": "#a81c19",
        "creditsOutline": "#ff6b66",
        "switchFill": "#168fd1",
        "switchOutline": "#5cb4ef",
        "switchInk": "#ffffff",
        "hudFill": "#0d0d0d",
        "hudBorder": "#a0a0a0",
        "axisX": "#ffffff",
        "axisY": "#7cc4ff",
        "axisZ": "#e5e5e5",
        "axisW": "#a8d8ff",
        "cursorPulseDim": "oklch(0.72 0.12 235)",
        "cursorPulseBright": "oklch(0.92 0.12 235)",
        "cursorRed": "oklch(0.68 0.22 27)",
        "cursorIdle": "oklch(0.60 0.15 262)",
    },
}

# Keep the shared rules in v1 order so parent refusals name the same setting.
LOCKED_KEYS = {
    "dashboards": "dashboard scripts and styles belong to the trusted client profile (docs/ui-configuration.md)",
    "overlay_hotkey": "the hotkey is Command-backtick (AGENTS.md, \"Launch and the overlay\")",
    "ui_flags.overlay_accessory": "nexus runs as an Accessory app with no Dock icon (AGENTS.md, \"Launch and the overlay\")",
    "ui_keys.dismiss": "Escape backs out one context and hides the overlay (AGENTS.md, \"Launch and the overlay\")",
    "ui_keys.submit": "Enter holds the message, and an empty Enter releases (AGENTS.md, \"AI tabs\")",
    "ui_keys.queue": "Command-Enter sends the held messages with the draft (AGENTS.md, \"AI tabs\")",
    "hold_on_enter": "Enter holds the message in its AI tab (AGENTS.md, \"AI tabs\")",
    "model_effort_keys": "Command-M and Command-E open the model and effort pickers (AGENTS.md, \"AI tabs\")",
    "hide_mode_keys": "Command-H toggles hide mode (AGENTS.md, \"AI tabs\")",
    "tab_groups": "the strip holds the sprint tab, then the AIs, then the terminals (AGENTS.md, \"Tabs\")",
    "tab_reorder": "Command-Shift-PageUp and PageDown reorder a tab within its group (AGENTS.md, \"Tabs\")",
    "reorder_tabs": "click-drag reorders a tab within its group (AGENTS.md, \"Tabs\")",
    "ui_style.zoom_step": "the text scale moves in steps of 0.1 (AGENTS.md, \"Tabs\")",
    "ui_style.zoom_min": "the text scale goes from 0.5 upward (AGENTS.md, \"Tabs\")",
    "ui_scroll": "scrolling is like Safari on macOS, with the owner's tuning (AGENTS.md, \"Scrolling\")",
    # Additional v2 rules.
    "rescue_chord": "rescue chord cannot be rebound",
    "ui_keys.rescue": "rescue chord cannot be rebound",
    "window_keys.rescue": "rescue chord cannot be rebound",
    "client_lock": "client_lock cannot be disabled or bypassed",
    "client_lock.enabled": "client_lock cannot be disabled",
    "ui_flags.protect_overlay_focus": "overlay focus protection is locked",
    "ui_flags.show_security_banner": "security banners cannot be hidden",
    "ui_flags.show_permission_banner": "permission banners cannot be hidden",
    "ui_flags.hide_security_banners": "security banners cannot be hidden",
    "ui_style.scanner_share_percent": "R246: knight_rider max width share is locked at 2/3 (66.666667%)",
    "ui_style.knight_rider_max_width_fraction": "R246: knight_rider max_width_fraction is locked at 2/3",
}

ALLOWED_ROOT_KEYS = [
    "theme_mode", "tab_style", "ui_colors", "ui_palette", "ui_style", "ui_flags",
    "ui_fonts", "ui_keys", "window_keys", "tab_labels", "overlay_opacity",
    "lock_idle_minutes", "client_lock", "rescue_chord", "overlay_hotkey",
    "hold_on_enter", "model_effort_keys", "hide_mode_keys", "tab_groups",
    "tab_reorder", "reorder_tabs", "ui_scroll", "transcript_style", "dashboards",
]

_HEX_DIGITS = "0123456789abcdefABCDEF"

def is_hex_color(v):
    if type(v) != "string" or not (len(v) == 7 or len(v) == 9) or v[0] != "#":
        return False
    for i in range(1, len(v)):
        if v[i] not in _HEX_DIGITS:
            return False
    return True

def _hex_byte(s, off):
    hi = _HEX_DIGITS.find(s[off].lower())
    lo = _HEX_DIGITS.find(s[off + 1].lower())
    return hi * 16 + lo

def _rel_luminance(hex_color):
    vals = []
    for off in [1, 3, 5]:
        x = float(_hex_byte(hex_color, off)) / 255.0
        lin = (x / 12.92) if x <= 0.04045 else (x * x * (0.28 + 0.72 * x))
        vals.append(lin)
    return 0.2126 * vals[0] + 0.7152 * vals[1] + 0.0722 * vals[2]

def contrast_ratio(c1, c2):
    l1 = _rel_luminance(c1)
    l2 = _rel_luminance(c2)
    hi = l1 if l1 >= l2 else l2
    lo = l2 if l1 >= l2 else l1
    return (hi + 0.05) / (lo + 0.05)

def check_locked(key):
    for lp, why in LOCKED_KEYS.items():
        if key == lp or key.startswith(lp + ".") or lp.startswith(key + "."):
            return {"ok": False, "error": "locked setting '{}': {}".format(key, why)}
    return {"ok": True}

def _is_num(v):
    return type(v) in ["int", "float"]

def _merge_dict(base, overlay):
    out = dict(base)
    for k, v in overlay.items():
        if k in out and type(out[k]) == "dict" and type(v) == "dict":
            out[k] = _merge_dict(out[k], v)
        else:
            out[k] = v
    return out

# The named surfaces seed the kit. Explicit palette entries replace them last,
# including the alpha byte. Keep ui_palette itself sparse for nexus_ui show.
_PALETTE_SLOTS = [
    "accent", "accentWeak", "textSelection", "accentText", "accentHover", "accentPress",
    "success", "warning", "danger", "bg0", "bg1", "bg2", "bg3", "bg4", "bgViewport",
    "line1", "line2", "line3", "text1", "text2", "text3", "text4", "textInverse",
    "hudFill", "hudBorder", "axisX", "axisY", "axisZ", "axisW",
]

_COLOR_SLOTS = {
    "background": "bg0",
    "control_hover": "bg2",
    "control_divider": "line2",
    "control_ink": "text1",
    "control_muted_ink": "text3",
    "control_faint_ink": "text4",
    "credits_fill": "creditsFill",
    "credits_outline": "creditsOutline",
    "switch_fill": "switchFill",
    "switch_outline": "switchOutline",
    "switch_ink": "switchInk",
}

def _named_colors(pal):
    colors = {
        "output_border": pal["line1"],
        "clock_ink": pal["text1"],
        "image_copy_flash": "#ffffff",
        "connecting_ink": "#ffffff",
        "find_match": "#5c4a12",
        "find_current": "#c77a1a",
        "credits_ink": "#ffffff",
        "table_highlight_ink": pal["textInverse"],
    }
    for name, slot in _COLOR_SLOTS.items():
        colors[name] = pal[slot]
    return colors

_UI_FLAGS = [
    "image_quote", "image_copy", "image_copy_rich", "overlay_blur", "overlay_accessory",
    "protect_overlay_focus", "dashboard_background_updates", "opaque_history_backdrop",
    "mobile_top_dialogs", "mobile_tap_ends_editing", "mobile_full_width_replies",
    "foreground_priority", "notch_aware", "performance_recording", "notifications",
    "mac_mode", "notification_sound", "notification_when_active", "session_menu_wrap_sessions",
    "session_menu_follows_tab_step", "archive_clean_session_without_asking", "session_menu_repeats",
    "prompt_history", "prompt_history_repeat", "paste_as_quote", "paste_link_plain", "selector_wrap",
]

def _validate_ui_flags(flags):
    if type(flags) != "dict":
        return "ui_flags must be an object"
    for name, value in flags.items():
        if name == "hide_on_blur":
            continue  # Retired setting accepted for older configurations.
        if name not in _UI_FLAGS:
            return "ui_flags." + str(name) + " is no setting the window knows"
        if type(value) != "bool":
            return "ui_flags." + name + " has a value the window cannot take"
    return ""

def _validate_merged(merged):
    mode = merged["theme_mode"]
    for key in ["tab_style", "ui_palette", "ui_colors", "transcript_style"]:
        if type(merged[key]) != "dict":
            return {"ok": False, "error": key + " must be an object"}
    ts = merged["tab_style"]
    h = ts.get("height", 52)
    th = ts.get("tab_height", 42)
    if not _is_num(h) or h < 12 or h > 256:
        return {"ok": False, "error": "tab_style.height out of range [12, 256]"}
    if not _is_num(th) or th < 10 or th > 256 or th > h:
        return {"ok": False, "error": "tab_style.tab_height out of range [10, height]"}
    for opk in ["opacity", "selected_opacity"]:
        ov = ts.get(opk, 1.0)
        if not _is_num(ov) or ov < 0 or ov > 1:
            return {"ok": False, "error": "tab_style." + opk + " out of range [0, 1]"}
    oo = merged["overlay_opacity"]
    if not _is_num(oo) or oo < 0 or oo > 1:
        return {"ok": False, "error": "overlay_opacity must be a number from 0 to 1"}
    lock_mins = merged.get("lock_idle_minutes", None)
    if lock_mins != None and (type(lock_mins) != "int" or lock_mins < 1 or lock_mins > 1440):
        return {"ok": False, "error": "lock_idle_minutes must be null or integer [1, 1440]"}
    pal = dict(PALETTES[mode])
    for field in ["fill", "ink", "selected_fill", "selected_ink", "divider"]:
        if not is_hex_color(ts[field]) or len(ts[field]) != 7:
            return {"ok": False, "error": "tab_style." + field + " must be #RRGGBB"}
    pal["bg1"] = ts["fill"]
    colors = merged["ui_colors"]
    known_colors = _named_colors(pal)
    for ck, cv in colors.items():
        if ck not in known_colors:
            return {"ok": False, "error": "ui_colors." + ck + " is no setting the window knows"}
        if not is_hex_color(cv) or len(cv) != 7:
            return {"ok": False, "error": "ui_colors." + ck + " has a value the window cannot take"}
        if ck in _COLOR_SLOTS:
            pal[_COLOR_SLOTS[ck]] = cv
    palette_overrides = merged["ui_palette"]
    for pk, pv in palette_overrides.items():
        if pk not in _PALETTE_SLOTS or not is_hex_color(pv):
            return {"ok": False, "error": "invalid ui_palette entry: " + str(pk)}
        pal[pk] = pv
    bg = colors["background"]
    fg = colors["control_ink"]
    palette_bg = palette_overrides.get("bg0", bg)
    palette_fg = palette_overrides.get("text1", fg)
    min_ratio = 7.0 if mode == "high_contrast" else 4.5
    if contrast_ratio(fg, bg) < min_ratio or contrast_ratio(palette_fg, palette_bg) < min_ratio:
        return {"ok": False, "error": "contrast ratio below minimum " + str(min_ratio)}
    transcript = merged["transcript_style"]
    if transcript.get("scanner_motion", "ease") not in ["ease", "linear"]:
        return {"ok": False, "error": 'transcript_style.scanner_motion must be "ease" or "linear"'}
    hm = transcript.get("hide_mode", {})
    if type(hm) != "dict":
        return {"ok": False, "error": "transcript_style.hide_mode must be an object"}
    if hm.get("peer_talk", "show") not in ["show", "fold"]:
        return {"ok": False, "error": "transcript_style.hide_mode.peer_talk must be show or fold"}
    kinds = hm.get("kinds", [])
    if type(kinds) != "list":
        return {"ok": False, "error": "transcript_style.hide_mode.kinds must be an array"}
    for k in kinds:
        if k not in ["tool", "bus", "notice"]:
            return {"ok": False, "error": "transcript_style.hide_mode.kinds cannot hide " + str(k)}
    return {"ok": True, "palette": pal}

def resolve_theme(layer = {}, palette_name = "dark"):
    if type(layer) != "dict":
        return {"ok": False, "error": "layer must be a dict"}
    if "dashboards" in layer:
        return {"ok": False, "error": "dashboards is locked to the client profile"}
    for root in layer:
        if root not in ALLOWED_ROOT_KEYS:
            return {"ok": False, "error": "unknown root key: " + str(root)}
    eff_mode = layer.get("theme_mode", palette_name)
    if type(eff_mode) != "string" or eff_mode not in PALETTES:
        return {"ok": False, "error": "theme_mode must be dark or high_contrast"}
    pal_def = PALETTES[eff_mode]
    base = {
        "theme_mode": eff_mode,
        "tab_style": dict(FIXED_CHROME["tab_style"]),
        "strip_border_height": FIXED_CHROME["strip_border_height"],
        "tab_divider_height": FIXED_CHROME["tab_divider_height"],
        "overlay_opacity": FIXED_CHROME["overlay_opacity"],
        "overlay_hotkey": dict(FIXED_CHROME["overlay_hotkey"]),
        "scanner_share_percent": FIXED_CHROME["scanner_share_percent"],
        "knight_rider_max_width_fraction": FIXED_CHROME["knight_rider_max_width_fraction"],
        "transcript_style": {"hide_mode": dict(FIXED_CHROME["hide_mode"])},
        "ui_palette": {},
        "ui_colors": _named_colors(pal_def),
        "spacing": dict(SPACING),
        "radii": dict(RADII),
        "typography": dict(TYPOGRAPHY),
    }
    merged = _merge_dict(base, layer)
    error = _validate_ui_flags(merged.get("ui_flags", {})) or _validate_ui_style(merged.get("ui_style", {}))
    if error:
        return {"ok": False, "error": error}
    v = _validate_merged(merged)
    if not v["ok"]:
        return v
    merged["palette"] = v["palette"]
    return {"ok": True, "theme": merged}

def _split_key(key):
    if type(key) != "string" or not key:
        return {"ok": False, "error": "key must be a non-empty string"}
    parts = key.split(".")
    if len(parts) > 8:
        return {"ok": False, "error": "key depth > 8"}
    for p in parts:
        if not p:
            return {"ok": False, "error": "empty path component in " + key}
    if parts[0] not in ALLOWED_ROOT_KEYS:
        return {"ok": False, "error": "unknown root key: " + parts[0]}
    return {"ok": True, "parts": parts}

def _get_path(obj, parts):
    cur = obj
    for p in parts:
        if type(cur) != "dict" or p not in cur:
            return {"found": False, "value": None}
        cur = cur[p]
    return {"found": True, "value": cur}

def _set_path(obj, parts, val):
    root = dict(obj)
    trail = [root]
    cur = root
    for i in range(len(parts) - 1):
        p = parts[i]
        nxt = dict(cur[p]) if (p in cur and type(cur[p]) == "dict") else {}
        cur[p] = nxt
        trail.append(nxt)
        cur = nxt
    cur[parts[-1]] = val
    for i in range(len(parts) - 2, -1, -1):
        trail[i][parts[i]] = trail[i + 1]
    return trail[0]

def _unset_path(obj, parts):
    if not _get_path(obj, parts)["found"]:
        return dict(obj)
    root = dict(obj)
    trail = [root]
    cur = root
    for i in range(len(parts) - 1):
        nxt = dict(cur[parts[i]])
        cur[parts[i]] = nxt
        trail.append(nxt)
        cur = nxt
    cur.pop(parts[-1])
    for i in range(len(parts) - 2, -1, -1):
        if len(trail[i + 1]) == 0:
            trail[i].pop(parts[i])
        else:
            trail[i][parts[i]] = trail[i + 1]
    return trail[0]

def apply_layer_op(layer, history, op, key = "", value = None, actor = "ai", reason = "", now_ms = 0):
    hist = list(history)
    if op == "show":
        return {"ok": True, "layer": dict(layer), "history": hist}
    if op == "history":
        return {"ok": True, "layer": dict(layer), "history": hist}
    if op == "undo":
        if not hist:
            return {"ok": False, "error": "ui-layer history is empty"}
        last = hist[-1]
        sp = _split_key(last.get("key", ""))
        if not sp["ok"]:
            return sp
        lk = check_locked(last["key"])
        if not lk["ok"]:
            return lk
        next_layer = _set_path(layer, last["key"].split("."), last["old_value"]) if last["had_old"] else _unset_path(layer, last["key"].split("."))
        rt = resolve_theme(next_layer)
        if not rt["ok"]:
            return rt
        return {"ok": True, "layer": next_layer, "history": hist[:-1], "reverted": last, "theme": rt["theme"]}

    sp = _split_key(key)
    if not sp["ok"]:
        return sp
    lk = check_locked(key)
    if not lk["ok"]:
        return lk
    parts = sp["parts"]
    prev = _get_path(layer, parts)
    if op == "set":
        next_layer = _set_path(layer, parts, value)
        rt = resolve_theme(next_layer)
        if not rt["ok"]:
            return rt
        entry = {"ts_ms": now_ms, "actor": actor, "op": "set", "key": key, "had_old": prev["found"], "old_value": prev["value"], "new_value": value, "reason": reason}
        return {"ok": True, "layer": next_layer, "history": hist + [entry], "theme": rt["theme"]}
    if op == "unset":
        next_layer = _unset_path(layer, parts)
        rt = resolve_theme(next_layer)
        if not rt["ok"]:
            return rt
        entry = {"ts_ms": now_ms, "actor": actor, "op": "unset", "key": key, "had_old": prev["found"], "old_value": prev["value"], "new_value": None, "reason": reason}
        return {"ok": True, "layer": next_layer, "history": hist + [entry], "theme": rt["theme"]}
    return {"ok": False, "error": "unknown nexus_ui op: " + str(op)}

def test_live_ui_refusals_name_the_setting():
    layer = {"tab_style": {"selected_opacity": 0.75}}
    history = []
    for key, value in [
        ("ui_flags.mac_mode", "yes"),
        ("ui_style.no_such_size", 3),
        ("transcript_style.scanner_motion", "wobbly"),
    ]:
        result = apply_layer_op(layer, history, "set", key, value)
        error = result.get("error", "")
        if result["ok"] or key not in error or "key chord, tab_style, prompt_style" in error:
            fail("expected a specific refusal for " + key + ", got " + str(result))
        if layer != {"tab_style": {"selected_opacity": 0.75}} or history:
            fail("refusal changed the layer or history for " + key)

def test_theme_tokens_and_locked_refusals():
    rt = resolve_theme()
    if not rt["ok"]:
        fail("default dark theme invalid: " + rt["error"])
    ts = rt["theme"]["tab_style"]
    if ts["height"] != 52 or ts["tab_height"] != 42:
        fail("expected tab_style 52 / 42")
    if rt["theme"]["transcript_style"]["hide_mode"]["peer_talk"] != "show" or rt["theme"]["scanner_share_percent"] != 66.666667:
        fail("expected v1.0.42 peer_talk=show and R246 scanner_share_percent=66.666667")
    hc = resolve_theme({}, "high_contrast")
    if not hc["ok"] or hc["theme"]["palette"]["text1"] != "#ffffff":
        fail("high contrast palette invalid")
    if not resolve_theme({"overlay_opacity": 0})["ok"]:
        fail("zero overlay opacity should be accepted")
    for layer, error in [
        ({"theme_mode": []}, "theme_mode must be dark or high_contrast"),
        ({"tab_style": False}, "tab_style must be an object"),
        ({"ui_colors": None}, "ui_colors must be an object"),
        ({"ui_palette": []}, "ui_palette must be an object"),
        ({"transcript_style": {"hide_mode": 4}}, "transcript_style.hide_mode must be an object"),
        ({"transcript_style": {"hide_mode": {"kinds": "tool"}}}, "transcript_style.hide_mode.kinds must be an array"),
    ]:
        bad = resolve_theme(layer)
        if bad["ok"] or bad["error"] != error:
            fail("expected refusal for " + str(layer))

    named = resolve_theme({"ui_colors": {"control_hover": "#111222"}, "tab_style": {"fill": "#010203"}})
    if not named["ok"] or named["theme"]["palette"]["bg2"] != "#111222" or named["theme"]["palette"]["bg1"] != "#010203":
        fail("named surfaces must seed the effective palette")
    if named["theme"]["ui_palette"] != {}:
        fail("derived colors must not become personal overrides")
    for bad in [
        {"unknown": {}},
        {"ui_palette": {"cursorRed": "#ff0000"}},
        {"ui_colors": {"no_such_ink": "#112233"}},
        {"ui_colors": {"control_hover": "#11223300"}},
        {"tab_style": {"fill": "bad"}},
    ]:
        if resolve_theme(bad)["ok"]:
            fail("invalid surface color accepted: " + str(bad))
    for key, value in [("unknown", True), ("overlay_opacity", 2)]:
        old = {"key": key, "old_value": value, "had_old": True}
        if apply_layer_op({}, [old], "undo")["ok"]:
            fail("undo restored invalid setting " + key)

    # Valid live overlay set -> undo roundtrip
    r1 = apply_layer_op({}, [], "set", "tab_style.selected_opacity", 0.75, "emma", "brighter pill", 100)
    if not r1["ok"] or r1["layer"]["tab_style"]["selected_opacity"] != 0.75:
        fail("valid set should succeed")
    r2 = apply_layer_op(r1["layer"], r1["history"], "undo", "", None, "emma", "revert", 200)
    if not r2["ok"] or len(r2["layer"]) != 0:
        fail("undo should cleanly empty layer")

    # Locked refusals
    locked_cases = [
        ("overlay_hotkey", {"code": "Space", "modifiers": "Command"}),
        ("rescue_chord", "Control+Q"),
        ("client_lock", False),
        ("client_lock.enabled", False),
        ("dashboards.X.script", ""),
        ("lock_idle_minutes", 0),
        ("ui_flags.show_security_banner", False),
        ("ui_flags.show_permission_banner", False),
        ("ui_flags.hide_security_banners", True),
        ("ui_keys.dismiss", "Control+G"),
        ("tab_groups", ["terminals", "ais"]),
        ("tab_style.height", 500),
        ("tab_style.tab_height", 80),
        ("ui_colors.control_ink", "#111418"),
        ("ui_palette.bg0", "#ffffff"),
        ("ui_palette.text1", "#111418"),
        ("ui_palette.text1", "not-hex"),
        ("ui_style.scanner_share_percent", 100),
        ("ui_style.knight_rider_max_width_fraction", 1.0),
    ]
    for k, v in locked_cases:
        bad = apply_layer_op({}, [], "set", k, v, "emma", "bad")
        if bad["ok"]:
            fail("expected refusal for " + k + "=" + str(v))

# policy/rules/config.json ui_style keys with v1 readSurface bounds.
_UI_STYLE_RANGES = {
    "account_anchor_extra_height": (0, 4096),
    "account_chevron_scale": (0, 4096),
    "account_row_extra_height": (0, 4096),
    "action_width": (1, 100),
    "attachment_stamp_size": (0, 4096),
    "attachment_stamp_stack": (0, 4096),
    "body_size": (1, 4096),
    "bold_weight": (0, 4096),
    "bubble_max_percent": (1, 100),
    "bubble_padding_x": (0, 4096),
    "bubble_padding_y": (0, 4096),
    "caret_floor": (0, 1),
    "clock_margin_left": (0, 4096),
    "clock_margin_right": (0, 4096),
    "clock_offset_y": (0, 4096),
    "clock_size": (0, 4096),
    "code_line_height": (0, 4096),
    "column_inset": (0, 4096),
    "connecting_text_size": (0, 4096),
    "credits_outline_width": (0, 16),
    "cursor_busy_bright_chroma": (0, 4096),
    "cursor_busy_bright_hue": (0, 4096),
    "cursor_busy_bright_lightness": (0, 4096),
    "cursor_busy_dim_chroma": (0, 4096),
    "cursor_busy_dim_hue": (0, 4096),
    "cursor_busy_dim_lightness": (0, 4096),
    "cursor_down_chroma": (0, 4096),
    "cursor_down_hue": (0, 4096),
    "cursor_down_lightness": (0, 4096),
    "cursor_gap": (0, 4096),
    "cursor_glow_radius": (0, 64),
    "cursor_glow_strength": (0, 1),
    "cursor_idle_chroma": (0, 4096),
    "cursor_idle_hue": (0, 4096),
    "cursor_idle_lightness": (0, 4096),
    "cursor_lost_chroma": (0, 4096),
    "cursor_lost_hue": (0, 4096),
    "cursor_lost_lightness": (0, 4096),
    "cursor_working_chroma": (0, 4096),
    "cursor_working_hue": (0, 4096),
    "cursor_working_lightness": (0, 4096),
    "dashboard_retry_seconds": (1, 4096),
    "default_zoom_desktop": (0, 4096),
    "default_zoom_mobile": (0, 4096),
    "dialog_inset": (0, 4096),
    "dialog_margin": (0, 4096),
    "dialog_width": (0, 4096),
    "display_line_height": (0, 4096),
    "entry_gap": (0, 4096),
    "focused_outline_inset": (0, 4096),
    "focused_outline_width": (0, 4096),
    "footer_padding": (0, 4096),
    "glyph_birth_spacing": (0, 4096),
    "heading_scale": (0, 4096),
    "heading_weight": (0, 4096),
    "highlight_hdr_flash": (0, 4096),
    "highlight_hdr_floor": (0, 4096),
    "highlight_hdr_pulse": (0, 4096),
    "highlight_sdr_flash": (0, 4096),
    "highlight_sdr_pulse": (0, 4096),
    "image_copy_flash_ms": (0, 4096),
    "image_copy_flash_opacity": (0, 4096),
    "image_long_press_ms": (0, 4096),
    "insertion_caret_min_width": (0, 4096),
    "insertion_caret_width": (0, 4096),
    "label_size": (0, 4096),
    "letter_spacing": (0, 4096),
    "line_pitch": (1, 4096),
    "list_column_em": (0, 4096),
    "meta_line_height": (0, 4096),
    "meta_size": (0, 4096),
    "normal_weight": (0, 4096),
    "notch_margin": (0, 4096),
    "notch_min_lane_width": (0, 4096),
    "notification_interval_seconds": (0, 4096),
    "output_border_width": (0, 4096),
    "overlay_hide_seconds": (0, 1),
    "overlay_scale_from": (0.5, 1),
    "overlay_show_seconds": (0, 1),
    "pending_dash_gap": (0, 4096),
    "pending_dash_length": (0, 4096),
    "person_bubble_max_percent": (1, 100),
    "phone_back_edge": (0, 4096),
    "phone_back_size": (0, 4096),
    "phone_bar_top": (0, 4096),
    "phone_menu_gap": (0, 4096),
    "phone_menu_row_height": (0, 4096),
    "phone_menu_side": (0, 4096),
    "phone_menu_vertical": (0, 4096),
    "phone_talk_bottom": (0, 4096),
    "prompt_border_width": (0, 4096),
    "prompt_markup_opacity": (0, 1),
    "quote_line_pitch": (0, 4096),
    "scanner_core": (0, 1),
    "scanner_decay_seconds": (0, 3),
    "scanner_dim_gain": (0, 4096),
    "scanner_glow_radius": (0, 64),
    "scanner_glow_strength": (0, 1),
    "scanner_share_percent": (1, 100),
    "scanner_spread": (0.01, 4096),
    "scroll_page_fraction": (0, 4096),
    "selection_opacity": (0, 1),
    "selection_pulse_amplitude": (0, 1),
    "selector_padding_lines": (0, 4096),
    "sessions_kept_per_tab": (0, 64),
    "small_line_height": (0, 4096),
    "strip_border_height": (0, 4096),
    "tab_divider_height": (0, 4096),
    "table_corner_radius": (0, 4096),
    "table_highlight_padding": (0, 4096),
    "table_highlight_radius": (0, 4096),
    "tablet_edge": (0, 200),
    "terminal_size": (0, 4096),
    "title_scale": (0, 4096),
    "tool_pitch": (1, 4096),
    "tool_size": (0, 4096),
    "transcript_selection_opacity": (0, 1),
    "window_height": (100, 4096),
    "window_width": (100, 4096),
    "zoom_max": (1, 8),
    "zoom_min": (0.1, 1),
    "zoom_step": (0.01, 1),
}

def _validate_ui_style(style):
    if type(style) != "dict":
        return "ui_style must be an object"
    for name, value in style.items():
        if name not in _UI_STYLE_RANGES:
            return "ui_style." + str(name) + " is no setting the window knows"
        low, high = _UI_STYLE_RANGES[name]
        if not _is_num(value) or not (low <= value and value <= high):
            return "ui_style." + name + " has a value the window cannot take"
    for name, default in [("default_zoom_desktop", 1), ("default_zoom_mobile", 0.8)]:
        zoom = style.get(name, default)
        if zoom < style.get("zoom_min", 0.5) or zoom > style.get("zoom_max", 2):
            return "ui_style." + name + " is outside the zoom range"
    return ""
