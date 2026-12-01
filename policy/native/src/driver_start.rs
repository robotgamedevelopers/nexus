//! The AI launcher's one Starlark call (docs/launcher.md): a profile's policy.star, run once with the start's context
//! and the profile's config.json, answering `driver_start(context, config)`. The launcher (src/server/launcher.cpp) runs
//! it in a child process of its own, under its own CPU and memory limits, so nothing here outlives the call.
//!
//! It is the native twin of policy/nexus_policy.py `evaluate`, which runs the same file on the pure-Python Starlark
//! (the `starlark` package): the same names in scope (the language's built-ins, `json`, and `print` bound to None, so
//! a script names it and cannot call it), the context and config frozen, the same step and allocation budget in this
//! engine's units, and the answer described for the launcher to check as nexus_policy.py `settings` does. The shared
//! corpus (tests/launcher) holds the two to the same answers; docs/launcher.md lists where the engines differ.
use anyhow::{Result, anyhow, bail};
use serde_json::{Value as Json, json};
use starlark::codemap::FileSpanRef;
use starlark::environment::{GlobalsBuilder, LibraryExtension, Module};
use starlark::eval::{BeforeStmtFunc, BeforeStmtFuncDyn, Evaluator};
use starlark::starlark_module;
use starlark::syntax::{AstModule, Dialect};
use starlark::values::dict::{AllocDict, DictRef};
use starlark::values::float::StarlarkFloat;
use starlark::values::list::AllocList;
use starlark::values::none::NoneType;
use starlark::values::{Heap, Value};
use std::ffi::{CStr, CString, c_char};

// nexus_policy.py: max_steps=50000, max_allocs=2 MiB. This engine counts ticks and heap bytes, its own units.
const MAX_TICKS: u64 = 50_000;
const MAX_HEAP: u64 = 2 * 1024 * 1024;
// starlark-python's to_value refuses data nested deeper than this (values.py MAX_NESTING_DEPTH).
const MAX_DEPTH: usize = 256;

// The data the launcher hands over: JSON as the launcher's reader read it (src/server/launcher_json.h writes it back
// canonical), which may hold what Python's json module reads and serde does not: NaN, Infinity, integers of any size,
// and a key given twice already settled (the first place, the last value).
enum Data {
    Null,
    Bool(bool),
    Int(String),
    Float(f64),
    Str(String),
    List(Vec<Data>),
    Object(Vec<(String, Data)>),
}

struct Reader<'a> {
    text: &'a [u8],
    at: usize,
}

impl Reader<'_> {
    fn space(&mut self) {
        while self.at < self.text.len() && matches!(self.text[self.at], b' ' | b'\t' | b'\n' | b'\r') {
            self.at += 1;
        }
    }

    fn word(&mut self, word: &str) -> bool {
        if self.text[self.at..].starts_with(word.as_bytes()) {
            self.at += word.len();
            true
        } else {
            false
        }
    }

    fn value(&mut self, depth: usize) -> Result<Data> {
        if depth > MAX_DEPTH + 1 {
            bail!("to_value: input too deeply nested (>{MAX_DEPTH} levels)");
        }
        self.space();
        let Some(&c) = self.text.get(self.at) else { bail!("the launcher's data ended early") };
        match c {
            b'n' if self.word("null") => Ok(Data::Null),
            b't' if self.word("true") => Ok(Data::Bool(true)),
            b'f' if self.word("false") => Ok(Data::Bool(false)),
            b'N' if self.word("NaN") => Ok(Data::Float(f64::NAN)),
            b'I' if self.word("Infinity") => Ok(Data::Float(f64::INFINITY)),
            b'-' if self.word("-Infinity") => Ok(Data::Float(f64::NEG_INFINITY)),
            b'"' => Ok(Data::Str(self.string()?)),
            b'[' => {
                self.at += 1;
                let mut items = Vec::new();
                self.space();
                if self.word("]") {
                    return Ok(Data::List(items));
                }
                loop {
                    items.push(self.value(depth + 1)?);
                    self.space();
                    if self.word("]") {
                        return Ok(Data::List(items));
                    }
                    if !self.word(",") {
                        bail!("the launcher's data is not JSON");
                    }
                }
            }
            b'{' => {
                self.at += 1;
                let mut items: Vec<(String, Data)> = Vec::new();
                self.space();
                if self.word("}") {
                    return Ok(Data::Object(items));
                }
                loop {
                    self.space();
                    let key = self.string()?;
                    self.space();
                    if !self.word(":") {
                        bail!("the launcher's data is not JSON");
                    }
                    let value = self.value(depth + 1)?;
                    match items.iter_mut().find(|(k, _)| *k == key) {
                        Some(item) => item.1 = value,
                        None => items.push((key, value)),
                    }
                    self.space();
                    if self.word("}") {
                        return Ok(Data::Object(items));
                    }
                    if !self.word(",") {
                        bail!("the launcher's data is not JSON");
                    }
                }
            }
            _ => self.number(),
        }
    }

    fn number(&mut self) -> Result<Data> {
        let start = self.at;
        while self.at < self.text.len() && matches!(self.text[self.at], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9')
        {
            self.at += 1;
        }
        let text = std::str::from_utf8(&self.text[start..self.at])?;
        if text.is_empty() {
            bail!("the launcher's data is not JSON");
        }
        if text.contains(['.', 'e', 'E']) {
            Ok(Data::Float(text.parse()?))
        } else {
            Ok(Data::Int(text.to_owned()))
        }
    }

    fn string(&mut self) -> Result<String> {
        if !self.word("\"") {
            bail!("the launcher's data is not JSON");
        }
        let mut out = String::new();
        loop {
            let Some(&c) = self.text.get(self.at) else { bail!("the launcher's data ended early") };
            self.at += 1;
            match c {
                b'"' => return Ok(out),
                b'\\' => {
                    let Some(&e) = self.text.get(self.at) else { bail!("the launcher's data ended early") };
                    self.at += 1;
                    match e {
                        b'"' => out.push('"'),
                        b'\\' => out.push('\\'),
                        b'/' => out.push('/'),
                        b'b' => out.push('\u{8}'),
                        b'f' => out.push('\u{c}'),
                        b'n' => out.push('\n'),
                        b'r' => out.push('\r'),
                        b't' => out.push('\t'),
                        b'u' => {
                            let high = self.hex()?;
                            let code = if (0xd800..0xdc00).contains(&high) && self.text[self.at..].starts_with(b"\\u")
                            {
                                let save = self.at;
                                self.at += 2;
                                let low = self.hex()?;
                                if (0xdc00..0xe000).contains(&low) {
                                    0x10000 + ((high - 0xd800) << 10) + (low - 0xdc00)
                                } else {
                                    self.at = save;
                                    high
                                }
                            } else {
                                high
                            };
                            // A lone surrogate is no character here (Python keeps it in a str): U+FFFD stands in.
                            out.push(char::from_u32(code).unwrap_or('\u{fffd}'));
                        }
                        _ => bail!("the launcher's data is not JSON"),
                    }
                }
                _ => {
                    // Copy the whole UTF-8 sequence this byte starts.
                    let len = match c {
                        0x00..=0x7f => 1,
                        0xc0..=0xdf => 2,
                        0xe0..=0xef => 3,
                        _ => 4,
                    };
                    let end = (self.at - 1 + len).min(self.text.len());
                    out.push_str(std::str::from_utf8(&self.text[self.at - 1..end])?);
                    self.at = end;
                }
            }
        }
    }

    fn hex(&mut self) -> Result<u32> {
        let digits = self.text.get(self.at..self.at + 4).ok_or_else(|| anyhow!("the launcher's data ended early"))?;
        self.at += 4;
        Ok(u32::from_str_radix(std::str::from_utf8(digits)?, 16)?)
    }
}

fn read(text: &str) -> Result<Data> {
    let mut reader = Reader { text: text.as_bytes(), at: 0 };
    let value = reader.value(0)?;
    reader.space();
    if reader.at != reader.text.len() {
        bail!("the launcher's data is not JSON");
    }
    Ok(value)
}

fn alloc<'v>(data: &Data, heap: Heap<'v>) -> Result<Value<'v>> {
    Ok(match data {
        Data::Null => Value::new_none(),
        Data::Bool(b) => Value::new_bool(*b),
        Data::Int(text) => heap.alloc(text.parse::<num_bigint::BigInt>()?),
        Data::Float(f) => heap.alloc(StarlarkFloat(*f)),
        Data::Str(s) => heap.alloc(s.as_str()),
        Data::List(items) => {
            let values = items.iter().map(|item| alloc(item, heap)).collect::<Result<Vec<_>>>()?;
            heap.alloc(AllocList(values))
        }
        Data::Object(items) => {
            let mut pairs = Vec::with_capacity(items.len());
            for (key, value) in items {
                pairs.push((heap.alloc(key.as_str()), alloc(value, heap)?));
            }
            heap.alloc(AllocDict(pairs))
        }
    })
}

// What the launcher checks of the answer (nexus_policy.py `evaluate` and `settings`): whether it is a dict, its size,
// and each key and value as a string, or the type of a value that is not one.
fn describe(value: Value) -> Json {
    match value.unpack_str() {
        Some(s) => Json::String(s.to_owned()),
        None => json!({"type": value.get_type()}),
    }
}

// The reference engine's language: Starlark as specified, with statements at the top level as well as in functions.
const DIALECT: Dialect = Dialect { enable_top_level_stmt: true, ..Dialect::Standard };

pub fn driver_start(source: &str, context: &str, config: &str) -> Result<String> {
    let context = read(context)?;
    let config = read(config)?;
    // The context and config are frozen, as starlark-python's to_value makes them: a script reads them, never changes
    // them.
    let data = Module::with_temp_heap(|data| -> Result<_> {
        data.set("context", alloc(&context, data.heap())?);
        data.set("config", alloc(&config, data.heap())?);
        data.freeze().map_err(|e| anyhow!("{e:?}"))
    })?;
    // nexus_policy.py's own line after the source, then the answer as the module's last value.
    let program = format!("{source}\n_nexus_answer = driver_start(_nexus_context, _nexus_config)\n_nexus_answer\n");
    let ast = AstModule::parse("policy.star", program, &DIALECT).map_err(|e| anyhow!("{e}"))?;
    let mut builder = GlobalsBuilder::extended_by(&[LibraryExtension::SetType]);
    builder.namespace("json", json_members);
    builder.set("print", NoneType);
    let globals = builder.build();
    Module::with_temp_heap(|module| -> Result<String> {
        module.set("_nexus_context", module.heap().access_owned_frozen_value(&data.get("context")?));
        module.set("_nexus_config", module.heap().access_owned_frozen_value(&data.get("config")?));
        let mut eval = Evaluator::new(&module);
        eval.set_max_tick_count(MAX_TICKS)?;
        eval.set_max_heap_size(MAX_HEAP as usize)?;
        eval.before_stmt_for_dap(BeforeStmtFunc::from_dyn(Box::new(NoRecursion)));
        let answer = eval.eval_module(ast, &globals).map_err(|e| anyhow!("{e}"))?;
        let described = match DictRef::from_value(answer) {
            None => json!({"dict": false}),
            Some(dict) => json!({
                "dict": true,
                "len": dict.len(),
                "items": dict.iter().map(|(k, v)| json!([describe(k), describe(v)])).collect::<Vec<_>>(),
            }),
        };
        Ok(described.to_string())
    })
}

// The reference engine's `json`: encode and decode, and encode_indent and indent, which this engine's own `json`
// lacks (they lay a value out as the reference does: arrays and objects one item a line, an object's keys sorted, a
// tab by default).
#[starlark_module]
fn json_members(builder: &mut GlobalsBuilder) {
    fn encode(#[starlark(require = pos)] x: Value) -> anyhow::Result<String> {
        x.to_json()
    }

    fn decode<'v>(#[starlark(require = pos)] x: &str, heap: Heap<'v>) -> anyhow::Result<Value<'v>> {
        Ok(heap.alloc(serde_json::from_str::<Json>(x)?))
    }

    fn encode_indent<'v>(
        #[starlark(require = pos)] x: Value<'v>,
        #[starlark(require = named, default = "")] prefix: &str,
        #[starlark(require = named, default = "\t")] indent: &str,
        heap: Heap<'v>,
    ) -> anyhow::Result<String> {
        let mut out = String::new();
        lay_out(x, &mut out, prefix, indent, 0, heap)?;
        Ok(out)
    }

    fn indent<'v>(
        #[starlark(require = pos)] x: &str,
        #[starlark(require = named, default = "")] prefix: &str,
        #[starlark(require = named, default = "\t")] indent: &str,
        heap: Heap<'v>,
    ) -> anyhow::Result<String> {
        let value = heap.alloc(serde_json::from_str::<Json>(x)?);
        let mut out = String::new();
        lay_out(value, &mut out, prefix, indent, 0, heap)?;
        Ok(out)
    }
}

fn lay_out<'v>(value: Value<'v>, out: &mut String, prefix: &str, indent: &str, depth: usize, heap: Heap<'v>) -> Result<()> {
    let pad = format!("{prefix}{}", indent.repeat(depth));
    let inner = format!("{prefix}{}", indent.repeat(depth + 1));
    if let Some(dict) = DictRef::from_value(value) {
        let mut pairs: Vec<(String, Value<'v>)> =
            dict.iter().filter_map(|(k, v)| k.unpack_str().map(|k| (k.to_owned(), v))).collect();
        drop(dict);
        if pairs.is_empty() {
            out.push_str("{}");
            return Ok(());
        }
        pairs.sort_by(|a, b| a.0.cmp(&b.0));
        out.push_str("{\n");
        let last = pairs.len() - 1;
        for (i, (k, v)) in pairs.into_iter().enumerate() {
            out.push_str(&inner);
            out.push_str(&heap.alloc(k.as_str()).to_json()?);
            out.push_str(": ");
            lay_out(v, out, prefix, indent, depth + 1, heap)?;
            if i != last {
                out.push(',');
            }
            out.push('\n');
        }
        out.push_str(&pad);
        out.push('}');
        return Ok(());
    }
    if matches!(value.get_type(), "list" | "tuple" | "range" | "set") {
        let items: Vec<Value<'v>> = value.iterate(heap).map_err(|e| anyhow!("{e}"))?.collect();
        if items.is_empty() {
            out.push_str("[]");
            return Ok(());
        }
        out.push_str("[\n");
        let last = items.len() - 1;
        for (i, item) in items.into_iter().enumerate() {
            out.push_str(&inner);
            lay_out(item, out, prefix, indent, depth + 1, heap)?;
            if i != last {
                out.push(',');
            }
            out.push('\n');
        }
        out.push_str(&pad);
        out.push(']');
        return Ok(());
    }
    out.push_str(&value.to_json()?);
    Ok(())
}

// The reference engine refuses a function that calls itself, directly or through others ("function 'f' called
// recursively"); this one allows it. Before each statement the call stack is read, and a function on it twice is
// refused in the same words. Lambdas all share one name here, so a lambda that recurses is bounded by the step
// budget alone (docs/launcher.md).
struct NoRecursion;

impl<'e> BeforeStmtFuncDyn<'e> for NoRecursion {
    fn call<'v>(&mut self, _span: FileSpanRef, _continued: bool, eval: &mut Evaluator<'v, '_, 'e>) -> starlark::Result<()> {
        if eval.call_stack_count() < 2 {
            return Ok(());
        }
        let stack = eval.call_stack();
        for (i, frame) in stack.frames.iter().enumerate() {
            if frame.name == "lambda" {
                continue;
            }
            if stack.frames[i + 1..].iter().any(|other| other.name == frame.name) {
                return Err(starlark::Error::new_other(anyhow!("function '{}' called recursively", frame.name)));
            }
        }
        Ok(())
    }
}

fn message(s: String) -> *mut c_char {
    CString::new(s.replace('\0', " ")).unwrap().into_raw()
}

/// The launcher's call: `source` is policy.star's text, `context` and `config` JSON. The answer described as JSON
/// ({"dict": false} or {"dict": true, "len", "items": [[key, value], ...]}, a string as itself and anything else as
/// {"type"}), or null with `err` saying why the script did not answer. The caller frees both with nexus_star_free_v1.
///
/// # Safety
/// Each argument is a NUL-terminated UTF-8 string and `err` a valid place for one pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_driver_start_v1(
    source: *const c_char,
    context: *const c_char,
    config: *const c_char,
    err: *mut *mut c_char,
) -> *mut c_char {
    let result = std::panic::catch_unwind(|| unsafe {
        let text = |p: *const c_char| -> Result<&str> {
            if p.is_null() {
                bail!("missing argument");
            }
            Ok(CStr::from_ptr(p).to_str()?)
        };
        driver_start(text(source)?, text(context)?, text(config)?)
    })
    .unwrap_or_else(|_| Err(anyhow!("policy evaluation panicked")));
    match result {
        Ok(s) => message(s),
        Err(e) => {
            unsafe { *err = message(format!("{e:#}")) };
            std::ptr::null_mut()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn run(source: &str, context: &str, config: &str) -> Result<Json> {
        Ok(serde_json::from_str(&driver_start(source, context, config)?)?)
    }

    #[test]
    fn the_answer_is_described() {
        let got = run("def driver_start(c, k):\n    return {\"effort\": k[\"e\"], \"model\": 3}\n", "{}", r#"{"e": "high"}"#)
            .unwrap();
        assert_eq!(got, json!({"dict": true, "len": 2, "items": [["effort", "high"], ["model", {"type": "int"}]]}));
        let got = run("def driver_start(c, k):\n    return None\n", "{}", "{}").unwrap();
        assert_eq!(got, json!({"dict": false}));
    }

    #[test]
    fn the_data_keeps_its_order_size_and_specials() {
        let source = "def driver_start(c, k):\n    return {\"model\": \",\".join([str(x) for x in k.values()])}\n";
        let got = run(source, "{}", r#"{"z": 1, "a": 123456789012345678901234567890, "m": 1.5, "n": NaN}"#).unwrap();
        assert_eq!(got["items"][0][1], json!("1,123456789012345678901234567890,1.5,nan"));
    }

    #[test]
    fn the_data_is_frozen_and_print_cannot_be_called() {
        assert!(run("def driver_start(c, k):\n    c[\"x\"] = 1\n    return {}\n", "{}", "{}").is_err());
        assert!(run("print(\"x\")\ndef driver_start(c, k):\n    return {}\n", "{}", "{}").is_err());
        // Named, never called: as in starlark-python, where print is None.
        assert!(run("def driver_start(c, k):\n    return {} if print == None else {\"x\": 1}\n", "{}", "{}").is_ok());
    }

    #[test]
    fn the_budget_holds() {
        assert!(run("def driver_start(c, k):\n    return {\"effort\": str([i for i in range(1000000)][-1])}\n", "{}", "{}")
            .is_err());
        assert!(run("load(\"other.star\", \"x\")\ndef driver_start(c, k):\n    return {}\n", "{}", "{}").is_err());
    }
    #[test]
    fn statements_run_at_the_top_level() {
        let source = "X = []\nfor i in range(2):\n    X.append(i)\nif len(X) == 2:\n    Y = \"high\"\ndef driver_start(c, k):\n    return {\"effort\": Y}\n";
        assert_eq!(run(source, "{}", "{}").unwrap()["items"][0][1], json!("high"));
    }

    #[test]
    fn a_function_that_calls_itself_is_refused() {
        let source = "def f(n):\n    return 0 if n == 0 else f(n - 1)\ndef driver_start(c, k):\n    return {\"model\": \"m\" + str(f(3))}\n";
        let error = run(source, "{}", "{}").unwrap_err().to_string();
        assert!(error.contains("function 'f' called recursively"), "{error}");
        let source = "def g(n):\n    return n\ndef f(n):\n    return g(n) + g(n)\ndef driver_start(c, k):\n    return {\"model\": \"m\" + str(f(3))}\n";
        assert_eq!(run(source, "{}", "{}").unwrap()["items"][0][1], json!("m6"));
    }

    #[test]
    fn json_lays_out_as_the_reference_does() {
        let source = "def driver_start(c, k):\n    return {\"model\": json.encode_indent({\"b\": [1, (2,)], \"a\": {}}) + \"|\" + json.indent('{\"x\": []}', prefix = \">\", indent = \"  \")}\n";
        assert_eq!(
            run(source, "{}", "{}").unwrap()["items"][0][1],
            json!("{\n\t\"a\": {},\n\t\"b\": [\n\t\t1,\n\t\t[\n\t\t\t2\n\t\t]\n\t]\n}|{\n>  \"x\": []\n>}")
        );
    }
}
