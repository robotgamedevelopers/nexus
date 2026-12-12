#![deny(warnings)]

use anyhow::{Context, bail};
use serde_json::{Value as JsonValue, json};
use starlark::any::ProvidesStaticType;
use starlark::codemap::{FileSpan, FileSpanRef};
use starlark::collections::SmallMap;
use starlark::environment::{FrozenModule, Globals, GlobalsBuilder, LibraryExtension, Module};
use starlark::eval::{BeforeStmtFunc, BeforeStmtFuncDyn, Evaluator, ReturnFileLoader};
use starlark::starlark_module;
use starlark::syntax::{AstModule, Dialect};
use starlark::values::dict::Dict;
use starlark::values::{FrozenHeapName, Heap, Value};
use std::collections::{HashMap, HashSet};
use std::ffi::{CStr, CString};
use std::os::raw::{c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::slice;
use std::str;
use std::sync::atomic::{AtomicU8, AtomicU64, Ordering};
use std::sync::{Arc, OnceLock};
use std::time::{Duration, Instant};

#[repr(C)]
pub struct NexusViewsModuleInput {
    pub name: *const c_char,
    pub source: *const c_char,
    pub source_len: usize,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct NexusViewsEvalLimits {
    pub max_steps: u64,
    pub max_ticks: u64,
    pub max_duration_ms: u64,
    pub max_heap_bytes: usize,
    pub max_callstack_depth: usize,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct NexusViewsEvalStats {
    pub steps: u64,
    pub duration_us: u64,
}

pub struct NexusViewsRespBuf {
    ok: bool,
    data: Vec<u8>,
}

pub type NexusViewsHostInvokeFn = unsafe extern "C" fn(
    host_ctx: *mut c_void,
    cap_ptr: *const c_char,
    cap_len: usize,
    args_json_ptr: *const c_char,
    args_json_len: usize,
    resp: *mut NexusViewsRespBuf,
);

pub type NexusViewsTestResetFn = unsafe extern "C" fn(host_ctx: *mut c_void);

#[repr(C)]
#[derive(Clone, Copy)]
pub struct NexusViewsHostCallbacks {
    pub host_ctx: *mut c_void,
    pub host_invoke: Option<NexusViewsHostInvokeFn>,
    pub test_reset: Option<NexusViewsTestResetFn>,
}

#[repr(C)]
pub struct NexusViewsOwnedStr {
    pub ptr: *mut c_char,
    pub len: usize,
}

#[repr(C)]
pub struct NexusViewsCompileResult {
    pub bundle: *mut NexusViewsBundle,
    pub test_count: usize,
    pub error: NexusViewsOwnedStr,
}

impl NexusViewsCompileResult {
    fn err(msg: impl Into<String>) -> Self {
        Self {
            bundle: std::ptr::null_mut(),
            test_count: 0,
            error: NexusViewsOwnedStr::from_string(msg.into()),
        }
    }
}

#[repr(C)]
pub struct NexusViewsCallResult {
    pub ok: i32,
    pub result_json: NexusViewsOwnedStr,
    pub error: NexusViewsOwnedStr,
    pub stats: NexusViewsEvalStats,
}

impl NexusViewsCallResult {
    fn err(msg: impl Into<String>, stats: NexusViewsEvalStats) -> Self {
        Self {
            ok: 0,
            result_json: NexusViewsOwnedStr::empty(),
            error: NexusViewsOwnedStr::from_string(msg.into()),
            stats,
        }
    }
}

pub struct NexusViewsBundle {
    modules: HashMap<String, FrozenModule>,
    module_count: usize,
    test_count: usize,
}

const _: () = {
    fn assert_send_sync<T: Send + Sync>() {}
    fn check() {
        assert_send_sync::<NexusViewsBundle>();
    }
    let _ = check;
};

impl NexusViewsOwnedStr {
    fn empty() -> Self {
        Self {
            ptr: std::ptr::null_mut(),
            len: 0,
        }
    }

    fn from_string(s: String) -> Self {
        let sanitized = if s.as_bytes().contains(&0) {
            s.replace('\0', " ")
        } else {
            s
        };
        let len = sanitized.len();
        let cstr = CString::new(sanitized).expect("null bytes sanitized");
        Self {
            ptr: cstr.into_raw(),
            len,
        }
    }
}

unsafe fn cstr_to_str<'a>(ptr: *const c_char, name: &str) -> anyhow::Result<&'a str> {
    if ptr.is_null() {
        bail!("null pointer for {name}");
    }
    unsafe { CStr::from_ptr(ptr) }
        .to_str()
        .with_context(|| format!("invalid UTF-8 in {name}"))
}

#[derive(Clone, Copy)]
struct ResolvedLimits {
    max_steps: u64,
    max_ticks: u64,
    max_duration: Duration,
    max_duration_ms: u64,
    max_heap_bytes: usize,
    max_callstack_depth: usize,
}

impl ResolvedLimits {
    fn from_ffi(limits: &NexusViewsEvalLimits) -> Self {
        let max_steps = if limits.max_steps == 0 { 250_000 } else { limits.max_steps };
        let max_duration_ms = if limits.max_duration_ms == 0 { 1000 } else { limits.max_duration_ms };
        let max_ticks = if limits.max_ticks == 0 {
            max_steps.saturating_mul(64).max(8000)
        } else {
            limits.max_ticks
        };
        let max_heap_bytes = if limits.max_heap_bytes == 0 { 16 * 1024 * 1024 } else { limits.max_heap_bytes };
        let max_callstack_depth = if limits.max_callstack_depth == 0 { 64 } else { limits.max_callstack_depth };
        Self {
            max_steps,
            max_ticks,
            max_duration: Duration::from_millis(max_duration_ms),
            max_duration_ms,
            max_heap_bytes,
            max_callstack_depth,
        }
    }
}

const ABORT_NONE: u8 = 0;
const ABORT_STEP: u8 = 1;
const ABORT_DEADLINE: u8 = 2;

struct EvalLimiter {
    started: Instant,
    limits: ResolvedLimits,
    steps: AtomicU64,
    abort_kind: AtomicU8,
}

impl EvalLimiter {
    fn new(limits: ResolvedLimits) -> Self {
        Self {
            started: Instant::now(),
            limits,
            steps: AtomicU64::new(0),
            abort_kind: AtomicU8::new(ABORT_NONE),
        }
    }

    fn on_step(&self) -> anyhow::Result<()> {
        let next = self.steps.fetch_add(1, Ordering::Relaxed) + 1;
        if next > self.limits.max_steps {
            let _ = self.abort_kind.compare_exchange(ABORT_NONE, ABORT_STEP, Ordering::Relaxed, Ordering::Relaxed);
            bail!("step budget exceeded ({next} > {})", self.limits.max_steps);
        }
        if self.started.elapsed() > self.limits.max_duration {
            let _ = self.abort_kind.compare_exchange(ABORT_NONE, ABORT_DEADLINE, Ordering::Relaxed, Ordering::Relaxed);
            bail!("wall-clock deadline exceeded ({} ms)", self.limits.max_duration_ms);
        }
        Ok(())
    }

    fn is_cancelled_or_expired(&self) -> bool {
        match self.abort_kind.load(Ordering::Relaxed) {
            ABORT_STEP => false,
            ABORT_DEADLINE => true,
            _ => {
                if self.started.elapsed() > self.limits.max_duration {
                    let _ = self.abort_kind.compare_exchange(ABORT_NONE, ABORT_DEADLINE, Ordering::Relaxed, Ordering::Relaxed);
                    true
                } else {
                    false
                }
            }
        }
    }

    fn format_err(&self, err: &starlark::Error, fallback_module: &str) -> String {
        let formatted = format_starlark_error(err, fallback_module);
        if self.abort_kind.load(Ordering::Relaxed) == ABORT_DEADLINE
            && formatted.contains("Evaluation cancelled")
        {
            return formatted.replace(
                "Evaluation cancelled",
                &format!("wall-clock deadline exceeded ({} ms)", self.limits.max_duration_ms),
            );
        }
        formatted
    }

    fn stats(&self) -> NexusViewsEvalStats {
        NexusViewsEvalStats {
            steps: self.steps.load(Ordering::Relaxed),
            duration_us: self.started.elapsed().as_micros() as u64,
        }
    }
}

struct StepGuard {
    limiter: Arc<EvalLimiter>,
}

impl<'e> BeforeStmtFuncDyn<'e> for StepGuard {
    fn call<'v>(
        &mut self,
        _span: FileSpanRef,
        continued: bool,
        _eval: &mut Evaluator<'v, '_, 'e>,
    ) -> starlark::Result<()> {
        if continued {
            return Ok(());
        }
        self.limiter.on_step().map_err(starlark::Error::new_other)
    }
}

#[derive(ProvidesStaticType)]
struct EvalContext {
    callbacks: NexusViewsHostCallbacks,
    in_toplevel_load: bool,
}

impl EvalContext {
    fn from_eval<'v, 'a, 'e>(eval: &'a mut Evaluator<'v, '_, 'e>) -> anyhow::Result<&'a mut Self> {
        let extra = eval
            .extra_mut
            .as_deref_mut()
            .ok_or_else(|| anyhow::anyhow!("missing Views EvalContext"))?;
        extra
            .downcast_mut::<EvalContext>()
            .ok_or_else(|| anyhow::anyhow!("unexpected Views EvalContext"))
    }

    fn invoke_host(&self, cap: &str, args: &JsonValue) -> anyhow::Result<JsonValue> {
        if self.in_toplevel_load {
            bail!("capability '{cap}' is forbidden during top-level module load");
        }
        let invoke = self
            .callbacks
            .host_invoke
            .ok_or_else(|| anyhow::anyhow!("host capability '{cap}' is not wired"))?;
        let args_str = serde_json::to_string(args)?;
        let mut resp = NexusViewsRespBuf {
            ok: false,
            data: Vec::new(),
        };
        unsafe {
            invoke(
                self.callbacks.host_ctx,
                cap.as_ptr() as *const c_char,
                cap.len(),
                args_str.as_ptr() as *const c_char,
                args_str.len(),
                &mut resp as *mut NexusViewsRespBuf,
            );
        }
        let text = String::from_utf8(resp.data).context("host response invalid UTF-8")?;
        if !resp.ok {
            bail!("{text}");
        }
        if text.is_empty() {
            return Ok(JsonValue::Null);
        }
        serde_json::from_str(&text)
            .with_context(|| format!("invalid JSON from capability '{cap}'"))
    }
}


const MAX_VALUE_DEPTH: usize = 64;
const MAX_VALUE_NODES: usize = 65_536;
const MAX_VALUE_BYTES: usize = 16 * 1024 * 1024;

fn check_value_budget<'v>(
    root: Value<'v>,
    heap: Option<starlark::values::Heap<'v>>,
    ctx: &str,
) -> anyhow::Result<()> {
    let mut stack: Vec<(Value<'v>, usize)> = vec![(root, 0)];
    let mut nodes_left = MAX_VALUE_NODES;
    let mut bytes_left = MAX_VALUE_BYTES;
    while let Some((val, depth)) = stack.pop() {
        if depth > MAX_VALUE_DEPTH {
            anyhow::bail!("{ctx}: maximum nesting depth ({MAX_VALUE_DEPTH}) exceeded");
        }
        if nodes_left == 0 {
            anyhow::bail!("{ctx}: value exceeds maximum serialized node budget ({MAX_VALUE_NODES})");
        }
        nodes_left -= 1;
        if let Some(st) = val.unpack_str() {
            if st.len() > bytes_left {
                anyhow::bail!("{ctx}: value exceeds maximum serialized byte budget ({MAX_VALUE_BYTES})");
            }
            bytes_left -= st.len();
            continue;
        }
        if let Some(list) = starlark::values::list::ListRef::from_value(val) {
            for item in list.iter() {
                stack.push((item, depth + 1));
            }
        } else if let Some(tuple) = starlark::values::tuple::TupleRef::from_value(val) {
            for item in tuple.iter() {
                stack.push((item, depth + 1));
            }
        } else if let Some(dict) = starlark::values::dict::DictRef::from_value(val) {
            for (k, v) in dict.iter() {
                stack.push((k, depth + 1));
                stack.push((v, depth + 1));
            }
        } else if let Some(st) = starlark::values::structs::StructRef::from_value(val) {
            for (k, v) in st.iter() {
                if k.as_str().len() > bytes_left {
                    anyhow::bail!("{ctx}: value exceeds maximum serialized byte budget ({MAX_VALUE_BYTES})");
                }
                bytes_left -= k.as_str().len();
                stack.push((v, depth + 1));
            }
        } else if let Some(rec) = starlark::values::record::Record::from_value(val) {
            for (k, v) in rec.iter() {
                if k.len() > bytes_left {
                    anyhow::bail!("{ctx}: value exceeds maximum serialized byte budget ({MAX_VALUE_BYTES})");
                }
                bytes_left -= k.len();
                stack.push((v, depth + 1));
            }
        } else if let Some(h) = heap {
            if val.get_type() == "set" {
                if let Ok(iter) = val.iterate(h) {
                    for item in iter {
                        stack.push((item, depth + 1));
                    }
                }
            } else if val.get_type() == "enum" {
                if let Ok(Some(inner)) = val.get_attr("value", h) {
                    stack.push((inner, depth + 1));
                }
            } else if val.get_type() == "namespace" {
                for k in val.dir_attr() {
                    if let Ok(Some(v)) = val.get_attr(&k, h) {
                        stack.push((v, depth + 1));
                    }
                }
            }
        }
    }
    Ok(())
}

struct LimitedWriter<'a>(&'a mut Vec<u8>);
impl std::io::Write for LimitedWriter<'_> {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        if self.0.len().saturating_add(buf.len()) > MAX_VALUE_BYTES {
            return Err(std::io::Error::other(format!(
                "serialized JSON exceeds maximum byte budget ({MAX_VALUE_BYTES})"
            )));
        }
        self.0.extend_from_slice(buf);
        Ok(buf.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

#[starlark_module]
fn register_safe_str_repr(globals: &mut GlobalsBuilder) {
    fn str<'v>(#[starlark(require = pos)] a: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        if let Some(s) = a.unpack_str() {
            return Ok(s.to_owned());
        }
        check_value_budget(a, Some(eval.heap()), "str").map_err(starlark::Error::new_other)?;
        Ok(a.to_str())
    }

    fn repr<'v>(#[starlark(require = pos)] a: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        check_value_budget(a, Some(eval.heap()), "repr").map_err(starlark::Error::new_other)?;
        Ok(a.to_repr())
    }
}

#[starlark_module]
fn register_safe_json(globals: &mut GlobalsBuilder) {
    fn encode<'v>(x: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        check_value_budget(x, Some(eval.heap()), "json.encode").map_err(starlark::Error::new_other)?;
        let mut buf = Vec::new();
        serde_json::to_writer(LimitedWriter(&mut buf), &x)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.encode: {e}")))?;
        String::from_utf8(buf)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.encode utf8: {e}")))
    }

    fn decode<'v>(x: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        if x.len() > MAX_VALUE_BYTES {
            return Err(starlark::Error::new_other(anyhow::anyhow!(
                "json.decode: input exceeds maximum byte budget ({MAX_VALUE_BYTES})"
            )));
        }
        let jv: JsonValue = serde_json::from_str(x)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.decode: {e}")))?;
        Ok(alloc_json(eval.heap(), &jv))
    }
}

fn to_json(v: Value<'_>) -> anyhow::Result<JsonValue> {
    check_value_budget(v, None, "views to_json")?;
    let mut buf = Vec::new();
    serde_json::to_writer(LimitedWriter(&mut buf), &v)?;
    Ok(serde_json::from_slice(&buf)?)
}

fn alloc_json<'v>(heap: Heap<'v>, v: &JsonValue) -> Value<'v> {
    match v {
        JsonValue::Null => Value::new_none(),
        JsonValue::Bool(b) => Value::new_bool(*b),
        JsonValue::Number(n) => {
            if let Some(i) = n.as_i64() {
                if let Ok(i32_v) = i32::try_from(i) {
                    heap.alloc(i32_v)
                } else {
                    heap.alloc(i as f64)
                }
            } else if let Some(u) = n.as_u64() {
                if let Ok(i32_v) = i32::try_from(u) {
                    heap.alloc(i32_v)
                } else {
                    heap.alloc(u as f64)
                }
            } else if let Some(f) = n.as_f64() {
                heap.alloc(f)
            } else {
                Value::new_none()
            }
        }
        JsonValue::String(s) => heap.alloc_str(s).to_value(),
        JsonValue::Array(items) => {
            let vals: Vec<Value<'v>> = items.iter().map(|x| alloc_json(heap, x)).collect();
            heap.alloc(vals)
        }
        JsonValue::Object(map) => {
            let mut sm = SmallMap::with_capacity(map.len());
            for (k, val) in map {
                let hk = heap.alloc_str(k).to_value();
                let hv = alloc_json(heap, val);
                sm.insert_hashed(hk.get_hashed().expect("str hash"), hv);
            }
            heap.alloc(Dict::new(sm))
        }
    }
}

fn invoke_cap<'v>(eval: &mut Evaluator<'v, '_, '_>, cap: &str, args: JsonValue) -> starlark::Result<Value<'v>> {
    let json_resp = {
        let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
        ctx.invoke_host(cap, &args).map_err(starlark::Error::new_other)?
    };
    Ok(alloc_json(eval.heap(), &json_resp))
}

#[starlark_module]
fn register_builtins(globals: &mut GlobalsBuilder) {
    fn assert_true(cond: bool, msg: &str) -> anyhow::Result<bool> {
        if !cond {
            bail!("assertion failed: {msg}");
        }
        Ok(true)
    }

    fn assert_eq(a: Value, b: Value, msg: &str) -> anyhow::Result<bool> {
        let ja = to_json(a)?;
        let jb = to_json(b)?;
        if ja != jb {
            bail!("assert_eq failed ({msg}): left={ja} right={jb}");
        }
        Ok(true)
    }

    fn store_reset<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "store_reset", json!({}))
    }

    fn store_get<'v>(key: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "store_get", json!({"key": key}))
    }

    fn store_prefix<'v>(prefix: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "store_prefix", json!({"prefix": prefix}))
    }

    fn store_inject_conflict<'v>(key: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "store_inject_conflict", json!({"key": key}))
    }

    fn store_cas_tx<'v>(
        expected: Value<'v>,
        writes: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let ej = to_json(expected).map_err(starlark::Error::new_other)?;
        let wj = to_json(writes).map_err(starlark::Error::new_other)?;
        invoke_cap(eval, "store_cas_tx", json!({"expected": ej, "writes": wj}))
    }

    fn edges_setup_stream<'v>(stream: &str, base_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "edges_setup_stream", json!({"stream": stream, "base_sha": base_sha}))
    }

    fn edges_setup_head<'v>(
        stream: &str,
        branch: &str,
        base_sha: &str,
        head_sha: &str,
        touched_paths: Value<'v>,
        author_name: &str,
        author_email: &str,
        gates_ok: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let tp = to_json(touched_paths).map_err(starlark::Error::new_other)?;
        let go = to_json(gates_ok).map_err(starlark::Error::new_other)?;
        invoke_cap(
            eval,
            "edges_setup_head",
            json!({
                "stream": stream,
                "branch": branch,
                "base_sha": base_sha,
                "head_sha": head_sha,
                "touched_paths": tp,
                "author_name": author_name,
                "author_email": author_email,
                "gates_ok": go
            }),
        )
    }

    fn edges_set_conflict<'v>(stream: &str, conflict: bool, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "edges_set_conflict", json!({"stream": stream, "conflict": conflict}))
    }

    fn edges_head_on_branch<'v>(stream: &str, branch: &str, head_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "edges_head_on_branch", json!({"stream": stream, "branch": branch, "head_sha": head_sha}))
    }

    fn edges_diff_paths<'v>(stream: &str, base_sha: &str, head_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "edges_diff_paths", json!({"stream": stream, "base_sha": base_sha, "head_sha": head_sha}))
    }

    fn edges_check_authors<'v>(
        stream: &str,
        base_sha: &str,
        head_sha: &str,
        want_name: &str,
        want_email: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        invoke_cap(
            eval,
            "edges_check_authors",
            json!({
                "stream": stream,
                "base_sha": base_sha,
                "head_sha": head_sha,
                "want_name": want_name,
                "want_email": want_email
            }),
        )
    }

    fn edges_run_gate<'v>(stream: &str, sha: &str, cmd: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "edges_run_gate", json!({"stream": stream, "sha": sha, "cmd": cmd}))
    }

    fn edges_base_sha<'v>(stream: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "edges_base_sha", json!({"stream": stream}))
    }

    fn edges_fetch_and_merge<'v>(stream: &str, expected_base: &str, head_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "edges_fetch_and_merge", json!({"stream": stream, "expected_base": expected_base, "head_sha": head_sha}))
    }

    fn jobs_now_ms<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "jobs_now_ms", json!({}))
    }

    fn jobs_set_now_ms<'v>(ms: i32, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "jobs_set_now_ms", json!({"ms": ms}))
    }

    fn jobs_reserve_claim<'v>(seat: &str, card_id: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "jobs_reserve_claim", json!({"seat": seat, "card_id": card_id}))
    }

    fn jobs_reserve_release<'v>(seat: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "jobs_reserve_release", json!({"seat": seat}))
    }

    fn jobs_active_reserves<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "jobs_active_reserves", json!({}))
    }

    fn bus_set_session<'v>(seat: &str, session: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "bus_set_session", json!({"seat": seat, "session": session}))
    }

    fn bus_who<'v>(seat: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "bus_who", json!({"seat": seat}))
    }

    fn bus_send<'v>(to_seat: &str, kind: &str, body: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let bj = to_json(body).map_err(starlark::Error::new_other)?;
        invoke_cap(eval, "bus_send", json!({"to_seat": to_seat, "kind": kind, "body": bj}))
    }

    fn bus_messages<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_cap(eval, "bus_messages", json!({}))
    }

    fn trace_emit<'v>(rec: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let rj = to_json(rec).map_err(starlark::Error::new_other)?;
        invoke_cap(eval, "trace_emit", json!({"rec": rj}))
    }
}

fn shared_globals() -> &'static Globals {
    static GLOBALS: OnceLock<Globals> = OnceLock::new();
    GLOBALS.get_or_init(|| {
        GlobalsBuilder::extended_by(&[
            LibraryExtension::StructType,
            LibraryExtension::RecordType,
            LibraryExtension::EnumType,
            LibraryExtension::NamespaceType,
            LibraryExtension::Map,
            LibraryExtension::Filter,
            LibraryExtension::Partial,
            LibraryExtension::SetType,
        ])
        .with(register_builtins)
        .with(register_safe_str_repr)
        .with(|b| b.namespace("json", register_safe_json))
        .build()
    })
}

fn views_dialect() -> Dialect {
    Dialect {
        enable_def: true,
        enable_lambda: true,
        enable_load: true,
        enable_top_level_stmt: true,
        enable_f_strings: true,
        enable_keyword_only_arguments: true,
        ..Dialect::Standard
    }
}

fn format_span_prefix(span: &FileSpan) -> String {
    let resolved = span.resolve();
    format!(
        "{}:{}:{}",
        resolved.file,
        resolved.span.begin.line + 1,
        resolved.span.begin.column + 1
    )
}

fn format_starlark_error(err: &starlark::Error, fallback_module: &str) -> String {
    let span = err.span().or_else(|| {
        err.call_stack()
            .frames
            .iter()
            .rev()
            .find_map(|frame| frame.location.as_ref())
    });
    let prefix = match span {
        Some(s) => format_span_prefix(s),
        None => format!("{fallback_module}:1:1"),
    };
    let mut callers = Vec::new();
    for frame in err.call_stack().frames.iter().rev() {
        if let Some(loc) = frame.location.as_ref() {
            let loc_str = format_span_prefix(loc);
            if loc_str != prefix && !callers.contains(&loc_str) {
                callers.push(loc_str);
            }
        }
    }
    let msg = format!("{:#}", err.without_diagnostic());
    if callers.is_empty() {
        format!("{prefix}: {msg}")
    } else {
        format!("{prefix}: {msg} [called from {}]", callers.join(" <- "))
    }
}

fn format_located_error(span: Option<&FileSpan>, fallback_module: &str, msg: impl std::fmt::Display) -> String {
    let prefix = span
        .map(format_span_prefix)
        .unwrap_or_else(|| format!("{fallback_module}:1:1"));
    format!("{prefix}: {msg}")
}

fn topo_sort_modules(names: &[String], parsed: &HashMap<String, AstModule>) -> Result<Vec<String>, String> {
    #[derive(Clone, Copy, PartialEq, Eq)]
    enum State {
        Unvisited,
        Visiting,
        Visited,
    }
    let mut state: HashMap<&str, State> = names.iter().map(|n| (n.as_str(), State::Unvisited)).collect();
    let mut order = Vec::with_capacity(names.len());
    let mut stack = Vec::new();

    fn visit<'a>(
        node: &'a str,
        parsed: &'a HashMap<String, AstModule>,
        state: &mut HashMap<&'a str, State>,
        stack: &mut Vec<String>,
        order: &mut Vec<String>,
    ) -> Result<(), String> {
        match state.get(node).copied().unwrap_or(State::Unvisited) {
            State::Visited => return Ok(()),
            State::Visiting => {
                stack.push(node.to_owned());
                return Err(format!("cyclic load detected: {}", stack.join(" -> ")));
            }
            State::Unvisited => {}
        }
        state.insert(node, State::Visiting);
        stack.push(node.to_owned());
        let ast = parsed
            .get(node)
            .ok_or_else(|| format!("{node}:1:1: missing AST"))?;
        for load in ast.loads() {
            let dep = load.module_id;
            if !parsed.contains_key(dep) {
                return Err(format_located_error(Some(&load.span), node, format!("unknown module '{dep}' in load()")));
            }
            match visit(dep, parsed, state, stack, order) {
                Ok(()) => {}
                Err(msg) if msg.starts_with("cyclic load detected:") => {
                    return Err(format_located_error(Some(&load.span), node, msg));
                }
                Err(e) => return Err(e),
            }
        }
        stack.pop();
        state.insert(node, State::Visited);
        order.push(node.to_owned());
        Ok(())
    }

    for name in names {
        visit(name.as_str(), parsed, &mut state, &mut stack, &mut order)?;
    }
    Ok(order)
}

fn configure_evaluator<'v, 'a, 'e>(
    eval: &mut Evaluator<'v, 'a, 'e>,
    limiter: Arc<EvalLimiter>,
    ctx: &'a mut EvalContext,
) -> starlark::Result<()> {
    eval.set_max_heap_size(limiter.limits.max_heap_bytes)?;
    eval.set_max_callstack_size(limiter.limits.max_callstack_depth)?;
    eval.set_max_tick_count(limiter.limits.max_ticks)?;
    let cancel_limiter = Arc::clone(&limiter);
    eval.set_check_cancelled(Box::new(move || cancel_limiter.is_cancelled_or_expired()));
    eval.before_stmt_for_dap(BeforeStmtFunc::from_dyn(Box::new(StepGuard { limiter })));
    eval.extra_mut = Some(ctx);
    Ok(())
}

fn compile_bundle_impl(
    modules_in: &[(&str, &str)],
    limits_raw: NexusViewsEvalLimits,
    callbacks: NexusViewsHostCallbacks,
) -> Result<(NexusViewsBundle, usize), String> {
    if modules_in.is_empty() {
        return Err("bundle must contain at least one module".to_owned());
    }
    let resolved_limits = ResolvedLimits::from_ffi(&limits_raw);
    let dialect = views_dialect();
    let mut names = Vec::with_capacity(modules_in.len());
    let mut parsed = HashMap::new();
    let mut seen = HashSet::new();

    for &(name, src) in modules_in {
        if !seen.insert(name.to_owned()) {
            return Err(format!("{name}:1:1: duplicate module '{name}'"));
        }
        let ast = AstModule::parse(name, src.to_owned(), &dialect)
            .map_err(|e| format_starlark_error(&e, name))?;
        names.push(name.to_owned());
        parsed.insert(name.to_owned(), ast);
    }

    let load_order = topo_sort_modules(&names, &parsed)?;
    let mut frozen_modules: HashMap<String, FrozenModule> = HashMap::new();

    for mod_name in &load_order {
        let ast = parsed
            .remove(mod_name)
            .ok_or_else(|| format!("{mod_name}:1:1: missing AST"))?;
        let loader_map: HashMap<&str, &FrozenModule> = frozen_modules
            .iter()
            .map(|(k, v)| (k.as_str(), v))
            .collect();
        let loader = ReturnFileLoader { modules: &loader_map };
        let frozen = Module::with_temp_heap(|module| -> Result<FrozenModule, String> {
            let limiter = Arc::new(EvalLimiter::new(resolved_limits));
            let mut ctx = EvalContext {
                callbacks,
                in_toplevel_load: true,
            };
            {
                let mut eval = Evaluator::new(&module);
                eval.set_loader(&loader);
                configure_evaluator(&mut eval, Arc::clone(&limiter), &mut ctx)
                    .map_err(|e| limiter.format_err(&e, mod_name))?;
                eval.eval_module(ast, shared_globals())
                    .map_err(|e| limiter.format_err(&e, mod_name))?;
            }
            module
                .freeze_named(FrozenHeapName::User(Box::new(mod_name.clone())))
                .map_err(|e| format_located_error(None, mod_name, format!("freeze failed: {e:?}")))
        })?;
        frozen_modules.insert(mod_name.clone(), frozen);
    }

    let mut test_count = 0usize;
    for mod_name in &load_order {
        let frozen = &frozen_modules[mod_name];
        let mut test_names: Vec<String> = frozen
            .names()
            .filter_map(|s| {
                let n = s.as_str();
                if n.starts_with("test_") {
                    Some(n.to_owned())
                } else {
                    None
                }
            })
            .collect();
        test_names.sort();

        for test_name in test_names {
            let owned = match frozen.get_option(&test_name) {
                Ok(Some(v)) => v,
                _ => continue,
            };
            if owned.value().get_type() != "function" {
                continue;
            }
            if let Some(reset_fn) = callbacks.test_reset {
                unsafe {
                    reset_fn(callbacks.host_ctx);
                }
            }
            Module::with_temp_heap(|eval_mod| -> Result<(), String> {
                let func = unsafe { owned.owned_frozen_value(eval_mod.frozen_heap()).to_value() };
                let limiter = Arc::new(EvalLimiter::new(resolved_limits));
                let mut ctx = EvalContext {
                    callbacks,
                    in_toplevel_load: false,
                };
                let mut eval = Evaluator::new(&eval_mod);
                configure_evaluator(&mut eval, Arc::clone(&limiter), &mut ctx)
                    .map_err(|e| limiter.format_err(&e, mod_name))?;
                eval.eval_function(func, &[], &[]).map_err(|e| {
                    let base = limiter.format_err(&e, mod_name);
                    if e.span().is_none() && e.call_stack().frames.is_empty() {
                        format!("{base} (in {mod_name}::{test_name})")
                    } else {
                        base
                    }
                })?;
                Ok(())
            })?;
            test_count += 1;
        }
    }

    let bundle = NexusViewsBundle {
        module_count: frozen_modules.len(),
        modules: frozen_modules,
        test_count,
    };
    Ok((bundle, test_count))
}

fn bundle_call_impl(
    bundle: &NexusViewsBundle,
    module_name: &str,
    fn_name: &str,
    args_json: &str,
    limits_raw: NexusViewsEvalLimits,
    callbacks: NexusViewsHostCallbacks,
) -> NexusViewsCallResult {
    let resolved_limits = ResolvedLimits::from_ffi(&limits_raw);
    let limiter = Arc::new(EvalLimiter::new(resolved_limits));

    let frozen = match bundle.modules.get(module_name) {
        Some(m) => m,
        None => {
            return NexusViewsCallResult::err(
                format!("{module_name}:1:1: module '{module_name}' not found"),
                limiter.stats(),
            );
        }
    };
    let owned = match frozen.get_option(fn_name) {
        Ok(Some(v)) => v,
        Ok(None) | Err(_) => {
            return NexusViewsCallResult::err(
                format!("{module_name}:1:1: function '{fn_name}' not found"),
                limiter.stats(),
            );
        }
    };
    let parsed_args: Vec<JsonValue> = if args_json.trim().is_empty() {
        Vec::new()
    } else {
        match serde_json::from_str::<JsonValue>(args_json) {
            Ok(JsonValue::Array(items)) => items,
            Ok(other) => {
                return NexusViewsCallResult::err(
                    format!("{module_name}:1:1: call arguments must be a JSON array, got {other}"),
                    limiter.stats(),
                );
            }
            Err(e) => {
                return NexusViewsCallResult::err(
                    format!("{module_name}:1:1: invalid args JSON: {e}"),
                    limiter.stats(),
                );
            }
        }
    };

    let res_json = Module::with_temp_heap(|eval_mod| -> Result<String, String> {
        let func = unsafe { owned.owned_frozen_value(eval_mod.frozen_heap()).to_value() };
        let positional: Vec<Value<'_>> = parsed_args
            .iter()
            .map(|a| alloc_json(eval_mod.heap(), a))
            .collect();
        let mut ctx = EvalContext {
            callbacks,
            in_toplevel_load: false,
        };
        let mut eval = Evaluator::new(&eval_mod);
        configure_evaluator(&mut eval, Arc::clone(&limiter), &mut ctx)
            .map_err(|e| limiter.format_err(&e, module_name))?;
        let ret = eval
            .eval_function(func, &positional, &[])
            .map_err(|e| limiter.format_err(&e, module_name))?;
        let out_j = to_json(ret).map_err(|e| format!("{module_name}:1:1: {e}"))?;
        serde_json::to_string(&out_j).map_err(|e| format!("{module_name}:1:1: {e}"))
    });

    match res_json {
        Ok(json_str) => NexusViewsCallResult {
            ok: 1,
            result_json: NexusViewsOwnedStr::from_string(json_str),
            error: NexusViewsOwnedStr::empty(),
            stats: limiter.stats(),
        },
        Err(err) => NexusViewsCallResult::err(err, limiter.stats()),
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_views_resp_set(
    resp: *mut NexusViewsRespBuf,
    ptr: *const c_char,
    len: usize,
    ok: i32,
) {
    if resp.is_null() {
        return;
    }
    let buf = unsafe { &mut *resp };
    buf.ok = ok != 0;
    buf.data.clear();
    if !ptr.is_null() && len > 0 {
        let bytes = unsafe { slice::from_raw_parts(ptr as *const u8, len) };
        buf.data.extend_from_slice(bytes);
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_views_string_free(ptr: *mut c_char) {
    if !ptr.is_null() {
        unsafe {
            let _ = CString::from_raw(ptr);
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_views_bundle_free(bundle: *mut NexusViewsBundle) {
    if !bundle.is_null() {
        unsafe {
            drop(Box::from_raw(bundle));
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_views_bundle_module_count(bundle: *const NexusViewsBundle) -> usize {
    if bundle.is_null() {
        return 0;
    }
    unsafe { &*bundle }.module_count
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_views_bundle_test_count(bundle: *const NexusViewsBundle) -> usize {
    if bundle.is_null() {
        return 0;
    }
    unsafe { &*bundle }.test_count
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_views_compile_bundle(
    modules: *const NexusViewsModuleInput,
    module_count: usize,
    limits: NexusViewsEvalLimits,
    callbacks: NexusViewsHostCallbacks,
) -> NexusViewsCompileResult {
    let res = catch_unwind(AssertUnwindSafe(|| -> NexusViewsCompileResult {
        if module_count > 0 && modules.is_null() {
            return NexusViewsCompileResult::err("null modules array");
        }
        let slice_in = if module_count == 0 {
            &[]
        } else {
            unsafe { slice::from_raw_parts(modules, module_count) }
        };
        let mut owned_inputs = Vec::with_capacity(slice_in.len());
        for (idx, m) in slice_in.iter().enumerate() {
            let name = match unsafe { cstr_to_str(m.name, "module.name") } {
                Ok(n) => n,
                Err(e) => return NexusViewsCompileResult::err(format!("module[{idx}]: {e}")),
            };
            let src = if m.source_len == 0 {
                ""
            } else if m.source.is_null() {
                return NexusViewsCompileResult::err(format!("{name}:1:1: null source buffer"));
            } else {
                let bytes = unsafe { slice::from_raw_parts(m.source as *const u8, m.source_len) };
                match str::from_utf8(bytes) {
                    Ok(s) => s,
                    Err(e) => return NexusViewsCompileResult::err(format!("{name}:1:1: invalid UTF-8: {e}")),
                }
            };
            owned_inputs.push((name, src));
        }

        match compile_bundle_impl(&owned_inputs, limits, callbacks) {
            Ok((bundle, test_count)) => NexusViewsCompileResult {
                bundle: Box::into_raw(Box::new(bundle)),
                test_count,
                error: NexusViewsOwnedStr::empty(),
            },
            Err(err) => NexusViewsCompileResult::err(err),
        }
    }));
    res.unwrap_or_else(|_| NexusViewsCompileResult::err("panic inside nexus_views_compile_bundle"))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_views_bundle_call(
    bundle: *const NexusViewsBundle,
    module_name: *const c_char,
    fn_name: *const c_char,
    args_json: *const c_char,
    limits: NexusViewsEvalLimits,
    callbacks: NexusViewsHostCallbacks,
) -> NexusViewsCallResult {
    let res = catch_unwind(AssertUnwindSafe(|| -> NexusViewsCallResult {
        let zero = NexusViewsEvalStats::default();
        if bundle.is_null() {
            return NexusViewsCallResult::err("null bundle pointer", zero);
        }
        let b = unsafe { &*bundle };
        let mod_name = match unsafe { cstr_to_str(module_name, "module_name") } {
            Ok(s) => s,
            Err(e) => return NexusViewsCallResult::err(format!("{e}"), zero),
        };
        let func = match unsafe { cstr_to_str(fn_name, "fn_name") } {
            Ok(s) => s,
            Err(e) => return NexusViewsCallResult::err(format!("{e}"), zero),
        };
        let args = if args_json.is_null() {
            "[]"
        } else {
            match unsafe { cstr_to_str(args_json, "args_json") } {
                Ok(s) => s,
                Err(e) => return NexusViewsCallResult::err(format!("{e}"), zero),
            }
        };
        bundle_call_impl(b, mod_name, func, args, limits, callbacks)
    }));
    res.unwrap_or_else(|_| NexusViewsCallResult::err("panic inside nexus_views_bundle_call", NexusViewsEvalStats::default()))
}

#[cfg(test)]
mod dos_tests {
    use super::*;

    #[test]
    fn dos_dag_deep_nesting_and_string_amplification_blocked() {
        let src = r#"
def dag_return():
    x = [1, 1]
    for _ in range(30):
        x = [x, x]
    return x

def deep_return():
    x = []
    for _ in range(500):
        x = [x]
    return x

def dag_json():
    x = [1, 1]
    for _ in range(30):
        x = [x, x]
    return json.encode(x)

def dag_str():
    x = [1, 1]
    for _ in range(30):
        x = [x, x]
    return str(x)

def str_amp():
    s = "A" * 100000
    return [s] * 300
"#;
        let limits = NexusViewsEvalLimits {
            max_steps: 50_000,
            max_ticks: 0,
            max_duration_ms: 5000,
            max_heap_bytes: 0,
            max_callstack_depth: 0,
        };
        let cbs = NexusViewsHostCallbacks {
            host_ctx: std::ptr::null_mut(),
            host_invoke: None,
            test_reset: None,
        };
        let (bundle, _) = compile_bundle_impl(&[("dos.star", src)], limits, cbs)
            .expect("compile dos.star");
        for fn_name in ["dag_return", "deep_return", "dag_json", "dag_str", "str_amp"] {
            let res = bundle_call_impl(&bundle, "dos.star", fn_name, "[]", limits, cbs);
            assert_eq!(res.ok, 0, "{fn_name} must be rejected");
            let err = unsafe {
                if res.error.ptr.is_null() {
                    String::new()
                } else {
                    std::ffi::CStr::from_ptr(res.error.ptr).to_string_lossy().into_owned()
                }
            };
            unsafe {
                nexus_views_string_free(res.error.ptr);
                nexus_views_string_free(res.result_json.ptr);
            }
            assert!(
                err.contains("depth") || err.contains("budget"),
                "{fn_name}: expected depth/budget error, got: {err}"
            );
        }
    }
}
