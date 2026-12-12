use std::collections::HashMap;
use std::fmt::Write as _;

use anyhow::Context;
use serde_json::Value as JsonValue;
use starlark::values::dict::DictRef;
use starlark::values::float::StarlarkFloat;
use starlark::values::list::ListRef;
use starlark::values::none::NoneType;
use starlark::values::tuple::TupleRef;
use starlark::values::{Heap, Value, ValueLike};

use crate::value::{starlark_to_plain_json_with_heap_budgeted, SecretRef, SerializeBudget};

pub const NXUI_MAGIC: u32 = 0x4955_584E; // "NXUI" LE
pub const NXUI_VERSION: u32 = 1;
pub const INVALID_IDX: u32 = u32::MAX;

pub const MAX_UI_DEPTH: usize = 64;
pub const MAX_UI_NODES: usize = 16_384;
pub const MAX_UI_PROPS: usize = 65_536;
pub const MAX_UI_UTF8_BYTES: usize = 16 * 1024 * 1024;

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WidgetKind {
    // Layout / Chrome (0..11)
    Column = 0,
    Row = 1,
    Stack = 2,
    Split = 3,
    Grid = 4,
    Scroll = 5,
    Card = 6,
    Section = 7,
    Collapsible = 8,
    Tabs = 9,
    Modal = 10,
    Toolbar = 11,
    // Content / Data (12..18)
    Text = 12,
    Badge = 13,
    Markdown = 14,
    CodeDiff = 15,
    KvList = 16,
    DataTable = 17,
    EmptyState = 18,
    // Telemetry & Embedded Slots (19..25)
    CursorPip = 19,
    KnightRider = 20,
    Meter = 21,
    Sparkline = 22,
    LogStream = 23,
    TerminalSlot = 24,
    Composer = 25,
    // Interactive Controls (26..31)
    Button = 26,
    Toggle = 27,
    Segmented = 28,
    Select = 29,
    TextInput = 30,
    SearchInput = 31,
}

impl WidgetKind {
    pub fn from_name(name: &str) -> anyhow::Result<Self> {
        match name {
            "column" => Ok(Self::Column),
            "row" => Ok(Self::Row),
            "stack" => Ok(Self::Stack),
            "split" => Ok(Self::Split),
            "grid" => Ok(Self::Grid),
            "scroll" => Ok(Self::Scroll),
            "card" => Ok(Self::Card),
            "section" => Ok(Self::Section),
            "collapsible" => Ok(Self::Collapsible),
            "tabs" => Ok(Self::Tabs),
            "modal" => Ok(Self::Modal),
            "toolbar" => Ok(Self::Toolbar),
            "text" => Ok(Self::Text),
            "badge" => Ok(Self::Badge),
            "markdown" => Ok(Self::Markdown),
            "code_diff" => Ok(Self::CodeDiff),
            "kv_list" => Ok(Self::KvList),
            "data_table" => Ok(Self::DataTable),
            "empty_state" => Ok(Self::EmptyState),
            "cursor_pip" => Ok(Self::CursorPip),
            "knight_rider" => Ok(Self::KnightRider),
            "meter" => Ok(Self::Meter),
            "sparkline" => Ok(Self::Sparkline),
            "log_stream" => Ok(Self::LogStream),
            "terminal_slot" => Ok(Self::TerminalSlot),
            "composer" => Ok(Self::Composer),
            "button" => Ok(Self::Button),
            "toggle" => Ok(Self::Toggle),
            "segmented" => Ok(Self::Segmented),
            "select" => Ok(Self::Select),
            "text_input" => Ok(Self::TextInput),
            "search_input" => Ok(Self::SearchInput),
            other => anyhow::bail!("unknown UI widget kind '{}'", other),
        }
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Tone {
    Default = 0,
    Neutral = 1,
    Accent = 2,
    Good = 3,
    Warn = 4,
    Danger = 5,
}

impl Tone {
    pub fn from_name(name: &str) -> anyhow::Result<Self> {
        match name {
            "default" => Ok(Self::Default),
            "neutral" | "muted" => Ok(Self::Neutral),
            "accent" | "info" | "primary" => Ok(Self::Accent),
            "good" | "success" | "ok" => Ok(Self::Good),
            "warn" | "warning" => Ok(Self::Warn),
            "danger" | "error" | "critical" => Ok(Self::Danger),
            other => anyhow::bail!("unknown UI tone '{}'", other),
        }
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum IntentKind {
    Command = 0,
    SetLocal = 1,
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PropType {
    Null = 0,
    Bool = 1,
    I64 = 2,
    F64 = 3,
    Str = 4,
    Json = 5,
}

pub const FLAG_HAS_KEY: u16 = 1 << 0;
pub const FLAG_DISABLED: u16 = 1 << 1;
pub const FLAG_OPEN_OR_CHECKED: u16 = 1 << 2;
pub const FLAG_VIRTUALIZED: u16 = 1 << 3;
pub const FLAG_MONOSPACE: u16 = 1 << 4;
pub const FLAG_SELECTABLE: u16 = 1 << 5;
pub const FLAG_FOLLOW_TAIL: u16 = 1 << 6;
pub const FLAG_MULTILINE: u16 = 1 << 7;

#[derive(Clone, Copy)]
struct EncodedNode {
    kind: u8,
    tone: u8,
    flags: u16,
    id: u32,
    key_str: u32,
    label_str: u32,
    value_str: u32,
    action_idx: u32,
    parent_idx: u32,
    child_start: u32,
    child_count: u32,
    prop_start: u32,
    prop_count: u32,
    metric_a_bits: u32,
    metric_b_bits: u32,
}

#[derive(Clone, Copy)]
struct EncodedProp {
    key_str: u32,
    val_type: u8,
    raw: u64,
}

#[derive(Clone, Copy)]
struct EncodedCommand {
    id_str: u32,
    title_str: u32,
    handler_str: u32,
    shortcut_str: u32,
    capability_str: u32,
    confirm_str: u32,
    trace_action_str: u32,
    palette: u8,
}

#[derive(Clone, Copy)]
struct EncodedAction {
    kind: u8,
    has_confirm: u8,
    target_str: u32,
    payload_str: u32,
    confirm_title_str: u32,
    confirm_body_str: u32,
}

#[derive(Default)]
struct ArenaBuilder {
    nodes: Vec<EncodedNode>,
    child_indices: Vec<u32>,
    props: Vec<EncodedProp>,
    watches: Vec<u32>,
    commands: Vec<EncodedCommand>,
    actions: Vec<EncodedAction>,
    strings: HashMap<String, u32>,
    spans: Vec<(u32, u32)>,
    utf8: Vec<u8>,
    scratch_json: String,
    budget: SerializeBudget,
}

impl ArenaBuilder {
    fn intern_str(&mut self, s: &str) -> anyhow::Result<u32> {
        if let Some(&idx) = self.strings.get(s) {
            return Ok(idx);
        }
        let next_utf8 = self.utf8.len().checked_add(s.len()).ok_or_else(|| {
            anyhow::anyhow!("UI string pool overflow")
        })?;
        if next_utf8 > MAX_UI_UTF8_BYTES {
            anyhow::bail!(
                "UI string pool exceeded max size ({} > {})",
                next_utf8,
                MAX_UI_UTF8_BYTES
            );
        }
        let idx = u32::try_from(self.spans.len()).context("UI string count exceeds u32")?;
        let offset = u32::try_from(self.utf8.len()).context("UI string offset exceeds u32")?;
        let len = u32::try_from(s.len()).context("UI string len exceeds u32")?;
        self.utf8.extend_from_slice(s.as_bytes());
        self.spans.push((offset, len));
        self.strings.insert(s.to_owned(), idx);
        Ok(idx)
    }

    fn intern_opt_str(&mut self, s: Option<&str>) -> anyhow::Result<u32> {
        match s {
            Some(text) if !text.is_empty() => self.intern_str(text),
            _ => Ok(INVALID_IDX),
        }
    }

    fn intern_json(&mut self, v: &JsonValue) -> anyhow::Result<u32> {
        self.scratch_json.clear();
        let s = serde_json::to_string(v).context("JSON encoding failed")?;
        self.scratch_json.push_str(&s);
        let idx = self.intern_str(&self.scratch_json.clone())?;
        Ok(idx)
    }
}

fn reject_forbidden_value<'v>(value: Value<'v>, where_ctx: &str) -> anyhow::Result<()> {
    if value.downcast_ref::<SecretRef>().is_some() {
        anyhow::bail!(
            "SecretRef is opaque and forbidden in UI trees ({})",
            where_ctx
        );
    }
    if value.get_type() == "function" {
        anyhow::bail!(
            "functions/closures are forbidden in UI trees ({}); use ui.action(...) or ui.set_local(...)",
            where_ctx
        );
    }
    Ok(())
}

fn validate_plain_json_budgeted<'v>(
    value: Value<'v>,
    depth: usize,
    where_ctx: &str,
    heap: Option<Heap<'v>>,
    budget: &mut SerializeBudget,
) -> anyhow::Result<JsonValue> {
    if depth > MAX_UI_DEPTH {
        anyhow::bail!("UI value nesting depth exceeds {} ({})", MAX_UI_DEPTH, where_ctx);
    }
    budget.charge_node(where_ctx)?;
    reject_forbidden_value(value, where_ctx)?;
    if value.is_none() || value.downcast_ref::<NoneType>().is_some() {
        return Ok(JsonValue::Null);
    }
    if let Some(b) = value.unpack_bool() {
        return Ok(JsonValue::Bool(b));
    }
    if let Some(i) = value.unpack_i32() {
        return Ok(JsonValue::from(i));
    }
    if let Some(f) = value.downcast_ref::<StarlarkFloat>() {
        if !f.0.is_finite() {
            anyhow::bail!("non-finite float in UI value ({})", where_ctx);
        }
        let num = serde_json::Number::from_f64(f.0)
            .ok_or_else(|| anyhow::anyhow!("invalid float {} in {}", f.0, where_ctx))?;
        return Ok(JsonValue::Number(num));
    }
    if let Some(s) = value.unpack_str() {
        budget.charge_bytes(s.len(), where_ctx)?;
        return Ok(JsonValue::String(s.to_owned()));
    }
    if let Some(list) = ListRef::from_value(value) {
        let mut out = Vec::with_capacity(list.len().min(budget.nodes_left));
        for item in list.iter() {
            out.push(validate_plain_json_budgeted(item, depth + 1, where_ctx, heap, budget)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(tuple) = TupleRef::from_value(value) {
        let mut out = Vec::with_capacity(tuple.len().min(budget.nodes_left));
        for item in tuple.iter() {
            out.push(validate_plain_json_budgeted(item, depth + 1, where_ctx, heap, budget)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(dict) = DictRef::from_value(value) {
        let mut map = serde_json::Map::new();
        for (k, v) in dict.iter() {
            reject_forbidden_value(k, where_ctx)?;
            let ks = k
                .unpack_str()
                .ok_or_else(|| anyhow::anyhow!("dict keys must be strings ({})", where_ctx))?;
            budget.charge_bytes(ks.len(), where_ctx)?;
            map.insert(ks.to_owned(), validate_plain_json_budgeted(v, depth + 1, where_ctx, heap, budget)?);
        }
        return Ok(JsonValue::Object(map));
    }
    // Handles big Starlark integers, structs, and records safely; rejects arbitrary opaque objects cleanly.
    starlark_to_plain_json_with_heap_budgeted(value, depth, heap, budget).with_context(|| format!("in {}", where_ctx))
}

use std::cell::RefCell;

thread_local! {
    static ARENA_BUILDER: RefCell<ArenaBuilder> = RefCell::new(ArenaBuilder::default());
}

impl ArenaBuilder {
    fn reset(&mut self) {
        self.nodes.clear();
        self.child_indices.clear();
        self.props.clear();
        self.watches.clear();
        self.commands.clear();
        self.actions.clear();
        self.strings.clear();
        self.spans.clear();
        self.utf8.clear();
        self.scratch_json.clear();
        self.budget = SerializeBudget::default();
    }
}

fn expect_str<'v>(v: Value<'v>, field: &str) -> anyhow::Result<&'v str> {
    reject_forbidden_value(v, field)?;
    v.unpack_str()
        .ok_or_else(|| anyhow::anyhow!("expected string for '{}', got {}", field, v.get_type()))
}

fn parse_bool<'v>(v: Value<'v>, field: &str, default_val: bool) -> anyhow::Result<bool> {
    if v.is_none() {
        return Ok(default_val);
    }
    reject_forbidden_value(v, field)?;
    v.unpack_bool().ok_or_else(|| {
        anyhow::anyhow!("expected bool for '{}', got {}", field, v.get_type())
    })
}

fn parse_f32<'v>(builder: &mut ArenaBuilder, v: Value<'v>, field: &str, default_val: f32, heap: Option<Heap<'v>>) -> anyhow::Result<f32> {
    if v.is_none() {
        return Ok(default_val);
    }
    reject_forbidden_value(v, field)?;
    if let Some(i) = v.unpack_i32() {
        return Ok(i as f32);
    }
    if let Some(f) = v.downcast_ref::<StarlarkFloat>() {
        if !f.0.is_finite() {
            anyhow::bail!("non-finite float for '{}'", field);
        }
        return Ok(f.0 as f32);
    }
    let parsed = validate_plain_json_budgeted(v, 0, field, heap, &mut builder.budget)?;
    if let Some(f) = parsed.as_f64() {
        if !f.is_finite() {
            anyhow::bail!("non-finite number for '{}'", field);
        }
        return Ok(f as f32);
    }
    anyhow::bail!("expected number for '{}', got {}", field, v.get_type())
}

fn scalar_to_opt_string<'v>(builder: &mut ArenaBuilder, v: Value<'v>, field: &str, heap: Option<Heap<'v>>) -> anyhow::Result<Option<String>> {
    if v.is_none() {
        return Ok(None);
    }
    reject_forbidden_value(v, field)?;
    if let Some(s) = v.unpack_str() {
        return Ok(if s.is_empty() {
            None
        } else {
            Some(s.to_owned())
        });
    }
    if let Some(b) = v.unpack_bool() {
        return Ok(Some(if b { "true" } else { "false" }.to_owned()));
    }
    if let Some(i) = v.unpack_i32() {
        let mut s = String::new();
        let _ = write!(&mut s, "{}", i);
        return Ok(Some(s));
    }
    if let Some(f) = v.downcast_ref::<StarlarkFloat>() {
        if !f.0.is_finite() {
            anyhow::bail!("non-finite float in '{}'", field);
        }
        let mut s = String::new();
        let _ = write!(&mut s, "{}", f.0);
        return Ok(Some(s));
    }
    let json = validate_plain_json_budgeted(v, 0, field, heap, &mut builder.budget)?;
    Ok(Some(json.to_string()))
}

fn encode_action<'v>(builder: &mut ArenaBuilder, val: Value<'v>, heap: Option<Heap<'v>>) -> anyhow::Result<u32> {
    reject_forbidden_value(val, "action")?;
    let dict = DictRef::from_value(val)
        .ok_or_else(|| anyhow::anyhow!("action must be a dict, got {}", val.get_type()))?;

    let mut kind = IntentKind::Command as u8;
    let mut target_val: Option<Value<'v>> = None;
    let mut payload_val: Option<Value<'v>> = None;
    let mut confirm_val: Option<Value<'v>> = None;

    for (k, v) in dict.iter() {
        if let Some(ks) = k.unpack_str() {
            match ks {
                "kind" if !v.is_none() => {
                    kind = match expect_str(v, "action.kind")? {
                        "command" | "action" => IntentKind::Command as u8,
                        "set_local" => IntentKind::SetLocal as u8,
                        other => anyhow::bail!("unknown action intent kind '{}'", other),
                    };
                }
                "target" | "command" => target_val = Some(v),
                "payload" | "args" => {
                    if payload_val.is_none() || !v.is_none() {
                        payload_val = Some(v);
                    }
                }
                "confirm" => confirm_val = Some(v),
                _ => {}
            }
        }
    }

    let tval = target_val.ok_or_else(|| anyhow::anyhow!("action missing 'target'"))?;
    let target = expect_str(tval, "action.target")?;
    if target.is_empty() {
        anyhow::bail!("action 'target' must not be empty");
    }
    let target_str = builder.intern_str(target)?;

    let payload_str = match payload_val {
        None => INVALID_IDX,
        Some(v) if v.is_none() => INVALID_IDX,
        Some(v) => {
            let j = validate_plain_json_budgeted(v, 0, "action.payload", heap, &mut builder.budget)?;
            builder.intern_json(&j)?
        }
    };

    let mut has_confirm = 0u8;
    let mut confirm_title_str = INVALID_IDX;
    let mut confirm_body_str = INVALID_IDX;
    if let Some(cval) = confirm_val {
        if !cval.is_none() {
            reject_forbidden_value(cval, "action.confirm")?;
            has_confirm = 1;
            if let Some(s) = cval.unpack_str() {
                confirm_title_str = builder.intern_opt_str(Some(s))?;
            } else if let Some(cd) = DictRef::from_value(cval) {
                for (ck, cv) in cd.iter() {
                    if let Some(cks) = ck.unpack_str() {
                        match cks {
                            "title" if !cv.is_none() => {
                                confirm_title_str = builder.intern_opt_str(Some(expect_str(cv, "action.confirm.title")?))?;
                            }
                            "body" if !cv.is_none() => {
                                confirm_body_str = builder.intern_opt_str(Some(expect_str(cv, "action.confirm.body")?))?;
                            }
                            _ => {}
                        }
                    }
                }
            } else {
                anyhow::bail!("action.confirm must be str, dict, or None");
            }
        }
    }

    let idx = u32::try_from(builder.actions.len()).context("action count exceeds u32")?;
    builder.actions.push(EncodedAction {
        kind,
        has_confirm,
        target_str,
        payload_str,
        confirm_title_str,
        confirm_body_str,
    });
    Ok(idx)
}

fn encode_prop<'v>(
    builder: &mut ArenaBuilder,
    key: &str,
    v: Value<'v>,
    heap: Option<Heap<'v>>,
) -> anyhow::Result<EncodedProp> {
    if builder.props.len() >= MAX_UI_PROPS {
        anyhow::bail!("UI property count exceeded limit ({})", MAX_UI_PROPS);
    }
    reject_forbidden_value(v, key)?;
    let key_str = builder.intern_str(key)?;

    if v.is_none() {
        return Ok(EncodedProp {
            key_str,
            val_type: PropType::Null as u8,
            raw: 0,
        });
    }
    if let Some(b) = v.unpack_bool() {
        return Ok(EncodedProp {
            key_str,
            val_type: PropType::Bool as u8,
            raw: u64::from(b),
        });
    }
    if let Some(i) = v.unpack_i32() {
        return Ok(EncodedProp {
            key_str,
            val_type: PropType::I64 as u8,
            raw: (i as i64) as u64,
        });
    }
    if let Some(f) = v.downcast_ref::<StarlarkFloat>() {
        if !f.0.is_finite() {
            anyhow::bail!("non-finite float prop '{}'", key);
        }
        return Ok(EncodedProp {
            key_str,
            val_type: PropType::F64 as u8,
            raw: f.0.to_bits(),
        });
    }
    if let Some(s) = v.unpack_str() {
        let s_idx = builder.intern_str(s)?;
        return Ok(EncodedProp {
            key_str,
            val_type: PropType::Str as u8,
            raw: u64::from(s_idx),
        });
    }

    let j = validate_plain_json_budgeted(v, 0, key, heap, &mut builder.budget)?;
    match &j {
        JsonValue::Null => Ok(EncodedProp {
            key_str,
            val_type: PropType::Null as u8,
            raw: 0,
        }),
        JsonValue::Bool(b) => Ok(EncodedProp {
            key_str,
            val_type: PropType::Bool as u8,
            raw: u64::from(*b),
        }),
        JsonValue::Number(n) => {
            if let Some(i) = n.as_i64() {
                Ok(EncodedProp {
                    key_str,
                    val_type: PropType::I64 as u8,
                    raw: i as u64,
                })
            } else if let Some(f) = n.as_f64() {
                if !f.is_finite() {
                    anyhow::bail!("non-finite float prop '{}'", key);
                }
                Ok(EncodedProp {
                    key_str,
                    val_type: PropType::F64 as u8,
                    raw: f.to_bits(),
                })
            } else {
                let s_idx = builder.intern_json(&j)?;
                Ok(EncodedProp {
                    key_str,
                    val_type: PropType::Json as u8,
                    raw: u64::from(s_idx),
                })
            }
        }
        JsonValue::String(s) => {
            let s_idx = builder.intern_str(s)?;
            Ok(EncodedProp {
                key_str,
                val_type: PropType::Str as u8,
                raw: u64::from(s_idx),
            })
        }
        _ => {
            let s_idx = builder.intern_json(&j)?;
            Ok(EncodedProp {
                key_str,
                val_type: PropType::Json as u8,
                raw: u64::from(s_idx),
            })
        }
    }
}

fn encode_node<'v>(
    builder: &mut ArenaBuilder,
    val: Value<'v>,
    parent_idx: u32,
    depth: usize,
    heap: Option<Heap<'v>>,
) -> anyhow::Result<u32> {
    if depth > MAX_UI_DEPTH {
        anyhow::bail!("UI tree depth exceeded limit ({})", MAX_UI_DEPTH);
    }
    if builder.nodes.len() >= MAX_UI_NODES {
        anyhow::bail!("UI node count exceeded limit ({})", MAX_UI_NODES);
    }
    reject_forbidden_value(val, "node")?;
    let dict = DictRef::from_value(val)
        .ok_or_else(|| anyhow::anyhow!("UI node must be a dict, got {}", val.get_type()))?;

    let mut kind_opt: Option<&'v str> = None;
    let mut tone_opt: Option<&'v str> = None;
    let mut key_opt: Option<&'v str> = None;
    let mut label_opt: Option<&'v str> = None;
    let mut value_val: Option<Value<'v>> = None;
    let mut explicit_id_val: Option<Value<'v>> = None;
    let mut action_val: Option<Value<'v>> = None;
    let mut props_val: Option<Value<'v>> = None;
    let mut children_val: Option<Value<'v>> = None;
    let mut flags = 0u16;
    let mut metric_a = 0.0f32;
    let mut metric_b = 0.0f32;

    for (k, v) in dict.iter() {
        if let Some(ks) = k.unpack_str() {
            match ks {
                "kind" | "type" if !v.is_none() => kind_opt = Some(expect_str(v, "node.kind")?),
                "tone" if !v.is_none() => tone_opt = Some(expect_str(v, "node.tone")?),
                "key" if !v.is_none() => key_opt = Some(expect_str(v, "node.key")?),
                "label" if !v.is_none() => label_opt = Some(expect_str(v, "node.label")?),
                "value" if !v.is_none() => value_val = Some(v),
                "id" if !v.is_none() => explicit_id_val = Some(v),
                "action" if !v.is_none() => action_val = Some(v),
                "props" if !v.is_none() => props_val = Some(v),
                "children" if !v.is_none() => children_val = Some(v),
                "disabled" => {
                    if parse_bool(v, "node.disabled", false)? {
                        flags |= FLAG_DISABLED;
                    }
                }
                "open" | "checked" => {
                    if parse_bool(v, ks, false)? {
                        flags |= FLAG_OPEN_OR_CHECKED;
                    }
                }
                "virtualized" => {
                    if parse_bool(v, "node.virtualized", false)? {
                        flags |= FLAG_VIRTUALIZED;
                    }
                }
                "monospace" => {
                    if parse_bool(v, "node.monospace", false)? {
                        flags |= FLAG_MONOSPACE;
                    }
                }
                "selectable" => {
                    if parse_bool(v, "node.selectable", false)? {
                        flags |= FLAG_SELECTABLE;
                    }
                }
                "follow_tail" => {
                    if parse_bool(v, "node.follow_tail", false)? {
                        flags |= FLAG_FOLLOW_TAIL;
                    }
                }
                "multiline" => {
                    if parse_bool(v, "node.multiline", false)? {
                        flags |= FLAG_MULTILINE;
                    }
                }
                "metric_a" => metric_a = parse_f32(builder, v, "node.metric_a", 0.0, heap)?,
                "metric_b" => metric_b = parse_f32(builder, v, "node.metric_b", 0.0, heap)?,
                _ => {}
            }
        }
    }

    if let Some(pv_dict) = props_val {
        if let Some(pdict) = DictRef::from_value(pv_dict) {
            for (pk, pv) in pdict.iter() {
                if let Some(pks) = pk.unpack_str() {
                    if pv.is_none() {
                        continue;
                    }
                    match pks {
                        "tone" if tone_opt.is_none() => tone_opt = Some(expect_str(pv, "node.props.tone")?),
                        "label" | "title" if label_opt.is_none() => {
                            if let Some(s) = pv.unpack_str() {
                                label_opt = Some(s);
                            }
                        }
                        "value" | "text" if value_val.is_none() => value_val = Some(pv),
                        "action" | "on_click" | "on_change" if action_val.is_none() => {
                            if DictRef::from_value(pv).is_some() {
                                action_val = Some(pv);
                            }
                        }
                        "disabled" => {
                            if parse_bool(pv, "node.props.disabled", false)? {
                                flags |= FLAG_DISABLED;
                            }
                        }
                        "open" | "checked" => {
                            if parse_bool(pv, pks, false)? {
                                flags |= FLAG_OPEN_OR_CHECKED;
                            }
                        }
                        _ => {}
                    }
                }
            }
        }
    }

    let kind_name = kind_opt.ok_or_else(|| anyhow::anyhow!("UI node missing 'kind'"))?;
    let kind = WidgetKind::from_name(kind_name)? as u8;
    let tone = Tone::from_name(tone_opt.unwrap_or("default"))? as u8;

    let key_str = builder.intern_opt_str(key_opt)?;
    if key_str != INVALID_IDX {
        flags |= FLAG_HAS_KEY;
    }
    let label_str = builder.intern_opt_str(label_opt)?;
    let value_str = match value_val {
        None => INVALID_IDX,
        Some(v) => {
            if let Some(s) = v.unpack_str() {
                builder.intern_opt_str(Some(s))?
            } else {
                let opt = scalar_to_opt_string(builder, v, "node.value", heap)?;
                builder.intern_opt_str(opt.as_deref())?
            }
        }
    };

    let action_idx = match action_val {
        None => INVALID_IDX,
        Some(v) => encode_action(builder, v, heap)?,
    };

    let node_idx = u32::try_from(builder.nodes.len()).context("node count exceeds u32")?;
    let explicit_id = match explicit_id_val {
        None => node_idx.wrapping_add(1),
        Some(v) => {
            reject_forbidden_value(v, "node.id")?;
            let i = v.unpack_i32().ok_or_else(|| {
                anyhow::anyhow!("node.id must be integer, got {}", v.get_type())
            })?;
            if i < 0 {
                anyhow::bail!("node.id must be non-negative");
            }
            i as u32
        }
    };

    let prop_start = u32::try_from(builder.props.len()).context("prop count exceeds u32")?;
    let mut prop_count = 0u32;
    if let Some(pv_dict) = props_val {
        reject_forbidden_value(pv_dict, "node.props")?;
        let props_dict = DictRef::from_value(pv_dict).ok_or_else(|| {
            anyhow::anyhow!("node.props must be a dict, got {}", pv_dict.get_type())
        })?;
        for (pk, pv) in props_dict.iter() {
            reject_forbidden_value(pk, "node.props key")?;
            let pk_str = pk.unpack_str().ok_or_else(|| {
                anyhow::anyhow!("node.props keys must be strings, got {}", pk.get_type())
            })?;
            let encoded = encode_prop(builder, pk_str, pv, heap)?;
            builder.props.push(encoded);
            prop_count += 1;
        }
    }

    builder.nodes.push(EncodedNode {
        kind,
        tone,
        flags,
        id: explicit_id,
        key_str,
        label_str,
        value_str,
        action_idx,
        parent_idx,
        child_start: 0,
        child_count: 0,
        prop_start,
        prop_count,
        metric_a_bits: metric_a.to_bits(),
        metric_b_bits: metric_b.to_bits(),
    });

    if let Some(cv) = children_val {
        reject_forbidden_value(cv, "node.children")?;
        let mut direct_children: Vec<u32> = Vec::new();
        if let Some(list) = ListRef::from_value(cv) {
            if list.len() > 0 {
                direct_children.reserve(list.len());
                for ch in list.iter() {
                    if ch.is_none() {
                        continue;
                    }
                    let child_idx = encode_node(builder, ch, node_idx, depth + 1, heap)?;
                    direct_children.push(child_idx);
                }
            }
        } else if let Some(tuple) = TupleRef::from_value(cv) {
            if tuple.len() > 0 {
                direct_children.reserve(tuple.len());
                for ch in tuple.iter() {
                    if ch.is_none() {
                        continue;
                    }
                    let child_idx = encode_node(builder, ch, node_idx, depth + 1, heap)?;
                    direct_children.push(child_idx);
                }
            }
        } else {
            anyhow::bail!(
                "node.children must be a list or tuple, got {}",
                cv.get_type()
            );
        }

        if !direct_children.is_empty() {
            let child_start =
                u32::try_from(builder.child_indices.len()).context("child index count exceeds u32")?;
            let child_count =
                u32::try_from(direct_children.len()).context("node child count exceeds u32")?;
            builder.child_indices.extend(direct_children);
            let slot = &mut builder.nodes[node_idx as usize];
            slot.child_start = child_start;
            slot.child_count = child_count;
        }
    }

    Ok(node_idx)
}

fn encode_command<'v>(builder: &mut ArenaBuilder, val: Value<'v>, heap: Option<Heap<'v>>) -> anyhow::Result<EncodedCommand> {
    reject_forbidden_value(val, "command")?;
    let dict = DictRef::from_value(val)
        .ok_or_else(|| anyhow::anyhow!("command entry must be a dict, got {}", val.get_type()))?;

    let mut id_opt: Option<&'v str> = None;
    let mut title_opt: Option<&'v str> = None;
    let mut handler_opt: Option<&'v str> = None;
    let mut shortcut_opt: Option<&'v str> = None;
    let mut capability_opt: Option<&'v str> = None;
    let mut confirm_val: Option<Value<'v>> = None;
    let mut trace_action_opt: Option<&'v str> = None;
    let mut palette = 1u8;

    for (k, v) in dict.iter() {
        if let Some(ks) = k.unpack_str() {
            match ks {
                "id" if !v.is_none() => id_opt = Some(expect_str(v, "command.id")?),
                "title" if !v.is_none() => title_opt = Some(expect_str(v, "command.title")?),
                "handler" | "handler_intent" if !v.is_none() => handler_opt = Some(expect_str(v, "command.handler")?),
                "shortcut" if !v.is_none() => shortcut_opt = Some(expect_str(v, "command.shortcut")?),
                "capability" if !v.is_none() => capability_opt = Some(expect_str(v, "command.capability")?),
                "confirm" if !v.is_none() => confirm_val = Some(v),
                "trace_action" if !v.is_none() => trace_action_opt = Some(expect_str(v, "command.trace_action")?),
                "palette" => palette = if parse_bool(v, "command.palette", true)? { 1 } else { 0 },
                _ => {}
            }
        }
    }

    let id = id_opt.ok_or_else(|| anyhow::anyhow!("command missing 'id'"))?;
    if id.is_empty() {
        anyhow::bail!("command 'id' must not be empty");
    }
    let id_str = builder.intern_str(id)?;
    let title_str = builder.intern_opt_str(title_opt)?;
    let handler_str = builder.intern_opt_str(handler_opt)?;
    let shortcut_str = builder.intern_opt_str(shortcut_opt)?;
    let capability_str = builder.intern_opt_str(capability_opt)?;
    let confirm_str = match confirm_val {
        None => INVALID_IDX,
        Some(v) => {
            reject_forbidden_value(v, "command.confirm")?;
            if let Some(s) = v.unpack_str() {
                builder.intern_opt_str(Some(s))?
            } else {
                let j = validate_plain_json_budgeted(v, 0, "command.confirm", heap, &mut builder.budget)?;
                builder.intern_json(&j)?
            }
        }
    };
    let trace_action_str = builder.intern_opt_str(trace_action_opt)?;

    Ok(EncodedCommand {
        id_str,
        title_str,
        handler_str,
        shortcut_str,
        capability_str,
        confirm_str,
        trace_action_str,
        palette,
    })
}

pub fn encode_surface_to_bytes_with_heap<'v>(surface: Value<'v>, out: &mut Vec<u8>, heap: Option<Heap<'v>>) -> anyhow::Result<()> {
    out.clear();
    reject_forbidden_value(surface, "surface")?;
    let dict = DictRef::from_value(surface)
        .ok_or_else(|| anyhow::anyhow!("surface return value must be a dict, got {}", surface.get_type()))?;

    ARENA_BUILDER.with(|cell| -> anyhow::Result<()> {
        let mut builder = cell.borrow_mut();
        builder.reset();

        let mut id_opt: Option<&'v str> = None;
        let mut title_opt: Option<&'v str> = None;
        let mut local_defaults_val: Option<Value<'v>> = None;
        let mut tokens_val: Option<Value<'v>> = None;
        let mut watches_val: Option<Value<'v>> = None;
        let mut commands_val: Option<Value<'v>> = None;
        let mut root_val: Option<Value<'v>> = None;

        for (k, v) in dict.iter() {
            if let Some(ks) = k.unpack_str() {
                match ks {
                    "id" if !v.is_none() => id_opt = Some(expect_str(v, "surface.id")?),
                    "title" if !v.is_none() => title_opt = Some(expect_str(v, "surface.title")?),
                    "local_defaults" if !v.is_none() => local_defaults_val = Some(v),
                    "tokens" if !v.is_none() => tokens_val = Some(v),
                    "watches" if !v.is_none() => watches_val = Some(v),
                    "commands" if !v.is_none() => commands_val = Some(v),
                    "root" if !v.is_none() => root_val = Some(v),
                    _ => {}
                }
            }
        }

        let mut direct_widget = false;
        if id_opt.is_none() && root_val.is_none() {
            for (k, v) in dict.iter() {
                if let Some(ks) = k.unpack_str() {
                    if (ks == "type" || ks == "kind") && !v.is_none() {
                        direct_widget = true;
                        break;
                    }
                }
            }
            if direct_widget {
                id_opt = Some("workspace.root");
                root_val = Some(surface);
            }
        }
        let surface_id =
            id_opt.ok_or_else(|| anyhow::anyhow!("surface missing required 'id'"))?;
        if surface_id.is_empty() {
            anyhow::bail!("surface 'id' must not be empty");
        }
        let surface_id_str = builder.intern_str(surface_id)?;
        let title_str = builder.intern_opt_str(title_opt)?;

        let local_defaults_str = match local_defaults_val {
            None => INVALID_IDX,
            Some(v) => {
                let j = validate_plain_json_budgeted(v, 0, "surface.local_defaults", heap, &mut builder.budget)?;
                if !j.is_object() {
                    anyhow::bail!("surface.local_defaults must be a dict");
                }
                builder.intern_json(&j)?
            }
        };

        let tokens_json_str = match tokens_val {
            None => INVALID_IDX,
            Some(v) => {
                let j = validate_plain_json_budgeted(v, 0, "surface.tokens", heap, &mut builder.budget)?;
                if !j.is_object() {
                    anyhow::bail!("surface.tokens must be a dict");
                }
                builder.intern_json(&j)?
            }
        };

        if let Some(wv) = watches_val {
            reject_forbidden_value(wv, "surface.watches")?;
            if let Some(list) = ListRef::from_value(wv) {
                for w in list.iter() {
                    let s = expect_str(w, "surface.watches[]")?;
                    if s.is_empty() {
                        anyhow::bail!("surface.watches cannot contain empty prefix");
                    }
                    let idx = builder.intern_str(s)?;
                    builder.watches.push(idx);
                }
            } else if let Some(tuple) = TupleRef::from_value(wv) {
                for w in tuple.iter() {
                    let s = expect_str(w, "surface.watches[]")?;
                    if s.is_empty() {
                        anyhow::bail!("surface.watches cannot contain empty prefix");
                    }
                    let idx = builder.intern_str(s)?;
                    builder.watches.push(idx);
                }
            } else {
                anyhow::bail!("surface.watches must be a list or tuple");
            }
        }

        if let Some(cv) = commands_val {
            reject_forbidden_value(cv, "surface.commands")?;
            if let Some(list) = ListRef::from_value(cv) {
                for c in list.iter() {
                    let cmd = encode_command(&mut builder, c, heap)?;
                    builder.commands.push(cmd);
                }
            } else if let Some(tuple) = TupleRef::from_value(cv) {
                for c in tuple.iter() {
                    let cmd = encode_command(&mut builder, c, heap)?;
                    builder.commands.push(cmd);
                }
            } else {
                anyhow::bail!("surface.commands must be a list or tuple");
            }
        }

        let rval = root_val.ok_or_else(|| anyhow::anyhow!("surface missing 'root' widget"))?;
        let root_node_idx = encode_node(&mut builder, rval, INVALID_IDX, 0, heap)?;

        let total_bytes = 60usize
            + builder.nodes.len() * 52
            + builder.child_indices.len() * 4
            + builder.props.len() * 16
            + builder.watches.len() * 4
            + builder.commands.len() * 32
            + builder.actions.len() * 20
            + builder.spans.len() * 8
            + builder.utf8.len();
        out.reserve(total_bytes);

        let write_u32 = |buf: &mut Vec<u8>, v: u32| buf.extend_from_slice(&v.to_le_bytes());
        let write_u16 = |buf: &mut Vec<u8>, v: u16| buf.extend_from_slice(&v.to_le_bytes());
        let write_u64 = |buf: &mut Vec<u8>, v: u64| buf.extend_from_slice(&v.to_le_bytes());

        // Header: 15 * u32 = 60 bytes
        write_u32(out, NXUI_MAGIC);
        write_u32(out, NXUI_VERSION);
        write_u32(out, surface_id_str);
        write_u32(out, title_str);
        write_u32(out, local_defaults_str);
        write_u32(out, tokens_json_str);
        write_u32(out, root_node_idx);
        write_u32(out, u32::try_from(builder.nodes.len())?);
        write_u32(out, u32::try_from(builder.props.len())?);
        write_u32(out, u32::try_from(builder.child_indices.len())?);
        write_u32(out, u32::try_from(builder.watches.len())?);
        write_u32(out, u32::try_from(builder.commands.len())?);
        write_u32(out, u32::try_from(builder.actions.len())?);
        write_u32(out, u32::try_from(builder.spans.len())?);
        write_u32(out, u32::try_from(builder.utf8.len())?);

        for n in &builder.nodes {
            out.push(n.kind);
            out.push(n.tone);
            write_u16(out, n.flags);
            write_u32(out, n.id);
            write_u32(out, n.key_str);
            write_u32(out, n.label_str);
            write_u32(out, n.value_str);
            write_u32(out, n.action_idx);
            write_u32(out, n.parent_idx);
            write_u32(out, n.child_start);
            write_u32(out, n.child_count);
            write_u32(out, n.prop_start);
            write_u32(out, n.prop_count);
            write_u32(out, n.metric_a_bits);
            write_u32(out, n.metric_b_bits);
        }

        for &cidx in &builder.child_indices {
            write_u32(out, cidx);
        }

        for p in &builder.props {
            write_u32(out, p.key_str);
            out.push(p.val_type);
            out.push(0);
            out.push(0);
            out.push(0);
            write_u64(out, p.raw);
        }

        for &w in &builder.watches {
            write_u32(out, w);
        }

        for c in &builder.commands {
            write_u32(out, c.id_str);
            write_u32(out, c.title_str);
            write_u32(out, c.handler_str);
            write_u32(out, c.shortcut_str);
            write_u32(out, c.capability_str);
            write_u32(out, c.confirm_str);
            write_u32(out, c.trace_action_str);
            out.push(c.palette);
            out.push(0);
            out.push(0);
            out.push(0);
        }

        for a in &builder.actions {
            out.push(a.kind);
            out.push(a.has_confirm);
            write_u16(out, 0);
            write_u32(out, a.target_str);
            write_u32(out, a.payload_str);
            write_u32(out, a.confirm_title_str);
            write_u32(out, a.confirm_body_str);
        }

        for &(off, len) in &builder.spans {
            write_u32(out, off);
            write_u32(out, len);
        }

        out.extend_from_slice(&builder.utf8);
        Ok(())
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use starlark::environment::{GlobalsBuilder, Module};
    use starlark::eval::Evaluator;
    use starlark::syntax::{AstModule, Dialect};

    use crate::value::register_secret_ref_type;

    fn read_u32(bytes: &[u8], off: usize) -> u32 {
        u32::from_le_bytes(bytes[off..off + 4].try_into().unwrap())
    }

    #[test]
    fn encode_surface_with_dedup_props_and_actions() {
        let mut gb = GlobalsBuilder::standard();
        register_secret_ref_type(&mut gb);
        let globals = gb.build();
        let ast = AstModule::parse(
            "ui_test.star",
            r###"
def build():
    return {
        "id": "sprint.board",
        "title": "Sprint",
        "watches": ["sprint/cards/", "fleet/machines/"],
        "local_defaults": {"sort": "priority"},
        "tokens": {"accent": "#58a6ff"},
        "commands": [{
            "id": "sprint.land",
            "title": "Land Ready",
            "handler": "land_ready",
            "shortcut": "Cmd+Return",
            "capability": "store_txn",
            "palette": True,
        }],
        "root": {
            "kind": "column",
            "key": "root",
            "children": [
                {
                    "kind": "badge",
                    "key": "b1",
                    "tone": "good",
                    "label": "Done",
                    "value": 42,
                    "action": {"kind": "command", "target": "sprint.land", "payload": {"id": 7}},
                    "props": {"tag": "same", "ratio": 0.5, "active": True},
                },
                {
                    "kind": "text",
                    "key": "t1",
                    "label": "Done",
                    "value": "OK",
                    "props": {"tag": "same"},
                },
            ],
        },
    }
build()
"###
            .to_owned(),
            &Dialect::Standard,
        )
        .unwrap();

        Module::with_temp_heap(|module| {
            let mut eval = Evaluator::new(&module);
            let val = eval.eval_module(ast, &globals).unwrap();

            let mut buf = Vec::new();
            encode_surface_to_bytes_with_heap(val, &mut buf, None).unwrap();
            assert_eq!(read_u32(&buf, 0), NXUI_MAGIC);
            assert_eq!(read_u32(&buf, 4), NXUI_VERSION);
            assert_eq!(read_u32(&buf, 28), 3); // node_count
            assert_eq!(read_u32(&buf, 32), 4); // prop_count
            assert_eq!(read_u32(&buf, 36), 2); // child_idx_count
            assert_eq!(read_u32(&buf, 40), 2); // watch_count
            assert_eq!(read_u32(&buf, 44), 1); // command_count
            assert_eq!(read_u32(&buf, 48), 1); // action_count
        });
    }

    #[test]
    fn rejects_secret_ref_and_closure_anywhere() {
        let mut gb = GlobalsBuilder::standard();
        register_secret_ref_type(&mut gb);
        let globals = gb.build();

        let ast1 = AstModule::parse(
            "bad_secret.star",
            r###"
def mk(sec):
    return {
        "id": "x",
        "root": {
            "kind": "card",
            "children": [{"kind": "text", "label": "leak", "props": {"bad": sec}}],
        },
    }
"###
            .to_owned(),
            &Dialect::Standard,
        )
        .unwrap();
        Module::with_temp_heap(|m1| {
            let secret = crate::value::SecretRef::new("opaque:k1".to_owned(), "test".to_owned());
            let sref_val = m1.heap().alloc_simple(secret);
            let mut eval = Evaluator::new(&m1);
            eval.eval_module(ast1, &globals).unwrap();
            let mk_fn = m1.get("mk").unwrap();
            let tree = eval.eval_function(mk_fn, &[sref_val], &[]).unwrap();
            let mut buf = Vec::new();
            let err = encode_surface_to_bytes_with_heap(tree, &mut buf, None).unwrap_err();
            assert!(err.to_string().contains("SecretRef"), "got {}", err);
        });

        let ast2 = AstModule::parse(
            "bad_closure.star",
            r###"
def mk():
    return {
        "id": "x",
        "root": {"kind": "button", "label": "Click", "action": {"target": "x", "payload": lambda: 1}},
    }
mk()
"###
            .to_owned(),
            &Dialect::Standard,
        )
        .unwrap();
        Module::with_temp_heap(|m2| {
            let mut eval2 = Evaluator::new(&m2);
            let tree2 = eval2.eval_module(ast2, &globals).unwrap();
            let mut buf2 = Vec::new();
            let err2 = encode_surface_to_bytes_with_heap(tree2, &mut buf2, None).unwrap_err();
            assert!(
                err2.to_string().contains("closure") || err2.to_string().contains("function"),
                "got {}",
                err2
            );
        });
    }

    #[test]
    fn all_32_widget_kinds_parse() {
        let names = [
            "column", "row", "stack", "split", "grid", "scroll", "card", "section",
            "collapsible", "tabs", "modal", "toolbar", "text", "badge", "markdown",
            "code_diff", "kv_list", "data_table", "empty_state", "cursor_pip",
            "knight_rider", "meter", "sparkline", "log_stream", "terminal_slot",
            "composer", "button", "toggle", "segmented", "select", "text_input",
            "search_input",
        ];
        assert_eq!(names.len(), 32);
        for (idx, name) in names.iter().enumerate() {
            assert_eq!(WidgetKind::from_name(name).unwrap() as usize, idx);
        }
    }
}
