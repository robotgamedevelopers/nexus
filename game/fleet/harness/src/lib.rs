#![deny(warnings)]
use anyhow::{Context, Result, anyhow, bail, ensure};
use serde::{Deserialize, Serialize};
use serde_json::{Value as JsonValue, json};
use starlark::any::ProvidesStaticType;
use starlark::environment::{FrozenModule, Globals, GlobalsBuilder, Module};
use starlark::eval::{Evaluator, ReturnFileLoader};
use starlark::starlark_module;
use starlark::syntax::{AstModule, Dialect};
use starlark::values::none::NoneType;
use starlark::values::{FrozenHeapName, Value};
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::env;
use std::fs;
use std::path::Path;
use std::sync::{Arc, Mutex};
use std::time::Instant;

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
struct HistoryEntry {
    rev: u64,
    at_ms: u64,
    actor: String,
    reason: String,
    kind: String,
    name: String,
    op: String,
    before: JsonValue,
    after: JsonValue,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
struct PlayRun {
    run_id: String,
    profile: String,
    actor: String,
    state: String,
    exit_code: Option<i32>,
    started_at_ms: u64,
}

#[derive(Default)]
struct HostState {
    now_ms: u64,
    rev: u64,
    records: BTreeMap<String, BTreeMap<String, JsonValue>>,
    record_revs: BTreeMap<(String, String), u64>,
    history: Vec<HistoryEntry>,
    grants: BTreeMap<String, BTreeSet<String>>,
    commits: BTreeMap<String, Vec<JsonValue>>,
    runs: BTreeMap<String, PlayRun>,
    play_exec_counts: BTreeMap<String, u64>,
    unauth_commits: u64,
    non_admin_starts: u64,
    traces: Vec<JsonValue>,
    fault_mode: String,
}

#[derive(Clone, ProvidesStaticType, Default)]
struct HostHandle(Arc<Mutex<HostState>>);

impl std::fmt::Debug for HostHandle {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("HostHandle").finish()
    }
}

fn with_host<T>(eval: &Evaluator<'_, '_, '_>, f: impl FnOnce(&mut HostState) -> Result<T>) -> starlark::Result<T> {
    let handle = eval
        .extra
        .and_then(|e| e.downcast_ref::<HostHandle>())
        .ok_or_else(|| anyhow!("missing HostHandle in Evaluator::extra"))?;
    let mut guard = handle.0.lock().map_err(|_| anyhow!("HostState mutex poisoned"))?;
    Ok(f(&mut guard)?)
}

fn to_json_val(v: Value<'_>) -> starlark::Result<JsonValue> {
    Ok(serde_json::to_value(&v).map_err(|e| anyhow!("to json: {e}"))?)
}

#[starlark_module]
fn fleet_builtins(builder: &mut GlobalsBuilder) {
    fn host_clock_now(eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<i64> {
        with_host(eval, |st| Ok(st.now_ms as i64))
    }

    fn host_clock_set(ms: i64, eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<NoneType> {
        with_host(eval, |st| {
            ensure!(ms >= 0, "negative timestamp");
            st.now_ms = ms as u64;
            Ok(NoneType)
        })
    }

    fn host_digest(text: &str) -> starlark::Result<String> {
        Ok(blake3::hash(text.as_bytes()).to_hex().to_string())
    }

    fn host_json_encode(val: Value<'_>) -> starlark::Result<String> {
        let jv = to_json_val(val)?;
        Ok(serde_json::to_string(&jv).map_err(|e| anyhow!("json encode: {e}"))?)
    }

    fn host_json_decode<'v>(text: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let jv: JsonValue = serde_json::from_str(text).map_err(|e| anyhow!("json decode: {e}"))?;
        Ok(eval.heap().alloc(jv))
    }

    fn host_store_reset(eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<NoneType> {
        with_host(eval, |st| {
            let fault = st.fault_mode.clone();
            *st = HostState::default();
            st.now_ms = 1_796_000_000_000;
            st.fault_mode = fault;
            Ok(NoneType)
        })
    }

    fn host_fault_mode(eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<String> {
        with_host(eval, |st| Ok(st.fault_mode.clone()))
    }

    fn host_store_get<'v>(kind: &str, name: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let found = with_host(eval, |st| {
            Ok(st.records.get(kind).and_then(|m| m.get(name)).cloned())
        })?;
        Ok(match found {
            Some(v) => eval.heap().alloc(v),
            None => Value::new_none(),
        })
    }

    fn host_store_list<'v>(kind: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let items = with_host(eval, |st| {
            let mut out = Vec::new();
            if let Some(m) = st.records.get(kind) {
                for v in m.values() {
                    out.push(v.clone());
                }
            }
            Ok(JsonValue::Array(out))
        })?;
        Ok(eval.heap().alloc(items))
    }

    // Atomic multi-record transaction committing ops + history entry together!
    fn host_store_commit<'v>(
        ops: Value<'v>,
        actor: &str,
        reason: &str,
        dry_run: bool,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let ops_json = to_json_val(ops)?;
        let res = with_host(eval, |st| {
            let list = ops_json.as_array().ok_or_else(|| anyhow!("ops must be a list"))?;
            if dry_run {
                return Ok(json!({"ok": true, "dry_run": true, "rev": st.rev, "planned": list.len()}));
            }
            struct StagedOp {
                op: String,
                kind: String,
                name: String,
                after: JsonValue,
            }
            let mut staged = Vec::with_capacity(list.len());
            for op_val in list {
                let obj = op_val.as_object().ok_or_else(|| anyhow!("op must be a dict"))?;
                let op = obj.get("op").and_then(|x| x.as_str()).ok_or_else(|| anyhow!("op missing"))?;
                ensure!(op == "add" || op == "set" || op == "remove", "invalid store op {op}");
                let kind = obj.get("kind").and_then(|x| x.as_str()).ok_or_else(|| anyhow!("kind missing"))?;
                ensure!(!kind.is_empty() && !kind.contains('\0'), "invalid kind");
                let name = obj.get("name").and_then(|x| x.as_str()).ok_or_else(|| anyhow!("name missing"))?;
                ensure!(!name.is_empty() && !name.contains('\0'), "invalid name");
                let after = obj.get("after").cloned().unwrap_or(JsonValue::Null);
                staged.push(StagedOp {
                    op: op.to_owned(),
                    kind: kind.to_owned(),
                    name: name.to_owned(),
                    after,
                });
            }
            let skip_hist = st.fault_mode == "unhistoredmutation";
            for item in staged {
                let grant = format!("registry.{}.{}", item.kind, item.op);
                let granted = st.grants.get(actor).is_some_and(|g| g.contains("admin") || g.contains(&grant));
                if !granted {
                    st.unauth_commits += 1;
                }
                let before = st.records.get(&item.kind).and_then(|m| m.get(&item.name)).cloned().unwrap_or(JsonValue::Null);
                st.rev += 1;
                let rev = st.rev;
                if item.op == "remove" {
                    if let Some(m) = st.records.get_mut(&item.kind) {
                        m.remove(&item.name);
                    }
                    st.record_revs.remove(&(item.kind.clone(), item.name.clone()));
                } else {
                    st.records.entry(item.kind.clone()).or_default().insert(item.name.clone(), item.after.clone());
                    st.record_revs.insert((item.kind.clone(), item.name.clone()), rev);
                }
                if !skip_hist {
                    st.history.push(HistoryEntry {
                        rev,
                        at_ms: st.now_ms,
                        actor: actor.to_owned(),
                        reason: reason.to_owned(),
                        kind: item.kind,
                        name: item.name,
                        op: item.op,
                        before,
                        after: item.after,
                    });
                }
            }
            Ok(json!({"ok": true, "dry_run": false, "rev": st.rev, "history_count": st.history.len()}))
        })?;
        Ok(eval.heap().alloc(res))
    }

    fn host_store_history<'v>(
        kind: &str,
        name: &str,
        since_ms: i64,
        max_count: i64,
        after_rev: i64,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let out = with_host(eval, |st| {
            let mut matched: Vec<JsonValue> = Vec::new();
            for h in st.history.iter().rev() {
                if !kind.is_empty() && h.kind != kind {
                    continue;
                }
                if !name.is_empty() && h.name != name {
                    continue;
                }
                if since_ms > 0 && h.at_ms < since_ms as u64 {
                    continue;
                }
                if after_rev > 0 && (h.rev as i64) <= after_rev {
                    continue;
                }
                matched.push(serde_json::to_value(h)?);
            }
            let more = max_count > 0 && (matched.len() as i64) > max_count;
            if max_count > 0 && (matched.len() as i64) > max_count {
                matched.truncate(max_count as usize);
            }
            Ok(json!({"items": matched, "more": more, "total": st.history.len()}))
        })?;
        Ok(eval.heap().alloc(out))
    }

    fn host_grants_set(actor: &str, grants: Value<'_>, eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<NoneType> {
        let jv = to_json_val(grants)?;
        with_host(eval, |st| {
            let arr = jv.as_array().ok_or_else(|| anyhow!("grants must be list"))?;
            let set: BTreeSet<String> = arr.iter().filter_map(|x| x.as_str().map(str::to_owned)).collect();
            st.grants.insert(actor.to_owned(), set);
            Ok(NoneType)
        })
    }

    fn host_has_grant(actor: &str, grant: &str, eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<bool> {
        with_host(eval, |st| {
            Ok(st.grants.get(actor).is_some_and(|g| g.contains("admin") || g.contains(grant)))
        })
    }

    fn host_edges_seed_commits(project: &str, commits: Value<'_>, eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<NoneType> {
        let jv = to_json_val(commits)?;
        with_host(eval, |st| {
            let arr = jv.as_array().ok_or_else(|| anyhow!("commits must be list"))?;
            st.commits.insert(project.to_owned(), arr.clone());
            Ok(NoneType)
        })
    }

    fn host_edges_git_log<'v>(project: &str, _rev: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let arr = with_host(eval, |st| {
            Ok(JsonValue::Array(st.commits.get(project).cloned().unwrap_or_default()))
        })?;
        Ok(eval.heap().alloc(arr))
    }

    fn host_edges_plays_start<'v>(
        run_id: &str,
        profile: &str,
        actor: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let out = with_host(eval, |st| {
            if st.fault_mode != "duplicaterunid" {
                if let Some(existing) = st.runs.get(run_id) {
                    return Ok(serde_json::to_value(existing)?);
                }
            }
            let has_play_grant = st.grants.get(actor).is_some_and(|g| g.contains("admin") || g.contains("fleet.run"));
            if !has_play_grant {
                st.non_admin_starts += 1;
            }
            *st.play_exec_counts.entry(run_id.to_owned()).or_insert(0) += 1;
            let r = PlayRun {
                run_id: run_id.to_owned(),
                profile: profile.to_owned(),
                actor: actor.to_owned(),
                state: "active".to_owned(),
                exit_code: None,
                started_at_ms: st.now_ms,
            };
            st.runs.insert(run_id.to_owned(), r.clone());
            Ok(serde_json::to_value(&r)?)
        })?;
        Ok(eval.heap().alloc(out))
    }

    fn host_edges_plays_status<'v>(run_id: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let out = with_host(eval, |st| Ok(st.runs.get(run_id).map(|r| serde_json::to_value(r)).transpose()?))?;
        Ok(match out {
            Some(v) => eval.heap().alloc(v),
            None => Value::new_none(),
        })
    }

    fn host_edges_plays_finish<'v>(
        run_id: &str,
        state: &str,
        exit_code: Option<i32>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let out = with_host(eval, |st| {
            let r = st.runs.get_mut(run_id).ok_or_else(|| anyhow!("unknown run_id {run_id}"))?;
            r.state = state.to_owned();
            r.exit_code = exit_code;
            Ok(serde_json::to_value(&*r)?)
        })?;
        Ok(eval.heap().alloc(out))
    }

    fn host_trace_emit(event: Value<'_>, eval: &mut Evaluator<'_, '_, '_>) -> starlark::Result<NoneType> {
        let jv = to_json_val(event)?;
        with_host(eval, |st| {
            st.traces.push(jv);
            Ok(NoneType)
        })
    }
}

fn make_globals() -> Globals {
    GlobalsBuilder::standard().with(fleet_builtins).build()
}

fn load_sources(dir: &Path) -> Result<BTreeMap<String, String>> {
    let mut out = BTreeMap::new();
    for entry in fs::read_dir(dir).with_context(|| format!("reading {}", dir.display()))? {
        let entry = entry?;
        let p = entry.path();
        if p.extension().and_then(|s| s.to_str()) == Some("star") && p.is_file() {
            let name = p.file_name().unwrap().to_string_lossy().to_string();
            out.insert(name, fs::read_to_string(&p)?);
        }
    }
    ensure!(!out.is_empty(), "no .star files in {}", dir.display());
    Ok(out)
}

fn compile_module(
    name: &str,
    sources: &BTreeMap<String, String>,
    globals: &Globals,
    done: &mut HashMap<String, FrozenModule>,
    visiting: &mut HashSet<String>,
    host: &HostHandle,
) -> Result<FrozenModule> {
    if let Some(m) = done.get(name) {
        return Ok(m.clone());
    }
    ensure!(visiting.insert(name.to_owned()), "cyclic load of {name}");
    let src = sources.get(name).ok_or_else(|| anyhow!("missing module {name}"))?;
    let ast = AstModule::parse(name, src.clone(), &Dialect::Standard).map_err(|e| anyhow!("{e}"))?;
    let mut deps = Vec::new();
    for load in ast.loads() {
        deps.push((load.module_id.to_owned(), compile_module(load.module_id, sources, globals, done, visiting, host)?));
    }
    let frozen = Module::with_temp_heap(|module| -> Result<FrozenModule> {
        let loader = ReturnFileLoader {
            modules: &deps.iter().map(|(n, m)| (n.as_str(), m)).collect(),
        };
        {
            let mut eval = Evaluator::new(&module);
            eval.set_max_tick_count(200_000)?;
            eval.set_max_heap_size(8 * 1024 * 1024)?;
            eval.set_max_callstack_size(64)?;
            eval.extra = Some(host);
            eval.set_loader(&loader);
            eval.eval_module(ast, globals).map_err(|e| anyhow!("{e}"))?;
        }
        module
            .freeze_named(FrozenHeapName::User(Box::new(name.to_owned())))
            .map_err(|e| anyhow!("{e:?}"))
    })?;
    visiting.remove(name);
    done.insert(name.to_owned(), frozen.clone());
    Ok(frozen)
}

fn compile_all(dir: &Path, host: &HostHandle) -> Result<(Globals, BTreeMap<String, FrozenModule>)> {
    let sources = load_sources(dir)?;
    let globals = make_globals();
    let mut done = HashMap::new();
    let mut visiting = HashSet::new();
    for name in sources.keys() {
        compile_module(name, &sources, &globals, &mut done, &mut visiting, host)?;
    }
    Ok((globals, done.into_iter().collect()))
}

fn call_star(module: &FrozenModule, func_name: &str, args: &[JsonValue], host: &HostHandle) -> Result<JsonValue> {
    Module::with_temp_heap(|heap_mod| {
        let fn_val = heap_mod.heap().access_owned_frozen_value(&module.get(func_name)?);
        let allocs: Vec<Value<'_>> = args.iter().map(|a| heap_mod.heap().alloc(a.clone())).collect();
        let mut eval = Evaluator::new(&heap_mod);
        eval.set_max_tick_count(200_000)?;
        eval.set_max_heap_size(8 * 1024 * 1024)?;
        eval.set_max_callstack_size(64)?;
        eval.extra = Some(host);
        let ans = eval.eval_function(fn_val, &allocs, &[]).map_err(|e| anyhow!("{e}"))?;
        Ok(serde_json::to_value(&ans)?)
    })
}

fn run_tests(dir: &Path) -> Result<()> {
    let start = Instant::now();
    let host = HostHandle::default();
    host.0.lock().unwrap().now_ms = 1_796_000_000_000;
    let (_globals, modules) = compile_all(dir, &host)?;
    let load_ms = start.elapsed().as_secs_f64() * 1000.0;
    let mut total_tests = 0usize;
    for (name, module) in &modules {
        for sym in module.names() {
            let s = sym.as_str();
            if s.starts_with("test_") {
                let res = call_star(module, s, &[], &host).with_context(|| format!("{name}::{s}"))?;
                total_tests += 1;
                println!("PASS {name}::{s} -> {res}");
            }
        }
    }
    let total_ms = start.elapsed().as_secs_f64() * 1000.0;
    ensure!(total_tests > 0, "expected at least one test_*() function across .star files");
    println!("nexus-game-fleet: {total_tests} Starlark test suites passed (load={load_ms:.2}ms total={total_ms:.2}ms)");
    Ok(())
}

fn run_bench(dir: &Path) -> Result<()> {
    let mut max_ms = 0.0f64;
    let mut sum_ms = 0.0f64;
    let iters = 10usize;
    for _ in 0..iters {
        let host = HostHandle::default();
        host.0.lock().unwrap().now_ms = 1_796_000_000_000;
        let t0 = Instant::now();
        let (_g, modules) = compile_all(dir, &host)?;
        for (name, module) in &modules {
            for sym in module.names() {
                let s = sym.as_str();
                if s.starts_with("test_") {
                    call_star(module, s, &[], &host).with_context(|| format!("{name}::{s}"))?;
                }
            }
        }
        let dt = t0.elapsed().as_secs_f64() * 1000.0;
        if dt > max_ms {
            max_ms = dt;
        }
        sum_ms += dt;
    }
    let avg = sum_ms / (iters as f64);
    println!("nexus-game-fleet bench: avg={avg:.2}ms max={max_ms:.2}ms (budget < 100ms)");
    ensure!(max_ms < 100.0, "Starlark reload+self-test exceeded 100 ms budget ({max_ms:.2}ms)");
    Ok(())
}

struct Lcg(u64);
impl Lcg {
    fn next_u32(&mut self) -> u32 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (self.0 >> 32) as u32
    }
    fn below(&mut self, n: u32) -> u32 {
        self.next_u32() % n
    }
}

fn run_walk(dir: &Path, seed: u64, steps: usize, out_path: &Path, faulty: &str) -> Result<()> {
    const VALID_FAULTS: &[&str] = &[
        "",
        "unauthwrite",
        "unhistoredmutation",
        "duplicaterunid",
        "unapprovedapply",
        "overdueignored",
        "nonadminplay",
    ];
    ensure!(VALID_FAULTS.contains(&faulty), "unknown --faulty-{faulty}");

    let host = HostHandle::default();
    {
        let mut st = host.0.lock().unwrap();
        // 2026-12-06T12:00:00Z (before rented return_by 2026-12-07T00:00:00Z)
        st.now_ms = 1_796_558_400_000;
        st.fault_mode = faulty.to_owned();
    }
    let (_g, modules) = compile_all(dir, &host)?;
    let records_mod = modules.get("records.star").context("records.star missing")?;
    let orch_mod = modules.get("orchestrator.star").context("orchestrator.star missing")?;
    let guards_mod = modules.get("guards.star").context("guards.star missing")?;

    call_star(records_mod, "walk_init_grants", &[], &host)?;

    let mut rng = Lcg(seed);
    let mut trace_lines: Vec<String> = Vec::new();
    let mut approved_targets = json!({});
    let mut guard_toggle = true;
    let mut unapproved_applies = 0u64;

    let read_live_targets = || -> Result<JsonValue> {
        call_star(orch_mod, "walk_current_targets", &[], &host)
    };
    let read_guard_passed = || -> Result<bool> {
        let chk = call_star(orch_mod, "api_read_verb", &[json!("check"), json!({"project": "proj", "rev": "HEAD"})], &host)?;
        Ok(chk["commit_guard"]["passed"].as_bool().unwrap_or(false))
    };
    let read_run_state = || -> Result<String> {
        let rs = call_star(orch_mod, "api_status", &[json!("r1")], &host)?;
        if rs["ok"].as_bool() == Some(true) {
            Ok(rs["run"]["state"].as_str().unwrap_or("idle").to_owned())
        } else {
            Ok("idle".to_owned())
        }
    };
    let read_overdue_pair = || -> Result<(bool, bool)> {
        let now_overdue = {
            let st = host.0.lock().unwrap();
            let has_rented = st.records.get("rented").and_then(|m| m.get("m1")).is_some();
            // return_by of "m1" is 2026-12-07T00:00:00Z = 1_796_601_600_000 ms
            has_rented && st.now_ms > 1_796_601_600_000
        };
        let rep = call_star(orch_mod, "api_read_verb", &[json!("rented")], &host)?;
        let alerts_nonempty = rep["overdue_alerts"].as_array().is_some_and(|a| !a.is_empty());
        Ok((now_overdue, alerts_nonempty))
    };

    let emit_obs = |op: &str, actor: &str, kind: &str, run: &str, gf: bool,
                    approved_map: &JsonValue, unapp: u64, lines: &mut Vec<String>| -> Result<()> {
        let live_targets = read_live_targets()?;
        let app = *approved_map == live_targets;
        let gok = read_guard_passed()?;
        let rst = read_run_state()?;
        let (ov, ov_rep) = read_overdue_pair()?;
        let st = host.0.lock().unwrap();
        let mrev = st.record_revs.get(&("machine".to_owned(), "m1".to_owned())).copied().unwrap_or(0);
        let rrev = st.record_revs.get(&("rented".to_owned(), "m1".to_owned())).copied().unwrap_or(0);
        let uaw = st.unauth_commits.min(2);
        let rexc = st.play_exec_counts.get("r1").copied().unwrap_or(0).min(2);
        let nap = st.non_admin_starts.min(2);
        lines.push(format!(
            "[op |-> \"{op}\", observed |-> TRUE, actor |-> \"{actor}\", kind |-> \"{kind}\", run |-> \"{run}\", guard_flag |-> {}, \
             obs_rev |-> {}, obs_hist |-> {}, obs_mach |-> {mrev}, obs_rent |-> {rrev}, obs_app |-> {}, obs_guard |-> {}, \
             obs_unauth |-> {uaw}, obs_exec |-> {rexc}, obs_run |-> \"{rst}\", obs_unapp |-> {}, obs_nap |-> {nap}, \
             obs_ov |-> {}, obs_ovrep |-> {}]",
            if gf { "TRUE" } else { "FALSE" },
            st.rev, st.history.len(),
            if app { "TRUE" } else { "FALSE" },
            if gok { "TRUE" } else { "FALSE" },
            unapp.min(2),
            if ov { "TRUE" } else { "FALSE" },
            if ov_rep { "TRUE" } else { "FALSE" },
        ));
        Ok(())
    };

    emit_obs("init", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;

    let mut note_seq = 1u64;
    let mut fault_fired = false;

    for step in 0..steps {
        // Deterministic fault triggers for each of the 6 GameFleet invariants
        if !faulty.is_empty() && !fault_fired && step >= 4 {
            if faulty == "unauthwrite" || faulty == "unhistoredmutation" {
                let f_actor = if faulty == "unauthwrite" { "ai_plain" } else { "admin" };
                let has_m1 = host.0.lock().unwrap().records.get("machine").and_then(|m| m.get("m1")).is_some();
                let f_op = if has_m1 { "set" } else { "add" };
                let res = call_star(records_mod, "api_write", &[
                    json!({"actor": f_actor, "kind": "machine", "op": f_op, "name": "m1", "reason": "fault test",
                           "fields": {"user": "glenn", "address": "10.0.99.99"}})
                ], &host)?;
                ensure!(res["ok"].as_bool() == Some(true), "expected fault {faulty} write to succeed");
                emit_obs("write", f_actor, "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                fault_fired = true;
                continue;
            } else if faulty == "duplicaterunid" {
                let has_m1 = host.0.lock().unwrap().records.get("machine").and_then(|m| m.get("m1")).is_some();
                if !has_m1 {
                    let wr = call_star(records_mod, "api_write", &[
                        json!({"actor": "admin", "kind": "machine", "op": "add", "name": "m1", "reason": "dup setup",
                               "fields": {"user": "glenn", "address": "10.0.1.1"}})
                    ], &host)?;
                    ensure!(wr["ok"].as_bool() == Some(true), "dup setup write failed");
                    emit_obs("write", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                let live = read_live_targets()?;
                if approved_targets != live {
                    approved_targets = live;
                    emit_obs("approve", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                if !read_guard_passed()? {
                    guard_toggle = true;
                    let _ = call_star(guards_mod, "walk_seed_guard", &[json!("proj"), json!([])], &host)?;
                    emit_obs("toggle_guard", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                if read_run_state()? == "idle" {
                    let r1 = call_star(orch_mod, "api_apply", &[json!({
                        "actor": "admin", "profile": "up", "run_id": "r1",
                        "approved_targets": approved_targets, "project": "proj", "rev": "HEAD", "dry_run": false
                    })], &host)?;
                    ensure!(r1["ok"].as_bool() == Some(true), "dup first apply failed");
                    emit_obs("apply", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                let r2 = call_star(orch_mod, "api_apply", &[json!({
                    "actor": "admin", "profile": "up", "run_id": "r1",
                    "approved_targets": approved_targets, "project": "proj", "rev": "HEAD", "dry_run": false
                })], &host)?;
                ensure!(r2["ok"].as_bool() == Some(true) && r2["reused"].as_bool() == Some(false), "expected dup apply");
                emit_obs("apply", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                fault_fired = true;
                continue;
            } else if faulty == "unapprovedapply" {
                let has_m1 = host.0.lock().unwrap().records.get("machine").and_then(|m| m.get("m1")).is_some();
                let f_op = if has_m1 { "set" } else { "add" };
                let wr = call_star(records_mod, "api_write", &[
                    json!({"actor": "admin", "kind": "machine", "op": f_op, "name": "m1", "reason": "unapp setup",
                           "fields": {"user": "glenn", "address": "10.0.88.88"}})
                ], &host)?;
                ensure!(wr["ok"].as_bool() == Some(true), "unapp setup write failed");
                emit_obs("write", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                if read_run_state()? == "idle" {
                    let res = call_star(orch_mod, "api_apply", &[json!({
                        "actor": "admin", "profile": "up", "run_id": "r1",
                        "approved_targets": {"m1": "0".repeat(64)}, "project": "proj", "rev": "HEAD", "dry_run": false
                    })], &host)?;
                    ensure!(res["ok"].as_bool() == Some(true), "expected fault unapprovedapply to succeed");
                    unapproved_applies += 1;
                    emit_obs("apply", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                    fault_fired = true;
                    continue;
                }
            } else if faulty == "nonadminplay" {
                let has_m1 = host.0.lock().unwrap().records.get("machine").and_then(|m| m.get("m1")).is_some();
                if !has_m1 {
                    let wr = call_star(records_mod, "api_write", &[
                        json!({"actor": "admin", "kind": "machine", "op": "add", "name": "m1", "reason": "nap setup",
                               "fields": {"user": "glenn", "address": "10.0.77.77"}})
                    ], &host)?;
                    ensure!(wr["ok"].as_bool() == Some(true), "nap setup write failed");
                    emit_obs("write", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                let live = read_live_targets()?;
                if approved_targets != live {
                    approved_targets = live;
                    emit_obs("approve", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                if !read_guard_passed()? {
                    guard_toggle = true;
                    let _ = call_star(guards_mod, "walk_seed_guard", &[json!("proj"), json!([])], &host)?;
                    emit_obs("toggle_guard", "admin", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                if read_run_state()? == "idle" {
                    let res = call_star(orch_mod, "api_apply", &[json!({
                        "actor": "ai_plain", "profile": "up", "run_id": "r1",
                        "approved_targets": approved_targets, "project": "proj", "rev": "HEAD", "dry_run": false
                    })], &host)?;
                    ensure!(res["ok"].as_bool() == Some(true), "expected fault nonadminplay to succeed");
                    emit_obs("apply", "ai_plain", "machine", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                    fault_fired = true;
                    continue;
                }
            } else if faulty == "overdueignored" {
                let has_rented = host.0.lock().unwrap().records.get("rented").and_then(|m| m.get("m1")).is_some();
                if !has_rented {
                    let wr = call_star(records_mod, "api_write", &[
                        json!({"actor": "admin", "kind": "rented", "op": "add", "name": "m1", "reason": "ov setup",
                               "fields": {"provider": "latitude", "purpose": "work-ov", "rented_by": "emma",
                                          "rented_at": "2026-12-06T00:00:00Z", "return_by": "2026-12-07T00:00:00Z"}})
                    ], &host)?;
                    ensure!(wr["ok"].as_bool() == Some(true), "ov setup write failed");
                    emit_obs("write", "admin", "rented", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
                let currently_ov = read_overdue_pair()?.0;
                if !currently_ov {
                    host.0.lock().unwrap().now_ms = 1_796_605_200_000;
                    emit_obs("set_overdue", "admin", "rented", "r1", true, &approved_targets, unapproved_applies, &mut trace_lines)?;
                    fault_fired = true;
                    continue;
                }
            }
        }

        if fault_fired {
            emit_obs("stutter", "admin", "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            continue;
        }

        let pick = rng.below(7);
        let cur_rev = host.0.lock().unwrap().rev;
        if pick == 0 && cur_rev < 200 {
            let actors = ["admin", "ai_grant", "ai_plain"];
            let actor = actors[rng.below(3) as usize];
            let kind = if rng.below(2) == 0 { "machine" } else { "rented" };
            note_seq += 1;
            let exists = host.0.lock().unwrap().records.get(kind).and_then(|m| m.get("m1")).is_some();
            let op = if exists { "set" } else { "add" };
            let fields = if kind == "machine" {
                json!({"user": "glenn", "address": format!("10.0.{}.{}", (note_seq / 200) % 250, (note_seq % 200) + 1)})
            } else {
                json!({"provider": "latitude", "purpose": format!("work-{note_seq}"), "rented_by": "emma",
                       "rented_at": "2026-12-06T00:00:00Z", "return_by": "2026-12-07T00:00:00Z"})
            };
            let res = call_star(records_mod, "api_write", &[
                json!({"actor": actor, "kind": kind, "op": op, "name": "m1", "reason": format!("step-{step}"), "fields": fields})
            ], &host)?;
            if res["ok"].as_bool() == Some(true) {
                emit_obs("write", actor, kind, "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            } else {
                emit_obs("refuse_write", actor, kind, "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            }
            continue;
        } else if pick == 1 {
            let live = read_live_targets()?;
            if approved_targets != live {
                approved_targets = live;
                emit_obs("approve", "admin", "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
                continue;
            }
        } else if pick == 2 {
            guard_toggle = !guard_toggle;
            let commits = if guard_toggle {
                json!([])
            } else {
                json!([{"sha": "deadbeef1234", "author_mail": "glenn@mas-bandwidth.com", "committer_mail": "glenn@mas-bandwidth.com", "body": "Co-Authored-By: Claude"}])
            };
            let _ = call_star(guards_mod, "walk_seed_guard", &[json!("proj"), commits], &host)?;
            emit_obs("toggle_guard", "admin", "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            continue;
        } else if pick == 3 {
            let actors = ["admin", "ai_plain"];
            let actor = actors[rng.below(2) as usize];
            let live = read_live_targets()?;
            let app_now = approved_targets == live;
            let guard_now = read_guard_passed()?;
            let prev_exec = host.0.lock().unwrap().play_exec_counts.get("r1").copied().unwrap_or(0);
            let target_map = if app_now {
                approved_targets.clone()
            } else {
                json!({"m1": "0".repeat(64)})
            };
            let res = call_star(orch_mod, "api_apply", &[json!({
                "actor": actor, "profile": "up", "run_id": "r1",
                "approved_targets": target_map, "project": "proj", "rev": "HEAD", "dry_run": false
            })], &host)?;
            if res["ok"].as_bool() == Some(true) {
                let new_exec = host.0.lock().unwrap().play_exec_counts.get("r1").copied().unwrap_or(0);
                let re_run = res["reused"].as_bool() == Some(true) && new_exec == prev_exec;
                if !re_run {
                    if !(app_now && guard_now) {
                        unapproved_applies += 1;
                    }
                    emit_obs("apply", actor, "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
                } else {
                    emit_obs("retry", actor, "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
                }
            } else {
                emit_obs("refuse_apply", actor, "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            }
            continue;
        } else if pick == 4 && read_run_state()? == "active" {
            let cancel = rng.below(2) == 0;
            let op_name = if cancel { "cancel" } else { "finish" };
            let res = if cancel {
                call_star(orch_mod, "api_cancel", &[json!({"actor": "admin", "run_id": "r1"})], &host)?
            } else {
                call_star(orch_mod, "api_finish", &[json!({"run_id": "r1", "exit_code": 0})], &host)?
            };
            ensure!(res["ok"].as_bool() == Some(true), "expected {op_name} on active run to succeed");
            emit_obs(op_name, "admin", "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            continue;
        } else if pick == 5 {
            let has_rented = host.0.lock().unwrap().records.get("rented").and_then(|m| m.get("m1")).is_some();
            if has_rented || cur_rev < 200 {
            if !has_rented && host.0.lock().unwrap().rev < 200 {
                let wr = call_star(records_mod, "api_write", &[
                    json!({"actor": "admin", "kind": "rented", "op": "add", "name": "m1", "reason": format!("ov-init-{step}"),
                           "fields": {"provider": "latitude", "purpose": "work-ov", "rented_by": "emma",
                                      "rented_at": "2026-12-06T00:00:00Z", "return_by": "2026-12-07T00:00:00Z"}})
                ], &host)?;
                ensure!(wr["ok"].as_bool() == Some(true), "rented init write failed");
                emit_obs("write", "admin", "rented", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            }
            let currently_ov = read_overdue_pair()?.0;
            host.0.lock().unwrap().now_ms = if currently_ov { 1_796_558_400_000 } else { 1_796_605_200_000 };
            let now_ov = read_overdue_pair()?.0;
            emit_obs(if now_ov { "set_overdue" } else { "clear_overdue" }, "admin", "rented", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
            continue;
            }
        }

        emit_obs("stutter", "admin", "machine", "r1", guard_toggle, &approved_targets, unapproved_applies, &mut trace_lines)?;
    }

    let mut content = String::from("---- MODULE GameFleetTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n");
    for (i, line) in trace_lines.iter().enumerate() {
        content.push_str("  ");
        content.push_str(line);
        if i + 1 < trace_lines.len() {
            content.push(',');
        }
        content.push('\n');
    }
    content.push_str(">>\n====\n");
    fs::write(out_path, content)?;
    println!("records {}", trace_lines.len().saturating_sub(1));
    Ok(())
}
pub fn run_cli() -> Result<()> {
    let args: Vec<String> = env::args().collect();
    if args.len() < 3 {
        bail!("usage: nexus-game-fleet <test|bench|walk> <starlark_dir> [...]");
    }
    match args[1].as_str() {
        "test" => run_tests(Path::new(&args[2])),
        "bench" => run_bench(Path::new(&args[2])),
        "walk" => {
            ensure!(args.len() >= 6, "walk requires STARLARK_DIR SEED STEPS OUT.tla [--faulty-KIND]");
            let seed: u64 = args[3].parse()?;
            let steps: usize = args[4].parse()?;
            let out = Path::new(&args[5]);
            let faulty = args.get(6).and_then(|s| s.strip_prefix("--faulty-")).unwrap_or("");
            run_walk(Path::new(&args[2]), seed, steps, out, faulty)
        }
        other => bail!("unknown command {other}"),
    }
}


// ---------------------------------------------------------------------------
// C FFI Bridge for C++ Host Drivers, Fuzzers, and Hot-Path Benchmarks
// ---------------------------------------------------------------------------

use std::ffi::{c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::slice;

pub struct NexusFleetBundle {
    modules: BTreeMap<String, FrozenModule>,
    host: HostHandle,
}

pub type NexusFleetSliceCb =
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
pub unsafe extern "C" fn nexus_fleet_bundle_load(
    dir_ptr: *const c_char,
    dir_len: usize,
    err_ctx: *mut c_void,
    err_cb: Option<NexusFleetSliceCb>,
) -> *mut NexusFleetBundle {
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<*mut NexusFleetBundle, String> {
        let dir_s = checked_slice(dir_ptr, dir_len, "starlark_dir", 4096)?;
        let host = HostHandle::default();
        host.0.lock().unwrap().now_ms = 1_796_000_000_000;
        let (_g, modules) = compile_all(Path::new(dir_s), &host).map_err(|e| e.to_string())?;
        Ok(Box::into_raw(Box::new(NexusFleetBundle { modules, host })))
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
                let msg = b"panic in nexus_fleet_bundle_load";
                unsafe { cb(err_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
            }
            std::ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_fleet_bundle_free(bundle: *mut NexusFleetBundle) {
    if !bundle.is_null() {
        unsafe { drop(Box::from_raw(bundle)) };
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_fleet_bundle_frozen_heap_bytes(
    bundle: *const NexusFleetBundle,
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
pub unsafe extern "C" fn nexus_fleet_reset_host(bundle: *const NexusFleetBundle) {
    if bundle.is_null() {
        return;
    }
    let b = unsafe { &*bundle };
    if let Ok(mut st) = b.host.0.lock() {
        *st = HostState::default();
        st.now_ms = 1_796_000_000_000;
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_fleet_host_rev(bundle: *const NexusFleetBundle) -> u64 {
    if bundle.is_null() {
        return 0;
    }
    let b = unsafe { &*bundle };
    b.host.0.lock().map(|st| st.rev).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_fleet_call_slice(
    bundle: *const NexusFleetBundle,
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
    out_cb: Option<NexusFleetSliceCb>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        if bundle.is_null() {
            return Err("null NexusFleetBundle".to_owned());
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
        let ticks = if max_ticks == 0 { 200_000 } else { max_ticks };
        let heap_cap = if max_heap_bytes == 0 {
            8 * 1024 * 1024
        } else {
            max_heap_bytes
        };
        let depth_cap = if max_callstack_depth == 0 {
            64
        } else {
            max_callstack_depth
        };

        Module::with_temp_heap(|heap_mod| -> Result<String, String> {
            let fn_val = heap_mod
                .heap()
                .access_owned_frozen_value(&fm.get(fn_name).map_err(|e| e.to_string())?);
            let allocs: Vec<Value<'_>> = args.iter().map(|a| heap_mod.heap().alloc(a.clone())).collect();
            let mut eval = Evaluator::new(&heap_mod);
            eval.set_max_tick_count(ticks).map_err(|e| e.to_string())?;
            eval.set_max_heap_size(heap_cap).map_err(|e| e.to_string())?;
            eval.set_max_callstack_size(depth_cap).map_err(|e| e.to_string())?;
            eval.extra = Some(&b.host);
            let ans = eval.eval_function(fn_val, &allocs, &[]).map_err(|e| e.to_string())?;
            serde_json::to_string(&ans).map_err(|e| e.to_string())
        })
    }));

    match outcome {
        Ok(Ok(json)) => unsafe { cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len()) },
        Ok(Err(err)) => unsafe { cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len()) },
        Err(_) => {
            let msg = b"panic in nexus_fleet_call_slice";
            unsafe { cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_fleet_eval_adhoc(
    script_ptr: *const c_char,
    script_len: usize,
    max_ticks: u64,
    max_heap_bytes: usize,
    max_callstack_depth: usize,
    out_ctx: *mut c_void,
    out_cb: Option<NexusFleetSliceCb>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        let src = checked_slice(script_ptr, script_len, "script", 256 * 1024)?;
        let ast = AstModule::parse("adhoc.star", src.to_owned(), &Dialect::Standard)
            .map_err(|e| format!("parse: {e}"))?;
        let globals = make_globals();
        let host = HostHandle::default();
        Module::with_temp_heap(|m| -> Result<String, String> {
            let mut eval = Evaluator::new(&m);
            eval.set_max_tick_count(max_ticks.max(1)).map_err(|e| e.to_string())?;
            eval.set_max_heap_size(max_heap_bytes.max(16 * 1024)).map_err(|e| e.to_string())?;
            eval.set_max_callstack_size(max_callstack_depth.max(4)).map_err(|e| e.to_string())?;
            eval.extra = Some(&host);
            let v = eval.eval_module(ast, &globals).map_err(|e| e.to_string())?;
            serde_json::to_string(&v).map_err(|e| e.to_string())
        })
    }));

    match outcome {
        Ok(Ok(json)) => unsafe { cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len()) },
        Ok(Err(err)) => unsafe { cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len()) },
        Err(_) => {
            let msg = b"panic in nexus_fleet_eval_adhoc";
            unsafe { cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
        }
    }
}
