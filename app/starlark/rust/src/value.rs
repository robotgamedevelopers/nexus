use std::fmt;

use allocative::Allocative;
use serde_json::{Map, Number, Value as JsonValue};
use starlark::any::ProvidesStaticType;
use starlark::environment::{GlobalsBuilder, Methods, MethodsBuilder};
use starlark::values::dict::DictRef;
use starlark::values::list::ListRef;
use starlark::values::none::NoneType;
use starlark::values::starlark_value_as_type::StarlarkValueAsType;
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

/// Convert a Starlark runtime value into JSON for passing to host capabilities.
/// Translates opaque `SecretRef` values into `{"$secret_ref": handle}` so C++ host
/// capability handlers can resolve them without exposing secret bytes to Starlark.
pub fn starlark_to_host_json<'v>(value: Value<'v>, depth: usize) -> anyhow::Result<JsonValue> {
    if depth > 64 {
        anyhow::bail!("value exceeds maximum JSON nesting depth (64)");
    }
    if value.is_none() {
        return Ok(JsonValue::Null);
    }
    if let Some(b) = value.unpack_bool() {
        return Ok(JsonValue::Bool(b));
    }
    if let Some(i) = value.unpack_i32() {
        return Ok(JsonValue::Number(Number::from(i)));
    }
    if let Some(s) = value.unpack_str() {
        return Ok(JsonValue::String(s.to_owned()));
    }
    if let Some(secret_ref) = value.downcast_ref::<SecretRef>() {
        let mut obj = Map::new();
        obj.insert(
            "$secret_ref".to_owned(),
            JsonValue::String(secret_ref.handle().to_owned()),
        );
        return Ok(JsonValue::Object(obj));
    }
    if let Some(list) = ListRef::from_value(value) {
        let mut out = Vec::with_capacity(list.len());
        for item in list.iter() {
            out.push(starlark_to_host_json(item, depth + 1)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(tuple) = TupleRef::from_value(value) {
        let mut out = Vec::with_capacity(tuple.len());
        for item in tuple.iter() {
            out.push(starlark_to_host_json(item, depth + 1)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(dict) = DictRef::from_value(value) {
        let mut out = Map::new();
        for (k, v) in dict.iter() {
            let key = k.unpack_str().ok_or_else(|| {
                anyhow::anyhow!("host dict keys must be strings, got {}", k.get_type())
            })?;
            out.insert(key.to_owned(), starlark_to_host_json(v, depth + 1)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Ok(json_str) = value.to_json() {
        let parsed: JsonValue = serde_json::from_str(&json_str)?;
        return Ok(parsed);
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
    if depth > 64 {
        anyhow::bail!("value exceeds maximum JSON nesting depth (64)");
    }
    if value.is_none() || value.downcast_ref::<NoneType>().is_some() {
        return Ok(JsonValue::Null);
    }
    if let Some(b) = value.unpack_bool() {
        return Ok(JsonValue::Bool(b));
    }
    if let Some(i) = value.unpack_i32() {
        return Ok(JsonValue::Number(Number::from(i)));
    }
    if let Some(s) = value.unpack_str() {
        return Ok(JsonValue::String(s.to_owned()));
    }
    if value.downcast_ref::<SecretRef>().is_some() {
        anyhow::bail!("SecretRef is opaque and cannot be serialized to plain JSON");
    }
    if let Some(list) = ListRef::from_value(value) {
        let mut out = Vec::with_capacity(list.len());
        for item in list.iter() {
            out.push(starlark_to_plain_json(item, depth + 1)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(tuple) = TupleRef::from_value(value) {
        let mut out = Vec::with_capacity(tuple.len());
        for item in tuple.iter() {
            out.push(starlark_to_plain_json(item, depth + 1)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(dict) = DictRef::from_value(value) {
        let mut out = Map::new();
        for (k, v) in dict.iter() {
            let key = k
                .unpack_str()
                .ok_or_else(|| anyhow::anyhow!("dict keys must be strings, got {}", k.get_type()))?;
            out.insert(key.to_owned(), starlark_to_plain_json(v, depth + 1)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Ok(json_str) = value.to_json() {
        let parsed: JsonValue = serde_json::from_str(&json_str)?;
        return Ok(parsed);
    }
    anyhow::bail!("value of type '{}' is not JSON-serializable", value.get_type())
}
