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
use starlark::syntax::{AstModule, Dialect, ast};
use starlark_syntax::syntax::uniplate::Visit;
use starlark::values::dict::{AllocDict, DictRef};
use starlark::values::float::StarlarkFloat;
use starlark::values::list::AllocList;
use starlark::values::none::NoneType;
use starlark::values::{Heap, Value};
use std::ffi::{CStr, CString, c_char, c_int};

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

// The reference engine's json.decode and json.indent read their text with a decoder of their own (starlark-python's
// eval/json_module.py `_Decoder`): strict JSON, an object's keys in the order given (the last of a key given twice
// wins, in its first place), integers of any size, no NaN or Infinity, a lone UTF-16 surrogate refused; its errors in
// its words, offsets counted in characters.
struct Decoder {
    s: Vec<char>,
    pos: usize,
    depth: usize,
}

impl Decoder {
    fn eof(&self) -> bool {
        self.pos >= self.s.len()
    }

    fn peek(&self) -> Result<char> {
        self.s.get(self.pos).copied().ok_or_else(|| anyhow!("unexpected end of JSON input"))
    }

    fn skip_ws(&mut self) {
        while self.pos < self.s.len() && matches!(self.s[self.pos], ' ' | '\t' | '\n' | '\r') {
            self.pos += 1;
        }
    }

    fn expect(&mut self, want: char) -> Result<()> {
        let Some(&c) = self.s.get(self.pos) else { bail!("expected {} at end of input", py_char(want)) };
        if c != want {
            bail!("expected {}, got {}", py_char(want), py_char(c));
        }
        self.pos += 1;
        Ok(())
    }

    fn starts(&self, word: &str) -> bool {
        let w: Vec<char> = word.chars().collect();
        self.s.len() >= self.pos + w.len() && self.s[self.pos..self.pos + w.len()] == w[..]
    }

    fn push(&mut self) -> Result<()> {
        self.depth += 1;
        if self.depth > MAX_DEPTH {
            bail!("nesting depth limit exceeded");
        }
        Ok(())
    }

    fn parse(&mut self) -> Result<Data> {
        self.skip_ws();
        let v = self.value()?;
        self.skip_ws();
        if !self.eof() {
            let tail: String = self.s[self.pos..(self.pos + 8).min(self.s.len())].iter().collect();
            bail!("unexpected trailing data at offset {}: {}", self.pos, py_repr(&tail));
        }
        Ok(v)
    }

    fn value(&mut self) -> Result<Data> {
        self.skip_ws();
        let c = self.peek()?;
        match c {
            '{' => self.object(),
            '[' => self.array(),
            '"' => Ok(Data::Str(self.string()?)),
            't' | 'f' => {
                if self.starts("true") {
                    self.pos += 4;
                    Ok(Data::Bool(true))
                } else if self.starts("false") {
                    self.pos += 5;
                    Ok(Data::Bool(false))
                } else {
                    bail!("invalid literal at offset {}", self.pos)
                }
            }
            'n' => {
                if self.starts("null") {
                    self.pos += 4;
                    Ok(Data::Null)
                } else {
                    bail!("invalid literal at offset {}", self.pos)
                }
            }
            '-' | '0'..='9' => self.number(),
            _ => bail!("unexpected character {} at offset {}", py_char(c), self.pos),
        }
    }

    fn digits(&mut self) {
        while self.pos < self.s.len() && self.s[self.pos].is_ascii_digit() {
            self.pos += 1;
        }
    }

    fn number(&mut self) -> Result<Data> {
        let start = self.pos;
        if self.peek()? == '-' {
            self.pos += 1;
        }
        if self.eof() {
            bail!("incomplete number");
        }
        let c = self.s[self.pos];
        if c == '0' {
            self.pos += 1;
            if self.pos < self.s.len() && self.s[self.pos].is_ascii_digit() {
                bail!("invalid number at offset {start}: leading zero");
            }
        } else if ('1'..='9').contains(&c) {
            self.digits();
        } else {
            bail!("invalid number at offset {start}");
        }
        let mut float = false;
        if self.pos < self.s.len() && self.s[self.pos] == '.' {
            float = true;
            self.pos += 1;
            if self.eof() || !self.s[self.pos].is_ascii_digit() {
                bail!("invalid number at offset {start}");
            }
            self.digits();
        }
        if self.pos < self.s.len() && matches!(self.s[self.pos], 'e' | 'E') {
            float = true;
            self.pos += 1;
            if self.pos < self.s.len() && matches!(self.s[self.pos], '+' | '-') {
                self.pos += 1;
            }
            if self.eof() || !self.s[self.pos].is_ascii_digit() {
                bail!("invalid number at offset {start}");
            }
            self.digits();
        }
        let text: String = self.s[start..self.pos].iter().collect();
        if float {
            // Python's float() of a numeral too large is inf, as is Rust's parse.
            Ok(Data::Float(text.parse()?))
        } else {
            Ok(Data::Int(text))
        }
    }

    fn hex4(&mut self) -> Result<u32> {
        if self.pos + 4 > self.s.len() {
            bail!("incomplete \\u escape in JSON string");
        }
        let digits: String = self.s[self.pos..self.pos + 4].iter().collect();
        self.pos += 4;
        // Python's int(x, 16) also takes a sign, an underscore between digits and surrounding spaces.
        let t = digits.trim();
        let (neg, body) = match t.strip_prefix('-') {
            Some(b) => (true, b),
            None => (false, t.strip_prefix('+').unwrap_or(t)),
        };
        let clean = !body.is_empty() && !body.starts_with('_') && !body.ends_with('_') && !body.contains("__");
        match u32::from_str_radix(&body.replace('_', ""), 16) {
            Ok(v) if clean && !body.replace('_', "").is_empty() => {
                if neg && v != 0 {
                    // A negative code is no character: chr() refuses it.
                    bail!("chr() arg not in range(0x110000)");
                }
                Ok(v)
            }
            _ => bail!("invalid \\u escape: {}", py_repr(&digits)),
        }
    }

    fn string(&mut self) -> Result<String> {
        self.expect('"')?;
        let mut out = String::new();
        loop {
            let Some(&c) = self.s.get(self.pos) else { bail!("unterminated string in JSON") };
            self.pos += 1;
            match c {
                '"' => return Ok(out),
                '\\' => {
                    let Some(&e) = self.s.get(self.pos) else { bail!("dangling escape in JSON string") };
                    self.pos += 1;
                    match e {
                        '"' => out.push('"'),
                        '\\' => out.push('\\'),
                        '/' => out.push('/'),
                        'b' => out.push('\u{8}'),
                        'f' => out.push('\u{c}'),
                        'n' => out.push('\n'),
                        'r' => out.push('\r'),
                        't' => out.push('\t'),
                        'u' => {
                            let mut code = self.hex4()?;
                            if (0xd800..=0xdbff).contains(&code) {
                                if self.pos + 6 > self.s.len() || self.s[self.pos] != '\\' || self.s[self.pos + 1] != 'u' {
                                    bail!("unpaired UTF-16 high surrogate in JSON string");
                                }
                                self.pos += 2;
                                let low = self.hex4()?;
                                if !(0xdc00..=0xdfff).contains(&low) {
                                    bail!("invalid UTF-16 low surrogate in JSON string");
                                }
                                code = 0x10000 + (((code - 0xd800) << 10) | (low - 0xdc00));
                            } else if (0xdc00..=0xdfff).contains(&code) {
                                bail!("unexpected UTF-16 low surrogate in JSON string");
                            }
                            out.push(char::from_u32(code).ok_or_else(|| anyhow!("chr() arg not in range(0x110000)"))?);
                        }
                        _ => bail!("invalid escape \\{e} in JSON string"),
                    }
                }
                c if (c as u32) < 0x20 => bail!("unescaped control character U+{:04X} in JSON string", c as u32),
                c => out.push(c),
            }
        }
    }

    fn array(&mut self) -> Result<Data> {
        self.expect('[')?;
        self.push()?;
        self.skip_ws();
        let mut items = Vec::new();
        if self.peek()? == ']' {
            self.pos += 1;
            self.depth -= 1;
            return Ok(Data::List(items));
        }
        loop {
            items.push(self.value()?);
            self.skip_ws();
            match self.peek()? {
                ',' => {
                    self.pos += 1;
                    self.skip_ws();
                }
                ']' => {
                    self.pos += 1;
                    self.depth -= 1;
                    return Ok(Data::List(items));
                }
                _ => bail!("expected ',' or ']' in array at offset {}", self.pos),
            }
        }
    }

    fn object(&mut self) -> Result<Data> {
        self.expect('{')?;
        self.push()?;
        self.skip_ws();
        let mut items: Vec<(String, Data)> = Vec::new();
        if self.peek()? == '}' {
            self.pos += 1;
            self.depth -= 1;
            return Ok(Data::Object(items));
        }
        loop {
            self.skip_ws();
            if self.peek()? != '"' {
                bail!("expected string key in object at offset {}", self.pos);
            }
            let key = self.string()?;
            self.skip_ws();
            self.expect(':')?;
            let value = self.value()?;
            match items.iter_mut().find(|(k, _)| *k == key) {
                Some(item) => item.1 = value,
                None => items.push((key, value)),
            }
            self.skip_ws();
            match self.peek()? {
                ',' => self.pos += 1,
                '}' => {
                    self.pos += 1;
                    self.depth -= 1;
                    return Ok(Data::Object(items));
                }
                _ => bail!("expected ',' or '}}' in object at offset {}", self.pos),
            }
        }
    }
}

// Python's repr of a one-character string, and of a string (the reference's errors show them so).
fn py_char(c: char) -> String {
    py_repr(&c.to_string())
}

fn py_repr(s: &str) -> String {
    let quote = if s.contains('\'') && !s.contains('"') { '"' } else { '\'' };
    let mut out = String::new();
    out.push(quote);
    for c in s.chars() {
        match c {
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if c == quote => {
                out.push('\\');
                out.push(c);
            }
            c if (c as u32) < 0x20 || c as u32 == 0x7f => out.push_str(&format!("\\x{:02x}", c as u32)),
            c if (0x80..0xa0).contains(&(c as u32)) => out.push_str(&format!("\\x{:02x}", c as u32)),
            c => out.push(c),
        }
    }
    out.push(quote);
    out
}

fn decode_json(text: &str) -> Result<Data> {
    Decoder { s: text.chars().collect(), pos: 0, depth: 0 }.parse()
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
    let norec = NoRecursion::new(&ast);
    let mut builder = GlobalsBuilder::extended_by(&[LibraryExtension::SetType]);
    builder.namespace("json", json_members);
    builder.set("print", NoneType);
    // hash() as the reference has it: None (nexus_policy.py evaluate), so a policy never decides by a value that changed
    // at every start there.
    builder.set("hash", NoneType);
    let globals = builder.build();
    Module::with_temp_heap(|module| -> Result<String> {
        module.set("_nexus_context", module.heap().access_owned_frozen_value(&data.get("context")?));
        module.set("_nexus_config", module.heap().access_owned_frozen_value(&data.get("config")?));
        let mut eval = Evaluator::new(&module);
        eval.set_max_tick_count(MAX_TICKS)?;
        eval.set_max_heap_size(MAX_HEAP as usize)?;
        eval.before_stmt_for_dap(BeforeStmtFunc::from_dyn(Box::new(norec)));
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
        alloc(&decode_json(x)?, heap)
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
        let value = alloc(&decode_json(x)?, heap)?;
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
// recursively"), by its definition, never its name; this engine allows it. Before each statement the call stack
// is read: each of the script's own frames is placed by where it is running (the statement about to run, for the top
// frame; the place it called the frame above it, for the others) in the innermost `def` or `lambda` of policy.star
// holding that place, and a definition on the stack twice is refused in the reference's words. The engine's own
// functions (sorted, map) are on the stack but are no definition of the script's, so they never count. Two functions
// made by one `def` (two closures from one factory) are one definition, and the reference refuses one calling the
// other too (the corpus's "check: a closure calling another made by the same definition"). A lambda runs no statement,
// so a lambda that calls itself and nothing with a statement is bounded by the step budget alone.
struct NoRecursion {
    // Each `def` statement's and each `lambda`'s span in the program, [begin, end).
    bodies: Vec<(u32, u32)>,
}

impl NoRecursion {
    fn new(ast: &AstModule) -> NoRecursion {
        fn stmt(s: &ast::AstStmt, out: &mut Vec<(u32, u32)>) {
            if let ast::Stmt::Def(_) = &s.node {
                out.push((s.span.begin().get(), s.span.end().get()));
            }
            s.node.visit_children(|v| visit(v, out));
        }
        fn expr(e: &ast::AstExpr, out: &mut Vec<(u32, u32)>) {
            if let ast::Expr::Lambda(_) = &e.node {
                out.push((e.span.begin().get(), e.span.end().get()));
            }
            e.node.visit_expr(|c| expr(c, out));
        }
        fn visit(v: Visit<ast::AstNoPayload>, out: &mut Vec<(u32, u32)>) {
            match v {
                Visit::Stmt(s) => stmt(s, out),
                Visit::Expr(e) => expr(e, out),
            }
        }
        let mut bodies = Vec::new();
        stmt(ast.statement(), &mut bodies);
        NoRecursion { bodies }
    }

    // The innermost definition holding `at`.
    fn body(&self, at: u32) -> Option<usize> {
        self.bodies
            .iter()
            .enumerate()
            .filter(|(_, (b, e))| *b <= at && at < *e)
            .max_by_key(|(_, (b, _))| *b)
            .map(|(i, _)| i)
    }
}

impl<'e> BeforeStmtFuncDyn<'e> for NoRecursion {
    fn call<'v>(&mut self, span: FileSpanRef, _continued: bool, eval: &mut Evaluator<'v, '_, 'e>) -> starlark::Result<()> {
        if eval.call_stack_count() < 2 {
            return Ok(());
        }
        let stack = eval.call_stack();
        let n = stack.frames.len();
        let mut seen: Vec<usize> = Vec::with_capacity(n);
        for k in 0..n {
            let at = if k + 1 < n {
                // Where this frame called the one above it: none when this frame is the engine's own.
                match &stack.frames[k + 1].location {
                    Some(l) => l.span.begin().get(),
                    None => continue,
                }
            } else {
                span.span.begin().get()
            };
            let Some(body) = self.body(at) else { continue };
            if seen.contains(&body) {
                return Err(starlark::Error::new_other(anyhow!(
                    "function '{}' called recursively",
                    stack.frames[k].name
                )));
            }
            seen.push(body);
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

/// Whether a home file's path part is made of word characters, `.` and `-` alone (the reference's
/// `re.fullmatch(r"[\w.-]+", part)` on a str, policy/ai_identity.py resolve): Python's `\w` is a letter (L*), a number
/// (N*) or `_`; this takes `[\p{L}\p{N}_.-]` (home_part below), the same letters and numbers and never a mark, not
/// `char::is_alphanumeric`, which also takes the marks Unicode counts as Alphabetic (a vowel sign such as U+093F). 1
/// when it is, 0 when not (or not UTF-8, or empty).
///
/// # Safety
/// `part` is a NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_home_part_v1(part: *const c_char) -> c_int {
    if part.is_null() {
        return 0;
    }
    match unsafe { CStr::from_ptr(part) }.to_str() {
        Ok(s) => c_int::from(home_part(s)),
        Err(_) => 0,
    }
}

// ai_identity.py's `[\w.-]+` on text: Python's \w is a letter or a number (str.isalnum: the categories L and N) or
// `_`. Rust's is_alphanumeric also takes the marks Unicode counts as alphabetic (U+093F, `ि`), which Python's does not.
fn home_part(s: &str) -> bool {
    static PART: std::sync::LazyLock<regex::Regex> =
        std::sync::LazyLock::new(|| regex::Regex::new(r"^[\p{L}\p{N}_.-]+$").expect("the home part pattern"));
    PART.is_match(s)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_home_part_takes_what_the_reference_takes() {
        for ok in ["MEMORY.md", "café.md", "日記", "a_b-c.d", "٣.md", "Ⅻ", "½", "𝟙"] {
            assert!(home_part(ok), "{ok}");
        }
        for no in ["", "a b", "a/b", "a\u{0}b", "a:b", "é\u{301}", "कि", "a\nb"] {
            assert!(!home_part(no), "{no:?}");
        }
    }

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
    fn hash_cannot_be_called() {
        // The reference's hash() of text changed at every start: None in both, as print is.
        assert!(run("def driver_start(c, k):\n    return {\"model\": str(hash(\"a\"))}\n", "{}", "{}").is_err());
        assert!(run("def driver_start(c, k):\n    return {} if hash == None else {\"x\": 1}\n", "{}", "{}").is_ok());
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
        // Two functions of one name, one calling the other: two definitions, so no recursion (the reference counts
        // the function, never its name).
        let source = "def make():\n    def f():\n        return 1\n    return f\nf1 = make()\ndef wrap():\n    def f():\n        return f1() + 1\n    return f\ndef driver_start(c, k):\n    return {\"model\": \"m\" + str(wrap()())}\n";
        assert_eq!(run(source, "{}", "{}").unwrap()["items"][0][1], json!("m2"));
        // The engine's own function on the stack twice (sorted, each with a key of the script's) is no recursion.
        let source = "def inner(x):\n    return -x\ndef outer(x):\n    return sorted([x, 1], key = inner)[0]\ndef driver_start(c, k):\n    return {\"model\": \"m\" + str(sorted([3, 2], key = outer))}\n";
        assert_eq!(run(source, "{}", "{}").unwrap()["items"][0][1], json!("m[2, 3]"));
        // Through another: f calls g calls f.
        let source = "def g(n):\n    return f(n - 1)\ndef f(n):\n    if n == 0:\n        return 0\n    return g(n)\ndef driver_start(c, k):\n    return {\"model\": \"m\" + str(f(2))}\n";
        let error = run(source, "{}", "{}").unwrap_err().to_string();
        assert!(error.contains("called recursively"), "{error}");
    }

    #[test]
    fn json_decode_reads_as_the_reference_does() {
        let model = |text: &str| {
            let source = format!("def driver_start(c, k):\n    return {{\"model\": str(json.decode({}))}}\n", serde_json::to_string(text).unwrap());
            run(&source, "{}", "{}").map(|v| v["items"][0][1].clone())
        };
        // The keys in the order given; the last of a key given twice, in its first place.
        assert_eq!(model(r#"{"z": 1, "a": 2, "z": 3}"#).unwrap(), json!("{\"z\": 3, \"a\": 2}"));
        // An integer of any size, exactly.
        assert_eq!(model("123456789012345678901234567890").unwrap(), json!("123456789012345678901234567890"));
        assert_eq!(model("-0").unwrap(), json!("0"));
        // Strict JSON: no NaN, no Infinity, no leading zero, no lone surrogate; the reference's words.
        assert!(model("NaN").unwrap_err().to_string().contains("unexpected character 'N' at offset 0"));
        assert!(model("-Infinity").unwrap_err().to_string().contains("invalid number at offset 0"));
        assert!(model("01").unwrap_err().to_string().contains("invalid number at offset 0: leading zero"));
        assert!(model(r#""\ud800""#).unwrap_err().to_string().contains("unpaired UTF-16 high surrogate"));
        assert!(model(r#""\udc00""#).unwrap_err().to_string().contains("unexpected UTF-16 low surrogate"));
        assert_eq!(model(r#""😀""#).unwrap(), json!("\u{1f600}"));
        assert!(model("[1] x").unwrap_err().to_string().contains("unexpected trailing data at offset 4: 'x'"));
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
