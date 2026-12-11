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
    "overlay_opacity": 1.0,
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

LOCKED_KEYS = {
    "overlay_hotkey": "rescue hotkey is Command-Backquote",
    "rescue_chord": "rescue chord cannot be rebound",
    "ui_keys.rescue": "rescue chord cannot be rebound",
    "window_keys.rescue": "rescue chord cannot be rebound",
    "client_lock": "client_lock cannot be disabled or bypassed",
    "client_lock.enabled": "client_lock cannot be disabled",
    "ui_flags.protect_overlay_focus": "overlay focus protection is locked",
    "ui_flags.overlay_accessory": "accessory policy is locked",
    "ui_flags.show_security_banner": "security banners cannot be hidden",
    "ui_flags.show_permission_banner": "permission banners cannot be hidden",
    "ui_flags.hide_security_banners": "security banners cannot be hidden",
    "ui_keys.dismiss": "Escape dismissal is locked",
    "ui_keys.submit": "Enter hold/send rule is locked",
    "ui_keys.queue": "Command-Enter queue rule is locked",
    "hold_on_enter": "hold_on_enter rule is locked",
    "model_effort_keys": "Command-M / Command-E pickers are locked",
    "hide_mode_keys": "Command-H hide mode shortcut is locked",
    "tab_groups": "tab strip group order is locked",
    "tab_reorder": "Command-Shift-PageUp/Down reorder is locked",
    "reorder_tabs": "drag-reorder policy is locked",
    "ui_style.zoom_step": "zoom_step is locked at 0.1",
    "ui_style.zoom_min": "zoom_min is locked at 0.5",
    "ui_scroll": "scroll physics tuning is locked",
    "ui_style.scanner_share_percent": "R246: knight_rider max width share is locked at 2/3 (66.666667%)",
    "ui_style.knight_rider_max_width_fraction": "R246: knight_rider max_width_fraction is locked at 2/3",
}

ALLOWED_ROOT_KEYS = [
    "theme_mode", "tab_style", "ui_colors", "ui_palette", "ui_style", "ui_flags",
    "ui_fonts", "ui_keys", "window_keys", "tab_labels", "overlay_opacity",
    "lock_idle_minutes", "client_lock", "rescue_chord", "overlay_hotkey",
    "hold_on_enter", "model_effort_keys", "hide_mode_keys", "tab_groups",
    "tab_reorder", "reorder_tabs", "ui_scroll", "transcript_style",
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
    if type(v) == "int":
        return True
    if type(v) == "float":
        return str(v) not in ["nan", "-nan", "inf", "-inf"] and v >= -1e300 and v <= 1e300
    return False

def _check_locked_tree(obj, prefix = ""):
    if type(obj) != "dict":
        return {"ok": True}
    for k, v in obj.items():
        if type(k) != "string":
            return {"ok": False, "error": "layer keys must be strings"}
        full = (prefix + "." + k) if prefix else k
        lk = check_locked(full)
        if not lk["ok"]:
            return lk
        if type(v) == "dict":
            sub = _check_locked_tree(v, full)
            if not sub["ok"]:
                return sub
    return {"ok": True}

def _merge_dict(base, overlay):
    out = dict(base)
    for k, v in overlay.items():
        if k in out and type(out[k]) == "dict" and type(v) == "dict":
            out[k] = _merge_dict(out[k], v)
        else:
            out[k] = v
    return out

def _validate_merged(merged):
    mode = merged.get("theme_mode", "dark")
    if type(mode) != "string" or mode not in PALETTES:
        return {"ok": False, "error": "theme_mode must be dark or high_contrast"}
    ts = merged.get("tab_style", {})
    if type(ts) != "dict":
        return {"ok": False, "error": "tab_style must be a dict"}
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
    oo = merged.get("overlay_opacity", 1.0)
    if not _is_num(oo) or oo < 0.2 or oo > 1.0:
        return {"ok": False, "error": "overlay_opacity out of range [0.2, 1.0]"}
    lock_mins = merged.get("lock_idle_minutes", None)
    if lock_mins != None and (type(lock_mins) != "int" or lock_mins < 1 or lock_mins > 1440):
        return {"ok": False, "error": "lock_idle_minutes must be null or integer [1, 1440]"}
    pal = dict(PALETTES[mode])
    ui_pal = merged.get("ui_palette", {})
    if type(ui_pal) != "dict":
        return {"ok": False, "error": "ui_palette must be a dict"}
    for pk, pv in ui_pal.items():
        if pk not in pal or not is_hex_color(pv):
            return {"ok": False, "error": "invalid ui_palette entry: " + str(pk)}
        pal[pk] = pv
    colors = merged.get("ui_colors", {})
    if type(colors) != "dict":
        return {"ok": False, "error": "ui_colors must be a dict"}
    for ck, cv in colors.items():
        if not is_hex_color(cv):
            return {"ok": False, "error": "ui_colors." + str(ck) + " must be hex color"}
    bg = colors.get("background", pal["bg0"])
    fg = colors.get("control_ink", pal["text1"])
    min_ratio = 7.0 if mode == "high_contrast" else 4.5
    if contrast_ratio(fg, bg) < min_ratio:
        return {"ok": False, "error": "contrast ratio below minimum " + str(min_ratio)}
    tstyle = merged.get("transcript_style", {})
    if type(tstyle) != "dict":
        return {"ok": False, "error": "transcript_style must be a dict"}
    hm = tstyle.get("hide_mode", {})
    if type(hm) != "dict":
        return {"ok": False, "error": "transcript_style.hide_mode must be a dict"}
    if hm.get("peer_talk", "show") not in ["show", "fold"]:
        return {"ok": False, "error": "transcript_style.hide_mode.peer_talk must be show or fold"}
    kinds = hm.get("kinds", [])
    if type(kinds) != "list":
        return {"ok": False, "error": "transcript_style.hide_mode.kinds must be a list"}
    for k in kinds:
        if k not in ["tool", "bus", "notice"]:
            return {"ok": False, "error": "transcript_style.hide_mode.kinds cannot hide " + str(k)}
    return {"ok": True, "palette": pal}

def resolve_theme(layer = {}, palette_name = "dark"):
    if type(layer) != "dict":
        return {"ok": False, "error": "layer must be a dict"}
    lk = _check_locked_tree(layer)
    if not lk["ok"]:
        return lk
    eff_mode = layer.get("theme_mode", palette_name)
    pal_def = PALETTES.get(eff_mode, PALETTES.get(palette_name, PALETTES["dark"]))
    base = {
        "theme_mode": eff_mode,
        "tab_style": dict(FIXED_CHROME["tab_style"]),
        "strip_border_height": FIXED_CHROME["strip_border_height"],
        "tab_divider_height": FIXED_CHROME["tab_divider_height"],
        "overlay_opacity": FIXED_CHROME["overlay_opacity"],
        "scanner_share_percent": FIXED_CHROME["scanner_share_percent"],
        "knight_rider_max_width_fraction": FIXED_CHROME["knight_rider_max_width_fraction"],
        "transcript_style": {"hide_mode": dict(FIXED_CHROME["hide_mode"])},
        "ui_palette": {},
        "ui_colors": {
            "background": pal_def["bg0"],
            "control_ink": pal_def["text1"],
        },
        "spacing": dict(SPACING),
        "radii": dict(RADII),
        "typography": dict(TYPOGRAPHY),
    }
    merged = _merge_dict(base, layer)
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
        lk = check_locked(last["key"])
        if not lk["ok"]:
            return lk
        next_layer = _set_path(layer, last["key"].split("."), last["old_value"]) if last["had_old"] else _unset_path(layer, last["key"].split("."))
        return {"ok": True, "layer": next_layer, "history": hist[:-1], "reverted": last}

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
        ("lock_idle_minutes", 0),
        ("ui_flags.show_security_banner", False),
        ("ui_flags.show_permission_banner", False),
        ("ui_flags.hide_security_banners", True),
        ("ui_keys.dismiss", "Control+G"),
        ("tab_groups", ["terminals", "ais"]),
        ("tab_style.height", 500),
        ("tab_style.tab_height", 80),
        ("ui_colors.control_ink", "#111418"),
        ("ui_palette.text1", "not-hex"),
        ("ui_style.scanner_share_percent", 100),
        ("ui_style.knight_rider_max_width_fraction", 1.0),
    ]
    for k, v in locked_cases:
        bad = apply_layer_op({}, [], "set", k, v, "emma", "bad")
        if bad["ok"]:
            fail("expected refusal for " + k + "=" + str(v))

def test_theme_rejects_nan_type_confusion_and_direct_locked_bypass():
    for bad_layer in [
        {"tab_style": "not-a-dict"},
        {"ui_palette": "not-a-dict"},
        {"ui_colors": 42},
        {"transcript_style": "not-a-dict"},
        {"transcript_style": {"hide_mode": "not-a-dict"}},
        {"transcript_style": {"hide_mode": {"kinds": 42}}},
        {"tab_style": {"height": float("nan")}},
        {"tab_style": {"opacity": float("nan")}},
        {"overlay_opacity": float("inf")},
        {"client_lock": {"enabled": False}},
        {"rescue_chord": "none"},
        {"ui_flags": {"show_security_banner": False}},
    ]:
        r = resolve_theme(bad_layer)
        if r["ok"]:
            fail("expected resolve_theme to refuse " + str(bad_layer))
