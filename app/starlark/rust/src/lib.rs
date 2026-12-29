#![deny(warnings)]

mod eval_clock;
mod game_builtins;
mod ui_arena;
mod value;

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::ffi::{CStr, CString};
use std::os::raw::{c_char, c_void};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::slice;
use std::str;
use std::sync::atomic::{AtomicU64, AtomicU8, Ordering};
use std::sync::{Arc, OnceLock};

use anyhow::Context;
use serde::{Deserialize, Serialize};
use serde_json::Value as JsonValue;
use starlark::any::ProvidesStaticType;
use starlark::codemap::{FileSpan, FileSpanRef, Pos, Span};
use starlark::environment::{FrozenModule, Globals, GlobalsBuilder, LibraryExtension, Module};
use starlark::eval::{BeforeStmtFunc, BeforeStmtFuncDyn, Evaluator, FileLoader};
use starlark::starlark_module;
use starlark::syntax::{AstModule, Dialect};
use starlark::values::none::NoneType;
use starlark::values::Value;
use starlark::ErrorKind;

use crate::eval_clock::{NexusA13EvalClock, Stopwatch};
use crate::value::{
    json_to_starlark, register_secret_ref_type, starlark_to_host_json, starlark_to_plain_json,
    SecretRef,
};

// ---------------------------------------------------------------------------
// C ABI Types
// ---------------------------------------------------------------------------

#[repr(C)]
pub struct NexusA13ModuleInput {
    pub name: *const c_char,
    pub source: *const c_char,
    pub source_len: usize,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct NexusA13EvalLimits {
    pub max_steps: u64,
    pub max_ticks: u64,
    pub max_duration_ms: u64,
    pub max_heap_bytes: usize,
    pub max_callstack_depth: usize,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct NexusA13EvalStats {
    pub steps: u64,
    pub duration_us: u64,
}

pub struct NexusA13RespBuf {
    ok: bool,
    data: Vec<u8>,
}

pub type NexusA13HostInvokeFn = unsafe extern "C" fn(
    host_ctx: *mut c_void,
    cap_ptr: *const c_char,
    cap_len: usize,
    args_json_ptr: *const c_char,
    args_json_len: usize,
    resp: *mut NexusA13RespBuf,
);

pub type NexusA13TestResetFn = unsafe extern "C" fn(host_ctx: *mut c_void);

#[repr(C)]
#[derive(Clone, Copy)]
pub struct NexusA13HostCallbacks {
    pub host_ctx: *mut c_void,
    pub host_invoke: Option<NexusA13HostInvokeFn>,
    pub test_reset: Option<NexusA13TestResetFn>,
    pub clock: NexusA13EvalClock,
}

#[repr(C)]
pub struct NexusA13OwnedStr {
    pub ptr: *mut c_char,
    pub len: usize,
}

#[repr(C)]
pub struct NexusA13CompileResult {
    pub bundle: *mut NexusA13Bundle,
    pub test_count: usize,
    pub schemas_json: NexusA13OwnedStr,
    pub pins_json: NexusA13OwnedStr,
    pub error: NexusA13OwnedStr,
}

impl NexusA13CompileResult {
    fn err(msg: impl Into<String>) -> Self {
        Self {
            bundle: std::ptr::null_mut(),
            test_count: 0,
            schemas_json: NexusA13OwnedStr::empty(),
            pins_json: NexusA13OwnedStr::empty(),
            error: NexusA13OwnedStr::from_string(msg.into()),
        }
    }
}

#[repr(C)]
pub struct NexusA13CallResult {
    pub ok: i32,
    pub result_json: NexusA13OwnedStr,
    pub error: NexusA13OwnedStr,
    pub stats: NexusA13EvalStats,
}

impl NexusA13CallResult {
    fn err(msg: impl Into<String>, stats: NexusA13EvalStats) -> Self {
        Self {
            ok: 0,
            result_json: NexusA13OwnedStr::empty(),
            error: NexusA13OwnedStr::from_string(msg.into()),
            stats,
        }
    }
}

pub type NexusA13BytesSinkFn =
    Option<unsafe extern "C" fn(sink_ctx: *mut c_void, ptr: *const u8, len: usize)>;

#[repr(C)]
pub struct NexusA13UiEvalResult {
    pub ok: i32,
    pub error: NexusA13OwnedStr,
    pub err_module: NexusA13OwnedStr,
    pub err_line: u32,
    pub err_col: u32,
    pub stats: NexusA13EvalStats,
}

impl NexusA13UiEvalResult {
    fn err(
        msg: impl Into<String>,
        module: impl Into<String>,
        line: u32,
        col: u32,
        stats: NexusA13EvalStats,
    ) -> Self {
        Self {
            ok: 0,
            error: NexusA13OwnedStr::from_string(msg.into()),
            err_module: NexusA13OwnedStr::from_string(module.into()),
            err_line: line,
            err_col: col,
            stats,
        }
    }
}

pub struct NexusA13Bundle {
    modules: HashMap<String, FrozenModule>,
    load_order: Vec<String>,
    test_count: usize,
    schemas_json: String,
    pins_json: String,
    // The most memory the heap limit counted for one module's load.
    #[cfg(test)]
    counted_bytes: usize,
}

// Compile-time assertion that compiled frozen bundles are Sync + Send across reader threads.
const _: () = {
    fn assert_send_sync<T: Send + Sync>() {}
    fn check() {
        assert_send_sync::<NexusA13Bundle>();
    }
    let _ = check;
};

// ---------------------------------------------------------------------------
// Owned String Helpers
// ---------------------------------------------------------------------------

impl NexusA13OwnedStr {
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
        anyhow::bail!("null pointer for {}", name);
    }
    CStr::from_ptr(ptr)
        .to_str()
        .with_context(|| format!("invalid UTF-8 in {}", name))
}

unsafe fn opt_cstr_to_str<'a>(ptr: *const c_char, name: &str) -> anyhow::Result<Option<&'a str>> {
    if ptr.is_null() {
        return Ok(None);
    }
    let s = CStr::from_ptr(ptr)
        .to_str()
        .with_context(|| format!("invalid UTF-8 in {}", name))?;
    if s.is_empty() {
        Ok(None)
    } else {
        Ok(Some(s))
    }
}

// ---------------------------------------------------------------------------
// Eval Limiter & Budget Enforcement
// ---------------------------------------------------------------------------

#[derive(Clone, Copy)]
struct ResolvedLimits {
    max_steps: u64,
    max_ticks: u64,
    max_duration_ms: u64,
    max_heap_bytes: usize,
    max_callstack_depth: usize,
}

impl ResolvedLimits {
    fn from_ffi(limits: &NexusA13EvalLimits) -> Self {
        let max_steps = if limits.max_steps == 0 {
            100_000
        } else {
            limits.max_steps
        };
        let max_duration_ms = if limits.max_duration_ms == 0 {
            500
        } else {
            limits.max_duration_ms
        };
        let max_ticks = if limits.max_ticks == 0 {
            max_steps.saturating_mul(64).max(4000)
        } else {
            limits.max_ticks
        };
        let max_heap_bytes = if limits.max_heap_bytes == 0 {
            16 * 1024 * 1024
        } else {
            limits.max_heap_bytes
        };
        let max_callstack_depth = if limits.max_callstack_depth == 0 {
            64
        } else {
            limits.max_callstack_depth
        };
        Self {
            max_steps,
            max_ticks,
            max_duration_ms,
            max_heap_bytes,
            max_callstack_depth,
        }
    }
}

const ABORT_NONE: u8 = 0;
const ABORT_STEP_BUDGET: u8 = 1;
const ABORT_DEADLINE: u8 = 2;

/// max_duration_ms is a limit on the evaluation's own CPU time. A script that waits still holds its caller (the
/// engine's one loop): for a CPU, which is the machine's doing and is not refused, or in host calls such as store
/// commits on a slow disk, which it goes on asking for. No limit can break into a host call, so past this many times
/// max_duration_ms on the wall clock no further one is started: 2 s for the default 500 ms. Core takes an application
/// for dead 5 s after the last heartbeat it answered; that one may be 1 s old when the script starts, and the last
/// host call still runs to its end.
const WALL_FACTOR: u64 = 4;

struct EvalLimiter {
    watch: Stopwatch,
    limits: ResolvedLimits,
    steps: AtomicU64,
    abort_kind: AtomicU8,
    // Which clock ran out, with both readings, as they were when it did.
    deadline_error: OnceLock<String>,
}

impl EvalLimiter {
    fn new(limits: ResolvedLimits, clock: NexusA13EvalClock) -> Self {
        Self {
            watch: Stopwatch::start(clock),
            limits,
            steps: AtomicU64::new(0),
            abort_kind: AtomicU8::new(ABORT_NONE),
            deadline_error: OnceLock::new(),
        }
    }

    fn on_step(&self) -> anyhow::Result<()> {
        let next = self.steps.fetch_add(1, Ordering::Relaxed) + 1;
        if next > self.limits.max_steps {
            self.abort(ABORT_STEP_BUDGET);
            anyhow::bail!(
                "step budget exceeded ({} > {})",
                next,
                self.limits.max_steps
            );
        }
        if (next & 63) == 1 && self.cpu_ran_out() {
            anyhow::bail!("{}", self.deadline_text());
        }
        Ok(())
    }

    fn abort(&self, kind: u8) {
        let _ = self.abort_kind.compare_exchange(ABORT_NONE, kind, Ordering::Relaxed, Ordering::Relaxed);
    }

    fn cpu_ran_out(&self) -> bool {
        // A thread's CPU time never passes the wall clock, which is much the cheaper of the two to read.
        let limit_us = self.limits.max_duration_ms.saturating_mul(1000);
        let wall_us = self.watch.wall_us();
        if wall_us <= limit_us {
            return false;
        }
        let cpu_us = self.watch.cpu_us();
        if cpu_us <= limit_us {
            return false;
        }
        let _ = self.deadline_error.set(format!(
            "CPU deadline exceeded: the script used {} ms of CPU time, limit {} ms ({} ms on the wall clock)",
            cpu_us / 1000,
            self.limits.max_duration_ms,
            wall_us / 1000
        ));
        self.abort(ABORT_DEADLINE);
        true
    }

    fn wall_ran_out(&self) -> bool {
        let limit_ms = self.limits.max_duration_ms.saturating_mul(WALL_FACTOR);
        let wall_us = self.watch.wall_us();
        if wall_us <= limit_ms.saturating_mul(1000) {
            return false;
        }
        let _ = self.deadline_error.set(format!(
            "wall-clock deadline exceeded: {} ms on the wall clock, limit {} ms, before another host call \
             (the script used {} ms of CPU time, limit {} ms)",
            wall_us / 1000,
            limit_ms,
            self.watch.cpu_us() / 1000,
            self.limits.max_duration_ms
        ));
        self.abort(ABORT_DEADLINE);
        true
    }

    fn deadline_text(&self) -> &str {
        self.deadline_error.get().map_or("deadline exceeded", String::as_str)
    }

    fn is_cancelled_or_expired(&self) -> bool {
        match self.abort_kind.load(Ordering::Relaxed) {
            // Preserve the exact `step budget exceeded` error produced by StepGuard
            // instead of letting Evaluator::eval_function's trailing infrequent check
            // overwrite it with `Evaluation cancelled`.
            ABORT_STEP_BUDGET => false,
            ABORT_DEADLINE => true,
            _ => self.cpu_ran_out(),
        }
    }

    // Game M10: the deadline also bounds host calls. None is started once either clock has run out. One that returns
    // is judged by CPU time alone: how long it waited is no fault of the script, and its answer may be a commit done.
    fn before_host_call(&self) -> anyhow::Result<()> {
        if self.is_cancelled_or_expired() || self.wall_ran_out() {
            anyhow::bail!("{}", self.deadline_text());
        }
        Ok(())
    }

    fn after_host_call(&self) -> anyhow::Result<()> {
        if self.is_cancelled_or_expired() {
            anyhow::bail!("{}", self.deadline_text());
        }
        Ok(())
    }

    fn is_aborted(&self) -> bool {
        self.abort_kind.load(Ordering::Relaxed) != ABORT_NONE
    }

    fn format_err(&self, err: &starlark::Error, fallback_module: &str) -> String {
        let formatted = format_starlark_error(err, fallback_module);
        if self.abort_kind.load(Ordering::Relaxed) == ABORT_DEADLINE
            && formatted.contains("Evaluation cancelled")
        {
            return formatted.replace("Evaluation cancelled", self.deadline_text());
        }
        formatted
    }

    fn steps(&self) -> u64 {
        self.steps.load(Ordering::Relaxed)
    }

    fn elapsed_us(&self) -> u64 {
        self.watch.wall_us()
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
        eval: &mut Evaluator<'v, '_, 'e>,
    ) -> starlark::Result<()> {
        if continued {
            return Ok(());
        }
        let alloc = eval.heap().allocated_bytes();
        if alloc > self.limiter.limits.max_heap_bytes {
            return Err(starlark::Error::new_other(anyhow::anyhow!(
                "heap limit exceeded ({} > {} bytes)",
                alloc,
                self.limiter.limits.max_heap_bytes
            )));
        }
        self.limiter
            .on_step()
            .map_err(starlark::Error::new_other)
    }
}

// ---------------------------------------------------------------------------
// Host Dispatch Context & Capabilities
// ---------------------------------------------------------------------------

#[derive(ProvidesStaticType)]
pub(crate) struct EvalContext {
    callbacks: NexusA13HostCallbacks,
    in_toplevel_load: bool,
    pub(crate) is_test_mode: bool,
    pub(crate) current_module: String,
    pub(crate) game_state: game_builtins::DryRunGameState,
    limiter: Arc<EvalLimiter>,
}

impl EvalContext {
    fn from_eval<'v, 'a, 'e>(eval: &'a mut Evaluator<'v, '_, 'e>) -> anyhow::Result<&'a mut Self> {
        let extra = eval
            .extra_mut
            .as_deref_mut()
            .ok_or_else(|| anyhow::anyhow!("missing Starlark EvalContext"))?;
        extra
            .downcast_mut::<EvalContext>()
            .ok_or_else(|| anyhow::anyhow!("unexpected EvalContext type"))
    }

    pub(crate) fn try_invoke_custom_host(&self, cap: &str, args: &JsonValue) -> anyhow::Result<Option<JsonValue>> {
        if self.in_toplevel_load {
            anyhow::bail!("effectful capability '{}' is forbidden during module top-level load", cap);
        }
        let Some(invoke) = self.callbacks.host_invoke else {
            return Ok(None);
        };
        self.limiter.before_host_call()?;
        let args_str = serde_json::to_string(args)?;
        let mut resp = NexusA13RespBuf { ok: false, data: Vec::new() };
        unsafe {
            invoke(
                self.callbacks.host_ctx,
                cap.as_ptr() as *const c_char,
                cap.len(),
                args_str.as_ptr() as *const c_char,
                args_str.len(),
                &mut resp as *mut NexusA13RespBuf,
            );
        }
        self.limiter.after_host_call()?;
        let text = String::from_utf8(resp.data).context("host capability response is not valid UTF-8")?;
        if !resp.ok {
            anyhow::bail!("{}", text);
        }
        if text.is_empty() {
            return Ok(Some(JsonValue::Null));
        }
        let parsed: JsonValue = serde_json::from_str(&text)
            .with_context(|| format!("invalid JSON returned from host capability '{}'", cap))?;
        Ok(Some(parsed))
    }

    fn invoke_host(&self, cap: &str, args: &JsonValue) -> anyhow::Result<JsonValue> {
        if self.in_toplevel_load {
            anyhow::bail!(
                "effectful capability '{}' is forbidden during module top-level load",
                cap
            );
        }
        let invoke = self
            .callbacks
            .host_invoke
            .ok_or_else(|| anyhow::anyhow!("host capability '{}' is not wired", cap))?;
        self.limiter.before_host_call()?;
        let args_str = serde_json::to_string(args)?;
        let mut resp = NexusA13RespBuf {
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
                &mut resp as *mut NexusA13RespBuf,
            );
        }
        self.limiter.after_host_call()?;
        let text =
            String::from_utf8(resp.data).context("host capability response is not valid UTF-8")?;
        if !resp.ok {
            anyhow::bail!("{}", text);
        }
        if text.is_empty() {
            return Ok(JsonValue::Null);
        }
        let parsed: JsonValue = serde_json::from_str(&text)
            .with_context(|| format!("invalid JSON returned from host capability '{}'", cap))?;
        Ok(parsed)
    }
}

fn invoke_capability<'v>(
    eval: &mut Evaluator<'v, '_, '_>,
    cap: &str,
    args: JsonValue,
) -> starlark::Result<Value<'v>> {
    let json_resp = {
        let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
        ctx.invoke_host(cap, &args)
            .map_err(starlark::Error::new_other)?
    };
    json_to_starlark(&json_resp, eval.heap(), 0).map_err(starlark::Error::new_other)
}

fn invoke_vault_secret_ref<'v>(
    eval: &mut Evaluator<'v, '_, '_>,
    secret_id: &str,
) -> starlark::Result<SecretRef> {
    let json_resp = {
        let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
        ctx.invoke_host(
            "vault_secret_ref",
            &serde_json::json!({ "secret_id": secret_id }),
        )
        .map_err(starlark::Error::new_other)?
    };
    let handle = json_resp
        .get("handle")
        .and_then(|v| v.as_str())
        .ok_or_else(|| {
            starlark::Error::new_other(anyhow::anyhow!(
                "vault_secret_ref host response missing 'handle'"
            ))
        })?;
    let scope = json_resp
        .get("scope")
        .and_then(|v| v.as_str())
        .unwrap_or("vault");
    Ok(SecretRef::new(handle.to_owned(), scope.to_owned()))
}

fn path_has_dir(path: &str, dir: &str) -> bool {
    path.rsplit_once("/")
        .is_some_and(|(parent, _)| parent.split("/").any(|seg| seg == dir))
}

#[starlark_module]
fn register_capabilities(globals: &mut GlobalsBuilder) {
    fn store_get<'v>(key: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let is_sprint_or_views = {
            let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
            path_has_dir(&ctx.current_module, "sprint")
                || path_has_dir(&ctx.current_module, "views")
                || key.starts_with("sprint/")
                || key.starts_with("fleet/")
                || key.starts_with("mail/")
                || key.starts_with("bus/")
                || key.starts_with("cairn/")
                || key.starts_with("config/")
        };
        if is_sprint_or_views {
            let v = {
                let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
                if !ctx.is_test_mode {
                    let res = ctx
                        .try_invoke_custom_host("sprint_store_get", &serde_json::json!({ "key": key }))
                        .map_err(starlark::Error::new_other)?
                        .ok_or_else(|| {
                            starlark::Error::new_other(anyhow::anyhow!(
                                "unknown host capability 'sprint_store_get' (live host has no silent mock fallback)"
                            ))
                        })?;
                    return json_to_starlark(&res, eval.heap(), 0).map_err(starlark::Error::new_other);
                }
                match ctx.game_state.sprint_records.get(key) {
                    Some((ver, val)) => serde_json::json!({"exists": true, "version": *ver, "value": val}),
                    None => serde_json::json!({"exists": false, "version": 0, "value": JsonValue::Null}),
                }
            };
            return json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other);
        }
        invoke_capability(eval, "store_get", serde_json::json!({ "key": key }))
    }

    fn store_txn<'v>(
        ops: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let ops_json = starlark_to_host_json(ops, 0).map_err(starlark::Error::new_other)?;
        invoke_capability(eval, "store_txn", serde_json::json!({ "ops": ops_json }))
    }

    fn vault_secret_ref<'v>(
        secret_id: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<SecretRef> {
        invoke_vault_secret_ref(eval, secret_id)
    }

    fn job_request<'v>(
        kind: &str,
        payload: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let payload_json =
            starlark_to_host_json(payload, 0).map_err(starlark::Error::new_other)?;
        invoke_capability(
            eval,
            "job_request",
            serde_json::json!({ "kind": kind, "payload": payload_json }),
        )
    }

    fn trace_emit<'v>(
        action_or_rec: Value<'v>,
        #[starlark(default = NoneType)] fields: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        if let Some(action) = action_or_rec.unpack_str() {
            let fields_json = if fields.is_none() {
                serde_json::json!({})
            } else {
                starlark_to_host_json(fields, 0).map_err(starlark::Error::new_other)?
            };
            return invoke_capability(
                eval,
                "trace_emit",
                serde_json::json!({ "action": action, "fields": fields_json }),
            );
        }
        let rec_json = starlark_to_plain_json(action_or_rec, 0).map_err(starlark::Error::new_other)?;
        {
            let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
            if ctx.is_test_mode {
                ctx.game_state.traces.push(rec_json);
                return Ok(Value::new_bool(true));
            }
        }
        let action = rec_json
            .get("action")
            .or_else(|| rec_json.get("event"))
            .and_then(|v| v.as_str())
            .unwrap_or("game.trace")
            .to_owned();
        let _ = invoke_capability(
            eval,
            "trace_emit",
            serde_json::json!({ "action": action, "fields": rec_json }),
        )?;
        Ok(Value::new_bool(true))
    }

    fn config_pin<'v>(name: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_capability(eval, "config_pin", serde_json::json!({ "name": name }))
    }

    fn __test_expect_fail<'v>(
        func: Value<'v>,
        #[starlark(default = "")] expected_substr: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<NoneType> {
        let (is_test_mode, limiter) = {
            let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
            (ctx.is_test_mode, Arc::clone(&ctx.limiter))
        };
        if !is_test_mode {
            return Err(starlark::Error::new_other(anyhow::anyhow!(
                "__test_expect_fail is only permitted inside test_* self-tests"
            )));
        }
        match eval.eval_function(func, &[], &[]) {
            Ok(_) => Err(starlark::Error::new_other(anyhow::anyhow!(
                "expected failure containing '{}', but callable succeeded",
                expected_substr
            ))),
            Err(err) => {
                // Never swallow step/deadline/heap/callstack exhaustion errors.
                if limiter.is_aborted()
                    || limiter.steps() > limiter.limits.max_steps
                    || matches!(err.kind(), ErrorKind::Other(_))
                {
                    let msg = format!("{:#}", err);
                    if msg.contains("budget exceeded") || msg.contains("deadline exceeded") {
                        return Err(err);
                    }
                }
                let msg = format!("{:#}", err);
                if !expected_substr.is_empty() && !msg.contains(expected_substr) {
                    return Err(starlark::Error::new_other(anyhow::anyhow!(
                        "expected failure containing '{}', got '{}'",
                        expected_substr,
                        msg
                    )));
                }
                Ok(NoneType)
            }
        }
    }
}

#[starlark_module]
fn register_store_ns(globals: &mut GlobalsBuilder) {
    fn get<'v>(key: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_capability(eval, "store_get", serde_json::json!({ "key": key }))
    }

    fn txn<'v>(ops: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let ops_json = starlark_to_host_json(ops, 0).map_err(starlark::Error::new_other)?;
        invoke_capability(eval, "store_txn", serde_json::json!({ "ops": ops_json }))
    }
}

#[starlark_module]
fn register_vault_ns(globals: &mut GlobalsBuilder) {
    fn secret_ref<'v>(
        secret_id: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<SecretRef> {
        invoke_vault_secret_ref(eval, secret_id)
    }
}

#[starlark_module]
fn register_job_ns(globals: &mut GlobalsBuilder) {
    fn request<'v>(
        kind: &str,
        payload: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let payload_json =
            starlark_to_host_json(payload, 0).map_err(starlark::Error::new_other)?;
        invoke_capability(
            eval,
            "job_request",
            serde_json::json!({ "kind": kind, "payload": payload_json }),
        )
    }
}

#[starlark_module]
fn register_trace_ns(globals: &mut GlobalsBuilder) {
    fn emit<'v>(
        action: &str,
        #[starlark(default = NoneType)] fields: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let fields_json = if fields.is_none() {
            serde_json::json!({})
        } else {
            starlark_to_host_json(fields, 0).map_err(starlark::Error::new_other)?
        };
        invoke_capability(
            eval,
            "trace_emit",
            serde_json::json!({ "action": action, "fields": fields_json }),
        )
    }
}

#[starlark_module]
fn register_config_ns(globals: &mut GlobalsBuilder) {
    fn pin<'v>(name: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        invoke_capability(eval, "config_pin", serde_json::json!({ "name": name }))
    }

}

fn checked_mul_impl<'v>(
    a: Value<'v>,
    b: Value<'v>,
    eval: &mut Evaluator<'v, '_, '_>,
) -> starlark::Result<Value<'v>> {
    let repeat_bytes = |seq: Value<'v>, cnt: Value<'v>| -> Option<usize> {
        let n_i64 = cnt.unpack_i32().map(|v| v as i64).or_else(|| {
            if cnt.get_type() == "int" {
                cnt.to_str().parse::<i64>().ok().or(Some(i64::MAX))
            } else {
                None
            }
        })?;
        if n_i64 <= 0 {
            return Some(0);
        }
        let n = n_i64 as usize;
        if let Some(st) = seq.unpack_str() {
            return Some(st.len().saturating_mul(n));
        }
        if let Some(list) = starlark::values::list::ListRef::from_value(seq) {
            return Some(list.len().saturating_mul(n).saturating_mul(16));
        }
        if let Some(tup) = starlark::values::tuple::TupleRef::from_value(seq) {
            return Some(tup.len().saturating_mul(n).saturating_mul(16));
        }
        None
    };

    if let Some(needed) = repeat_bytes(a, b).or_else(|| repeat_bytes(b, a)) {
        let max_heap = EvalContext::from_eval(eval)
            .map(|c| c.limiter.limits.max_heap_bytes)
            .unwrap_or(16 * 1024 * 1024);
        let used = eval.heap().allocated_bytes();
        if needed > max_heap || used.saturating_add(needed) > max_heap {
            return Err(starlark::Error::new_other(anyhow::anyhow!(
                "heap limit exceeded: repeat allocation (~{} bytes) exceeds max_heap_bytes ({} bytes, used {})",
                needed,
                max_heap,
                used
            )));
        }
    }
    a.mul(b, eval.heap())
}

#[starlark_module]
fn register_mul_guard(globals: &mut GlobalsBuilder) {
    fn nexus_checked_mul<'v>(
        a: Value<'v>,
        b: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        checked_mul_impl(a, b, eval)
    }

    fn nexus_checked_imul_index<'v>(
        container: Value<'v>,
        key: Value<'v>,
        rhs: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<NoneType> {
        let old = container.at(key, eval.heap())?;
        let next = checked_mul_impl(old, rhs, eval)?;
        container.set_at(key, next)?;
        Ok(NoneType)
    }

    fn nexus_checked_imul_attr<'v>(
        obj: Value<'v>,
        field: &str,
        rhs: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<NoneType> {
        let old = obj.get_attr_error(field, eval.heap())?;
        let next = checked_mul_impl(old, rhs, eval)?;
        obj.set_attr(field, next)?;
        Ok(NoneType)
    }
}

fn collect_imul_edits(
    stmt: &starlark::syntax::ast::AstStmt,
    src: &str,
    edits: &mut Vec<(usize, usize, String)>,
) {
    use starlark::syntax::ast::{AssignOp, AssignTargetP, StmtP};
    if let StmtP::AssignModify(lhs, AssignOp::Multiply, rhs) = &stmt.node {
        let start = stmt.span.begin().get() as usize;
        let end = stmt.span.end().get() as usize;
        let rstart = rhs.span.begin().get() as usize;
        let rend = rhs.span.end().get() as usize;
        if end <= src.len() && rend <= src.len() {
            let rhs_src = &src[rstart..rend];
            match &lhs.node {
                AssignTargetP::Identifier(id) => {
                    let ident = id.node.ident.as_str();
                    edits.push((
                        start,
                        end,
                        format!("{} = nexus_checked_mul({}, ({}))", ident, ident, rhs_src),
                    ));
                }
                AssignTargetP::Index(box_pair) => {
                    let (arr, idx) = box_pair.as_ref();
                    let as_ = arr.span.begin().get() as usize;
                    let ae = arr.span.end().get() as usize;
                    let is_ = idx.span.begin().get() as usize;
                    let ie = idx.span.end().get() as usize;
                    if ae <= src.len() && ie <= src.len() {
                        edits.push((
                            start,
                            end,
                            format!(
                                "nexus_checked_imul_index({}, {}, ({}))",
                                &src[as_..ae],
                                &src[is_..ie],
                                rhs_src
                            ),
                        ));
                    }
                }
                AssignTargetP::Dot(obj, field) => {
                    let os_ = obj.span.begin().get() as usize;
                    let oe = obj.span.end().get() as usize;
                    if oe <= src.len() {
                        edits.push((
                            start,
                            end,
                            format!(
                                "nexus_checked_imul_attr({}, {:?}, ({}))",
                                &src[os_..oe],
                                field.node.as_str(),
                                rhs_src
                            ),
                        ));
                    }
                }
                _ => {}
            }
        }
        return;
    }
    stmt.visit_stmt(|child| collect_imul_edits(child, src, edits));
}

fn parse_and_guard_mul(
    name: &str,
    src: &str,
    dialect: &Dialect,
) -> Result<AstModule, String> {
    let mut ast = AstModule::parse(name, src.to_owned(), dialect)
        .map_err(|e| format_starlark_error(&e, name))?;
    let mut edits = Vec::new();
    collect_imul_edits(ast.statement(), src, &mut edits);
    if !edits.is_empty() {
        edits.sort_by(|a, b| b.0.cmp(&a.0));
        let mut rewritten = src.to_owned();
        for (start, end, rep) in edits {
            rewritten.replace_range(start..end, &rep);
        }
        ast = AstModule::parse(name, rewritten, dialect)
            .map_err(|e| format_starlark_error(&e, name))?;
    }
    let mut ops = HashMap::new();
    ops.insert("*".to_owned(), "nexus_checked_mul".to_owned());
    ast.replace_binary_operators(&ops);
    Ok(ast)
}

const MAX_JSON_DEPTH: usize = 64;

fn check_json_depth(s: &str, max_depth: usize) -> anyhow::Result<()> {
    let b = s.as_bytes();
    let mut i: usize = 0;
    let mut depth: usize = 0;
    let mut in_str = false;
    while i < b.len() {
        let c = b[i];
        if in_str {
            if c == b'\\' {
                i += 2;
                continue;
            }
            if c == b'"' {
                in_str = false;
            }
            i += 1;
            continue;
        }
        match c {
            b'"' => in_str = true,
            b'[' | b'{' => {
                depth += 1;
                if depth > max_depth {
                    anyhow::bail!("json.decode: maximum nesting depth ({}) exceeded", max_depth);
                }
            }
            b']' | b'}' => {
                depth = depth.saturating_sub(1);
            }
            _ => {}
        }
        i += 1;
    }
    Ok(())
}

fn starlark_to_json_strict<'v>(value: Value<'v>, heap: starlark::values::Heap<'v>, depth: usize) -> anyhow::Result<JsonValue> {
    if depth > MAX_JSON_DEPTH {
        anyhow::bail!("json.encode: maximum nesting depth ({}) exceeded", MAX_JSON_DEPTH);
    }
    if value.is_none() {
        return Ok(JsonValue::Null);
    }
    if let Some(b) = value.unpack_bool() {
        return Ok(JsonValue::Bool(b));
    }
    if let Some(i) = value.unpack_i32() {
        return Ok(JsonValue::Number(serde_json::Number::from(i)));
    }
    if value.get_type() == "int" {
        let s = value.to_str();
        if let Ok(n) = s.parse::<i64>() {
            return Ok(JsonValue::Number(serde_json::Number::from(n)));
        }
        if let Ok(u) = s.parse::<u64>() {
            return Ok(JsonValue::Number(serde_json::Number::from(u)));
        }
        // Arbitrary-precision ints past 64 bits are refused explicitly because IEEE-754 JSON
        // numbers / serde_json without arbitrary_precision cannot round-trip them losslessly.
        anyhow::bail!("json.encode: integer out of JSON 64-bit range (arbitrary-precision ints refused)");
    }
    if let Some(f) = starlark::values::ValueLike::downcast_ref::<starlark::values::float::StarlarkFloat>(value) {
        let num = serde_json::Number::from_f64(f.0)
            .ok_or_else(|| anyhow::anyhow!("json.encode: non-finite float cannot be serialized"))?;
        return Ok(JsonValue::Number(num));
    }
    if let Some(s) = value.unpack_str() {
        return Ok(JsonValue::String(s.to_owned()));
    }
    if starlark::values::ValueLike::downcast_ref::<SecretRef>(value).is_some() {
        anyhow::bail!("json.encode: cannot serialize SecretRef");
    }
    if let Some(list) = starlark::values::list::ListRef::from_value(value) {
        let mut out = Vec::with_capacity(list.len());
        for item in list.iter() {
            out.push(starlark_to_json_strict(item, heap, depth + 1)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(tuple) = starlark::values::tuple::TupleRef::from_value(value) {
        let mut out = Vec::with_capacity(tuple.len());
        for item in tuple.iter() {
            out.push(starlark_to_json_strict(item, heap, depth + 1)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if let Some(dict) = starlark::values::dict::DictRef::from_value(value) {
        let mut out = serde_json::Map::new();
        for (k, v) in dict.iter() {
            let key = k.unpack_str().ok_or_else(|| {
                anyhow::anyhow!("json.encode: dict keys must be strings, got {}", k.get_type())
            })?;
            out.insert(key.to_owned(), starlark_to_json_strict(v, heap, depth + 1)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Some(st) = starlark::values::structs::StructRef::from_value(value) {
        let mut out = serde_json::Map::new();
        for (k, v) in st.iter() {
            out.insert(k.as_str().to_owned(), starlark_to_json_strict(v, heap, depth + 1)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if let Some(rec) = starlark::values::record::Record::from_value(value) {
        let mut out = serde_json::Map::new();
        for (k, v) in rec.iter() {
            out.insert(k.to_owned(), starlark_to_json_strict(v, heap, depth + 1)?);
        }
        return Ok(JsonValue::Object(out));
    }
    if value.get_type() == "enum" {
        if let Ok(Some(inner)) = value.get_attr("value", heap) {
            return starlark_to_json_strict(inner, heap, depth + 1);
        }
    }
    if value.get_type() == "set" {
        let iter = value.iterate(heap).map_err(|e| anyhow::anyhow!("json.encode: set iterate failed: {}", e))?;
        let mut out = Vec::new();
        for item in iter {
            out.push(starlark_to_json_strict(item, heap, depth + 1)?);
        }
        return Ok(JsonValue::Array(out));
    }
    if value.get_type() == "namespace" {
        let mut out = serde_json::Map::new();
        for k in value.dir_attr() {
            if let Ok(Some(v)) = value.get_attr(&k, heap) {
                out.insert(k, starlark_to_json_strict(v, heap, depth + 1)?);
            }
        }
        return Ok(JsonValue::Object(out));
    }
    anyhow::bail!("json.encode: cannot serialize type '{}'", value.get_type())
}

const MAX_VALUE_REPR_DEPTH: usize = 64;

/// Iterative (zero-recursion) depth check protecting `str()` and `repr()` from overflowing
/// small thread stacks (e.g. 1 MB) on deeply nested containers (e.g. 200,000-deep list).
fn check_value_depth<'v>(root: Value<'v>, heap: starlark::values::Heap<'v>, max_depth: usize) -> anyhow::Result<()> {
    let mut stack: Vec<(Value<'v>, usize)> = vec![(root, 0)];
    while let Some((val, depth)) = stack.pop() {
        if depth > max_depth {
            anyhow::bail!("str/repr: maximum nesting depth ({}) exceeded", max_depth);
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
            for (_, v) in st.iter() {
                stack.push((v, depth + 1));
            }
        } else if let Some(rec) = starlark::values::record::Record::from_value(val) {
            for (_, v) in rec.iter() {
                stack.push((v, depth + 1));
            }
        } else if val.get_type() == "set" {
            if let Ok(iter) = val.iterate(heap) {
                for item in iter {
                    stack.push((item, depth + 1));
                }
            }
        } else if val.get_type() == "enum" {
            if let Ok(Some(inner)) = val.get_attr("value", heap) {
                stack.push((inner, depth + 1));
            }
        } else if val.get_type() == "namespace" {
            for k in val.dir_attr() {
                if let Ok(Some(v)) = val.get_attr(&k, heap) {
                    stack.push((v, depth + 1));
                }
            }
        }
    }
    Ok(())
}

#[starlark_module]
fn register_safe_str_repr(globals: &mut GlobalsBuilder) {
    fn str<'v>(#[starlark(require = pos)] a: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        if let Some(s) = a.unpack_str() {
            return Ok(s.to_owned());
        }
        check_value_depth(a, eval.heap(), MAX_VALUE_REPR_DEPTH).map_err(starlark::Error::new_other)?;
        Ok(a.to_str())
    }

    fn repr<'v>(#[starlark(require = pos)] a: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        check_value_depth(a, eval.heap(), MAX_VALUE_REPR_DEPTH).map_err(starlark::Error::new_other)?;
        Ok(a.to_repr())
    }
}

#[starlark_module]
fn register_json_ns(globals: &mut GlobalsBuilder) {
    fn encode<'v>(x: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        let jv = starlark_to_json_strict(x, eval.heap(), 0).map_err(starlark::Error::new_other)?;
        serde_json::to_string(&jv)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.encode failed: {}", e)))
    }

    fn decode<'v>(x: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        check_json_depth(x, MAX_JSON_DEPTH).map_err(starlark::Error::new_other)?;
        let jv: JsonValue = serde_json::from_str(x)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.decode failed: {}", e)))?;
        json_to_starlark(&jv, eval.heap(), 0).map_err(starlark::Error::new_other)
    }
}

fn shared_globals() -> &'static Globals {
    static GLOBALS: OnceLock<Globals> = OnceLock::new();
    GLOBALS.get_or_init(|| {
        let extensions = [
            LibraryExtension::StructType,
            LibraryExtension::RecordType,
            LibraryExtension::EnumType,
            LibraryExtension::NamespaceType,
            LibraryExtension::Map,
            LibraryExtension::Filter,
            LibraryExtension::Partial,
            LibraryExtension::SetType,
            LibraryExtension::Print,
        ];
        let mut builder = GlobalsBuilder::extended_by(&extensions);
        register_secret_ref_type(&mut builder);
        game_builtins::register_game_builtins(&mut builder);
        register_capabilities(&mut builder);
        register_mul_guard(&mut builder);
        register_safe_str_repr(&mut builder);
        builder.namespace("store", register_store_ns);
        builder.namespace("vault", register_vault_ns);
        builder.namespace("job", register_job_ns);
        builder.namespace("trace", register_trace_ns);
        builder.namespace("config", register_config_ns);
        builder.namespace("json", register_json_ns);
        builder.build()
    })
}


const MAX_SOURCE_BRACKET_DEPTH: usize = 64;
const MAX_SOURCE_EXPR_OPS: usize = 512;

/// Linear-time pre-parse guard preventing starlark-rust's recursive-descent parser and AST
/// compiler from overflowing the host stack on deeply nested brackets or long operator chains
/// (game.md C1: e.g. 8000 nested parens or 5000 chained `+` terms).
fn is_fstring_quote(b: &[u8], quote_idx: usize) -> bool {
    if quote_idx == 0 {
        return false;
    }
    let p1 = b[quote_idx - 1];
    let is_ident = |c: u8| c.is_ascii_alphanumeric() || c == b'_';
    if matches!(p1, b'f' | b'F') {
        if quote_idx == 1 || !is_ident(b[quote_idx - 2]) {
            return true;
        }
        if quote_idx >= 2 && matches!(b[quote_idx - 2], b'r' | b'R')
            && (quote_idx == 2 || !is_ident(b[quote_idx - 3]))
        {
            return true;
        }
    } else if matches!(p1, b'r' | b'R') && quote_idx >= 2 && matches!(b[quote_idx - 2], b'f' | b'F')
        && (quote_idx == 2 || !is_ident(b[quote_idx - 3]))
    {
        return true;
    }
    false
}

fn check_source_stack_safety(name: &str, src: &str) -> Result<(), String> {
    check_source_stack_safety_at(name, src, 1, 0)
}

fn check_source_stack_safety_at(
    name: &str,
    src: &str,
    start_line: usize,
    base_depth: usize,
) -> Result<(), String> {
    if base_depth > MAX_SOURCE_BRACKET_DEPTH {
        return Err(format!(
            "{}:{}:1: nesting depth exceeds limit ({})",
            name, start_line, MAX_SOURCE_BRACKET_DEPTH
        ));
    }
    let b = src.as_bytes();
    let n = b.len();
    let mut i: usize = 0;
    let mut line: usize = start_line;
    let mut bracket_depth: usize = base_depth;
    let mut expr_ops = [0usize; MAX_SOURCE_BRACKET_DEPTH + 1];

    while i < n {
        let c = b[i];
        if c == b'\\' {
            // Backslash line continuation continues the same logical line without resetting expr_ops.
            if i + 1 < n && b[i + 1] == b'\n' {
                line += 1;
                i += 2;
                continue;
            }
            if i + 2 < n && b[i + 1] == b'\r' && b[i + 2] == b'\n' {
                line += 1;
                i += 3;
                continue;
            }
            i += 1;
            continue;
        }
        if c == b'\n' {
            line += 1;
            if bracket_depth == 0 {
                expr_ops[0] = 0;
            }
            i += 1;
            continue;
        }
        if c == b'#' {
            while i < n && b[i] != b'\n' {
                i += 1;
            }
            continue;
        }
        if c == b'"' || c == b'\'' {
            let is_fstr = is_fstring_quote(b, i);
            let q = c;
            let triple = i + 2 < n && b[i + 1] == q && b[i + 2] == q;
            i += if triple { 3 } else { 1 };
            while i < n {
                if b[i] == b'\\' {
                    i += 2;
                    continue;
                }
                if is_fstr && b[i] == b'{' {
                    if i + 1 < n && b[i + 1] == b'{' {
                        i += 2;
                        continue;
                    }
                    // Scan the `{...}` f-string expression up to its matching `}`.
                    let expr_start = i + 1;
                    let expr_line = line;
                    i += 1;
                    let mut brace_lvl: usize = 1;
                    while i < n && brace_lvl > 0 {
                        if b[i] == b'\\' {
                            i += 2;
                            continue;
                        }
                        if b[i] == b'\n' {
                            line += 1;
                        } else if b[i] == b'{' {
                            brace_lvl += 1;
                        } else if b[i] == b'}' {
                            brace_lvl -= 1;
                            if brace_lvl == 0 {
                                break;
                            }
                        }
                        i += 1;
                    }
                    let expr_end = i;
                    if expr_end > expr_start {
                        check_source_stack_safety_at(
                            name,
                            &src[expr_start..expr_end],
                            expr_line,
                            bracket_depth + 1,
                        )?;
                    }
                    if i < n && b[i] == b'}' {
                        i += 1;
                    }
                    continue;
                }
                if is_fstr && b[i] == b'}' && i + 1 < n && b[i + 1] == b'}' {
                    i += 2;
                    continue;
                }
                if b[i] == b'\n' {
                    line += 1;
                    if !triple {
                        i += 1;
                        break;
                    }
                }
                if triple {
                    if i + 2 < n && b[i] == q && b[i + 1] == q && b[i + 2] == q {
                        i += 3;
                        break;
                    }
                } else if b[i] == q {
                    i += 1;
                    break;
                }
                i += 1;
            }
            continue;
        }
        match c {
            b'(' | b'[' | b'{' => {
                bracket_depth += 1;
                if bracket_depth > MAX_SOURCE_BRACKET_DEPTH {
                    return Err(format!(
                        "{}:{}:1: nesting depth exceeds limit ({})",
                        name, line, MAX_SOURCE_BRACKET_DEPTH
                    ));
                }
                expr_ops[bracket_depth] = 0;
                i += 1;
            }
            b')' | b']' | b'}' => {
                bracket_depth = bracket_depth.saturating_sub(1);
                i += 1;
            }
            b';' | b',' | b':' => {
                expr_ops[bracket_depth] = 0;
                i += 1;
            }
            b'+' | b'-' | b'*' | b'/' | b'%' | b'|' | b'&' | b'^' | b'<' | b'>' | b'~' => {
                expr_ops[bracket_depth] += 1;
                if expr_ops[bracket_depth] > MAX_SOURCE_EXPR_OPS {
                    return Err(format!(
                        "{}:{}:1: expression operator chain exceeds limit ({})",
                        name, line, MAX_SOURCE_EXPR_OPS
                    ));
                }
                if i + 1 < n && matches!(b[i + 1], b'=' | b'/' | b'*' | b'<' | b'>') {
                    i += 2;
                } else {
                    i += 1;
                }
            }
            _ => {
                i += 1;
            }
        }
    }
    Ok(())
}

fn a13_dialect() -> Dialect {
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

// ---------------------------------------------------------------------------
// Error & Span Formatting
// ---------------------------------------------------------------------------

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
        None => format!("{}:1:1", fallback_module),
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
        format!("{}: {}", prefix, msg)
    } else {
        format!("{}: {} [called from {}]", prefix, msg, callers.join(" <- "))
    }
}

fn extract_error_location(err: &starlark::Error, fallback_module: &str) -> (String, u32, u32) {
    let span = err.span().or_else(|| {
        err.call_stack()
            .frames
            .iter()
            .rev()
            .find_map(|frame| frame.location.as_ref())
    });
    match span {
        Some(s) => {
            let resolved = s.resolve();
            (
                resolved.file.to_owned(),
                resolved.span.begin.line as u32 + 1,
                resolved.span.begin.column as u32 + 1,
            )
        }
        None => (fallback_module.to_owned(), 1, 1),
    }
}

fn format_located_error(span: Option<&FileSpan>, fallback_module: &str, msg: impl std::fmt::Display) -> String {
    let prefix = span.map(format_span_prefix).unwrap_or_else(|| format!("{}:1:1", fallback_module));
    format!("{}: {}", prefix, msg)
}

// ---------------------------------------------------------------------------
// AST Symbol Span Extraction & Load Graph Validation
// ---------------------------------------------------------------------------

fn find_symbol_span(ast: &AstModule, source: &str, symbol: &str) -> FileSpan {
    let def_pat = format!("def {}(", symbol);
    let def_ws = format!("def {} (", symbol);
    let assign_pat = format!("{} =", symbol);
    let assign_tight = format!("{}=", symbol);
    let mut offset = 0usize;
    for line in source.split_inclusive('\n') {
        let trimmed = line.trim_start();
        let indent = line.len() - trimmed.len();
        if trimmed.starts_with(&def_pat)
            || trimmed.starts_with(&def_ws)
            || trimmed.starts_with(&assign_pat)
            || trimmed.starts_with(&assign_tight)
        {
            let pos = offset + indent;
            let end = (pos + symbol.len()).min(source.len());
            return ast.file_span(Span::new(Pos::new(pos as u32), Pos::new(end as u32)));
        }
        offset += line.len();
    }
    ast.file_span(Span::new(Pos::new(0), Pos::new(0)))
}

struct BundleFileLoader<'a> {
    importer: &'a str,
    modules: &'a HashMap<String, FrozenModule>,
}

impl<'a> FileLoader for BundleFileLoader<'a> {
    fn load(&self, path: &str) -> starlark::Result<FrozenModule> {
        if let Some(m) = self.modules.get(path) {
            return Ok(m.clone());
        }
        let known: HashSet<&str> = self.modules.keys().map(String::as_str).collect();
        if let Some(resolved) = game_builtins::resolve_load_id(self.importer, path, &known) {
            if let Some(m) = self.modules.get(&resolved) {
                return Ok(m.clone());
            }
        }
        Err(starlark::Error::new_other(anyhow::anyhow!("unknown module '{}'", path)))
    }
}

fn topo_sort_modules(
    names: &[String],
    parsed: &HashMap<String, AstModule>,
) -> Result<Vec<String>, String> {
    #[derive(Clone, Copy, PartialEq, Eq)]
    enum State {
        Unvisited,
        Visiting,
        Visited,
    }

    let mut state: HashMap<&str, State> =
        names.iter().map(|n| (n.as_str(), State::Unvisited)).collect();
    let mut order = Vec::with_capacity(names.len());
    let mut stack: Vec<String> = Vec::new();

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
            .ok_or_else(|| format!("{}:1:1: missing AST for module '{}'", node, node))?;
        let known: HashSet<&str> = parsed.keys().map(String::as_str).collect();
        for load in ast.loads() {
            let raw_dep = load.module_id;
            let Some(resolved_dep) = game_builtins::resolve_load_id(node, raw_dep, &known) else {
                return Err(format_located_error(Some(&load.span), node, format!("unknown module '{}' in load()", raw_dep)));
            };
            let dep_key = parsed.get_key_value(resolved_dep.as_str()).map(|(k, _)| k.as_str()).unwrap();
            match visit(dep_key, parsed, state, stack, order) {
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

// ---------------------------------------------------------------------------
// Schema & Config Pin Validation
// ---------------------------------------------------------------------------

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
struct FieldSpec {
    #[serde(rename = "type")]
    field_type: String,
    #[serde(default)]
    required: bool,
    #[serde(default)]
    default: Option<JsonValue>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
struct SchemaSpec {
    name: String,
    version: i64,
    fields: BTreeMap<String, FieldSpec>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
struct PinSpec {
    #[serde(rename = "type")]
    pin_type: String,
    value: JsonValue,
    #[serde(default)]
    min: Option<f64>,
    #[serde(default)]
    max: Option<f64>,
    #[serde(default)]
    choices: Option<Vec<JsonValue>>,
    #[serde(default)]
    immutable: bool,
}

fn is_valid_field_type(t: &str) -> bool {
    matches!(
        t,
        "str" | "int" | "bool" | "float" | "list" | "dict" | "secret_ref" | "any"
    )
}

fn json_matches_type(val: &JsonValue, ty: &str) -> bool {
    match ty {
        "any" => true,
        "str" => val.is_string(),
        "int" => val.is_i64() || val.is_u64(),
        "bool" => val.is_boolean(),
        "float" => val.is_f64() || val.is_i64() || val.is_u64(),
        "list" => val.is_array(),
        "dict" => val.is_object(),
        _ => false,
    }
}

fn parse_schemas_value(
    val: JsonValue,
    module_name: &str,
    span: &FileSpan,
) -> Result<BTreeMap<String, SchemaSpec>, String> {
    let obj = val.as_object().ok_or_else(|| {
        format_located_error(Some(span), module_name, "SCHEMAS must be a dict mapping schema name to spec",)
    })?;
    let mut out = BTreeMap::new();
    for (key, raw_spec) in obj {
        let spec: SchemaSpec = serde_json::from_value(raw_spec.clone()).map_err(|e| {
            format_located_error(Some(span),
                module_name,
                format!("invalid schema '{}': {}", key, e),
            )
        })?;
        if spec.name != *key {
            return Err(format_located_error(Some(span), module_name, format!("schema key '{}' does not match spec.name '{}'", key, spec.name),));
        }
        if spec.version < 1 {
            return Err(format_located_error(Some(span), module_name, format!("schema '{}' version must be >= 1, got {}", key, spec.version),));
        }
        for (fname, fspec) in &spec.fields {
            if !is_valid_field_type(&fspec.field_type) {
                return Err(format_located_error(Some(span), module_name, format!( "schema '{}' field '{}' has invalid type '{}'", key, fname, fspec.field_type ),));
            }
            if let Some(def_val) = &fspec.default {
                if fspec.field_type != "secret_ref" && !json_matches_type(def_val, &fspec.field_type)
                {
                    return Err(format_located_error(Some(span), module_name, format!( "schema '{}' field '{}' default does not match type '{}'", key, fname, fspec.field_type ),));
                }
            }
        }
        out.insert(key.clone(), spec);
    }
    Ok(out)
}

fn validate_schema_evolution(
    prev: &BTreeMap<String, SchemaSpec>,
    next: &BTreeMap<String, SchemaSpec>,
    locs: &HashMap<String, (String, FileSpan)>,
    fallback_mod: &str,
) -> Result<(), String> {
    for (name, old_spec) in prev {
        let loc_opt = locs.get(name);
        let mod_name = loc_opt.map(|(m, _)| m.as_str()).unwrap_or(fallback_mod);
        let span_opt = loc_opt.map(|(_, s)| s);

        let new_spec = next.get(name).ok_or_else(|| {
            format_located_error(
                span_opt,
                mod_name,
                format!(
                    "schema '{}' was removed; only additive schema evolution is permitted",
                    name
                ),
            )
        })?;
        if new_spec.version < old_spec.version {
            return Err(format_located_error(span_opt, mod_name, format!( "schema '{}' downgraded version {} -> {}", name, old_spec.version, new_spec.version ),));
        }
        for (fname, old_field) in &old_spec.fields {
            let new_field = new_spec.fields.get(fname).ok_or_else(|| {
                format_located_error(
                    span_opt,
                    mod_name,
                    format!(
                        "schema '{}' removed field '{}'; only additive schema evolution is permitted",
                        name, fname
                    ),
                )
            })?;
            if new_field.field_type != old_field.field_type {
                return Err(format_located_error(span_opt, mod_name, format!( "schema '{}' changed field '{}' type '{}' -> '{}'", name, fname, old_field.field_type, new_field.field_type ),));
            }
            if !old_field.required && new_field.required && new_field.default.is_none() {
                return Err(format_located_error(span_opt, mod_name, format!( "schema '{}' made optional field '{}' required without default", name, fname ),));
            }
        }
    }
    Ok(())
}

fn parse_pins_value(
    val: JsonValue,
    module_name: &str,
    span: &FileSpan,
) -> Result<BTreeMap<String, PinSpec>, String> {
    let obj = val.as_object().ok_or_else(|| {
        format_located_error(Some(span), module_name, "PINS must be a dict mapping pin name to spec",)
    })?;
    let mut out = BTreeMap::new();
    for (key, raw_spec) in obj {
        let spec: PinSpec = serde_json::from_value(raw_spec.clone()).map_err(|e| {
            format_located_error(Some(span),
                module_name,
                format!("invalid pin '{}': {}", key, e),
            )
        })?;
        if !matches!(
            spec.pin_type.as_str(),
            "str" | "int" | "bool" | "float" | "list" | "dict"
        ) {
            return Err(format_located_error(Some(span), module_name, format!("pin '{}' has invalid type '{}'", key, spec.pin_type),));
        }
        if !json_matches_type(&spec.value, &spec.pin_type) {
            return Err(format_located_error(Some(span), module_name, format!( "pin '{}' value does not match declared type '{}'", key, spec.pin_type ),));
        }
        if let Some(num) = spec.value.as_f64() {
            if let Some(min) = spec.min {
                if num < min {
                    return Err(format_located_error(Some(span), module_name, format!("pin '{}' value {} is below min {}", key, num, min),));
                }
            }
            if let Some(max) = spec.max {
                if num > max {
                    return Err(format_located_error(Some(span), module_name, format!("pin '{}' value {} exceeds max {}", key, num, max),));
                }
            }
        }
        if let Some(choices) = &spec.choices {
            if !choices.iter().any(|c| c == &spec.value) {
                return Err(format_located_error(Some(span), module_name, format!("pin '{}' value is not in allowed choices", key),));
            }
        }
        out.insert(key.clone(), spec);
    }
    Ok(out)
}

fn validate_pin_evolution(
    prev: &BTreeMap<String, PinSpec>,
    next: &BTreeMap<String, PinSpec>,
    locs: &HashMap<String, (String, FileSpan)>,
    fallback_mod: &str,
) -> Result<(), String> {
    for (name, old_pin) in prev {
        let loc_opt = locs.get(name);
        let mod_name = loc_opt.map(|(m, _)| m.as_str()).unwrap_or(fallback_mod);
        let span_opt = loc_opt.map(|(_, s)| s);

        let new_pin = next.get(name).ok_or_else(|| {
            format_located_error(
                span_opt,
                mod_name,
                format!("pin '{}' was removed across reload", name),
            )
        })?;
        if new_pin.pin_type != old_pin.pin_type {
            return Err(format_located_error(span_opt, mod_name, format!( "pin '{}' changed type '{}' -> '{}'", name, old_pin.pin_type, new_pin.pin_type ),));
        }
        if old_pin.immutable && new_pin.value != old_pin.value {
            return Err(format_located_error(span_opt, mod_name, format!("immutable pin '{}' cannot change value on reload", name),));
        }
    }
    Ok(())
}

// ---------------------------------------------------------------------------
// Evaluator Setup Helper
// ---------------------------------------------------------------------------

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
    eval.before_stmt_for_dap(BeforeStmtFunc::from_dyn(Box::new(StepGuard {
        limiter: Arc::clone(&limiter),
    })));
    eval.extra_mut = Some(ctx);
    Ok(())
}

// ---------------------------------------------------------------------------
// Bundle Compilation & Verification
// ---------------------------------------------------------------------------

/// Minimum heap bytes consumed per nesting level in starlark-rust 0.14.3, measured empirically on
/// amd-1 (x86_64, --release):
///   - 1-element tuple `(x,)`: 260,608 B / 10,000 = 26.06 B/level (densest)
///   - 1-element list  `[x]` : 522,688 B / 10,000 = 52.27 B/level
/// Using 24 B/level as a conservative floor so `max_possible_depth = max_heap_bytes / 24` upper-bounds
/// the deepest nested value that can ever fit in `max_heap_bytes`.
const MIN_HEAP_BYTES_PER_LEVEL: usize = 24;

/// Worst-case stack bytes per recursion frame during implicit recursive walks (`to_repr`,
/// `"%s" % (x,)`, `"{}".format(x)`, `f"{x}"`, `print(x)`), measured empirically on amd-1
/// (x86_64, --release):
///   - 10,000-deep `(x,)` overflows at 2,500 KiB and survives at 2,700 KiB (~270 B/frame)
///   - 10,000-deep `[x]`  overflows at 1,536 KiB and survives at 2,048 KiB (~200 B/frame)
/// Using 512 B/frame (~1.9x safety margin covering arm64/Windows/debug frame layouts).
const STACK_BYTES_PER_FRAME: usize = 512;

/// Fixed non-recursive call overhead + floor/ceiling for the dedicated Starlark eval thread stack.
/// Note: OS thread stacks are demand-paged virtual memory (unaccessed pages consume 0 physical RSS).
const EVAL_STACK_BASE_OVERHEAD: usize = 2 * 1024 * 1024;
const EVAL_STACK_MIN_BYTES: usize = 8 * 1024 * 1024;
const EVAL_STACK_MAX_BYTES: usize = 512 * 1024 * 1024;

fn eval_stack_size_for_heap(max_heap_bytes: usize) -> usize {
    let max_possible_depth = max_heap_bytes / MIN_HEAP_BYTES_PER_LEVEL;
    let needed = EVAL_STACK_BASE_OVERHEAD
        .saturating_add(max_possible_depth.saturating_mul(STACK_BYTES_PER_FRAME));
    needed.clamp(EVAL_STACK_MIN_BYTES, EVAL_STACK_MAX_BYTES)
}

struct EvalTask {
    run: unsafe fn(*mut c_void),
    data: *mut c_void,
}

unsafe impl Send for EvalTask {}

struct EvalWorkerState {
    task: Option<EvalTask>,
    done: bool,
    shutdown: bool,
}

struct EvalWorker {
    stack_size: usize,
    shared: Arc<(std::sync::Mutex<EvalWorkerState>, std::sync::Condvar)>,
    handle: Option<std::thread::JoinHandle<()>>,
}

impl EvalWorker {
    fn spawn(stack_size: usize) -> std::io::Result<Self> {
        let shared = Arc::new((
            std::sync::Mutex::new(EvalWorkerState {
                task: None,
                done: false,
                shutdown: false,
            }),
            std::sync::Condvar::new(),
        ));
        let worker_shared = Arc::clone(&shared);
        let handle = std::thread::Builder::new()
            .name("nexus-starlark-eval".to_owned())
            .stack_size(stack_size)
            .spawn(move || {
                IN_EVAL_WORKER_STACK.with(|c| c.set(stack_size));
                let (mu, cv) = &*worker_shared;
                loop {
                    let task = {
                        let mut guard = mu.lock().unwrap_or_else(|e| e.into_inner());
                        while guard.task.is_none() && !guard.shutdown {
                            guard = cv.wait(guard).unwrap_or_else(|e| e.into_inner());
                        }
                        if guard.shutdown && guard.task.is_none() {
                            break;
                        }
                        guard.task.take()
                    };
                    if let Some(t) = task {
                        unsafe { (t.run)(t.data) };
                        let mut guard = mu.lock().unwrap_or_else(|e| e.into_inner());
                        guard.done = true;
                        cv.notify_one();
                    }
                }
            })?;
        Ok(Self {
            stack_size,
            shared,
            handle: Some(handle),
        })
    }

    fn execute<R, F: FnOnce() -> R>(&self, f: F) -> R {
        struct Frame<R, F> {
            func: Option<F>,
            result: Option<std::thread::Result<R>>,
        }
        unsafe fn trampoline<R, F: FnOnce() -> R>(ptr: *mut c_void) {
            let frame = &mut *(ptr as *mut Frame<R, F>);
            let func = frame.func.take().expect("EvalTask invoked twice");
            frame.result = Some(std::panic::catch_unwind(std::panic::AssertUnwindSafe(func)));
        }

        let mut frame = Frame {
            func: Some(f),
            result: None,
        };
        let task = EvalTask {
            run: trampoline::<R, F>,
            data: (&mut frame as *mut Frame<R, F>) as *mut c_void,
        };
        let (mu, cv) = &*self.shared;
        {
            let mut guard = mu.lock().unwrap_or_else(|e| e.into_inner());
            guard.done = false;
            guard.task = Some(task);
            cv.notify_one();
            while !guard.done {
                guard = cv.wait(guard).unwrap_or_else(|e| e.into_inner());
            }
        }
        match frame.result.expect("EvalTask completed without result") {
            Ok(val) => val,
            Err(payload) => std::panic::resume_unwind(payload),
        }
    }

    /// Ends the worker and waits until its thread is gone: for one made for a single task in an ordinary call. Its
    /// stack is given back, and none of its code runs if this module is unloaded next.
    fn join(mut self) {
        let handle = self.handle.take();
        drop(self);
        if let Some(h) = handle {
            let _ = h.join();
        }
    }
}

/// Tells the worker to stop and detaches it; never joins. The lasting worker lives in a thread_local, so this runs
/// during the caller's TLS teardown, and on Windows the main thread's TLS teardown runs inside ExitProcess,
/// after the OS has already killed every other thread without unwinding. Joining a worker killed that way
/// makes std's JoinHandle::join panic ("threads should not terminate unexpectedly": its result packet was
/// never released), and a panic in a TLS destructor aborts the process (0xc0000409). Detaching is safe: the
/// worker owns only its Arc of the shared state, holds no task once execute() has returned, and leaves its
/// loop as soon as it sees shutdown.
impl Drop for EvalWorker {
    fn drop(&mut self) {
        let (mu, cv) = &*self.shared;
        {
            let mut guard = mu.lock().unwrap_or_else(|e| e.into_inner());
            guard.shutdown = true;
            cv.notify_one();
        }
        drop(self.handle.take());
    }
}

thread_local! {
    static IN_EVAL_WORKER_STACK: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
    static EVAL_WORKER: RefCell<Option<EvalWorker>> = const { RefCell::new(None) };
}

/// Runs `f` synchronously on a dedicated per-thread eval worker whose OS stack is sized to survive
/// the deepest nested Starlark value that can fit in `max_heap_bytes` (even when the caller is on
/// a 1 MiB stack thread). Zero heap allocations per call.
const EVAL_WORKER_UNAVAILABLE_ERR: &str = "eval worker unavailable";

fn run_on_eval_stack<R, F: FnOnce() -> R>(stack_size: usize, f: F) -> Result<R, &'static str> {
    let already_enough = IN_EVAL_WORKER_STACK.with(|c| c.get() >= stack_size);
    if already_enough {
        return Ok(f());
    }
    EVAL_WORKER.with(|slot| {
        let Ok(mut borrow) = slot.try_borrow_mut() else {
            return Err(EVAL_WORKER_UNAVAILABLE_ERR);
        };
        let needs_spawn = match borrow.as_ref() {
            Some(w) => w.stack_size < stack_size,
            None => true,
        };
        if needs_spawn {
            match EvalWorker::spawn(stack_size) {
                Ok(w) => *borrow = Some(w),
                Err(_) => return Err(EVAL_WORKER_UNAVAILABLE_ERR),
            }
        }
        Ok(borrow.as_ref().unwrap().execute(f))
    })
}

fn compile_bundle_impl(
    modules_in: &[(&str, &str)],
    limits_raw: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    prev_schemas_raw: Option<&str>,
    prev_pins_raw: Option<&str>,
) -> Result<(NexusA13Bundle, usize, String, String), String> {
    let stack_size = eval_stack_size_for_heap(ResolvedLimits::from_ffi(&limits_raw).max_heap_bytes);
    // On a thread of its own, which ends with the load, as v1.0.80 compiles its policy (policy/native/src/lib.rs,
    // compile_alone). Starlark keeps the unused tails of each thread's frozen-heap chunks for the next frozen heap made
    // on that thread, and a heap counts every chunk it takes whole: on the caller's lasting worker, a load of 4.6 KB
    // was counted as up to 495 KB, by what had been loaded before it, and a load near its limit was refused now and
    // then for memory it did not use.
    let worker = EvalWorker::spawn(stack_size).map_err(|_| EVAL_WORKER_UNAVAILABLE_ERR.to_string())?;
    let loaded =
        worker.execute(|| compile_bundle_impl_inner(modules_in, limits_raw, callbacks, prev_schemas_raw, prev_pins_raw));
    worker.join();
    loaded
}

fn compile_bundle_impl_inner(
    modules_in: &[(&str, &str)],
    limits_raw: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    prev_schemas_raw: Option<&str>,
    prev_pins_raw: Option<&str>,
) -> Result<(NexusA13Bundle, usize, String, String), String> {
    if modules_in.is_empty() {
        return Err("bundle must contain at least one module".to_owned());
    }
    let resolved_limits = ResolvedLimits::from_ffi(&limits_raw);
    let dialect = a13_dialect();

    let mut names = Vec::with_capacity(modules_in.len());
    let mut sources: HashMap<String, String> = HashMap::new();
    let mut parsed: HashMap<String, AstModule> = HashMap::new();
    let mut seen_names = HashSet::new();

    for &(name, src) in modules_in {
        if !seen_names.insert(name.to_owned()) {
            return Err(format!("{}:1:1: duplicate module name '{}'", name, name));
        }
        check_source_stack_safety(name, src)?;
        let ast = parse_and_guard_mul(name, src, &dialect)?;
        names.push(name.to_owned());
        sources.insert(name.to_owned(), src.to_owned());
        parsed.insert(name.to_owned(), ast);
    }

    let load_order = topo_sort_modules(&names, &parsed)?;

    let mut frozen_modules: HashMap<String, FrozenModule> = HashMap::new();
    #[cfg(test)]
    let mut counted_bytes = 0usize;
    let mut all_schemas: BTreeMap<String, SchemaSpec> = BTreeMap::new();
    let mut schema_locs: HashMap<String, (String, FileSpan)> = HashMap::new();
    let mut all_pins: BTreeMap<String, PinSpec> = BTreeMap::new();
    let mut pin_locs: HashMap<String, (String, FileSpan)> = HashMap::new();

    for mod_name in &load_order {
        let ast = parsed
            .remove(mod_name)
            .ok_or_else(|| format!("{}:1:1: missing AST", mod_name))?;
        let src = sources.get(mod_name).map(String::as_str).unwrap_or("");
        let schema_span = find_symbol_span(&ast, src, "SCHEMAS");
        let pin_span = find_symbol_span(&ast, src, "PINS");

        let loader = BundleFileLoader {
            importer: mod_name.as_str(),
            modules: &frozen_modules,
        };
        let frozen = Module::with_temp_heap(|module| -> Result<FrozenModule, String> {
            let limiter = Arc::new(EvalLimiter::new(resolved_limits, callbacks.clock));
            let mut ctx = EvalContext {
                callbacks,
                in_toplevel_load: true,
                is_test_mode: false,
                current_module: mod_name.clone(),
                game_state: game_builtins::DryRunGameState::default(),
                limiter: Arc::clone(&limiter),
            };
            {
                let mut eval = Evaluator::new(&module);
                eval.set_loader(&loader);
                configure_evaluator(&mut eval, Arc::clone(&limiter), &mut ctx)
                    .map_err(|e| limiter.format_err(&e, mod_name))?;
                eval.eval_module(ast, shared_globals())
                    .map_err(|e| limiter.format_err(&e, mod_name))?;
                #[cfg(test)]
                {
                    // As Evaluator::check_heap_size_limit counts it.
                    counted_bytes = counted_bytes
                        .max(eval.heap().peak_allocated_bytes() + eval.frozen_heap().allocated_bytes());
                }
            }
            module.freeze().map_err(|e| {
                format_located_error(None, mod_name, format!("freeze failed: {:?}", e))
            })
        })?;

        if !mod_name.ends_with("fleet/records.star") {
        if let Ok(Some(owned)) = frozen.get_option("SCHEMAS") {
            let jval = starlark_to_plain_json(owned.value(), 0)
                .map_err(|e| format_located_error(Some(&schema_span), mod_name, e))?;
            let mod_schemas = parse_schemas_value(jval, mod_name, &schema_span)?;
            for (k, v) in mod_schemas {
                if all_schemas.contains_key(&k) {
                    return Err(format_located_error(Some(&schema_span), mod_name, format!("duplicate schema '{}' across modules", k),));
                }
                schema_locs.insert(k.clone(), (mod_name.clone(), schema_span.clone()));
                all_schemas.insert(k, v);
            }
        }
        }

        if let Ok(Some(owned)) = frozen.get_option("PINS") {
            let jval = starlark_to_plain_json(owned.value(), 0)
                .map_err(|e| format_located_error(Some(&pin_span), mod_name, e))?;
            let mod_pins = parse_pins_value(jval, mod_name, &pin_span)?;
            for (k, v) in mod_pins {
                if all_pins.contains_key(&k) {
                    return Err(format_located_error(Some(&pin_span), mod_name, format!("duplicate pin '{}' across modules", k),));
                }
                pin_locs.insert(k.clone(), (mod_name.clone(), pin_span.clone()));
                all_pins.insert(k, v);
            }
        }

        frozen_modules.insert(mod_name.clone(), frozen);
    }

    let first_mod = load_order.first().map(String::as_str).unwrap_or("<bundle>");

    if let Some(prev_s_str) = prev_schemas_raw {
        let prev_schemas: BTreeMap<String, SchemaSpec> =
            serde_json::from_str(prev_s_str).map_err(|e| {
                format_located_error(
                    None,
                    first_mod,
                    format!("invalid previous schemas JSON: {}", e),
                )
            })?;
        validate_schema_evolution(&prev_schemas, &all_schemas, &schema_locs, first_mod)?;
    }

    if let Some(prev_p_str) = prev_pins_raw {
        let prev_pins: BTreeMap<String, PinSpec> =
            serde_json::from_str(prev_p_str).map_err(|e| {
                format_located_error(None, first_mod, format!("invalid previous pins JSON: {}", e))
            })?;
        validate_pin_evolution(&prev_pins, &all_pins, &pin_locs, first_mod)?;
    }

    // Execute every module's `test_*()` functions in isolated dry-run mode before going live.
    let mut test_count = 0usize;
    for mod_name in &load_order {
        let frozen = &frozen_modules[mod_name];
        let mut test_names: Vec<String> = frozen
            .names()
            .filter_map(|s| {
                let name = s.as_str();
                if name.starts_with("test_") {
                    Some(name.to_owned())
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
                // SAFETY: `eval_mod.frozen_heap()` holds a reference to `owned.owner()`, and `owned` outlives `eval_mod`.
                let func = unsafe { owned.owned_frozen_value(eval_mod.frozen_heap()).to_value() };
                let limiter = Arc::new(EvalLimiter::new(resolved_limits, callbacks.clock));
                let mut ctx = EvalContext {
                    callbacks,
                    in_toplevel_load: false,
                    is_test_mode: true,
                    current_module: mod_name.clone(),
                    game_state: game_builtins::DryRunGameState::default(),
                    limiter: Arc::clone(&limiter),
                };
                let mut eval = Evaluator::new(&eval_mod);
                configure_evaluator(&mut eval, Arc::clone(&limiter), &mut ctx)
                    .map_err(|e| limiter.format_err(&e, mod_name))?;
                eval.eval_function(func, &[], &[]).map_err(|e| {
                    let base = limiter.format_err(&e, mod_name);
                    if e.span().is_none() && e.call_stack().frames.is_empty() {
                        format!("{} (in {}::{})", base, mod_name, test_name)
                    } else {
                        base
                    }
                })?;
                Ok(())
            })?;
            test_count += 1;
        }
    }

    let schemas_json = serde_json::to_string(&all_schemas).map_err(|e| e.to_string())?;
    let pins_json = serde_json::to_string(&all_pins).map_err(|e| e.to_string())?;

    Ok((
        NexusA13Bundle {
            modules: frozen_modules,
            load_order,
            test_count,
            schemas_json: schemas_json.clone(),
            pins_json: pins_json.clone(),
            #[cfg(test)]
            counted_bytes,
        },
        test_count,
        schemas_json,
        pins_json,
    ))
}

fn bundle_call_impl(
    bundle: &NexusA13Bundle,
    module_name: &str,
    fn_name: &str,
    args_json_str: Option<&str>,
    limits_raw: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
) -> (Result<String, String>, NexusA13EvalStats) {
    bundle_call_checked_impl(bundle, module_name, fn_name, args_json_str, limits_raw, callbacks, false)
}

fn bundle_call_checked_impl(
    bundle: &NexusA13Bundle,
    module_name: &str,
    fn_name: &str,
    args_json_str: Option<&str>,
    limits_raw: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    require_exported: bool,
) -> (Result<String, String>, NexusA13EvalStats) {
    let stack_size = eval_stack_size_for_heap(ResolvedLimits::from_ffi(&limits_raw).max_heap_bytes);
    match run_on_eval_stack(stack_size, || {
        bundle_call_impl_inner(
            bundle,
            module_name,
            fn_name,
            args_json_str,
            limits_raw,
            callbacks,
            require_exported,
        )
    }) {
        Ok(r) => r,
        Err(e) => (Err(e.to_string()), NexusA13EvalStats::default()),
    }
}

fn bundle_call_impl_inner(
    bundle: &NexusA13Bundle,
    module_name: &str,
    fn_name: &str,
    args_json_str: Option<&str>,
    limits_raw: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    require_exported: bool,
) -> (Result<String, String>, NexusA13EvalStats) {
    let resolved_limits = ResolvedLimits::from_ffi(&limits_raw);
    let limiter = Arc::new(EvalLimiter::new(resolved_limits, callbacks.clock));

    let res = (|| -> Result<String, String> {
        let frozen = bundle
            .modules
            .get(module_name)
            .ok_or_else(|| format!("unknown module '{}'", module_name))?;
        if require_exported {
            let (exports_owned, _vis) = frozen
                .get_any_visibility("__exports__")
                .map_err(|_| format!("REFUSED: module '{}' exports no RPC functions", module_name))?;
            let allowed = Module::with_temp_heap(|chk_mod| -> Result<bool, String> {
                let exp_val = unsafe { exports_owned.owned_frozen_value(chk_mod.frozen_heap()).to_value() };
                let exp_json = starlark_to_plain_json(exp_val, 0)
                    .map_err(|e| format!("invalid __exports__ in '{}': {}", module_name, e))?;
                let arr = exp_json.as_array().ok_or_else(|| {
                    format!(
                        "__exports__ in '{}' must be a tuple or list of function names",
                        module_name
                    )
                })?;
                Ok(arr.iter().any(|item| item.as_str() == Some(fn_name)))
            })?;
            if !allowed {
                return Err(format!(
                    "REFUSED: function '{}' is not exported by module '{}'",
                    fn_name, module_name
                ));
            }
        }
        let owned = frozen
            .get_option(fn_name)
            .map_err(|e| format!("lookup '{}' in '{}' failed: {}", fn_name, module_name, e))?
            .ok_or_else(|| format!("function '{}' not found in module '{}'", fn_name, module_name))?;

        let parsed_args: Vec<JsonValue> = match args_json_str {
            Some(s) if !s.trim().is_empty() => {
                let v: JsonValue =
                    serde_json::from_str(s).map_err(|e| format!("invalid args JSON: {}", e))?;
                match v {
                    JsonValue::Array(arr) => arr,
                    other => vec![other],
                }
            }
            _ => Vec::new(),
        };

        Module::with_temp_heap(|eval_mod| -> Result<String, String> {
            // SAFETY: `eval_mod.frozen_heap()` holds a reference to `owned.owner()`, and `owned` outlives `eval_mod`.
            let func = unsafe { owned.owned_frozen_value(eval_mod.frozen_heap()).to_value() };
            let mut pos_vals = Vec::with_capacity(parsed_args.len());
            for a in &parsed_args {
                let sv = json_to_starlark(a, eval_mod.heap(), 0)
                    .map_err(|e| format!("arg conversion failed: {}", e))?;
                pos_vals.push(sv);
            }

            let mut ctx = EvalContext {
                callbacks,
                in_toplevel_load: false,
                is_test_mode: false,
                current_module: module_name.to_owned(),
                game_state: game_builtins::DryRunGameState::default(),
                limiter: Arc::clone(&limiter),
            };
            let mut eval = Evaluator::new(&eval_mod);
            configure_evaluator(&mut eval, Arc::clone(&limiter), &mut ctx)
                .map_err(|e| limiter.format_err(&e, module_name))?;
            let ret = eval
                .eval_function(func, &pos_vals, &[])
                .map_err(|e| limiter.format_err(&e, module_name))?;
            let out_json = starlark_to_plain_json(ret, 0)
                .map_err(|e| format_located_error(None, module_name, e))?;
            serde_json::to_string(&out_json).map_err(|e| e.to_string())
        })
    })();

    let stats = NexusA13EvalStats {
        steps: limiter.steps(),
        duration_us: limiter.elapsed_us(),
    };
    (res, stats)
}

thread_local! {
    static UI_ENCODE_BUF: RefCell<Vec<u8>> = RefCell::new(Vec::with_capacity(64 * 1024));
}

fn bundle_eval_ui_impl(
    bundle: &NexusA13Bundle,
    module_name: &str,
    fn_name: &str,
    ctx_json_str: Option<&str>,
    limits_raw: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    bytes_sink: unsafe extern "C" fn(*mut c_void, *const u8, usize),
    sink_ctx: *mut c_void,
) -> (Result<(), (String, String, u32, u32)>, NexusA13EvalStats) {
    let stack_size = eval_stack_size_for_heap(ResolvedLimits::from_ffi(&limits_raw).max_heap_bytes);
    match run_on_eval_stack(stack_size, || {
        bundle_eval_ui_impl_inner(
            bundle,
            module_name,
            fn_name,
            ctx_json_str,
            limits_raw,
            callbacks,
            bytes_sink,
            sink_ctx,
        )
    }) {
        Ok(r) => r,
        Err(e) => (Err((e.to_string(), module_name.to_string(), 0, 0)), NexusA13EvalStats::default()),
    }
}

fn bundle_eval_ui_impl_inner(
    bundle: &NexusA13Bundle,
    module_name: &str,
    fn_name: &str,
    ctx_json_str: Option<&str>,
    limits_raw: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    bytes_sink: unsafe extern "C" fn(*mut c_void, *const u8, usize),
    sink_ctx: *mut c_void,
) -> (Result<(), (String, String, u32, u32)>, NexusA13EvalStats) {
    let resolved_limits = ResolvedLimits::from_ffi(&limits_raw);
    let limiter = Arc::new(EvalLimiter::new(resolved_limits, callbacks.clock));

    let res = (|| -> Result<(), (String, String, u32, u32)> {
        let frozen = bundle
            .modules
            .get(module_name)
            .ok_or_else(|| (format!("unknown module '{}'", module_name), module_name.to_owned(), 1, 1))?;
        let owned = frozen
            .get_option(fn_name)
            .map_err(|e| (format!("lookup '{}' in '{}' failed: {}", fn_name, module_name, e), module_name.to_owned(), 1, 1))?
            .ok_or_else(|| (format!("function '{}' not found in module '{}'", fn_name, module_name), module_name.to_owned(), 1, 1))?;

        let parsed_args: Vec<JsonValue> = match ctx_json_str {
            Some(s) if !s.trim().is_empty() => {
                let v: JsonValue = serde_json::from_str(s)
                    .map_err(|e| (format!("invalid ctx JSON: {}", e), module_name.to_owned(), 1, 1))?;
                match v {
                    JsonValue::Array(arr) => arr,
                    other => vec![other],
                }
            }
            _ => Vec::new(),
        };

        Module::with_temp_heap(|eval_mod| -> Result<(), (String, String, u32, u32)> {
            // SAFETY: `eval_mod.frozen_heap()` holds a reference to `owned.owner()`, and `owned` outlives `eval_mod`.
            let func = unsafe { owned.owned_frozen_value(eval_mod.frozen_heap()).to_value() };
            let mut pos_vals = Vec::with_capacity(parsed_args.len());
            for a in &parsed_args {
                let sv = json_to_starlark(a, eval_mod.heap(), 0)
                    .map_err(|e| (format!("ctx conversion failed: {}", e), module_name.to_owned(), 1, 1))?;
                pos_vals.push(sv);
            }

            let mut ctx = EvalContext {
                callbacks,
                in_toplevel_load: false,
                is_test_mode: false,
                current_module: module_name.to_owned(),
                game_state: game_builtins::DryRunGameState::default(),
                limiter: Arc::clone(&limiter),
            };
            let mut eval = Evaluator::new(&eval_mod);
            configure_evaluator(&mut eval, Arc::clone(&limiter), &mut ctx).map_err(|e| {
                let (m, l, c) = extract_error_location(&e, module_name);
                (limiter.format_err(&e, module_name), m, l, c)
            })?;
            let ret = eval.eval_function(func, &pos_vals, &[]).map_err(|e| {
                let (m, l, c) = extract_error_location(&e, module_name);
                (limiter.format_err(&e, module_name), m, l, c)
            })?;

            UI_ENCODE_BUF.with(|cell| -> Result<(), (String, String, u32, u32)> {
                let mut buf = cell.borrow_mut();
                ui_arena::encode_surface_to_bytes(ret, &mut buf)
                    .map_err(|e| (format_located_error(None, module_name, e), module_name.to_owned(), 1, 1))?;
                unsafe {
                    bytes_sink(sink_ctx, buf.as_ptr(), buf.len());
                }
                Ok(())
            })
        })
    })();

    let stats = NexusA13EvalStats {
        steps: limiter.steps(),
        duration_us: limiter.elapsed_us(),
    };
    (res, stats)
}

// ---------------------------------------------------------------------------
// C FFI Exports
// ---------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_resp_set(
    resp: *mut NexusA13RespBuf,
    ptr: *const c_char,
    len: usize,
    ok: i32,
) {
    if resp.is_null() {
        return;
    }
    let buf = &mut *resp;
    buf.ok = ok != 0;
    buf.data.clear();
    if !ptr.is_null() && len > 0 {
        let bytes = slice::from_raw_parts(ptr as *const u8, len);
        buf.data.extend_from_slice(bytes);
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_string_free(ptr: *mut c_char) {
    if !ptr.is_null() {
        drop(CString::from_raw(ptr));
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_free(bundle: *mut NexusA13Bundle) {
    if !bundle.is_null() {
        drop(Box::from_raw(bundle));
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_module_count(bundle: *const NexusA13Bundle) -> usize {
    if bundle.is_null() {
        return 0;
    }
    (*bundle).load_order.len()
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_compile_bundle(
    modules: *const NexusA13ModuleInput,
    module_count: usize,
    limits: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    prev_schemas_json: *const c_char,
    prev_pins_json: *const c_char,
) -> NexusA13CompileResult {
    let outcome = catch_unwind(AssertUnwindSafe(|| -> NexusA13CompileResult {
        let mut parsed_modules: Vec<(&str, &str)> = Vec::with_capacity(module_count);
        if module_count > 0 {
            if modules.is_null() {
                return NexusA13CompileResult::err("null modules pointer".to_owned());
            }
            let slice_mods = slice::from_raw_parts(modules, module_count);
            for (idx, m) in slice_mods.iter().enumerate() {
                let name = match cstr_to_str(m.name, "module.name") {
                    Ok(s) => s,
                    Err(e) => {
                        return NexusA13CompileResult::err(format!(
                                "module[{}]: {}",
                                idx, e
                            ));
                    }
                };
                if m.source.is_null() && m.source_len > 0 {
                    return NexusA13CompileResult::err(format!(
                            "module '{}' has null source",
                            name
                        ));
                }
                let src_bytes = if m.source_len == 0 {
                    &[]
                } else {
                    slice::from_raw_parts(m.source as *const u8, m.source_len)
                };
                let src = match str::from_utf8(src_bytes) {
                    Ok(s) => s,
                    Err(e) => {
                        return NexusA13CompileResult::err(format!(
                                "{}:1:1: invalid UTF-8: {}",
                                name, e
                            ));
                    }
                };
                parsed_modules.push((name, src));
            }
        }

        let prev_s = match opt_cstr_to_str(prev_schemas_json, "prev_schemas_json") {
            Ok(v) => v,
            Err(e) => {
                return NexusA13CompileResult::err(e.to_string());
            }
        };
        let prev_p = match opt_cstr_to_str(prev_pins_json, "prev_pins_json") {
            Ok(v) => v,
            Err(e) => {
                return NexusA13CompileResult::err(e.to_string());
            }
        };

        match compile_bundle_impl(&parsed_modules, limits, callbacks, prev_s, prev_p) {
            Ok((bundle, test_count, schemas_json, pins_json)) => NexusA13CompileResult {
                bundle: Box::into_raw(Box::new(bundle)),
                test_count,
                schemas_json: NexusA13OwnedStr::from_string(schemas_json),
                pins_json: NexusA13OwnedStr::from_string(pins_json),
                error: NexusA13OwnedStr::empty(),
            },
            Err(err) => NexusA13CompileResult::err(err),
        }
    }));

    match outcome {
        Ok(res) => res,
        Err(_) => NexusA13CompileResult::err("panic inside nexus_a13_compile_bundle".to_owned()),
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_call(
    bundle: *const NexusA13Bundle,
    module_name: *const c_char,
    fn_name: *const c_char,
    args_json: *const c_char,
    limits: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
) -> NexusA13CallResult {
    let outcome = catch_unwind(AssertUnwindSafe(|| -> NexusA13CallResult {
        if bundle.is_null() {
            return NexusA13CallResult::err("null bundle pointer".to_owned(), NexusA13EvalStats {
                    steps: 0,
                    duration_us: 0,
                });
        }
        let mod_str = match cstr_to_str(module_name, "module_name") {
            Ok(s) => s,
            Err(e) => {
                return NexusA13CallResult::err(e.to_string(), NexusA13EvalStats {
                        steps: 0,
                        duration_us: 0,
                    });
            }
        };
        let fn_str = match cstr_to_str(fn_name, "fn_name") {
            Ok(s) => s,
            Err(e) => {
                return NexusA13CallResult::err(e.to_string(), NexusA13EvalStats {
                        steps: 0,
                        duration_us: 0,
                    });
            }
        };
        let args_str = match opt_cstr_to_str(args_json, "args_json") {
            Ok(v) => v,
            Err(e) => {
                return NexusA13CallResult::err(e.to_string(), NexusA13EvalStats {
                        steps: 0,
                        duration_us: 0,
                    });
            }
        };

        let (res, stats) = bundle_call_impl(&*bundle, mod_str, fn_str, args_str, limits, callbacks);
        match res {
            Ok(json) => NexusA13CallResult {
                ok: 1,
                result_json: NexusA13OwnedStr::from_string(json),
                error: NexusA13OwnedStr::empty(),
                stats,
            },
            Err(err) => NexusA13CallResult {
                ok: 0,
                result_json: NexusA13OwnedStr::empty(),
                error: NexusA13OwnedStr::from_string(err),
                stats,
            },
        }
    }));

    match outcome {
        Ok(res) => res,
        Err(_) => NexusA13CallResult::err("panic inside nexus_a13_bundle_call".to_owned(), NexusA13EvalStats {
                steps: 0,
                duration_us: 0,
            }),
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_eval_ui(
    bundle: *const NexusA13Bundle,
    module_name: *const c_char,
    fn_name: *const c_char,
    ctx_json: *const c_char,
    limits: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    bytes_sink: NexusA13BytesSinkFn,
    sink_ctx: *mut c_void,
) -> NexusA13UiEvalResult {
    let outcome = catch_unwind(AssertUnwindSafe(|| -> NexusA13UiEvalResult {
        let zero = NexusA13EvalStats {
            steps: 0,
            duration_us: 0,
        };
        if bundle.is_null() {
            return NexusA13UiEvalResult::err("null bundle pointer", "", 1, 1, zero);
        }
        let sink = match bytes_sink {
            Some(f) => f,
            None => return NexusA13UiEvalResult::err("null bytes_sink pointer", "", 1, 1, zero),
        };
        let mod_str = match cstr_to_str(module_name, "module_name") {
            Ok(s) => s,
            Err(e) => return NexusA13UiEvalResult::err(e.to_string(), "", 1, 1, zero),
        };
        let fn_str = match cstr_to_str(fn_name, "fn_name") {
            Ok(s) => s,
            Err(e) => return NexusA13UiEvalResult::err(e.to_string(), mod_str, 1, 1, zero),
        };
        let ctx_str = match opt_cstr_to_str(ctx_json, "ctx_json") {
            Ok(v) => v,
            Err(e) => return NexusA13UiEvalResult::err(e.to_string(), mod_str, 1, 1, zero),
        };

        let (res, stats) =
            bundle_eval_ui_impl(&*bundle, mod_str, fn_str, ctx_str, limits, callbacks, sink, sink_ctx);
        match res {
            Ok(()) => NexusA13UiEvalResult {
                ok: 1,
                error: NexusA13OwnedStr::empty(),
                err_module: NexusA13OwnedStr::empty(),
                err_line: 0,
                err_col: 0,
                stats,
            },
            Err((err, emod, line, col)) => NexusA13UiEvalResult::err(err, emod, line, col, stats),
        }
    }));

    match outcome {
        Ok(res) => res,
        Err(_) => NexusA13UiEvalResult::err(
            "panic inside nexus_a13_bundle_eval_ui",
            "",
            1,
            1,
            NexusA13EvalStats {
                steps: 0,
                duration_us: 0,
            },
        ),
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_test_count(bundle: *const NexusA13Bundle) -> usize {
    if bundle.is_null() {
        return 0;
    }
    (*bundle).test_count
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_schemas_json(
    bundle: *const NexusA13Bundle,
) -> NexusA13OwnedStr {
    if bundle.is_null() {
        return NexusA13OwnedStr::empty();
    }
    NexusA13OwnedStr::from_string((*bundle).schemas_json.clone())
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_pins_json(
    bundle: *const NexusA13Bundle,
) -> NexusA13OwnedStr {
    if bundle.is_null() {
        return NexusA13OwnedStr::empty();
    }
    NexusA13OwnedStr::from_string((*bundle).pins_json.clone())
}

pub type NexusA13SliceResultFn = unsafe extern "C" fn(
    out_ctx: *mut c_void,
    ok: i32,
    ptr: *const c_char,
    len: usize,
    stats: NexusA13EvalStats,
);

unsafe fn slice_to_checked_str<'a>(
    ptr: *const c_char,
    len: usize,
    name: &str,
    max_bytes: usize,
) -> Result<&'a str, String> {
    if len == 0 {
        return Ok("");
    }
    if ptr.is_null() {
        return Err(format!("null pointer with non-zero length for {}", name));
    }
    if len > max_bytes {
        return Err(format!("{} exceeds {} byte FFI limit", name, max_bytes));
    }
    let bytes = slice::from_raw_parts(ptr as *const u8, len);
    if bytes.contains(&0) {
        return Err(format!("embedded NUL byte in {}", name));
    }
    str::from_utf8(bytes).map_err(|_| format!("invalid UTF-8 in {}", name))
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_call_slice(
    bundle: *const NexusA13Bundle,
    module_ptr: *const c_char,
    module_len: usize,
    fn_ptr: *const c_char,
    fn_len: usize,
    args_json_ptr: *const c_char,
    args_json_len: usize,
    limits: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    out_ctx: *mut c_void,
    out_cb: Option<NexusA13SliceResultFn>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let zero_stats = NexusA13EvalStats {
        steps: 0,
        duration_us: 0,
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| {
        if bundle.is_null() {
            let msg = b"null bundle pointer";
            cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
            return;
        }
        let mod_str = match slice_to_checked_str(module_ptr, module_len, "module_name", 1024) {
            Ok(s) if !s.is_empty() => s,
            Ok(_) => {
                let msg = b"empty module_name";
                cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
                return;
            }
            Err(e) => {
                cb(out_ctx, 0, e.as_ptr() as *const c_char, e.len(), zero_stats);
                return;
            }
        };
        let fn_str = match slice_to_checked_str(fn_ptr, fn_len, "fn_name", 1024) {
            Ok(s) if !s.is_empty() => s,
            Ok(_) => {
                let msg = b"empty fn_name";
                cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
                return;
            }
            Err(e) => {
                cb(out_ctx, 0, e.as_ptr() as *const c_char, e.len(), zero_stats);
                return;
            }
        };
        let args_opt = match slice_to_checked_str(
            args_json_ptr,
            args_json_len,
            "args_json",
            4 * 1024 * 1024,
        ) {
            Ok("") => None,
            Ok(s) => Some(s),
            Err(e) => {
                cb(out_ctx, 0, e.as_ptr() as *const c_char, e.len(), zero_stats);
                return;
            }
        };

        let (res, stats) = bundle_call_impl(&*bundle, mod_str, fn_str, args_opt, limits, callbacks);
        match res {
            Ok(json) => cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len(), stats),
            Err(err) => cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len(), stats),
        }
    }));

    if outcome.is_err() {
        let msg = b"panic inside nexus_a13_bundle_call_slice";
        cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_call_exported_slice(
    bundle: *const NexusA13Bundle,
    module_ptr: *const c_char,
    module_len: usize,
    fn_ptr: *const c_char,
    fn_len: usize,
    args_json_ptr: *const c_char,
    args_json_len: usize,
    limits: NexusA13EvalLimits,
    callbacks: NexusA13HostCallbacks,
    out_ctx: *mut c_void,
    out_cb: Option<NexusA13SliceResultFn>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let zero_stats = NexusA13EvalStats {
        steps: 0,
        duration_us: 0,
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| {
        if bundle.is_null() {
            let msg = b"null bundle pointer";
            cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
            return;
        }
        let mod_str = match slice_to_checked_str(module_ptr, module_len, "module_name", 1024) {
            Ok(s) if !s.is_empty() => s,
            Ok(_) => {
                let msg = b"empty module_name";
                cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
                return;
            }
            Err(e) => {
                cb(out_ctx, 0, e.as_ptr() as *const c_char, e.len(), zero_stats);
                return;
            }
        };
        let fn_str = match slice_to_checked_str(fn_ptr, fn_len, "fn_name", 1024) {
            Ok(s) if !s.is_empty() => s,
            Ok(_) => {
                let msg = b"empty fn_name";
                cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
                return;
            }
            Err(e) => {
                cb(out_ctx, 0, e.as_ptr() as *const c_char, e.len(), zero_stats);
                return;
            }
        };
        let args_opt = match slice_to_checked_str(
            args_json_ptr,
            args_json_len,
            "args_json",
            4 * 1024 * 1024,
        ) {
            Ok("") => None,
            Ok(s) => Some(s),
            Err(e) => {
                cb(out_ctx, 0, e.as_ptr() as *const c_char, e.len(), zero_stats);
                return;
            }
        };

        let (res, stats) = bundle_call_checked_impl(&*bundle, mod_str, fn_str, args_opt, limits, callbacks, true);
        match res {
            Ok(json) => cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len(), stats),
            Err(err) => cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len(), stats),
        }
    }));

    if outcome.is_err() {
        let msg = b"panic inside nexus_a13_bundle_call_exported_slice";
        cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len(), zero_stats);
    }
}

#[no_mangle]
pub unsafe extern "C" fn nexus_a13_bundle_frozen_heap_bytes(bundle: *const NexusA13Bundle) -> usize {
    if bundle.is_null() {
        return 0;
    }
    (*bundle)
        .modules
        .values()
        .map(|m| m.frozen_heap().allocated_bytes())
        .sum()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Mutex;

    struct MockHost {
        kv: Mutex<HashMap<String, JsonValue>>,
        secrets: HashMap<String, String>,
    }

    unsafe extern "C" fn mock_invoke(
        host_ctx: *mut c_void,
        cap_ptr: *const c_char,
        cap_len: usize,
        args_json_ptr: *const c_char,
        args_json_len: usize,
        resp: *mut NexusA13RespBuf,
    ) {
        let host = &*(host_ctx as *const MockHost);
        let cap = str::from_utf8(slice::from_raw_parts(cap_ptr as *const u8, cap_len)).unwrap();
        let args_str =
            str::from_utf8(slice::from_raw_parts(args_json_ptr as *const u8, args_json_len))
                .unwrap();
        let args: JsonValue = serde_json::from_str(args_str).unwrap();
        let reply = |ok: bool, text: &str| {
            nexus_a13_resp_set(resp, text.as_ptr() as *const c_char, text.len(), i32::from(ok));
        };
        match cap {
            "store_get" => {
                let key = args["key"].as_str().unwrap();
                let guard = host.kv.lock().unwrap();
                let val = guard.get(key).cloned().unwrap_or(JsonValue::Null);
                reply(true, &val.to_string());
            }
            "store_txn" => {
                let mut guard = host.kv.lock().unwrap();
                if let Some(ops) = args["ops"].as_array() {
                    for op in ops {
                        if let (Some(k), Some(v)) = (op["key"].as_str(), op.get("value")) {
                            guard.insert(k.to_owned(), v.clone());
                        }
                    }
                }
                reply(true, "true");
            }
            "vault_secret_ref" => {
                let id = args["secret_id"].as_str().unwrap();
                if host.secrets.contains_key(id) {
                    let out = serde_json::json!({ "handle": format!("opaque:{}", id), "scope": "test" }).to_string();
                    reply(true, &out);
                } else {
                    reply(false, "secret not found");
                }
            }
            "trace_emit" => {
                reply(true, "true");
            }
            "job_request" => {
                let out = serde_json::json!({ "accepted": true, "kind": args["kind"] }).to_string();
                reply(true, &out);
            }
            "config_pin" => {
                reply(true, "42");
            }
            other => reply(false, &format!("unknown cap {}", other)),
        }
    }

    unsafe extern "C" fn mock_reset(host_ctx: *mut c_void) {
        let host = &*(host_ctx as *const MockHost);
        host.kv.lock().unwrap().clear();
    }

    fn default_limits() -> NexusA13EvalLimits {
        NexusA13EvalLimits {
            max_steps: 5000,
            max_ticks: 0,
            max_duration_ms: 500,
            max_heap_bytes: 0,
            max_callstack_depth: 0,
        }
    }

    #[test]
    fn compile_test_fail_secret_and_step_cap() {
        let mut secrets = HashMap::new();
        secrets.insert("k1".to_owned(), "SUPER_SECRET_RAW_BYTES_DO_NOT_LEAK".to_owned());
        let host = MockHost {
            kv: Mutex::new(HashMap::new()),
            secrets,
        };
        let callbacks = NexusA13HostCallbacks {
            host_ctx: (&host as *const MockHost) as *mut c_void,
            host_invoke: Some(mock_invoke),
            test_reset: Some(mock_reset),
            clock: NexusA13EvalClock::MACHINE,
        };

        let src = r#"
def check_secret():
    ref = vault.secret_ref("k1")
    return {"s": str(ref), "r": repr(ref), "h": ref.handle, "sc": ref.scope}

def spin():
    acc = 0
    for i in range(1000):
        acc += i
    return acc

def test_secret_opaque():
    r = check_secret()
    if "SUPER_SECRET" in r["s"] or "SUPER_SECRET" in r["r"]:
        fail("secret leaked")

def test_expect_fail_works():
    def _boom():
        fail("expected failure here")
    __test_expect_fail(_boom, "expected failure")
"#;
        let (bundle, count, _, _) =
            compile_bundle_impl(&[("m.star", src)], default_limits(), callbacks, None, None)
                .expect("compile should pass");
        assert_eq!(count, 2);

        let (res, _) =
            bundle_call_impl(&bundle, "m.star", "check_secret", None, default_limits(), callbacks);
        let out = res.expect("call ok");
        assert!(!out.contains("SUPER_SECRET"));
        assert!(out.contains("SecretRef(opaque:k1)"));

        let tight = NexusA13EvalLimits {
            max_steps: 10,
            max_ticks: 0,
            max_duration_ms: 500,
            max_heap_bytes: 0,
            max_callstack_depth: 0,
        };
        let (spin_res, stats) = bundle_call_impl(&bundle, "m.star", "spin", None, tight, callbacks);
        let err = spin_res.expect_err("spin should exceed step cap");
        assert!(err.contains("step budget exceeded"), "got: {}", err);
        assert!(stats.steps >= 10);
    }

    #[test]
    fn eval_ui_streams_binary_and_enforces_limits() {
        let mut secrets = HashMap::new();
        secrets.insert("k1".to_owned(), "SECRET_NEVER_IN_UI".to_owned());
        let host = MockHost {
            kv: Mutex::new(HashMap::new()),
            secrets,
        };
        let callbacks = NexusA13HostCallbacks {
            host_ctx: (&host as *const MockHost) as *mut c_void,
            host_invoke: Some(mock_invoke),
            test_reset: Some(mock_reset),
            clock: NexusA13EvalClock::MACHINE,
        };
        let src = r#"
def surface(ctx):
    w = ctx.get("viewport", {}).get("width", 1200)
    return {
        "id": "demo.panel",
        "title": "Demo",
        "watches": ["sprint/cards/"],
        "root": {
            "kind": "column",
            "key": "root",
            "children": [
                {"kind": "text", "key": "title", "value": "width=" + str(w)},
                {"kind": "cursor_pip", "key": "pip", "value": "pulse"},
            ],
        },
    }

def broken(ctx):
    x = 1 / 0
    return {"id": "broken", "root": {"kind": "text", "value": str(x)}}
"#;
        let (bundle, _, _, _) =
            compile_bundle_impl(&[("ui_mod.star", src)], default_limits(), callbacks, None, None)
                .unwrap();

        unsafe extern "C" fn capture_bytes(ctx: *mut c_void, ptr: *const u8, len: usize) {
            let out = &mut *(ctx as *mut Vec<u8>);
            out.clear();
            out.extend_from_slice(slice::from_raw_parts(ptr, len));
        }

        let mut arena_bytes: Vec<u8> = Vec::new();
        let (ok_res, _) = bundle_eval_ui_impl(
            &bundle,
            "ui_mod.star",
            "surface",
            Some(r#"{"viewport":{"width":1440}}"#),
            default_limits(),
            callbacks,
            capture_bytes,
            (&mut arena_bytes as *mut Vec<u8>) as *mut c_void,
        );
        ok_res.expect("eval_ui should succeed");
        assert!(arena_bytes.len() >= 60);
        assert_eq!(&arena_bytes[0..4], b"NXUI");

        let mut err_bytes: Vec<u8> = Vec::new();
        let (err_res, _) = bundle_eval_ui_impl(
            &bundle,
            "ui_mod.star",
            "broken",
            Some("{}"),
            default_limits(),
            callbacks,
            capture_bytes,
            (&mut err_bytes as *mut Vec<u8>) as *mut c_void,
        );
        let (msg, emod, line, _col) = err_res.expect_err("divide by zero must fail");
        assert!(msg.contains("zero"), "got {}", msg);
        assert_eq!(emod, "ui_mod.star");
        assert_eq!(line, 19);
    }

    #[test]
    fn json_encode_enum_set_namespace_and_bigint_refusal() {
        let src = r#"
Color = enum("red", "blue")
def enc_enum():
    return json.encode(Color("red"))
def enc_set():
    return json.encode(set([1, 2]))
def enc_ns():
    return json.encode(namespace(a = 1, b = Color("blue")))
def enc_bigint():
    return json.encode(1 << 100)
"#;
        let cbs = NexusA13HostCallbacks { host_ctx: std::ptr::null_mut(), host_invoke: None, test_reset: None, clock: NexusA13EvalClock::MACHINE };
        let (bundle, _, _, _) = compile_bundle_impl(&[("m.star", src)], default_limits(), cbs, None, None).expect("bundle should build");
        let (r1, _) = bundle_call_impl(&bundle, "m.star", "enc_enum", Some("[]"), default_limits(), cbs);
        assert_eq!(r1.expect("enum encode"), r#""\"red\"""#);
        let (r2, _) = bundle_call_impl(&bundle, "m.star", "enc_set", Some("[]"), default_limits(), cbs);
        let s2 = r2.expect("set encode");
        assert!(s2.contains("1") && s2.contains("2"), "got {}", s2);
        let (r3, _) = bundle_call_impl(&bundle, "m.star", "enc_ns", Some("[]"), default_limits(), cbs);
        let s3 = r3.expect("ns encode");
        assert!(s3.contains(r#"\"a\":1"#) && s3.contains(r#"\"b\":\"blue\""#), "got {}", s3);
        let (r4, _) = bundle_call_impl(&bundle, "m.star", "enc_bigint", Some("[]"), default_limits(), cbs);
        let err4 = r4.expect_err("bigint >64-bit must be refused");
        assert!(err4.contains("64-bit"), "got {}", err4);
    }

    // The least heap limit, to 16 KiB, that compiles a small module: the same whatever this thread did before. With the
    // compile on the caller's own worker it grew with what earlier evaluations had left there.
    #[test]
    fn a_compile_counts_its_own_memory_whatever_its_thread_did_before() {
        let cbs = NexusA13HostCallbacks { host_ctx: std::ptr::null_mut(), host_invoke: None, test_reset: None, clock: NexusA13EvalClock::MACHINE };
        let mut wide = default_limits();
        wide.max_steps = 5_000_000;
        wide.max_duration_ms = 10_000;
        wide.max_heap_bytes = 16 * 1024 * 1024;
        let least = || {
            (1..=256usize).map(|n| n * 16 * 1024).find(|&heap| {
                let mut lim = wide;
                lim.max_heap_bytes = heap;
                compile_bundle_impl(&[("small.star", "def f():\n    return 1\n")], lim, cbs, None, None).is_ok()
            })
        };
        // The process's first compile makes Starlark's own statics, whose leftovers it counts: not this test's.
        compile_bundle_impl(&[("small.star", "def f():\n    return 1\n")], wide, cbs, None, None).expect("compile");
        let first = least().expect("a small module compiles in 4 MiB");
        let table: String = (0..4000).map(|n| format!("T{n} = [\"{n}\", {n}]\n")).collect();
        let mut kept = Vec::new();
        for round in 0..6 {
            // On the thread's own worker, as evaluations are: large modules, some kept, some dropped.
            let stack = eval_stack_size_for_heap(wide.max_heap_bytes);
            let made = run_on_eval_stack(stack, || {
                compile_bundle_impl_inner(&[("large.star", table.as_str())], wide, cbs, None, None)
            })
            .expect("worker")
            .expect("the large module compiles");
            if round % 2 == 0 {
                kept.push(made);
            }
            assert_eq!(least(), Some(first), "round {round}");
        }
    }

    #[test]
    fn fstring_5000_plus_chain_refused_before_parser() {
        let mut expr = String::from("f\"{1");
        for _ in 0..5000 {
            expr.push_str(" + 1");
        }
        expr.push_str("}\"");
        let src = format!("def f():\n    return {}\n", expr);
        let err = check_source_stack_safety("fstr.star", &src)
            .expect_err("5000-term + chain inside f-string must be refused");
        assert!(err.contains("operator chain exceeds limit"), "got {}", err);
    }

    #[test]
    fn deep_list_200k_str_and_repr_safe_on_1mb_stack() {
        let handle = std::thread::Builder::new()
            .name("starlark-1mb-stack".to_string())
            .stack_size(1024 * 1024)
            .spawn(|| {
                let src = r#"
def deep_str():
    x = []
    for _ in range(200000):
        x = [x]
    return str(x)

def deep_repr():
    x = []
    for _ in range(200000):
        x = [x]
    return repr(x)
"#;
                let cbs = NexusA13HostCallbacks { host_ctx: std::ptr::null_mut(), host_invoke: None, test_reset: None, clock: NexusA13EvalClock::MACHINE };
                let (bundle, _, _, _) = compile_bundle_impl(&[("deep.star", src)], default_limits(), cbs, None, None).expect("bundle");
                let mut lim = default_limits();
                lim.max_steps = 5_000_000;
                lim.max_duration_ms = 10_000;
                let (rs, _) = bundle_call_impl(&bundle, "deep.star", "deep_str", Some("[]"), lim, cbs);
                let es = rs.expect_err("str() on 200k-deep list must fail cleanly");
                assert!(es.contains("nesting depth"), "got {}", es);
                let (rr, _) = bundle_call_impl(&bundle, "deep.star", "deep_repr", Some("[]"), lim, cbs);
                let er = rr.expect_err("repr() on 200k-deep list must fail cleanly");
                assert!(er.contains("nesting depth"), "got {}", er);
            })
            .expect("spawn 1MB thread");
        handle.join().expect("1MB stack thread must not overflow");
    }

    #[test]
    fn eval_worker_fails_closed_when_reentrant_borrow_busy() {
        let mut ran = false;
        let res = EVAL_WORKER.with(|slot| {
            let _held = slot.borrow_mut();
            run_on_eval_stack(8 * 1024 * 1024, || {
                ran = true;
                42
            })
        });
        assert_eq!(res, Err("eval worker unavailable"));
        assert!(!ran, "closure must never fall back to caller stack");
    }

    #[test]
    fn eval_worker_fails_closed_when_spawn_fails() {
        let mut ran = false;
        // Requesting usize::MAX stack bytes forces thread::Builder::spawn to fail on every OS.
        let res = run_on_eval_stack(usize::MAX, || {
            ran = true;
            42
        });
        assert_eq!(res, Err("eval worker unavailable"));
        assert!(!ran, "closure must never fall back to caller stack when spawn fails");
    }

    /// Ends the calling OS thread at once, running none of its Rust frames' drops: what ExitProcess does to
    /// every thread but the exiting one on Windows.
    #[cfg(any(windows, all(target_os = "linux", any(target_arch = "x86_64", target_arch = "aarch64"))))]
    unsafe fn kill_current_thread_without_unwinding(_: *mut c_void) {
        #[cfg(windows)]
        {
            extern "system" {
                fn ExitThread(code: u32) -> !;
            }
            ExitThread(0);
        }
        #[cfg(target_os = "linux")]
        {
            extern "C" {
                fn syscall(num: std::os::raw::c_long, ...) -> std::os::raw::c_long;
            }
            #[cfg(target_arch = "x86_64")]
            const SYS_EXIT: std::os::raw::c_long = 60;
            #[cfg(target_arch = "aarch64")]
            const SYS_EXIT: std::os::raw::c_long = 93;
            // SYS_exit ends this thread only (exit_group would end the process).
            syscall(SYS_EXIT, 0 as std::os::raw::c_long);
            unreachable!("SYS_exit returned");
        }
    }

    /// Windows CI ui_kit_test aborted with 0xc0000409 at process exit: the main thread's EVAL_WORKER TLS
    /// destructor joined a worker ExitProcess had already killed, and join panicked with "threads should not
    /// terminate unexpectedly". Kill a worker the same way, then drop it: the drop must not panic.
    #[cfg(any(windows, all(target_os = "linux", any(target_arch = "x86_64", target_arch = "aarch64"))))]
    #[test]
    fn eval_worker_drop_survives_worker_killed_without_unwinding() {
        let worker = EvalWorker::spawn(EVAL_STACK_MIN_BYTES).expect("spawn eval worker");
        {
            let (mu, cv) = &*worker.shared;
            let mut guard = mu.lock().unwrap_or_else(|e| e.into_inner());
            guard.task = Some(EvalTask {
                run: kill_current_thread_without_unwinding,
                data: std::ptr::null_mut(),
            });
            cv.notify_one();
        }
        // Before the fix this drop joined the dead worker and panicked.
        drop(worker);
    }

    // A load is counted for its own memory, whatever the calling thread's worker loaded before (compile_bundle_impl).
    #[test]
    fn a_load_counts_its_own_memory_whatever_was_loaded_before() {
        let limits = NexusA13EvalLimits { max_steps: 0, max_ticks: 0, max_duration_ms: 0, max_heap_bytes: 0, max_callstack_depth: 0 };
        let cbs = NexusA13HostCallbacks { host_ctx: std::ptr::null_mut(), host_invoke: None, test_reset: None, clock: NexusA13EvalClock::MACHINE };
        let load = |src: &str| {
            compile_bundle_impl(&[("m.star", src)], limits, cbs, None, None).expect("loads").0
        };
        let small = "def f(n):\n    return [n, n + 1]\nX = f(1)\n";
        // The process's first load makes Starlark's own statics.
        load(small);
        let first = load(small).counted_bytes;
        let mut kept = Vec::new();
        let mut counted = Vec::new();
        for round in 0..40usize {
            let other = format!("Y = [str(i) + 'x' * {} for i in range({})]\n", round * 7, 20 + round * 40);
            let b = load(&other);
            if round % 2 == 0 {
                kept.push(b);
            }
            counted.push(load(small).counted_bytes);
        }
        eprintln!("a small load counts {first} bytes; after others: {counted:?}");
        assert!(first > 0);
        assert!(counted.iter().all(|&c| c == first), "first {first}, then {counted:?}");
    }
}
