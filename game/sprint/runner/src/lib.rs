#![deny(warnings)]
use anyhow::{Context, Result, anyhow, bail};
use serde_json::{Value as JsonValue, json};
use starlark::any::ProvidesStaticType;
use starlark::collections::SmallMap;
use starlark::environment::{FrozenModule, Globals, GlobalsBuilder, LibraryExtension, Module};
use starlark::eval::{Evaluator, ReturnFileLoader};
use starlark::starlark_module;
use starlark::syntax::{AstModule, Dialect};
use starlark::values::dict::Dict;
use starlark::values::{FrozenHeapName, Heap, Value};
use std::sync::{Arc, Mutex, MutexGuard};
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet, VecDeque};
use std::fs;
use std::path::{Path, PathBuf};
use std::time::Instant;

const STAR_MODULES: &[&str] = &[
    "game/sprint/schema.star",
    "game/sprint/default.star",
    "game/sprint/playbook.star",
    "game/sprint/card_machine.star",
    "game/sprint/merge_queue.star",
    "game/sprint/run.star",
    "game/sprint/mcp_verbs.star",
];

#[derive(Default)]
struct StoreState {
    records: BTreeMap<String, (u64, JsonValue)>,
    injected_conflicts: VecDeque<String>,
}

#[derive(Default)]
struct StreamMock {
    base_sha: String,
    branch_heads: BTreeMap<String, BTreeSet<String>>,
    diffs: BTreeMap<(String, String), Vec<String>>,
    authors: BTreeMap<(String, String), Vec<(String, String)>>,
    gates: BTreeMap<(String, String), (bool, String)>,
    force_conflict: bool,
}

#[derive(Default)]
struct EdgesState {
    streams: BTreeMap<String, StreamMock>,
}

#[derive(Default)]
struct JobsState {
    now_ms: i64,
    reserves: BTreeMap<String, String>,
}

#[derive(Default)]
struct BusState {
    sessions: BTreeMap<String, String>,
    messages: Vec<JsonValue>,
}

#[derive(Default)]
struct HostInner {
    store: StoreState,
    edges: EdgesState,
    jobs: JobsState,
    bus: BusState,
    traces: Vec<JsonValue>,
}

type SyncHookFn = unsafe extern "C" fn(*mut std::ffi::c_void);

#[derive(Clone, Copy)]
struct ExternalSync {
    ctx: usize,
    lock_fn: SyncHookFn,
    unlock_fn: SyncHookFn,
}

#[derive(Default)]
struct SyncSlot {
    ext: Option<ExternalSync>,
    inner: Mutex<HostInner>,
}

struct SyncedGuard<'a> {
    ext: Option<ExternalSync>,
    guard: MutexGuard<'a, HostInner>,
}

impl std::ops::Deref for SyncedGuard<'_> {
    type Target = HostInner;
    fn deref(&self) -> &Self::Target {
        &self.guard
    }
}

impl std::ops::DerefMut for SyncedGuard<'_> {
    fn deref_mut(&mut self) -> &mut Self::Target {
        &mut self.guard
    }
}

impl Drop for SyncedGuard<'_> {
    fn drop(&mut self) {
        if let Some(ext) = self.ext {
            unsafe { (ext.unlock_fn)(ext.ctx as *mut std::ffi::c_void) };
        }
    }
}

#[derive(Clone, ProvidesStaticType, Default)]
struct HostExtra(Arc<SyncSlot>);

impl HostExtra {
    fn with_sync(ctx: *mut std::ffi::c_void, lock_fn: Option<SyncHookFn>, unlock_fn: Option<SyncHookFn>) -> Self {
        let ext = match (lock_fn, unlock_fn) {
            (Some(l), Some(u)) if !ctx.is_null() => Some(ExternalSync {
                ctx: ctx as usize,
                lock_fn: l,
                unlock_fn: u,
            }),
            _ => None,
        };
        Self(Arc::new(SyncSlot {
            ext,
            inner: Mutex::new(HostInner::default()),
        }))
    }
    fn lock_inner(&self) -> SyncedGuard<'_> {
        if let Some(ext) = self.0.ext {
            unsafe { (ext.lock_fn)(ext.ctx as *mut std::ffi::c_void) };
        }
        let guard = self.0.inner.lock().unwrap_or_else(|e| e.into_inner());
        SyncedGuard {
            ext: self.0.ext,
            guard,
        }
    }
    fn reset(&self) {
        *self.lock_inner() = HostInner::default();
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

fn to_json(v: Value<'_>) -> anyhow::Result<JsonValue> {
    check_value_budget(v, None, "sprint to_json")?;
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

fn host_of<'v, 'a>(eval: &Evaluator<'v, 'a, '_>) -> anyhow::Result<&'a HostExtra> {
    eval.extra
        .ok_or_else(|| anyhow!("missing HostExtra"))?
        .downcast_ref::<HostExtra>()
        .ok_or_else(|| anyhow!("bad HostExtra type"))
}

#[starlark_module]
fn nexus_builtins(builder: &mut GlobalsBuilder) {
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

    fn store_reset(eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.reset();
        Ok(true)
    }

    fn store_get<'v>(key: &str, eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        let val = match h.store.records.get(key) {
            Some((ver, v)) => json!({"exists": true, "version": *ver, "value": v}),
            None => json!({"exists": false, "version": 0, "value": JsonValue::Null}),
        };
        Ok(alloc_json(eval.heap(), &val))
    }

    fn store_prefix<'v>(prefix: &str, eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        let mut items = Vec::new();
        for (k, (ver, v)) in &h.store.records {
            if k.starts_with(prefix) {
                items.push(json!({"key": k, "version": *ver, "value": v}));
            }
        }
        Ok(alloc_json(eval.heap(), &JsonValue::Array(items)))
    }

    fn store_inject_conflict(key: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.lock_inner().store.injected_conflicts.push_back(key.to_owned());
        Ok(true)
    }

    fn store_cas_tx<'v>(
        expected: Value<'v>,
        writes: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> anyhow::Result<Value<'v>> {
        let exp_j = to_json(expected)?;
        let wr_j = to_json(writes)?;
        let exp_map = exp_j.as_object().ok_or_else(|| anyhow!("expected must be dict"))?;
        let wr_map = wr_j.as_object().ok_or_else(|| anyhow!("writes must be dict"))?;

        let mut h = host_of(eval)?.lock_inner();
        if let Some(inj) = h.store.injected_conflicts.front() {
            if exp_map.contains_key(inj) || wr_map.contains_key(inj) {
                let conflict_key = h.store.injected_conflicts.pop_front().unwrap();
                return Ok(alloc_json(eval.heap(), &json!({"ok": false, "conflict": conflict_key})));
            }
        }

        for (k, v) in exp_map {
            let want = v.as_u64().ok_or_else(|| anyhow!("expected version for {k} must be int"))?;
            let cur = h.store.records.get(k).map(|(ver, _)| *ver).unwrap_or(0);
            if cur != want {
                return Ok(alloc_json(eval.heap(), &json!({"ok": false, "conflict": k})));
            }
        }

        let mut new_vers = serde_json::Map::new();
        for (k, v) in wr_map {
            let cur = h.store.records.get(k).map(|(ver, _)| *ver).unwrap_or(0);
            if v.is_null() {
                h.store.records.remove(k);
                new_vers.insert(k.clone(), json!(0));
            } else {
                let next_ver = cur + 1;
                h.store.records.insert(k.clone(), (next_ver, v.clone()));
                new_vers.insert(k.clone(), json!(next_ver));
            }
        }
        Ok(alloc_json(eval.heap(), &json!({"ok": true, "versions": new_vers})))
    }

    fn edges_setup_stream(
        stream: &str,
        base_sha: &str,
        eval: &mut Evaluator<'_, '_, '_>,
    ) -> anyhow::Result<bool> {
        let mut h = host_of(eval)?.lock_inner();
        let st = h.edges.streams.entry(stream.to_owned()).or_default();
        st.base_sha = base_sha.to_owned();
        Ok(true)
    }

    fn edges_setup_head(
        stream: &str,
        branch: &str,
        base_sha: &str,
        head_sha: &str,
        touched_paths: Value,
        author_name: &str,
        author_email: &str,
        gates_ok: Value,
        eval: &mut Evaluator<'_, '_, '_>,
    ) -> anyhow::Result<bool> {
        let tp_j = to_json(touched_paths)?;
        let go_j = to_json(gates_ok)?;
        let mut paths = Vec::new();
        for p in tp_j.as_array().ok_or_else(|| anyhow!("touched_paths must be list"))? {
            paths.push(p.as_str().unwrap_or_default().to_owned());
        }
        let mut h = host_of(eval)?.lock_inner();
        let st = h.edges.streams.entry(stream.to_owned()).or_default();
        if st.base_sha.is_empty() {
            st.base_sha = base_sha.to_owned();
        }
        st.branch_heads.entry(branch.to_owned()).or_default().insert(head_sha.to_owned());
        st.diffs.insert((base_sha.to_owned(), head_sha.to_owned()), paths);
        st.authors.insert(
            (base_sha.to_owned(), head_sha.to_owned()),
            vec![(author_name.to_owned(), author_email.to_owned())],
        );
        if let Some(gm) = go_j.as_object() {
            for (cmd, res) in gm {
                let ok = res.as_bool().unwrap_or(false);
                let msg = if ok { "ok".to_owned() } else { format!("gate failed: {cmd}") };
                st.gates.insert((head_sha.to_owned(), cmd.clone()), (ok, msg));
            }
        }
        Ok(true)
    }

    fn edges_set_conflict(stream: &str, conflict: bool, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        let mut h = host_of(eval)?.lock_inner();
        h.edges.streams.entry(stream.to_owned()).or_default().force_conflict = conflict;
        Ok(true)
    }

    fn edges_head_on_branch(
        stream: &str,
        branch: &str,
        head_sha: &str,
        eval: &mut Evaluator<'_, '_, '_>,
    ) -> anyhow::Result<bool> {
        let h = host_of(eval)?.lock_inner();
        let ok = h.edges.streams.get(stream)
            .and_then(|s| s.branch_heads.get(branch))
            .map(|set| set.contains(head_sha))
            .unwrap_or(false);
        Ok(ok)
    }

    fn edges_diff_paths<'v>(
        stream: &str,
        base_sha: &str,
        head_sha: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        let paths = h.edges.streams.get(stream)
            .and_then(|s| s.diffs.get(&(base_sha.to_owned(), head_sha.to_owned())))
            .cloned()
            .unwrap_or_default();
        Ok(alloc_json(eval.heap(), &json!(paths)))
    }

    fn edges_check_authors(
        stream: &str,
        base_sha: &str,
        head_sha: &str,
        want_name: &str,
        want_email: &str,
        eval: &mut Evaluator<'_, '_, '_>,
    ) -> anyhow::Result<bool> {
        let h = host_of(eval)?.lock_inner();
        let Some(list) = h.edges.streams.get(stream)
            .and_then(|s| s.authors.get(&(base_sha.to_owned(), head_sha.to_owned()))) else {
            return Ok(false);
        };
        Ok(!list.is_empty() && list.iter().all(|(n, e)| n == want_name && e == want_email))
    }

    fn edges_run_gate<'v>(
        stream: &str,
        sha: &str,
        cmd: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        let (ok, output) = h.edges.streams.get(stream)
            .and_then(|s| s.gates.get(&(sha.to_owned(), cmd.to_owned())))
            .cloned()
            .unwrap_or((true, "ok".to_owned()));
        Ok(alloc_json(eval.heap(), &json!({"ok": ok, "output": output})))
    }

    fn edges_base_sha<'v>(stream: &str, eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        let sha = h.edges.streams.get(stream).map(|s| s.base_sha.clone()).unwrap_or_default();
        Ok(eval.heap().alloc_str(&sha).to_value())
    }

    fn edges_fetch_and_merge<'v>(
        stream: &str,
        expected_base: &str,
        head_sha: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> anyhow::Result<Value<'v>> {
        let mut h = host_of(eval)?.lock_inner();
        let st = h.edges.streams.entry(stream.to_owned()).or_default();
        if !expected_base.is_empty() && st.base_sha != expected_base {
            return Ok(alloc_json(eval.heap(), &json!({
                "ok": false,
                "base_moved": true,
                "new_base_sha": st.base_sha,
                "merge_sha": "",
                "why": "origin base moved; re-run gates against moved base"
            })));
        }
        if st.force_conflict {
            return Ok(alloc_json(eval.heap(), &json!({
                "ok": false,
                "base_moved": false,
                "new_base_sha": st.base_sha,
                "merge_sha": "",
                "why": "merge conflict with base branch"
            })));
        }
        // Synthetic deterministic 40-hex merge SHA anchored at head_sha prefix + 'm' marker converted to hex 'f'
        let tail: String = head_sha.chars().take(32).collect();
        let merge_sha = format!("deadbeef{tail}");
        st.base_sha = merge_sha.clone();
        Ok(alloc_json(eval.heap(), &json!({
            "ok": true,
            "base_moved": false,
            "new_base_sha": merge_sha,
            "merge_sha": merge_sha,
            "why": ""
        })))
    }

    fn jobs_now_ms(eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<i32> {
        Ok(host_of(eval)?.lock_inner().jobs.now_ms as i32)
    }

    fn jobs_set_now_ms(ms: i32, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.lock_inner().jobs.now_ms = i64::from(ms);
        Ok(true)
    }

    fn jobs_reserve_claim(seat: &str, card_id: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.lock_inner().jobs.reserves.insert(seat.to_owned(), card_id.to_owned());
        Ok(true)
    }

    fn jobs_reserve_release(seat: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.lock_inner().jobs.reserves.remove(seat);
        Ok(true)
    }

    fn jobs_active_reserves<'v>(eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        Ok(alloc_json(eval.heap(), &json!(h.jobs.reserves)))
    }

    fn bus_set_session(seat: &str, session: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        let mut h = host_of(eval)?.lock_inner();
        if session.is_empty() {
            h.bus.sessions.remove(seat);
        } else {
            h.bus.sessions.insert(seat.to_owned(), session.to_owned());
        }
        Ok(true)
    }

    fn bus_who<'v>(seat: &str, eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        let s = h.bus.sessions.get(seat).cloned().unwrap_or_default();
        Ok(eval.heap().alloc_str(&s).to_value())
    }

    fn bus_send(to_seat: &str, kind: &str, body: Value, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        let j = to_json(body)?;
        host_of(eval)?.lock_inner().bus.messages.push(json!({
            "to": to_seat, "kind": kind, "body": j
        }));
        Ok(true)
    }

    fn bus_messages<'v>(eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.lock_inner();
        Ok(alloc_json(eval.heap(), &JsonValue::Array(h.bus.messages.clone())))
    }

    fn trace_emit(rec: Value, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        let j = to_json(rec)?;
        host_of(eval)?.lock_inner().traces.push(j);
        Ok(true)
    }
}

fn sprint_globals() -> Globals {
    GlobalsBuilder::extended_by(&[LibraryExtension::StructType, LibraryExtension::RecordType])
        .with(nexus_builtins)
        .with(register_safe_str_repr)
        .build()
}

fn bounded(eval: &mut Evaluator<'_, '_, '_>) -> Result<()> {
    eval.set_max_tick_count(500_000)?;
    eval.set_max_heap_size(16 * 1024 * 1024)?;
    eval.set_max_callstack_size(64)?;
    Ok(())
}

fn compile_file(
    root: &Path,
    rel: &str,
    globals: &Globals,
    done: &mut HashMap<String, FrozenModule>,
    visiting: &mut HashSet<String>,
) -> Result<FrozenModule> {
    if let Some(m) = done.get(rel) {
        return Ok(m.clone());
    }
    if !visiting.insert(rel.to_owned()) {
        bail!("cyclic load of {rel}");
    }
    let full = root.join(rel);
    let src = fs::read_to_string(&full).with_context(|| format!("reading {}", full.display()))?;
    let ast = AstModule::parse(rel, src, &Dialect::Standard).map_err(|e| anyhow!("{e}"))?;
    let mut imports = Vec::new();
    for load in ast.loads() {
        imports.push((
            load.module_id.to_owned(),
            compile_file(root, load.module_id, globals, done, visiting)?,
        ));
    }
    let frozen = Module::with_temp_heap(|module| -> Result<_> {
        let loader_map: HashMap<&str, &FrozenModule> = imports.iter().map(|(n, m)| (n.as_str(), m)).collect();
        let loader = ReturnFileLoader { modules: &loader_map };
        {
            let mut eval = Evaluator::new(&module);
            bounded(&mut eval)?;
            eval.set_loader(&loader);
            eval.eval_module(ast, globals).map_err(|e| anyhow!("{e}"))?;
        }
        module
            .freeze_named(FrozenHeapName::User(Box::new(rel.to_owned())))
            .map_err(|e| anyhow!("{e:?}"))
    })?;
    visiting.remove(rel);
    done.insert(rel.to_owned(), frozen.clone());
    Ok(frozen)
}

fn compile_all(root: &Path, extra_modules: &[&str], globals: &Globals) -> Result<BTreeMap<String, FrozenModule>> {
    let mut done = HashMap::new();
    let mut visiting = HashSet::new();
    let mut out = BTreeMap::new();
    for m in STAR_MODULES.iter().chain(extra_modules.iter()) {
        let fm = compile_file(root, m, globals, &mut done, &mut visiting)?;
        out.insert((*m).to_owned(), fm);
    }
    Ok(out)
}

fn run_module_tests(modules: &BTreeMap<String, FrozenModule>, extra: &HostExtra) -> Result<usize> {
    let mut count = 0usize;
    for (name, fm) in modules {
        let test_names: Vec<String> = fm
            .names()
            .filter(|n| n.as_str().starts_with("test_"))
            .map(|n| n.as_str().to_owned())
            .collect();
        for tname in test_names {
            extra.reset();
            Module::with_temp_heap(|m| -> Result<()> {
                let func = m.heap().access_owned_frozen_value(&fm.get(&tname)?);
                let mut eval = Evaluator::new(&m);
                eval.extra = Some(extra);
                bounded(&mut eval)?;
                eval.eval_function(func, &[], &[])
                    .map_err(|e| anyhow!("{name}::{tname} failed: {e}"))?;
                Ok(())
            })?;
            count += 1;
        }
    }
    Ok(count)
}

fn tla_str_set(v: Option<&JsonValue>) -> String {
    let mut items: Vec<String> = v
        .and_then(|x| x.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|i| i.as_str())
                .map(|s| format!("\"{s}\""))
                .collect()
        })
        .unwrap_or_default();
    items.sort();
    items.dedup();
    format!("{{{}}}", items.join(", "))
}

fn tla_bool(v: Option<&JsonValue>) -> &'static str {
    if v.and_then(|x| x.as_bool()).unwrap_or(false) { "TRUE" } else { "FALSE" }
}

fn tla_fn3(m: Option<&JsonValue>, keys: &[&str], kind: &str) -> String {
    let obj = m.and_then(|x| x.as_object());
    let args: Vec<String> = keys
        .iter()
        .map(|k| {
            let v = obj.and_then(|o| o.get(*k));
            match kind {
                "str" => format!("\"{}\"", v.and_then(|x| x.as_str()).unwrap_or("")),
                "bool" => tla_bool(v).to_owned(),
                "int" => format!("{}", v.and_then(|x| x.as_i64()).unwrap_or(0)),
                "set" => tla_str_set(v),
                _ => "\"\"".to_owned(),
            }
        })
        .collect();
    let fn_name = if keys.len() == 3 { "FnSeat" } else { "FnCard" };
    format!("{fn_name}({})", args.join(", "))
}

fn emit_tla_trace(out_path: &Path, traces: &[JsonValue]) -> Result<()> {
    let seats = ["coord", "w1", "w2"];
    let cards = ["c1", "c2"];
    let mut text = String::new();
    text.push_str("---- MODULE GameSprintTraceData ----\n");
    text.push_str("EXTENDS Sequences, Integers\n");
    text.push_str(
        "FnSeat(v0, v1, v2) == [s \\in {\"coord\", \"w1\", \"w2\"} |-> IF s = \"coord\" THEN v0 ELSE IF s = \"w1\" THEN v1 ELSE v2]\n",
    );
    text.push_str("FnCard(v0, v1) == [c \\in {\"c1\", \"c2\"} |-> IF c = \"c1\" THEN v0 ELSE v1]\n");
    text.push_str("Trace == <<\n");

    for (idx, r) in traces.iter().enumerate() {
        let op = r.get("op").and_then(|x| x.as_str()).unwrap_or("");
        let mut fields = vec![
            format!("op |-> \"{op}\""),
            format!("busGen |-> {}", r.get("busGen").and_then(|x| x.as_i64()).unwrap_or(1)),
            format!("seatHeld |-> {}", tla_fn3(r.get("seatHeld"), &seats, "bool")),
            format!("seatSession |-> {}", tla_fn3(r.get("seatSession"), &seats, "int")),
            format!("seatHand |-> {}", tla_fn3(r.get("seatHand"), &seats, "set")),
            format!("cardState |-> {}", tla_fn3(r.get("cardState"), &cards, "str")),
            format!("cardAuthors |-> {}", tla_fn3(r.get("cardAuthors"), &cards, "set")),
            format!("workHolders |-> {}", tla_fn3(r.get("workHolders"), &cards, "set")),
            format!("cardReviewers |-> {}", tla_fn3(r.get("cardReviewers"), &cards, "set")),
            format!("cardReadOk |-> {}", tla_fn3(r.get("cardReadOk"), &cards, "bool")),
            format!("cardGateOk |-> {}", tla_fn3(r.get("cardGateOk"), &cards, "bool")),
            format!("retriedAfterDone |-> {}", tla_bool(r.get("retriedAfterDone"))),
        ];
        if let Some(s) = r.get("seat").and_then(|x| x.as_str()) {
            fields.push(format!("seat |-> \"{s}\""));
        }
        if let Some(c) = r.get("card").and_then(|x| x.as_str()) {
            fields.push(format!("card |-> \"{c}\""));
        }
        if let Some(h) = r.get("hold").and_then(|x| x.as_bool()) {
            fields.push(format!("hold |-> {}", if h { "TRUE" } else { "FALSE" }));
        }
        if let Some(y) = r.get("yes").and_then(|x| x.as_bool()) {
            fields.push(format!("yes |-> {}", if y { "TRUE" } else { "FALSE" }));
        }
        if let Some(ok) = r.get("ok").and_then(|x| x.as_bool()) {
            fields.push(format!("ok |-> {}", if ok { "TRUE" } else { "FALSE" }));
        }
        if r.get("touched").is_some() {
            fields.push(format!("touched |-> {}", tla_str_set(r.get("touched"))));
        }
        let comma = if idx + 1 < traces.len() { "," } else { "" };
        text.push_str(&format!("  [{}]{}\n", fields.join(", "), comma));
    }
    text.push_str(">>\n====\n");
    fs::write(out_path, text).with_context(|| format!("writing {}", out_path.display()))?;
    Ok(())
}

pub fn run_cli() -> Result<()> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 4 || args[1] != "--root" {
        bail!("usage: {} --root <repo_root> <test | bench N | walk SEED STEPS OUT.tla [--faulty-KIND]>", args[0]);
    }
    let root = PathBuf::from(&args[2]);
    let cmd = args[3].as_str();
    let globals = sprint_globals();
    let extra = HostExtra::default();

    match cmd {
        "test" => {
            let t0 = Instant::now();
            let modules = compile_all(&root, &[], &globals)?;
            let count = run_module_tests(&modules, &extra)?;
            let elapsed_ms = t0.elapsed().as_secs_f64() * 1000.0;
            println!("game_sprint_test: {} modules, {} tests passed in {:.2} ms", modules.len(), count, elapsed_ms);
            Ok(())
        }
        "bench" => {
            let iters: usize = args.get(4).and_then(|s| s.parse().ok()).unwrap_or(20);
            let mut times_ms = Vec::with_capacity(iters);
            let mut tests_per_iter = 0usize;
            for _ in 0..iters {
                let t0 = Instant::now();
                let modules = compile_all(&root, &[], &globals)?;
                tests_per_iter = run_module_tests(&modules, &extra)?;
                times_ms.push(t0.elapsed().as_secs_f64() * 1000.0);
            }
            times_ms.sort_by(|a, b| a.partial_cmp(b).unwrap());
            let median = times_ms[times_ms.len() / 2];
            let p95 = times_ms[((times_ms.len() * 95) / 100).min(times_ms.len() - 1)];
            println!(
                "game_sprint_bench: {} iters ({} self-tests/iter) median={:.2} ms p95={:.2} ms max={:.2} ms",
                iters,
                tests_per_iter,
                median,
                p95,
                times_ms.last().copied().unwrap_or(0.0)
            );
            if median >= 100.0 || p95 >= 200.0 {
                bail!("A13 reload budget exceeded: median {:.2} ms / p95 {:.2} ms", median, p95);
            }
            Ok(())
        }
        "walk" => {
            if args.len() < 7 {
                bail!("usage: {} --root <dir> walk SEED STEPS OUT.tla [--faulty-KIND]", args[0]);
            }
            let seed: i32 = args[4].parse().context("seed")?;
            let steps: i32 = args[5].parse().context("steps")?;
            let out_tla = PathBuf::from(&args[6]);
            let faulty = args.get(7)
                .and_then(|s| s.strip_prefix("--faulty-"))
                .unwrap_or("")
                .to_owned();

            let modules = compile_all(&root, &["game/sprint/walk.star"], &globals)?;
            let walk_fm = modules.get("game/sprint/walk.star").context("walk.star missing")?;
            extra.reset();
            Module::with_temp_heap(|m| -> Result<()> {
                let func = m.heap().access_owned_frozen_value(&walk_fm.get("run_walk")?);
                let heap = m.heap();
                let fargs = [heap.alloc(seed), heap.alloc(steps), heap.alloc_str(&faulty).to_value()];
                let mut eval = Evaluator::new(&m);
                eval.extra = Some(&extra);
                eval.set_max_tick_count(5_000_000)?;
                eval.set_max_heap_size(32 * 1024 * 1024)?;
                eval.set_max_callstack_size(64)?;
                eval.eval_function(func, &fargs, &[]).map_err(|e| anyhow!("{e}"))?;
                Ok(())
            })?;

            let traces = extra.lock_inner().traces.clone();
            emit_tla_trace(&out_tla, &traces)?;
            if let Some(jsonl_path) = out_tla.with_extension("jsonl").to_str() {
                let mut lines = String::new();
                for t in &traces {
                    lines.push_str(&serde_json::to_string(t)?);
                    lines.push('\n');
                }
                fs::write(jsonl_path, lines)?;
            }
            println!("records {}", traces.len().saturating_sub(1));
            Ok(())
        }
        other => bail!("unknown command: {other}"),
    }
}


// ---------------------------------------------------------------------------
// C FFI Bridge for C++ Host Drivers, Concurrent Race DST, Fuzzers, and Bench
// ---------------------------------------------------------------------------

use std::ffi::{c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::slice;

pub struct NexusSprintBundle {
    modules: BTreeMap<String, FrozenModule>,
    extra: HostExtra,
}

const _: () = {
    fn assert_send_sync<T: Send + Sync>() {}
    fn check() {
        assert_send_sync::<NexusSprintBundle>();
    }
    let _ = check;
};

pub type NexusSprintSliceCb =
    unsafe extern "C" fn(ctx: *mut c_void, ok: i32, ptr: *const c_char, len: usize);

fn json_depth_ok(v: &JsonValue, depth: usize) -> bool {
    if depth > 64 {
        return false;
    }
    match v {
        JsonValue::Array(a) => a.iter().all(|x| json_depth_ok(x, depth + 1)),
        JsonValue::Object(m) => m.values().all(|x| json_depth_ok(x, depth + 1)),
        JsonValue::Number(n) => n.as_f64().is_some_and(f64::is_finite),
        _ => true,
    }
}

fn checked_slice<'a>(
    ptr: *const c_char,
    len: usize,
    label: &str,
    max_len: usize,
) -> Result<&'a str, String> {
    if len == 0 {
        return Ok("");
    }
    if ptr.is_null() {
        return Err(format!("null pointer for {label}"));
    }
    if len > max_len {
        return Err(format!("{label} exceeds {max_len} byte limit"));
    }
    let bytes = unsafe { slice::from_raw_parts(ptr as *const u8, len) };
    if bytes.contains(&0) {
        return Err(format!("embedded NUL byte in {label}"));
    }
    std::str::from_utf8(bytes).map_err(|_| format!("invalid UTF-8 in {label}"))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_bundle_load(
    root_ptr: *const c_char,
    root_len: usize,
    sync_ctx: *mut c_void,
    lock_fn: Option<SyncHookFn>,
    unlock_fn: Option<SyncHookFn>,
    err_ctx: *mut c_void,
    err_cb: Option<NexusSprintSliceCb>,
) -> *mut NexusSprintBundle {
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<*mut NexusSprintBundle, String> {
        let root_s = checked_slice(root_ptr, root_len, "repo_root", 4096)?;
        let globals = sprint_globals();
        let modules = compile_all(Path::new(root_s), &[], &globals).map_err(|e| e.to_string())?;
        Ok(Box::into_raw(Box::new(NexusSprintBundle {
            modules,
            extra: HostExtra::with_sync(sync_ctx, lock_fn, unlock_fn),
        })))
    }));
    match outcome {
        Ok(Ok(p)) => p,
        Ok(Err(e)) => {
            if let Some(cb) = err_cb {
                unsafe { cb(err_ctx, 0, e.as_ptr() as *const c_char, e.len()) };
            }
            std::ptr::null_mut()
        }
        Err(_) => {
            if let Some(cb) = err_cb {
                let msg = b"panic in nexus_sprint_bundle_load";
                unsafe { cb(err_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
            }
            std::ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_bundle_free(bundle: *mut NexusSprintBundle) {
    if !bundle.is_null() {
        unsafe { drop(Box::from_raw(bundle)) };
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_bundle_frozen_heap_bytes(
    bundle: *const NexusSprintBundle,
) -> usize {
    if bundle.is_null() {
        return 0;
    }
    let b = unsafe { &*bundle };
    b.modules
        .values()
        .map(|m| m.frozen_heap().allocated_bytes())
        .sum()
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_reset_host(bundle: *const NexusSprintBundle) {
    if bundle.is_null() {
        return;
    }
    let b = unsafe { &*bundle };
    b.extra.reset();
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_inject_conflict(
    bundle: *const NexusSprintBundle,
    key_ptr: *const c_char,
    key_len: usize,
) {
    if bundle.is_null() {
        return;
    }
    if let Ok(k) = checked_slice(key_ptr, key_len, "conflict_key", 256)
        && !k.is_empty()
    {
        let b = unsafe { &*bundle };
        b.extra
            .lock_inner()
            .store
            .injected_conflicts
            .push_back(k.to_owned());
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_setup_git_head(
    bundle: *const NexusSprintBundle,
    stream_ptr: *const c_char,
    stream_len: usize,
    branch_ptr: *const c_char,
    branch_len: usize,
    base_ptr: *const c_char,
    base_len: usize,
    head_ptr: *const c_char,
    head_len: usize,
    path_ptr: *const c_char,
    path_len: usize,
    author_name_ptr: *const c_char,
    author_name_len: usize,
    author_mail_ptr: *const c_char,
    author_mail_len: usize,
    gate_cmd_ptr: *const c_char,
    gate_cmd_len: usize,
    gate_ok: i32,
) -> i32 {
    if bundle.is_null() {
        return 0;
    }
    let res = catch_unwind(AssertUnwindSafe(|| -> Result<(), String> {
        let b = unsafe { &*bundle };
        let stream = checked_slice(stream_ptr, stream_len, "stream", 128)?;
        let branch = checked_slice(branch_ptr, branch_len, "branch", 256)?;
        let base_sha = checked_slice(base_ptr, base_len, "base_sha", 128)?;
        let head_sha = checked_slice(head_ptr, head_len, "head_sha", 128)?;
        let path = checked_slice(path_ptr, path_len, "path", 512)?;
        let aname = checked_slice(author_name_ptr, author_name_len, "author_name", 128)?;
        let amail = checked_slice(author_mail_ptr, author_mail_len, "author_mail", 128)?;
        let gcmd = checked_slice(gate_cmd_ptr, gate_cmd_len, "gate_cmd", 256)?;

        let mut h = b.extra.lock_inner();
        let st = h.edges.streams.entry(stream.to_owned()).or_default();
        if st.base_sha.is_empty() {
            st.base_sha = base_sha.to_owned();
        }
        st.branch_heads
            .entry(branch.to_owned())
            .or_default()
            .insert(head_sha.to_owned());
        st.diffs
            .insert((base_sha.to_owned(), head_sha.to_owned()), vec![path.to_owned()]);
        st.authors.insert(
            (base_sha.to_owned(), head_sha.to_owned()),
            vec![(aname.to_owned(), amail.to_owned())],
        );
        if !gcmd.is_empty() {
            st.gates.insert(
                (head_sha.to_owned(), gcmd.to_owned()),
                (gate_ok != 0, if gate_ok != 0 { "ok".to_owned() } else { "failed".to_owned() }),
            );
        }
        Ok(())
    }));
    match res {
        Ok(Ok(())) => 1,
        _ => 0,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_set_bus_session(
    bundle: *const NexusSprintBundle,
    seat_ptr: *const c_char,
    seat_len: usize,
    sess_ptr: *const c_char,
    sess_len: usize,
) -> i32 {
    if bundle.is_null() {
        return 0;
    }
    let Ok(seat) = checked_slice(seat_ptr, seat_len, "seat", 128) else { return 0; };
    let Ok(sess) = checked_slice(sess_ptr, sess_len, "sess", 128) else { return 0; };
    let b = unsafe { &*bundle };
    let mut h = b.extra.lock_inner();
    if sess.is_empty() {
        h.bus.sessions.remove(seat);
    } else {
        h.bus.sessions.insert(seat.to_owned(), sess.to_owned());
    }
    1
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_set_stream_base(
    bundle: *const NexusSprintBundle,
    stream_ptr: *const c_char,
    stream_len: usize,
    base_ptr: *const c_char,
    base_len: usize,
) -> i32 {
    if bundle.is_null() {
        return 0;
    }
    let Ok(stream) = checked_slice(stream_ptr, stream_len, "stream", 128) else { return 0; };
    let Ok(base) = checked_slice(base_ptr, base_len, "base", 128) else { return 0; };
    let b = unsafe { &*bundle };
    let mut h = b.extra.lock_inner();
    h.edges.streams.entry(stream.to_owned()).or_default().base_sha = base.to_owned();
    1
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_call_slice(
    bundle: *const NexusSprintBundle,
    mod_ptr: *const c_char,
    mod_len: usize,
    fn_ptr: *const c_char,
    fn_len: usize,
    args_ptr: *const c_char,
    args_len: usize,
    max_ticks: u64,
    max_heap_bytes: usize,
    max_callstack_depth: usize,
    out_ctx: *mut c_void,
    out_cb: Option<NexusSprintSliceCb>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        if bundle.is_null() {
            return Err("null NexusSprintBundle".to_owned());
        }
        let b = unsafe { &*bundle };
        let mod_name = checked_slice(mod_ptr, mod_len, "module_name", 512)?;
        let fn_name = checked_slice(fn_ptr, fn_len, "fn_name", 512)?;
        let args_str = checked_slice(args_ptr, args_len, "args_json", 1024 * 1024)?;

        let fm = b
            .modules
            .get(mod_name)
            .ok_or_else(|| format!("unknown module '{mod_name}'"))?;
        let parsed: JsonValue = if args_str.trim().is_empty() {
            JsonValue::Array(Vec::new())
        } else {
            serde_json::from_str(args_str).map_err(|e| format!("invalid JSON: {e}"))?
        };
        if !json_depth_ok(&parsed, 0) {
            return Err("JSON exceeds nesting depth 64 or non-finite".to_owned());
        }
        let args = match parsed {
            JsonValue::Array(arr) => arr,
            other => vec![other],
        };
        let ticks = if max_ticks == 0 { 500_000 } else { max_ticks };
        let heap_cap = if max_heap_bytes == 0 {
            16 * 1024 * 1024
        } else {
            max_heap_bytes
        };
        let depth_cap = if max_callstack_depth == 0 {
            64
        } else {
            max_callstack_depth
        };

        Module::with_temp_heap(|m| -> Result<String, String> {
            let func = m
                .heap()
                .access_owned_frozen_value(&fm.get(fn_name).map_err(|e| e.to_string())?);
            let heap = m.heap();
            let mut fargs = Vec::with_capacity(args.len());
            for a in &args {
                fargs.push(alloc_json(heap, a));
            }
            let mut eval = Evaluator::new(&m);
            eval.extra = Some(&b.extra);
            eval.set_max_tick_count(ticks).map_err(|e| e.to_string())?;
            eval.set_max_heap_size(heap_cap).map_err(|e| e.to_string())?;
            eval.set_max_callstack_size(depth_cap).map_err(|e| e.to_string())?;
            let ret = eval.eval_function(func, &fargs, &[]).map_err(|e| e.to_string())?;
            let j = to_json(ret).map_err(|e| e.to_string())?;
            serde_json::to_string(&j).map_err(|e| e.to_string())
        })
    }));

    match outcome {
        Ok(Ok(json)) => unsafe { cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len()) },
        Ok(Err(err)) => unsafe { cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len()) },
        Err(_) => {
            let msg = b"panic in nexus_sprint_call_slice";
            unsafe { cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_sprint_eval_adhoc(
    script_ptr: *const c_char,
    script_len: usize,
    max_ticks: u64,
    max_heap_bytes: usize,
    max_callstack_depth: usize,
    out_ctx: *mut c_void,
    out_cb: Option<NexusSprintSliceCb>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        let src = checked_slice(script_ptr, script_len, "script", 256 * 1024)?;
        let ast = AstModule::parse("adhoc.star", src.to_owned(), &Dialect::Standard)
            .map_err(|e| format!("parse: {e}"))?;
        let globals = sprint_globals();
        let extra = HostExtra::default();
        Module::with_temp_heap(|m| -> Result<String, String> {
            let mut eval = Evaluator::new(&m);
            eval.extra = Some(&extra);
            eval.set_max_tick_count(max_ticks.max(1)).map_err(|e| e.to_string())?;
            eval.set_max_heap_size(max_heap_bytes.max(16 * 1024)).map_err(|e| e.to_string())?;
            eval.set_max_callstack_size(max_callstack_depth.max(4)).map_err(|e| e.to_string())?;
            let v = eval.eval_module(ast, &globals).map_err(|e| e.to_string())?;
            let j = to_json(v).map_err(|e| e.to_string())?;
            serde_json::to_string(&j).map_err(|e| e.to_string())
        })
    }));

    match outcome {
        Ok(Ok(json)) => unsafe { cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len()) },
        Ok(Err(err)) => unsafe { cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len()) },
        Err(_) => {
            let msg = b"panic in nexus_sprint_eval_adhoc";
            unsafe { cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
        }
    }
}

#[cfg(test)]
mod dos_tests {
    use super::*;

    #[test]
    fn dos_dag_deep_nesting_and_string_amplification_blocked() {
        let globals = sprint_globals();
        for (name, expr) in [
            ("dag_return", "def f():\n    x = [1, 1]\n    for _ in range(30):\n        x = [x, x]\n    return x\nf()"),
            ("deep_return", "def f():\n    x = []\n    for _ in range(500):\n        x = [x]\n    return x\nf()"),
            ("dag_str", "def f():\n    x = [1, 1]\n    for _ in range(30):\n        x = [x, x]\n    return str(x)\nf()"),
            ("str_amp", "def f():\n    s = 'A' * 100000\n    return [s] * 300\nf()"),
        ] {
            let ast = AstModule::parse("dos.star", expr.to_owned(), &Dialect::Standard).unwrap();
            let res: Result<JsonValue> = Module::with_temp_heap(|m| {
                let mut eval = Evaluator::new(&m);
                bounded(&mut eval)?;
                let v = eval.eval_module(ast, &globals).map_err(|e| anyhow!("{e}"))?;
                to_json(v)
            });
            let err = res.expect_err(&format!("{name} must be rejected"));
            let msg = format!("{err}");
            assert!(
                msg.contains("depth") || msg.contains("budget"),
                "{name}: expected depth/budget error, got: {msg}"
            );
        }
    }
}
