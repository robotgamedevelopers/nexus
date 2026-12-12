use std::fmt;

use allocative::Allocative;
use serde_json::{Map, Number, Value as JsonValue};
use starlark::any::ProvidesStaticType;
use starlark::environment::{GlobalsBuilder, Methods, MethodsBuilder};
use starlark::values::dict::DictRef;
use starlark::values::float::StarlarkFloat;
use starlark::values::list::ListRef;
use starlark::values::none::NoneType;
use starlark::values::record::Record;
use starlark::values::starlark_value_as_type::StarlarkValueAsType;
use starlark::values::structs::StructRef;
use starlark::values::tuple::TupleRef;
use starlark::values::{starlark_value, Heap, NoSerialize, StarlarkValue, Value, ValueLike};
use starlark::{methods_static, starlark_module, starlark_simple_value};

/// Opaque handle representing a vault secret inside Starlark.
/// Raw secret bytes never enter Starlark heaps or cross into Starlark values.
#[derive(Clone, PartialEq, Eq, ProvidesStaticType, NoSerialize, Allocative)]
pub struct SecretRef {
    handle: String,
    scope: String,
}

impl SecretRef {
    pub fn new(handle: String, scope: String) -> Self {
        Self { handle, scope }
    }

    pub fn handle(&self) -> &str {
        &self.handle
    }

    pub fn scope(&self) -> &str {
        &self.scope
    }
}

impl fmt::Debug for SecretRef {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "SecretRef({})", self.handle)
    }
}

impl fmt::Display for SecretRef {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "SecretRef({})", self.handle)
    }
}

starlark_simple_value!(SecretRef);
methods_static!(SECRET_REF_METHODS = secret_ref_methods);

#[starlark_value(type = "SecretRef")]
impl<'v> StarlarkValue<'v> for SecretRef {
    fn get_methods() -> Option<&'static Methods> {
        Some(SECRET_REF_METHODS.methods())
    }

    fn equals(&self, other: Value<'v>) -> starlark::Result<bool> {
        match other.downcast_ref::<SecretRef>() {
            Some(other_ref) => Ok(self == other_ref),
            None => Ok(false),
        }
    }
}

#[starlark_module]
fn secret_ref_methods(builder: &mut MethodsBuilder) {
    #[starlark(attribute)]
    fn handle<'v>(this: &'v SecretRef) -> anyhow::Result<&'v str> {
        Ok(this.handle())
    }

    #[starlark(attribute)]
    fn scope<'v>(this: &'v SecretRef) -> anyhow::Result<&'v str> {
        Ok(this.scope())
    }
}

#[starlark_module]
pub fn register_secret_ref_type(globals: &mut GlobalsBuilder) {
    const SecretRef: StarlarkValueAsType<crate::value::SecretRef> = StarlarkValueAsType::new();
}

/// Shared node and output-byte budget preventing exponential DAG ("billion laughs")
/// and aliased-string amplification DoS when walking Starlark or JSON containers.
pub const MAX_SERIALIZE_NODES: usize = 65_536;
pub const MAX_SERIALIZE_BYTES: usize = 16 * 1024 * 1024;

pub struct SerializeBudget {
    pub nodes_left: usize,
    pub bytes_left: usize,
}

impl Default for SerializeBudget {
    fn default() -> Self {
        Self {
            nodes_left: MAX_SERIALIZE_NODES,
            bytes_left: MAX_SERIALIZE_BYTES,
        }
    }
}

impl SerializeBudget {
    pub fn charge_node(&mut self, ctx: &str) -> anyhow::Result<()> {
        if self.nodes_left == 0 {
            anyhow::bail!("{}: value exceeds maximum serialized node budget ({})", ctx, MAX_SERIALIZE_NODES);
        }
        self.nodes_left -= 1;
        Ok(())
    }

    pub fn charge_bytes(&mut self, n: usize, ctx: &str) -> anyhow::Result<()> {
        if n > self.bytes_left {
            anyhow::bail!("{}: value exceeds maximum serialized byte budget ({})", ctx, MAX_SERIALIZE_BYTES);
        }
        self.bytes_left -= n;
        Ok(())
    }
}

/// Convert a Starlark runtime value into JSON for passing to host capabilities.
/// Translates opaque `SecretRef` values into `{"$secret_ref": handle}` so C++ host
/// capability handlers can resolve them without exposing secret bytes to Starlark.
pub fn starlark_to_host_json_with_heap<'v>(
    value: Value<'v>,
    depth: usize,
    heap: Option<Heap<'v>>,
) -> anyhow::Result<JsonValue> {
    let mut budget = SerializeBudget::default();
    starlark_to_host_json_with_heap_budgeted(value, depth, heap, &mut budget)
}

pub fn starlark_to_host_json_with_heap_budgeted<'v>(
    value: Value<'v>,
    depth: usize,
    heap: Option<Heap<'v>>,
    budget: &mut SerializeBudget,
) -> anyhow::Result<JsonValue> {
    if depth > 64 {
        anyhow::bail!("value exceeds maximum JSON nesting depth (64)");
    }
    budget.charge_node("host json")?;
    if value.is_none() {
        return Ok(JsonValue::Null);
    }
    if let Some(b) = value.unpack_bool() {
        return Ok(JsonValue::Bool(b));
    }
    if let Some(i) = value.unpack_i32() {
        return Ok(JsonValue::Number(Number::from(i)));
    }
    if value.get_type() == "int" {
        let s = value.to_str();
        if let Ok(n) = s.parse::<i64>() {
            return Ok(JsonValue::Number(Number::from(n)));
        }
        if let Ok(u) = s.parse::<u64>() {
            return Ok(JsonValue::Number(Number::from(u)));
        }
        anyhow::bail!("host json: integer out of 64-bit JSON range");
    }
    if let Some(f) = value.downcast_ref::<StarlarkFloat>() {
        let num = Number::from_f64(f.0)
            .ok_or_else(|| anyhow::anyhow!("host json: non-finite float cannot be serialized"))?;
        return Ok(JsonValue::Number(num));
    }
    if let Some(s) = value.unpack_str() {
        budget.charge_bytes(s.len(), "host json")?;
        return Ok(JsonValue::String(s.to_owned()));
    }
    if let Some(secret_ref) = value.downcast_ref::<SecretRef>() {
        budget.charge_bytes(secret_ref.handle().len(), "host json")?;
        let mut obj = Map::new();
        obj.insert(
            "$secret_ref".to_owned(),
            JsonValue::String(secret_ref.handle().to_owned()),
        );
        return Ok(JsonValue::Object(obj));
    }
    if let Some(list) = ListRef::from_value(value) {
        let mut out = Vec::with_capacity(list.len().min(budget.nodes_left));
        for item in list.iter() {
            out.push(starlark_to_host_json_with_heap_budgeted(item, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(tuple) = TupleRef::from_value(value) {
        let mut out = Vec::with_capacity(tuple.len().min(budget.nodes_left));
        for item in tuple.iter() {
            out.push(starlark_to_host_json_with_heap_budgeted(item, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(dict) = DictRef::from_value(value) {
        let mut out = Map::new();
        for (k, v) in dict.iter() {
            let key = k.unpack_str().ok_or_else(|| {
                anyhow::anyhow!("host dict keys must be strings, got {}", k.get_type())
            })?;
            budget.charge_bytes(key.len(), "host json")?;
            out.insert(key.to_owned(), starlark_to_host_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Some(st) = StructRef::from_value(value) {
        let mut out = Map::new();
        for (k, v) in st.iter() {
            budget.charge_bytes(k.as_str().len(), "host json")?;
            out.insert(k.as_str().to_owned(), starlark_to_host_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Some(rec) = Record::from_value(value) {
        let mut out = Map::new();
        for (k, v) in rec.iter() {
            budget.charge_bytes(k.len(), "host json")?;
            out.insert(k.to_owned(), starlark_to_host_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if value.get_type() == "enum" {
        let h = heap.ok_or_else(|| anyhow::anyhow!("host json: enum requires heap for budgeted serialization"))?;
        if let Ok(Some(inner)) = value.get_attr("value", h) {
            return starlark_to_host_json_with_heap_budgeted(inner, depth + 1, heap, budget);
        }
    }
    if value.get_type() == "namespace" {
        let h = heap.ok_or_else(|| anyhow::anyhow!("host json: namespace requires heap for budgeted serialization"))?;
        let mut out = Map::new();
        for k in value.dir_attr() {
            budget.charge_bytes(k.len(), "host json")?;
            if let Ok(Some(v)) = value.get_attr(&k, h) {
                out.insert(k, starlark_to_host_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
            }
        }
        return Ok(JsonValue::Object(out));
    }
    anyhow::bail!(
        "unsupported Starlark value type '{}' for host boundary",
        value.get_type()
    )
}

/// Convert JSON returned from host capabilities or callers into Starlark `Value`.
pub fn json_to_starlark<'v>(
    json: &JsonValue,
    heap: Heap<'v>,
    depth: usize,
) -> anyhow::Result<Value<'v>> {
    if depth > 64 {
        anyhow::bail!("JSON exceeds maximum nesting depth (64)");
    }
    match json {
        JsonValue::Null => Ok(Value::new_none()),
        JsonValue::Bool(b) => Ok(Value::new_bool(*b)),
        JsonValue::Number(n) => {
            if let Some(i) = n.as_i64() {
                if let Ok(i32_val) = i32::try_from(i) {
                    return Ok(heap.alloc(i32_val));
                }
                return Ok(heap.alloc(i));
            }
            if let Some(u) = n.as_u64() {
                if let Ok(i32_val) = i32::try_from(u) {
                    return Ok(heap.alloc(i32_val));
                }
                return Ok(heap.alloc(u));
            }
            if let Some(f) = n.as_f64() {
                return Ok(heap.alloc(f));
            }
            anyhow::bail!("unsupported JSON number {}", n)
        }
        JsonValue::String(s) => Ok(heap.alloc(s.as_str())),
        JsonValue::Array(items) => {
            let mut vals = Vec::with_capacity(items.len());
            for item in items {
                vals.push(json_to_starlark(item, heap, depth + 1)?);
            }
            Ok(heap.alloc(vals))
        }
        JsonValue::Object(map) => {
            let mut pairs = Vec::with_capacity(map.len());
            for (k, v) in map {
                let sv = json_to_starlark(v, heap, depth + 1)?;
                pairs.push((heap.alloc_str(k).to_value(), sv));
            }
            Ok(heap.alloc(starlark::values::dict::AllocDict(pairs)))
        }
    }
}

/// Convert a Starlark value to plain JSON (rejecting non-serializable values like `SecretRef`).
pub fn starlark_to_plain_json<'v>(value: Value<'v>, depth: usize) -> anyhow::Result<JsonValue> {
    starlark_to_plain_json_with_heap(value, depth, None)
}

pub fn starlark_to_plain_json_with_heap<'v>(
    value: Value<'v>,
    depth: usize,
    heap: Option<Heap<'v>>,
) -> anyhow::Result<JsonValue> {
    let mut budget = SerializeBudget::default();
    starlark_to_plain_json_with_heap_budgeted(value, depth, heap, &mut budget)
}

pub fn starlark_to_plain_json_with_heap_budgeted<'v>(
    value: Value<'v>,
    depth: usize,
    heap: Option<Heap<'v>>,
    budget: &mut SerializeBudget,
) -> anyhow::Result<JsonValue> {
    if depth > 64 {
        anyhow::bail!("value exceeds maximum JSON nesting depth (64)");
    }
    budget.charge_node("plain json")?;
    if value.is_none() || value.downcast_ref::<NoneType>().is_some() {
        return Ok(JsonValue::Null);
    }
    if let Some(b) = value.unpack_bool() {
        return Ok(JsonValue::Bool(b));
    }
    if let Some(i) = value.unpack_i32() {
        return Ok(JsonValue::Number(Number::from(i)));
    }
    if value.get_type() == "int" {
        let s = value.to_str();
        if let Ok(n) = s.parse::<i64>() {
            return Ok(JsonValue::Number(Number::from(n)));
        }
        if let Ok(u) = s.parse::<u64>() {
            return Ok(JsonValue::Number(Number::from(u)));
        }
        anyhow::bail!("plain json: integer out of 64-bit JSON range");
    }
    if let Some(f) = value.downcast_ref::<StarlarkFloat>() {
        let num = Number::from_f64(f.0)
            .ok_or_else(|| anyhow::anyhow!("plain json: non-finite float cannot be serialized"))?;
        return Ok(JsonValue::Number(num));
    }
    if let Some(s) = value.unpack_str() {
        budget.charge_bytes(s.len(), "plain json")?;
        return Ok(JsonValue::String(s.to_owned()));
    }
    if value.downcast_ref::<SecretRef>().is_some() {
        anyhow::bail!("SecretRef is opaque and cannot be serialized to plain JSON");
    }
    if let Some(list) = ListRef::from_value(value) {
        let mut out = Vec::with_capacity(list.len().min(budget.nodes_left));
        for item in list.iter() {
            out.push(starlark_to_plain_json_with_heap_budgeted(item, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(tuple) = TupleRef::from_value(value) {
        let mut out = Vec::with_capacity(tuple.len().min(budget.nodes_left));
        for item in tuple.iter() {
            out.push(starlark_to_plain_json_with_heap_budgeted(item, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(dict) = DictRef::from_value(value) {
        let mut out = Map::new();
        for (k, v) in dict.iter() {
            let key = k
                .unpack_str()
                .ok_or_else(|| anyhow::anyhow!("dict keys must be strings, got {}", k.get_type()))?;
            budget.charge_bytes(key.len(), "plain json")?;
            out.insert(key.to_owned(), starlark_to_plain_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Some(st) = StructRef::from_value(value) {
        let mut out = Map::new();
        for (k, v) in st.iter() {
            budget.charge_bytes(k.as_str().len(), "plain json")?;
            out.insert(k.as_str().to_owned(), starlark_to_plain_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Some(rec) = Record::from_value(value) {
        let mut out = Map::new();
        for (k, v) in rec.iter() {
            budget.charge_bytes(k.len(), "plain json")?;
            out.insert(k.to_owned(), starlark_to_plain_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if value.get_type() == "enum" {
        let h = heap.ok_or_else(|| anyhow::anyhow!("plain json: enum requires heap for budgeted serialization"))?;
        if let Ok(Some(inner)) = value.get_attr("value", h) {
            return starlark_to_plain_json_with_heap_budgeted(inner, depth + 1, heap, budget);
        }
    }
    if value.get_type() == "namespace" {
        let h = heap.ok_or_else(|| anyhow::anyhow!("plain json: namespace requires heap for budgeted serialization"))?;
        let mut out = Map::new();
        for k in value.dir_attr() {
            budget.charge_bytes(k.len(), "plain json")?;
            if let Ok(Some(v)) = value.get_attr(&k, h) {
                out.insert(k, starlark_to_plain_json_with_heap_budgeted(v, depth + 1, heap, budget)?);
            }
        }
        return Ok(JsonValue::Object(out));
    }
    anyhow::bail!("value of type '{}' is not JSON-serializable", value.get_type())
}
