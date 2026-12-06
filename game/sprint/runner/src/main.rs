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
use std::cell::RefCell;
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

#[derive(ProvidesStaticType, Default)]
struct HostExtra(RefCell<HostInner>);

impl HostExtra {
    fn reset(&self) {
        *self.0.borrow_mut() = HostInner::default();
    }
}

fn to_json(v: Value<'_>) -> anyhow::Result<JsonValue> {
    let mut buf = Vec::new();
    serde_json::to_writer(&mut buf, &v)?;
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
        let h = host_of(eval)?.0.borrow();
        let val = match h.store.records.get(key) {
            Some((ver, v)) => json!({"exists": true, "version": *ver, "value": v}),
            None => json!({"exists": false, "version": 0, "value": JsonValue::Null}),
        };
        Ok(alloc_json(eval.heap(), &val))
    }

    fn store_prefix<'v>(prefix: &str, eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.0.borrow();
        let mut items = Vec::new();
        for (k, (ver, v)) in &h.store.records {
            if k.starts_with(prefix) {
                items.push(json!({"key": k, "version": *ver, "value": v}));
            }
        }
        Ok(alloc_json(eval.heap(), &JsonValue::Array(items)))
    }

    fn store_inject_conflict(key: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.0.borrow_mut().store.injected_conflicts.push_back(key.to_owned());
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

        let mut h = host_of(eval)?.0.borrow_mut();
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
        let mut h = host_of(eval)?.0.borrow_mut();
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
        let mut h = host_of(eval)?.0.borrow_mut();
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
        let mut h = host_of(eval)?.0.borrow_mut();
        h.edges.streams.entry(stream.to_owned()).or_default().force_conflict = conflict;
        Ok(true)
    }

    fn edges_head_on_branch(
        stream: &str,
        branch: &str,
        head_sha: &str,
        eval: &mut Evaluator<'_, '_, '_>,
    ) -> anyhow::Result<bool> {
        let h = host_of(eval)?.0.borrow();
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
        let h = host_of(eval)?.0.borrow();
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
        let h = host_of(eval)?.0.borrow();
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
        let h = host_of(eval)?.0.borrow();
        let (ok, output) = h.edges.streams.get(stream)
            .and_then(|s| s.gates.get(&(sha.to_owned(), cmd.to_owned())))
            .cloned()
            .unwrap_or((true, "ok".to_owned()));
        Ok(alloc_json(eval.heap(), &json!({"ok": ok, "output": output})))
    }

    fn edges_base_sha<'v>(stream: &str, eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.0.borrow();
        let sha = h.edges.streams.get(stream).map(|s| s.base_sha.clone()).unwrap_or_default();
        Ok(eval.heap().alloc_str(&sha).to_value())
    }

    fn edges_fetch_and_merge<'v>(
        stream: &str,
        expected_base: &str,
        head_sha: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> anyhow::Result<Value<'v>> {
        let mut h = host_of(eval)?.0.borrow_mut();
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
        Ok(host_of(eval)?.0.borrow().jobs.now_ms as i32)
    }

    fn jobs_set_now_ms(ms: i32, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.0.borrow_mut().jobs.now_ms = i64::from(ms);
        Ok(true)
    }

    fn jobs_reserve_claim(seat: &str, card_id: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.0.borrow_mut().jobs.reserves.insert(seat.to_owned(), card_id.to_owned());
        Ok(true)
    }

    fn jobs_reserve_release(seat: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        host_of(eval)?.0.borrow_mut().jobs.reserves.remove(seat);
        Ok(true)
    }

    fn jobs_active_reserves<'v>(eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.0.borrow();
        Ok(alloc_json(eval.heap(), &json!(h.jobs.reserves)))
    }

    fn bus_set_session(seat: &str, session: &str, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        let mut h = host_of(eval)?.0.borrow_mut();
        if session.is_empty() {
            h.bus.sessions.remove(seat);
        } else {
            h.bus.sessions.insert(seat.to_owned(), session.to_owned());
        }
        Ok(true)
    }

    fn bus_who<'v>(seat: &str, eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.0.borrow();
        let s = h.bus.sessions.get(seat).cloned().unwrap_or_default();
        Ok(eval.heap().alloc_str(&s).to_value())
    }

    fn bus_send(to_seat: &str, kind: &str, body: Value, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        let j = to_json(body)?;
        host_of(eval)?.0.borrow_mut().bus.messages.push(json!({
            "to": to_seat, "kind": kind, "body": j
        }));
        Ok(true)
    }

    fn bus_messages<'v>(eval: &mut Evaluator<'v, '_, '_>) -> anyhow::Result<Value<'v>> {
        let h = host_of(eval)?.0.borrow();
        Ok(alloc_json(eval.heap(), &JsonValue::Array(h.bus.messages.clone())))
    }

    fn trace_emit(rec: Value, eval: &mut Evaluator<'_, '_, '_>) -> anyhow::Result<bool> {
        let j = to_json(rec)?;
        host_of(eval)?.0.borrow_mut().traces.push(j);
        Ok(true)
    }
}

fn sprint_globals() -> Globals {
    GlobalsBuilder::extended_by(&[LibraryExtension::StructType, LibraryExtension::RecordType])
        .with(nexus_builtins)
        .build()
}

fn bounded(eval: &mut Evaluator<'_, '_, '_>) -> Result<()> {
    eval.set_max_tick_count(500_000)?;
    eval.set_max_heap_size(16 * 1024 * 1024)?;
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

fn main() -> Result<()> {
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
            if p95 >= 100.0 {
                bail!("A13 reload budget exceeded: p95 {:.2} ms >= 100.0 ms", p95);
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
                eval.eval_function(func, &fargs, &[]).map_err(|e| anyhow!("{e}"))?;
                Ok(())
            })?;

            let traces = extra.0.borrow().traces.clone();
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
