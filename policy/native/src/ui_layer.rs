//! The person's own customization layer (docs/ui-configuration.md, "Changing the UI by talking to an AI"): settings
//! that sit over the shipped client config, in the client's home beside its policy bundle (`ui-layer.json`), with a
//! log of every change (`ui-layer-history.jsonl`: when, who asked, which AI, what changed from what). The window's
//! policy reader merges the layer into the config it compiles (lib.rs, `compile_inputs`), so a change is live at the
//! next frame; the shipped defaults (policy/rules) are never written. Glenn, 2026-11-30: "We need to be able to
//! customize just by talking to AIs, and this customization goes live right away."
//!
//! This module is the pure part: reading the layer, planning a change (set, unset, undo) and answering show and
//! history. No files, no clock: the caller reads and writes the files and supplies the time. What AGENTS.md locks is
//! readable here and never settable.
use anyhow::{Context, Result, anyhow, bail, ensure};
use serde_json::{Map, Value, json};

pub const LAYER_FILE: &str = "ui-layer.json";
pub const HISTORY_FILE: &str = "ui-layer-history.jsonl";
pub const LAYER_VERSION: u64 = 1;

/// The client config keys a layer may hold: every key the client's rules read (policy/rules/client.star and client/),
/// checked against their sources by `every_client_key_is_known`. The server's keys (process_wall, take_queue and the
/// rest) are not here: a window's layer cannot change the server.
pub const CLIENT_KEYS: &[&str] = &[
    "account_auto_label", "account_menu", "account_picker_keys", "account_picker_shortcuts", "account_shortcuts",
    "account_switch_keys", "centered_account_menu", "clear_draft_keys", "clock", "close_session", "command_help",
    "copy_message_keys", "dashboards", "find_bar_keys", "find_keys", "help", "hide_mode_keys", "hide_when_apps_open",
    "hold_on_enter", "limit_choice_keys", "lock_idle_minutes", "message_card", "modals", "model_effort_keys",
    "notification_quiet_ais",
    "output_selection_keys", "overlay_hotkey", "overlay_opacity", "phone", "prompt_commands",
    "prompt_selection_shortcuts",
    "prompt_style", "quote_style", "reload_dashboard_keys", "reorder_tabs", "repeating_keys", "session_menu_passes",
    "show_tabs", "sign_in_on_select", "sounds",
    "tab_groups", "tab_labels", "tab_navigation", "tab_navigation_wrap", "tab_reorder", "tab_style", "tab_types",
    "terminal_undo_close_kept", "terminal_undo_close_seconds",
    "transcript_scroll_keys", "transcript_style", "ui_colors", "ui_flags", "ui_fonts", "ui_keys", "ui_palette",
    "ui_scroll", "ui_style", "ui_text", "window_keys",
];

/// What AGENTS.md's "How nexus behaves (locked: the owner's decisions)" fixes, by the setting that would change it, and
/// the rule. Show can read these settings. Set, unset and apply cannot supply new overrides.
/// Undo drops locked overrides and leaves the shipped rule in effect.
pub const LOCKED: &[(&str, &str)] = &[
    ("dashboards", "dashboard scripts and styles belong to the trusted client profile (docs/ui-configuration.md)"),
    ("overlay_hotkey", "the hotkey is Command-backtick (AGENTS.md, \"Launch and the overlay\")"),
    ("ui_flags.overlay_accessory", "nexus runs as an Accessory app with no Dock icon (AGENTS.md, \"Launch and the overlay\")"),
    ("ui_keys.dismiss", "Escape backs out one context and hides the overlay (AGENTS.md, \"Launch and the overlay\")"),
    ("ui_keys.submit", "Enter holds the message, and an empty Enter releases (AGENTS.md, \"AI tabs\")"),
    ("ui_keys.queue", "Command-Enter sends the held messages with the draft (AGENTS.md, \"AI tabs\")"),
    ("hold_on_enter", "Enter holds the message in its AI tab (AGENTS.md, \"AI tabs\")"),
    ("model_effort_keys", "Command-M and Command-E open the model and effort pickers (AGENTS.md, \"AI tabs\")"),
    ("hide_mode_keys", "Command-H toggles hide mode (AGENTS.md, \"AI tabs\")"),
    ("tab_groups", "the strip holds the sprint tab, then the AIs, then the terminals (AGENTS.md, \"Tabs\")"),
    ("tab_reorder", "Command-Shift-PageUp and PageDown reorder a tab within its group (AGENTS.md, \"Tabs\")"),
    ("reorder_tabs", "click-drag reorders a tab within its group (AGENTS.md, \"Tabs\")"),
    ("ui_style.zoom_step", "the text scale moves in steps of 0.1 (AGENTS.md, \"Tabs\")"),
    ("ui_style.zoom_min", "the text scale goes from 0.5 upward (AGENTS.md, \"Tabs\")"),
    ("ui_scroll", "scrolling is like Safari on macOS, with the owner's tuning (AGENTS.md, \"Scrolling\")"),
];

fn parse_path(key: &str) -> Result<Vec<String>> {
    let parts: Vec<String> = key.split('.').map(str::to_owned).collect();
    ensure!(
        !key.is_empty() && parts.iter().all(|p| !p.is_empty()) && parts.len() <= 8,
        "\"{key}\" is not a setting's key: dot-separated names, such as transcript_style.scanner_motion"
    );
    Ok(parts)
}

/// The key's parts: dot-separated, each part nonempty, the first a client config key.
pub fn key_path(key: &str) -> Result<Vec<String>> {
    let parts = parse_path(key)?;
    if !CLIENT_KEYS.contains(&parts[0].as_str()) {
        bail!(
            "\"{}\" is not a setting of the window. The window's settings are: {}",
            parts[0],
            CLIENT_KEYS.join(", ")
        );
    }
    Ok(parts)
}

/// Why `key` may not be changed, when it is locked or holds a locked setting.
pub fn locked(key: &str) -> Option<String> {
    LOCKED.iter().find_map(|(path, why)| {
        let under = key == *path || key.starts_with(&format!("{path}."));
        let holds = path.starts_with(&format!("{key}."));
        if under {
            Some(format!("{key} is locked: {why}. Only the owner changes a locked rule."))
        } else if holds {
            Some(format!(
                "{key} holds {path}, which is locked: {why}. Set {key}'s other fields one at a time, as {key}.<field>."
            ))
        } else {
            None
        }
    })
}

/// The layer's settings, from the file's bytes (none: no settings).
pub fn read_layer(bytes: Option<&[u8]>) -> Result<Value> {
    let Some(bytes) = bytes else { return Ok(json!({})) };
    let layer: Value = serde_json::from_slice(bytes).context("reading the customization layer (ui-layer.json)")?;
    let version = layer.get("version").and_then(Value::as_u64).unwrap_or(0);
    ensure!(
        version == LAYER_VERSION,
        "ui-layer.json is version {version}; this window reads version {LAYER_VERSION}"
    );
    let settings = layer.get("settings").cloned().unwrap_or_else(|| json!({}));
    ensure!(settings.is_object(), "ui-layer.json's settings must be an object");
    // A hand-edited layer must not install web scripts either.
    ensure!(settings.get("dashboards").is_none(), "dashboards is locked to the client profile");
    Ok(settings)
}

/// The file's text for `settings`.
pub fn layer_text(settings: &Value) -> String {
    let mut text = serde_json::to_string_pretty(&json!({"version": LAYER_VERSION, "settings": settings}))
        .expect("a JSON value serializes");
    text.push('\n');
    text
}

/// Each object member of `over` into `base`, recursively; anything else replaces.
pub fn merge(base: &mut Value, over: &Value) {
    match (base, over) {
        (Value::Object(base), Value::Object(over)) => {
            for (key, value) in over {
                match base.get_mut(key) {
                    Some(slot) if slot.is_object() && value.is_object() => merge(slot, value),
                    _ => {
                        base.insert(key.clone(), value.clone());
                    }
                }
            }
        }
        (base, over) => *base = over.clone(),
    }
}

pub fn get<'a>(value: &'a Value, path: &[String]) -> Option<&'a Value> {
    path.iter().try_fold(value, |v, part| v.get(part))
}

/// Set (Some) or remove (None) the value at `path`, making objects on the way and removing those a removal empties.
pub fn put(value: &mut Value, path: &[String], new: Option<Value>) -> Result<()> {
    let (last, parents) = path.split_last().ok_or_else(|| anyhow!("an empty key"))?;
    if new.is_none() {
        let Some(object) = parents.iter().try_fold(&mut *value, |v, part| v.get_mut(part)) else { return Ok(()) };
        if let Some(map) = object.as_object_mut() {
            map.remove(last);
        }
        // Remove the objects the removal emptied, deepest first.
        for depth in (1..path.len()).rev() {
            let empty = get(value, &path[..depth]).is_some_and(|v| v.as_object().is_some_and(Map::is_empty));
            if empty
                && let Some(parent) = path[..depth - 1].iter().try_fold(&mut *value, |v, part| v.get_mut(part))
                && let Some(map) = parent.as_object_mut()
            {
                map.remove(&path[depth - 1]);
            }
        }
        return Ok(());
    }
    let mut at = value;
    for part in parents {
        if !at.get(part).is_some_and(Value::is_object) {
            at.as_object_mut()
                .ok_or_else(|| anyhow!("{} is not an object", path.join(".")))?
                .insert(part.clone(), json!({}));
        }
        at = at.get_mut(part).expect("just made");
    }
    at.as_object_mut()
        .ok_or_else(|| anyhow!("{} is not an object", parents.join(".")))?
        .insert(last.clone(), new.expect("checked"));
    Ok(())
}

/// The history's entries, from the log's text (none: no entries).
pub fn read_history(text: Option<&str>) -> Result<Vec<Value>> {
    text.unwrap_or("")
        .lines()
        .filter(|line| !line.trim().is_empty())
        .enumerate()
        .map(|(i, line)| {
            serde_json::from_str(line).with_context(|| format!("reading ui-layer-history.jsonl, line {}", i + 1))
        })
        .collect()
}

/// The entries in effect, oldest first: each set, unset or application not taken back by an undo.
fn in_effect(history: &[Value]) -> Vec<usize> {
    let mut stack = Vec::new();
    for (i, entry) in history.iter().enumerate() {
        match entry.get("verb").and_then(Value::as_str) {
            Some("undo") => {
                stack.pop();
            }
            Some("set" | "unset" | "apply") => stack.push(i),
            _ => {}
        }
    }
    stack
}

/// A change planned: the settings it leaves and the history entry that records it.
#[derive(Debug)]
pub struct Plan {
    pub settings: Value,
    pub entry: Value,
    pub text: String,
}

fn field<'a>(request: &'a Value, name: &str) -> Result<&'a str> {
    request
        .get(name)
        .and_then(Value::as_str)
        .filter(|s| !s.trim().is_empty())
        .ok_or_else(|| anyhow!("the request needs \"{name}\""))
}

fn shown(value: Option<&Value>) -> String {
    value.map_or_else(|| "the shipped default".to_owned(), Value::to_string)
}

/// A complete replacement carries only client overrides. Check the same locked
/// fields as a single-key change, including attempts to replace a parent with a
/// scalar. A sibling such as ui_style.body_size remains independently editable.
pub fn replacement(config: &Value) -> Result<Value> {
    ensure!(
        config.as_object().is_some_and(|obj| obj.len() == 2)
            && config.get("version").and_then(Value::as_u64) == Some(LAYER_VERSION),
        "config needs version {LAYER_VERSION} and settings only"
    );
    let settings = config.get("settings").and_then(Value::as_object).context("settings must be an object")?;
    for key in settings.keys() {
        ensure!(CLIENT_KEYS.contains(&key.as_str()), "{key} is not a client setting");
    }
    for (key, why) in LOCKED {
        let mut node = &config["settings"];
        let mut parts = key.split('.').peekable();
        while let Some(part) = parts.next() {
            let Some(next) = node.get(part) else { break };
            ensure!(parts.peek().is_some() && next.is_object(), "{key} is locked: {why}");
            node = next;
        }
    }
    Ok(config["settings"].clone())
}

// readTranscriptStyle in src/window_app.cpp rejects unknown fields in these three
// objects. The shipped config omits optional fields (including scanner_motion).
// Other maps, such as tool_inks, use names chosen by the person.
const TRANSCRIPT_FIELDS: &[&str] = &[
    "battery_animation_idle_seconds", "bus_ink", "caption_padding_x", "caption_padding_y", "code_background",
    "code_fill", "code_ink", "code_padding", "code_radius", "code_size_offset", "command_ink", "compaction",
    "conversation_panel", "disconnected_outline_still", "fill", "flash_seconds", "glyph_peak", "glyph_seconds",
    "glyph_stagger", "goal_fill", "goal_gap", "goal_ink", "goal_label", "goal_max_height_fraction",
    "goal_max_height_percent", "goal_max_width_fraction", "goal_min_height", "goal_outline_width", "goal_padding",
    "heading_gap_lines", "hidden_notice_fragments", "hidden_tool_prefixes", "hide_mode", "highlight_energy",
    "highlight_seconds", "idle_animations", "ink", "lead_gap_lines", "link_ink", "list_gap_em",
    "list_item_gap_lines", "markdown", "message_inks", "modal_outline_width", "modal_pulse_slowdown", "notice_ink",
    "panel_fill", "pending_dash_seconds", "pending_outline_width", "pending_text_pulse", "pending_text_seconds",
    "person_bold", "person_flash_peak", "person_flash_seconds", "person_headings", "person_ink", "radius",
    "read_path_ink", "reply_measure", "reply_width", "scanner_count_hold", "scanner_curve", "scanner_ease",
    "scanner_fade", "scanner_gap", "scanner_ink", "scanner_motion", "scanner_nudge_dark_seconds",
    "scanner_nudge_peak", "scanner_nudge_seconds", "scanner_pause", "scanner_peak", "scanner_pulse_floor",
    "scanner_seconds", "sent_outline_ink", "sent_outline_width", "show_notices", "show_tools", "status_ink",
    "switch_email_ink", "tool_chevron", "tool_chevron_gap", "tool_chevron_ink", "tool_chevron_size", "tool_gap",
    "tool_inks", "tool_previews", "tool_prompts", "work_lines",
];

fn retain_fields(settings: &mut Value, key: &str, fields: &[&str], skipped: &mut Vec<String>) -> Result<()> {
    let path = key_path(key)?;
    let Some(map) = path.iter().try_fold(&mut *settings, |v, part| v.get_mut(part)).and_then(Value::as_object_mut) else {
        return Ok(());
    };
    let was_empty = map.is_empty();
    map.retain(|name, _| {
        if fields.contains(&name.as_str()) {
            return true;
        }
        skipped.push(format!("{key}.{name} is retired"));
        false
    });
    if !was_empty && map.is_empty() {
        put(settings, &path, None)?;
    }
    Ok(())
}

// Filter both sides of snapshot comparisons identically. The last undo may
// already have discarded fields present in the preceding apply's after image.
fn restorable(mut settings: Value, skipped: &mut Vec<String>) -> Result<Value> {
    let object = settings.as_object_mut().context("missing settings in client history")?;
    object.retain(|key, _| {
        if CLIENT_KEYS.contains(&key.as_str()) {
            return true;
        }
        skipped.push(format!("{key} is retired"));
        false
    });
    for &(key, _) in LOCKED {
        let path = key_path(key)?;
        for depth in 1..=path.len() {
            let prefix = &path[..depth];
            let Some(value) = get(&settings, prefix) else { break };
            if depth == path.len() || !value.is_object() {
                skipped.push(format!("{key} is locked"));
                put(&mut settings, prefix, None)?;
                break;
            }
        }
    }
    retain_fields(&mut settings, "transcript_style", TRANSCRIPT_FIELDS, skipped)?;
    retain_fields(&mut settings, "transcript_style.hide_mode", &["kinds", "notice_fragments", "peer_talk"], skipped)?;
    retain_fields(&mut settings, "transcript_style.compaction",
                  &["fill", "outline", "ink", "running", "done", "merging", "closed_all"], skipped)?;
    Ok(settings)
}

fn undo_text(mut text: String, skipped: &[String]) -> String {
    for reason in skipped {
        text.push_str(&format!(" Skipped override because {reason}."));
    }
    text
}

/// Plan `request` (verb set, unset, apply or undo; key; value; who; ai; time) over the layer's `settings` and `history`.
pub fn plan(settings: &Value, history: &[Value], request: &Value) -> Result<Plan> {
    let verb = field(request, "verb")?;
    let who = field(request, "who")?;
    let ai = request.get("ai").and_then(Value::as_str).unwrap_or("");
    let time = field(request, "time")?;
    let mut skipped = Vec::new();
    // Keep a whole replacement as one undo step. History stays on the client.
    let last_apply = if verb == "undo" {
        in_effect(history).last().copied().filter(|&n| history[n]["verb"] == "apply")
    } else {
        None
    };
    if verb == "apply" || last_apply.is_some() {
        let next = match last_apply {
            Some(n) => {
                ensure!(
                    restorable(history[n]["after"].clone(), &mut Vec::new())?
                        == restorable(settings.clone(), &mut Vec::new())?,
                    "the client settings changed since the last apply. Undo would overwrite those changes"
                );
                restorable(history[n]["before"].clone(), &mut skipped)?
            }
            None => replacement(&request["config"])?,
        };
        let mut entry = json!({"n": history.len(), "time": time, "who": who, "ai": ai,
                               "verb": verb, "before": settings, "after": next});
        if let Some(n) = last_apply {
            entry["undoes"] = json!(n);
        }
        return Ok(Plan {
            settings: next,
            entry,
            text: if last_apply.is_some() {
                undo_text("Restored the previous client settings.".to_owned(), &skipped)
            } else {
                "Applied the client settings.".to_owned()
            },
        });
    }
    let mut after = settings.clone();
    let (key, path, new, undoes) = match verb {
        "set" | "unset" => {
            let key = field(request, "key")?;
            let path = key_path(key)?;
            if let Some(why) = locked(key) {
                bail!(why);
            }
            let new = if verb == "set" {
                Some(request.get("value").cloned().ok_or_else(|| anyhow!("set needs a value"))?)
            } else {
                None
            };
            (key, path, new, None)
        }
        "undo" => {
            let Some(&last) = in_effect(history).last() else { bail!("there is nothing to undo") };
            let entry = &history[last];
            let key = entry.get("key").and_then(Value::as_str).ok_or_else(|| anyhow!("history entry {last} has no key"))?;
            // Only removal may use a retired path. Filter a previous object
            // like a snapshot so a parent edit cannot restore locked children.
            let (path, new) = match key_path(key) {
                Ok(path) => {
                    let mut previous = json!({});
                    // A placeholder lets a removal report the lock or retirement
                    // even when the original set had no previous override.
                    put(&mut previous, &path, Some(entry["before"].clone()))?;
                    let allowed = restorable(previous, &mut skipped)?;
                    let new = entry.get("before").and_then(|_| get(&allowed, &path)).cloned();
                    (path, new)
                }
                Err(_) => {
                    skipped.push(format!("{key} is retired"));
                    (parse_path(key)?, None)
                }
            };
            (key, path, new, Some(last))
        }
        other => bail!("\"{other}\" is not a verb that changes the layer: set, unset, apply or undo"),
    };
    let before = get(settings, &path).cloned();
    put(&mut after, &path, new.clone())?;
    let mut entry = json!({"n": history.len(), "time": time, "who": who, "ai": ai, "verb": verb, "key": key});
    if let Some(before) = &before {
        entry["before"] = before.clone();
    }
    if let Some(new) = &new {
        entry["after"] = new.clone();
    }
    if let Some(undoes) = undoes {
        entry["undoes"] = json!(undoes);
    }
    let text = match verb {
        "undo" if !skipped.is_empty() => undo_text(format!("Undid change {}.", undoes.unwrap_or(0)), &skipped),
        "undo" => format!("Undid change {}: {key} is {} again.", undoes.unwrap_or(0), shown(new.as_ref())),
        _ => format!("{key}: {} -> {}.", shown(before.as_ref()), shown(new.as_ref())),
    };
    Ok(Plan { settings: after, entry, text })
}

// The relay counts bytes of the encoded JSON (sync::kMaxClientCallBytes).
const REPLY_BYTES: usize = 128 * 1024;

pub(crate) fn bounded_reply(mut answer: Value) -> Value {
    if (answer.get("versioned").is_none() && answer.get("history").is_none())
        || answer.to_string().len() <= REPLY_BYTES
    {
        return answer;
    }
    if answer.get("versioned").is_some() {
        // Publication has already happened. Never turn a large before/after pair into a refusal.
        let mut receipt = json!({"ok": true, "versioned": answer["versioned"],
                                 "text": "Settings applied. The details exceed the reply limit."});
        if answer.get("warning").is_some() {
            receipt["warning"] = json!("The change may be missing from undo history.");
        }
        return receipt;
    }
    let Some(entries) = answer.get_mut("history").and_then(Value::as_array_mut) else {
        return answer;
    };
    // Reserve the envelope with the largest possible omitted count. Keep a contiguous
    // newest suffix in chronological order, including only whole JSON objects.
    let mut summary = json!({"ok": true, "history": [], "omitted": entries.len(), "local_history": HISTORY_FILE});
    let mut bytes = summary.to_string().len();
    let mut omitted = entries.len();
    for entry in entries.iter().rev() {
        bytes += entry.to_string().len() + usize::from(omitted < entries.len());
        if bytes > REPLY_BYTES {
            break;
        }
        omitted -= 1;
    }
    summary["omitted"] = json!(omitted);
    summary["history"] = Value::Array(entries.split_off(omitted));
    summary
}

/// What show answers: for `key`, its effective value, the person's value and the shipped one, and whether it is locked;
/// for no key, the effective settings of every client key, the person's layer and the locked list.
pub fn show(shipped: &Value, settings: &Value, key: Option<&str>) -> Result<Value> {
    let mut effective = shipped.clone();
    merge(&mut effective, settings);
    let locked_list: Vec<Value> = LOCKED.iter().map(|(k, why)| json!({"key": k, "why": why})).collect();
    if let Some(key) = key {
        let path = key_path(key)?;
        let mut answer = json!({"key": key, "locked": locked(key)});
        match get(&effective, &path) {
            Some(v) => answer["effective"] = v.clone(),
            None => {
                answer["note"] = json!("not in the config: the client rules (client/window.star) give its default")
            }
        }
        if let Some(v) = get(settings, &path) {
            answer["yours"] = v.clone();
        }
        if let Some(v) = get(shipped, &path) {
            answer["shipped"] = v.clone();
        }
        return Ok(answer);
    }
    let mut client = Map::new();
    for key in CLIENT_KEYS {
        if let Some(v) = effective.get(*key) {
            client.insert((*key).to_owned(), v.clone());
        }
    }
    Ok(json!({"effective": client, "yours": settings, "locked": locked_list}))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn history_keeps_whole_recent_entries_within_the_encoded_byte_limit() {
        let small = json!({"ok":true, "history":[{"n":0}]});
        assert_eq!(bounded_reply(small.clone()), small);
        let rows: Vec<_> = (0..3).map(|n| json!({"n": n, "who": "é\n".repeat(15000)})).collect();
        let answer = bounded_reply(json!({"ok":true, "history":rows}));
        assert_eq!(answer["omitted"], 1);
        assert_eq!(answer["local_history"], HISTORY_FILE);
        assert_eq!(answer["history"], json!(&rows[1..]));
        assert!(answer.to_string().len() <= REPLY_BYTES);

        let huge = json!({"ok":true, "history":[{"n":0}, {"n":1,"before":"x".repeat(REPLY_BYTES)}]});
        let answer = bounded_reply(huge);
        assert_eq!(answer["omitted"], 2);
        assert_eq!(answer["history"], json!([]));
        assert_eq!(answer["ok"], true);
    }

    #[test]
    fn a_large_change_still_reports_publication_and_history_status() {
        for versioned in [true, false] {
            let mut receipt = json!({"ok":true, "text":"changed", "versioned":versioned});
            assert_eq!(bounded_reply(receipt.clone()), receipt);
            receipt["entry"] = json!({"before":"x".repeat(REPLY_BYTES)});
            assert!(bounded_reply(receipt.clone()).get("warning").is_none());
            receipt["warning"] = json!("history could not be saved");
            let answer = bounded_reply(receipt);
            assert_eq!(answer["ok"], true);
            assert_eq!(answer["versioned"], versioned);
            assert!(answer["warning"].is_string() && answer.get("entry").is_none());
            assert!(answer.to_string().len() <= REPLY_BYTES);
        }
    }

    fn request(verb: &str, key: &str, value: Option<Value>) -> Value {
        let mut r = json!({"verb": verb, "key": key, "who": "the person", "ai": "rowan", "time": "2026-11-30T12:00:00Z"});
        if let Some(v) = value {
            r["value"] = v;
        }
        r
    }

    // Applies each plan as the caller would: the settings it leaves, the entry appended.
    fn run(settings: &mut Value, history: &mut Vec<Value>, r: Value) -> Result<String> {
        let p = plan(settings, history, &r)?;
        *settings = p.settings;
        history.push(p.entry);
        Ok(p.text)
    }

    #[test]
    fn client_config_checks_the_envelope_and_every_locked_path() {
        let good = json!({"version": 1, "settings": {"ui_style": {"body_size": 16}}});
        assert_eq!(replacement(&good).unwrap(), good["settings"]);
        for bad in [
            json!({"version": 2, "settings": {}}),
            json!({"version": 1, "settings": {}, "other": 3}),
            json!({"version": 1, "settings": []}),
            json!({"version": 1, "settings": {"server": {}}}),
            json!({"version": 1, "settings": {"ui_style": false}}),
        ] {
            assert!(replacement(&bad).is_err(), "{bad}");
        }
        for (key, _) in LOCKED {
            let mut config = json!({"version": 1, "settings": {}});
            put(&mut config["settings"], &key_path(key).unwrap(), Some(json!({}))).unwrap();
            assert!(replacement(&config).is_err(), "{key}");
        }
    }

    #[test]
    fn undo_skips_retired_and_locked_snapshot_fields_and_keeps_valid_siblings() {
        let old = json!({
            "retired_setting": true, "overlay_hotkey": "F1", "ui_keys": false,
            "ui_style": {"zoom_step": 0.1, "body_size": 14},
            "transcript_style": {"old_glow": true, "scanner_motion": "linear",
                "hide_mode": {"old": true, "peer_talk": "show"}, "compaction": {"gone": true},
                "tool_inks": {"custom": "#123456"}}
        });
        let mut apply = request("apply", "", None);
        apply["config"] = json!({"version":1, "settings":old});
        assert!(plan(&json!({}), &[], &apply).is_err());
        apply["config"] = json!({"version":1, "settings":{}});
        let saved = plan(&old, &[], &apply).unwrap();
        let undo = request("undo", "", None);
        let mut entry = saved.entry;
        let restored = plan(&saved.settings, &[entry.clone()], &undo).unwrap();
        assert_eq!(restored.settings, json!({
            "ui_style": {"body_size": 14},
            "transcript_style": {"scanner_motion": "linear", "hide_mode": {"peer_talk": "show"},
                "tool_inks": {"custom": "#123456"}}
        }));
        assert!(restored.text.contains("ui_style.zoom_step is locked"));
        assert!(restored.text.contains("transcript_style.old_glow is retired"));
        assert_eq!(restored.entry["after"], restored.settings);
        let earlier = json!({"verb":"apply", "before":{"overlay_opacity":0.8}, "after":old});
        let mut history = vec![earlier, entry.clone()];
        let mut settings = saved.settings.clone();
        run(&mut settings, &mut history, undo.clone()).unwrap();
        run(&mut settings, &mut history, undo.clone()).unwrap();
        assert_eq!(settings, json!({"overlay_opacity":0.8}));
        entry["before"] = Value::Null;
        assert!(plan(&saved.settings, &[entry], &undo).is_err());
    }

    #[test]
    fn apply_replaces_all_settings_in_one_undo_step() {
        let old = json!({"overlay_opacity": 0.9});
        let next = json!({"transcript_style":{"scanner_motion":"linear"}});
        let mut apply = request("apply", "", None);
        apply["config"] = json!({"version":1, "settings":next});
        let result = plan(&old, &[], &apply).unwrap();
        assert_eq!(result.settings, next);
        let undo = request("undo", "", None);
        let history = [result.entry];
        let mut edited = next.clone();
        edited["overlay_opacity"] = json!(0.7);
        assert!(plan(&edited, &history, &undo).unwrap_err().to_string().contains("changed since"));
        let mut incomplete = history.clone();
        incomplete[0].as_object_mut().unwrap().remove("after");
        assert!(plan(&next, &incomplete, &undo).is_err());
        let back = plan(&next, &history, &undo).unwrap();
        assert_eq!(back.settings, old);
        assert_eq!(back.entry["undoes"], 0);
        assert!(plan(&old, &[history[0].clone(), back.entry], &undo).is_err());
    }

    #[test]
    fn set_unset_and_undo() {
        let (mut s, mut h) = (json!({}), Vec::new());
        run(&mut s, &mut h, request("set", "transcript_style.scanner_motion", Some(json!("linear")))).unwrap();
        assert_eq!(s, json!({"transcript_style": {"scanner_motion": "linear"}}));
        run(&mut s, &mut h, request("set", "transcript_style.scanner_seconds", Some(json!(2)))).unwrap();
        run(&mut s, &mut h, request("set", "transcript_style.scanner_motion", Some(json!("ease")))).unwrap();
        // Undo takes back the last change, then the one before it, restoring each previous value.
        let text = run(&mut s, &mut h, request("undo", "", None)).unwrap();
        assert!(text.contains("\"linear\""), "{text}");
        assert_eq!(s["transcript_style"]["scanner_motion"], json!("linear"));
        run(&mut s, &mut h, request("undo", "", None)).unwrap();
        assert_eq!(s, json!({"transcript_style": {"scanner_motion": "linear"}}));
        run(&mut s, &mut h, request("undo", "", None)).unwrap();
        assert_eq!(s, json!({}), "an undo back to the shipped default removes the setting and its emptied object");
        assert!(run(&mut s, &mut h, request("undo", "", None)).unwrap_err().to_string().contains("nothing to undo"));
        // Every change is logged: who asked, which AI, when, what from what.
        assert_eq!(h.len(), 6);
        assert_eq!(h[0]["who"], "the person");
        assert_eq!(h[0]["ai"], "rowan");
        assert_eq!(h[3]["verb"], "undo");
        assert_eq!(h[3]["undoes"], 2);
        // Unset goes back to the shipped default, and undo brings the person's value back.
        run(&mut s, &mut h, request("set", "ui_colors.clock_ink", Some(json!("#ffffff")))).unwrap();
        run(&mut s, &mut h, request("unset", "ui_colors.clock_ink", None)).unwrap();
        assert_eq!(s, json!({}));
        run(&mut s, &mut h, request("undo", "", None)).unwrap();
        assert_eq!(s, json!({"ui_colors": {"clock_ink": "#ffffff"}}));
    }

    #[test]
    fn undo_can_pass_edits_to_now_locked_and_retired_keys() {
        let mut s = json!({"ui_style": {"zoom_step": 0.2}, "retired_pref": true});
        let mut h = vec![
            json!({"verb": "set", "key": "ui_style.zoom_step", "before": 0.1, "after": 0.2}),
            json!({"verb": "set", "key": "retired_pref", "before": false, "after": true}),
        ];
        for key in ["ui_style.zoom_step", "retired_pref"] {
            assert!(plan(&s, &h, &request("unset", key, None)).is_err());
        }
        run(&mut s, &mut h, request("undo", "", None)).unwrap();
        assert_eq!(s, json!({"ui_style": {"zoom_step": 0.2}}));
        assert_eq!(h[2]["undoes"], 1);
        let text = run(&mut s, &mut h, request("undo", "", None)).unwrap();
        assert!(text.contains("ui_style.zoom_step is locked"));
        assert_eq!(s, json!({}));
        assert_eq!(h[3]["undoes"], 0);
        assert!(h[3].get("after").is_none());
    }

    #[test]
    fn undo_consumes_retired_unset_and_filters_parent_overrides() {
        let mut s = json!({});
        let mut h = vec![
            json!({"verb":"unset", "key":"ui_style", "before":{"zoom_min":0.3,"body_size":14}}),
            json!({"verb":"unset", "key":"transcript_style.old_glow", "before":true}),
            json!({"verb":"unset", "key":"take_queue", "before":true}),
        ];
        for key in ["take_queue", "transcript_style.old_glow"] {
            let text = run(&mut s, &mut h, request("undo", "", None)).unwrap();
            assert!(text.contains(key) && text.contains("retired"));
            assert_eq!(s, json!({}));
        }
        run(&mut s, &mut h, request("undo", "", None)).unwrap();
        assert_eq!(s, json!({"ui_style":{"body_size":14}}));
        assert_eq!(h[5]["undoes"], 0);
    }

    #[test]
    fn locked_and_unknown_keys_are_refused() {
        let s = json!({});
        for key in ["overlay_hotkey", "ui_scroll.spring_omega", "ui_keys.submit", "tab_groups"] {
            let why = plan(&s, &[], &request("set", key, Some(json!(1)))).unwrap_err().to_string();
            assert!(why.contains("locked") && why.contains("AGENTS.md"), "{key}: {why}");
        }
        // A parent of a locked setting is refused whole; its other fields are set one at a time.
        let why = plan(&s, &[], &request("set", "ui_keys", Some(json!({})))).unwrap_err().to_string();
        assert!(why.contains("ui_keys.<field>"), "{why}");
        assert!(plan(&s, &[], &request("set", "ui_keys.copy", Some(json!("Command+C")))).is_ok());
        // A server setting is not the window's.
        let why = plan(&s, &[], &request("set", "take_queue.join", Some(json!(" ")))).unwrap_err().to_string();
        assert!(why.contains("not a setting of the window"), "{why}");
        // Show reads a locked setting.
        let shipped: Value = serde_json::from_str(crate::SHIPPED_CONFIG).unwrap();
        let answer = show(&shipped, &s, Some("overlay_hotkey")).unwrap();
        assert!(answer["locked"].as_str().unwrap().contains("Command-backtick"));
        assert_eq!(answer["effective"], shipped["overlay_hotkey"]);
    }

    #[test]
    fn dashboard_scripts_are_profile_only() {
        let settings = json!({});
        for key in ["dashboards", "dashboards.X", "dashboards.X.script", "dashboards.X.style"] {
            let edit = request("set", key, Some(json!("globalThis.label = 'test'")));
            let why = plan(&settings, &[], &edit).unwrap_err().to_string();
            assert!(why.contains("locked") && why.contains("client profile"), "{key}: {why}");
        }
        let layer = layer_text(&json!({"dashboards":{"X":{"script":"globalThis.label = 'test'"}}}));
        assert!(read_layer(Some(layer.as_bytes())).is_err());
    }

    #[test]
    fn a_request_names_who_asked() {
        let mut r = request("set", "overlay_opacity", Some(json!(0.8)));
        r.as_object_mut().unwrap().remove("who");
        assert!(plan(&json!({}), &[], &r).unwrap_err().to_string().contains("\"who\""));
    }

    #[test]
    fn the_layer_merges_over_the_shipped_config() {
        let shipped: Value = serde_json::from_str(crate::SHIPPED_CONFIG).unwrap();
        let settings = json!({"transcript_style": {"scanner_motion": "linear"}});
        let answer = show(&shipped, &settings, Some("transcript_style.scanner_motion")).unwrap();
        assert_eq!(answer["effective"], "linear");
        assert_eq!(answer["yours"], "linear");
        let all = show(&shipped, &settings, None).unwrap();
        // The rest of transcript_style is the shipped one's.
        assert_eq!(all["effective"]["transcript_style"]["panel_fill"], shipped["transcript_style"]["panel_fill"]);
        assert!(all["effective"].get("take_queue").is_none(), "server settings are not shown as the window's");
        assert_eq!(read_layer(Some(layer_text(&settings).as_bytes())).unwrap(), settings);
        assert!(read_layer(Some(br#"{"version":2,"settings":{}}"#)).is_err());
    }

    #[test]
    fn transcript_fields_match_the_window_reader() {
        let reader = include_str!("../../../src/window_app.cpp").split_once("bool readTranscriptStyle(").unwrap().1;
        let fields = reader.split_once("unknown transcript_style field").unwrap().0;
        let mut keys: Vec<_> = fields.split("key != \"").skip(1)
            .map(|rest| rest.split_once('"').unwrap().0).collect();
        keys.sort_unstable();
        assert_eq!(keys.as_slice(), TRANSCRIPT_FIELDS);
    }

    // Every key the client's rules read is a client key, so the layer can set each one.
    #[test]
    fn every_client_key_is_known() {
        let files: &[(&str, &str)] = include!(concat!(env!("OUT_DIR"), "/rules.rs"));
        for (name, text) in files {
            if !(name.starts_with("client/") || *name == "client.star") {
                continue;
            }
            for pattern in ["config.get(\"", "config[\""] {
                for (at, _) in text.match_indices(pattern) {
                    let rest = &text[at + pattern.len()..];
                    let key = &rest[..rest.find('"').unwrap()];
                    if key == "nova_ais" {
                        continue; // the AI directory, which the window's reader fills, not a setting
                    }
                    assert!(CLIENT_KEYS.contains(&key), "{name} reads config key {key}, missing from CLIENT_KEYS");
                }
            }
        }
        for (key, _) in LOCKED {
            assert!(key_path(key).is_ok(), "locked key {key} is not a client key");
        }
    }

    // The product's name is written "nexus" in every fixed text a person reads (owner, 2026-12-02: "Always go \"nexus\"
    // not \"Nexus\""): no string in the rules or the shipped config says "Nexus", but a path or a name a program matches
    // on (~/NexusWorkspaces, Nexus.app). Plant: "Show or hide Nexus" in window.star.
    #[test]
    fn person_facing_text_says_nexus_lower_case() {
        let files: &[(&str, &str)] = include!(concat!(env!("OUT_DIR"), "/rules.rs"));
        let config = ("config.json", include_str!("../../rules/config.json"));
        let allowed = ["NexusWorkspaces", "Nexus.app"];
        for (name, text) in files.iter().copied().chain(std::iter::once(config)) {
            for (n, line) in text.lines().enumerate() {
                let code = if name.ends_with(".star") { line.split(" #").next().unwrap() } else { line };
                if code.trim_start().starts_with('#') {
                    continue;
                }
                // Each double-quoted literal on the line, escapes skipped.
                let mut chars = code.char_indices();
                while let Some((start, c)) = chars.next() {
                    if c != '"' {
                        continue;
                    }
                    let mut end = code.len();
                    while let Some((at, c)) = chars.next() {
                        if c == '\\' {
                            chars.next();
                        } else if c == '"' {
                            end = at;
                            break;
                        }
                    }
                    let literal = &code[start + 1..end];
                    let mut rest = literal.to_owned();
                    for a in allowed {
                        rest = rest.replace(a, "");
                    }
                    assert!(!rest.contains("Nexus"), "{name}:{}: \"{literal}\" says nexus; write nexus", n + 1);
                }
            }
        }
    }
}
