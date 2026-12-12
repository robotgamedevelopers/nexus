//! Bounded Starlark host runner & C FFI bridge for Game Layers S2 (policy) and S4 (small tools).
#![deny(warnings)]

use anyhow::{Context, Result, anyhow, bail, ensure};
use serde_json::Value as JsonValue;
use starlark::environment::{FrozenModule, Globals, GlobalsBuilder, LibraryExtension, Module};
use starlark::starlark_module;
use starlark::eval::{Evaluator, ReturnFileLoader};
use starlark::syntax::{AstModule, Dialect};
use starlark::values::dict::AllocDict;
use starlark::values::list::AllocList;
use starlark::values::{FrozenHeapName, Heap, Value as StarValue};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::env;
use std::ffi::{c_char, c_void};
use std::fs;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::Path;
use std::slice;
use std::str;
use std::time::Instant;

#[derive(Clone, Copy)]
pub struct HostEvalLimits {
    pub max_ticks: u64,
    pub max_heap_bytes: usize,
    pub max_callstack_depth: usize,
}

impl Default for HostEvalLimits {
    fn default() -> Self {
        Self {
            max_ticks: 1_500_000,
            max_heap_bytes: 16 * 1024 * 1024,
            max_callstack_depth: 64,
        }
    }
}


const MAX_VALUE_DEPTH: usize = 64;
const MAX_VALUE_NODES: usize = 65_536;
const MAX_VALUE_BYTES: usize = 16 * 1024 * 1024;

fn check_value_budget<'v>(
    root: StarValue<'v>,
    heap: Option<starlark::values::Heap<'v>>,
    ctx: &str,
) -> anyhow::Result<()> {
    let mut stack: Vec<(StarValue<'v>, usize)> = vec![(root, 0)];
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
    fn str<'v>(#[starlark(require = pos)] a: StarValue<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        if let Some(s) = a.unpack_str() {
            return Ok(s.to_owned());
        }
        check_value_budget(a, Some(eval.heap()), "str").map_err(starlark::Error::new_other)?;
        Ok(a.to_str())
    }

    fn repr<'v>(#[starlark(require = pos)] a: StarValue<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        check_value_budget(a, Some(eval.heap()), "repr").map_err(starlark::Error::new_other)?;
        Ok(a.to_repr())
    }
}

#[starlark_module]
fn register_safe_json(globals: &mut GlobalsBuilder) {
    fn encode<'v>(x: StarValue<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        check_value_budget(x, Some(eval.heap()), "json.encode").map_err(starlark::Error::new_other)?;
        let mut buf = Vec::new();
        serde_json::to_writer(LimitedWriter(&mut buf), &x)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.encode: {e}")))?;
        String::from_utf8(buf)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.encode utf8: {e}")))
    }

    fn decode<'v>(x: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<StarValue<'v>> {
        if x.len() > MAX_VALUE_BYTES {
            return Err(starlark::Error::new_other(anyhow::anyhow!(
                "json.decode: input exceeds maximum byte budget ({MAX_VALUE_BYTES})"
            )));
        }
        let jv: JsonValue = serde_json::from_str(x)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json.decode: {e}")))?;
        json_to_star(&jv, eval.heap(), 0).map_err(starlark::Error::new_other)
    }
}

fn starlark_globals() -> Globals {
    GlobalsBuilder::extended_by(&[
        LibraryExtension::StructType,
        LibraryExtension::Print,
    ])
    .with(register_safe_str_repr)
    .with(|b| b.namespace("json", register_safe_json))
    .build()
}

fn apply_limits(eval: &mut Evaluator, lim: HostEvalLimits) -> Result<()> {
    eval.set_max_tick_count(lim.max_ticks.max(1))?;
    eval.set_max_heap_size(lim.max_heap_bytes.max(16 * 1024))?;
    eval.set_max_callstack_size(lim.max_callstack_depth.max(4))?;
    Ok(())
}

fn bounded(eval: &mut Evaluator) -> Result<()> {
    apply_limits(eval, HostEvalLimits::default())
}

fn json_to_star<'v>(v: &JsonValue, heap: Heap<'v>, depth: usize) -> Result<StarValue<'v>> {
    ensure!(depth <= 64, "JSON nesting depth exceeds 64");
    Ok(match v {
        JsonValue::Null => StarValue::new_none(),
        JsonValue::Bool(b) => StarValue::new_bool(*b),
        JsonValue::Number(n) => {
            if let Some(i) = n.as_i64() {
                if let Ok(i32v) = i32::try_from(i) {
                    heap.alloc(i32v)
                } else {
                    heap.alloc(i as f64)
                }
            } else {
                let fv = n.as_f64().unwrap_or(0.0);
                ensure!(fv.is_finite(), "non-finite JSON number");
                heap.alloc(fv)
            }
        }
        JsonValue::String(s) => heap.alloc(s.as_str()),
        JsonValue::Array(items) => {
            let mut vec = Vec::with_capacity(items.len());
            for item in items {
                vec.push(json_to_star(item, heap, depth + 1)?);
            }
            heap.alloc(AllocList(vec))
        }
        JsonValue::Object(map) => {
            let mut pairs = Vec::with_capacity(map.len());
            for (k, val) in map {
                pairs.push((heap.alloc(k.as_str()), json_to_star(val, heap, depth + 1)?));
            }
            heap.alloc(AllocDict(pairs))
        }
    })
}

fn collect_star_files(root: &Path, sub: &str, out: &mut BTreeMap<String, String>) -> Result<()> {
    let dir = root.join(sub);
    if !dir.is_dir() {
        return Ok(());
    }
    let canon_root = root.canonicalize()?;
    for entry in fs::read_dir(&dir).with_context(|| format!("reading {}", dir.display()))? {
        let entry = entry?;
        let p = entry.path();
        let name = entry.file_name().to_string_lossy().into_owned();
        if name.starts_with('.') {
            continue;
        }
        if entry.file_type()?.is_dir() {
            collect_star_files(root, &format!("{sub}/{name}"), out)?;
        } else if entry.file_type()?.is_file() && name.ends_with(".star") {
            let canon = p.canonicalize()?;
            ensure!(canon.starts_with(&canon_root), "star path escapes game root");
            let rel = format!("{sub}/{name}");
            let src = fs::read_to_string(&canon).with_context(|| format!("reading {rel}"))?;
            out.insert(rel, src);
        }
    }
    Ok(())
}

fn compile_module(
    name: &str,
    sources: &BTreeMap<String, String>,
    globals: &Globals,
    done: &mut HashMap<String, FrozenModule>,
    visiting: &mut HashSet<String>,
) -> Result<FrozenModule> {
    if let Some(m) = done.get(name) {
        return Ok(m.clone());
    }
    ensure!(
        name.ends_with(".star")
            && name.split('/').all(|p| !p.is_empty() && p != "." && p != ".."),
        "invalid module name: {name}"
    );
    ensure!(visiting.insert(name.to_owned()), "cyclic load of {name}");
    let src = sources
        .get(name)
        .ok_or_else(|| anyhow!("missing Starlark module '{name}'"))?;
    let ast = AstModule::parse(name, src.clone(), &Dialect::Standard)
        .map_err(|e| anyhow!("parse {name}: {e}"))?;
    let mut imports = Vec::new();
    for load in ast.loads() {
        imports.push((
            load.module_id.to_owned(),
            compile_module(load.module_id, sources, globals, done, visiting)?,
        ));
    }
    let frozen = Module::with_temp_heap(|module| -> Result<_> {
        let map: HashMap<&str, &FrozenModule> =
            imports.iter().map(|(k, v)| (k.as_str(), v)).collect();
        let loader = ReturnFileLoader { modules: &map };
        {
            let mut eval = Evaluator::new(&module);
            bounded(&mut eval)?;
            eval.set_loader(&loader);
            eval.eval_module(ast, globals)
                .map_err(|e| anyhow!("eval {name}: {e}"))?;
        }
        module
            .freeze_named(FrozenHeapName::User(Box::new(name.to_owned())))
            .map_err(|e| anyhow!("freeze {name}: {e:?}"))
    })?;
    visiting.remove(name);
    done.insert(name.to_owned(), frozen.clone());
    Ok(frozen)
}

pub fn load_all(root: &Path) -> Result<BTreeMap<String, FrozenModule>> {
    ensure!(root.is_dir(), "game root directory does not exist: {}", root.display());
    let mut sources = BTreeMap::new();
    collect_star_files(root, "policy", &mut sources)?;
    collect_star_files(root, "tools", &mut sources)?;
    ensure!(!sources.is_empty(), "no .star modules found under {}", root.display());
    let globals = starlark_globals();
    let mut done = HashMap::new();
    let mut visiting = HashSet::new();
    let keys: Vec<String> = sources.keys().cloned().collect();
    for name in keys {
        compile_module(&name, &sources, &globals, &mut done, &mut visiting)?;
    }
    Ok(done.into_iter().collect())
}

fn call_json_str_with_limits(
    module: &FrozenModule,
    fn_name: &str,
    args: &[JsonValue],
    lim: HostEvalLimits,
) -> Result<String> {
    Module::with_temp_heap(|tmp| {
        let owned = tmp
            .heap()
            .access_owned_frozen_value(&module.get(fn_name).map_err(|e| anyhow!("{fn_name}: {e}"))?);
        let heap = tmp.heap();
        let mut star_args = Vec::with_capacity(args.len());
        for a in args {
            star_args.push(json_to_star(a, heap, 0)?);
        }
        let mut eval = Evaluator::new(&tmp);
        apply_limits(&mut eval, lim)?;
        let ret = eval
            .eval_function(owned, &star_args, &[])
            .map_err(|e| anyhow!("{fn_name}: {e}"))?;
        check_value_budget(ret, Some(heap), "game runner answer")?;
        let mut buf = Vec::new();
        serde_json::to_writer(LimitedWriter(&mut buf), &ret)?;
        Ok(String::from_utf8(buf)?)
    })
}

fn call_json(module: &FrozenModule, fn_name: &str, args: &[JsonValue]) -> Result<JsonValue> {
    let text = call_json_str_with_limits(module, fn_name, args, HostEvalLimits::default())?;
    Ok(serde_json::from_str(&text)?)
}

fn cmd_test(root: &Path, max_ms: Option<u128>) -> Result<()> {
    let t0 = Instant::now();
    let modules = load_all(root)?;
    let mut ran = 0usize;
    let mut failed = 0usize;

    for (mod_name, module) in &modules {
        let mut tests: Vec<String> = module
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
        tests.sort();
        for tname in tests {
            ran += 1;
            match call_json(module, &tname, &[]) {
                Ok(_) => println!("PASS {mod_name}::{tname}"),
                Err(e) => {
                    failed += 1;
                    eprintln!("FAIL {mod_name}::{tname}: {e}");
                }
            }
        }
    }

    let elapsed_ms = t0.elapsed().as_millis();
    ensure!(ran > 0, "no test_* functions found under {}", root.display());
    println!(
        "SUMMARY: modules={} tests={} failed={} elapsed_ms={}",
        modules.len(),
        ran,
        failed,
        elapsed_ms
    );
    if failed > 0 {
        bail!("{failed} Starlark self-test(s) failed");
    }
    if let Some(limit) = max_ms {
        ensure!(
            elapsed_ms <= limit,
            "load + test took {elapsed_ms}ms, past limit {limit}ms"
        );
    }
    Ok(())
}

fn cmd_eval(root: &Path, mod_name: &str, fn_name: &str, args_json: &str) -> Result<()> {
    let modules = load_all(root)?;
    let module = modules
        .get(mod_name)
        .ok_or_else(|| anyhow!("unknown module {mod_name}"))?;
    let parsed: JsonValue = serde_json::from_str(args_json)?;
    let args = match parsed {
        JsonValue::Array(a) => a,
        other => vec![other],
    };
    let res = call_json(module, fn_name, &args)?;
    println!("{}", serde_json::to_string(&res)?);
    Ok(())
}

struct SplitMix64(u64);
impl SplitMix64 {
    fn next_u64(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E3779B97F4A7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58476D1CE4E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D049BB133111EB);
        z ^ (z >> 31)
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next_u64() % n
    }
}

fn tla_bool(b: bool) -> &'static str {
    if b { "TRUE" } else { "FALSE" }
}

fn cmd_trace(
    root: &Path,
    seed: u64,
    steps: usize,
    out_path: &Path,
    faulty: Option<&str>,
) -> Result<()> {
    let modules = load_all(root)?;
    let creds = modules
        .get("policy/credentials.star")
        .context("missing policy/credentials.star")?;
    let wall = modules
        .get("policy/wall.star")
        .context("missing policy/wall.star")?;
    let cairn = modules
        .get("tools/cairn.star")
        .context("missing tools/cairn.star")?;
    let roadmap = modules
        .get("tools/roadmap.star")
        .context("missing tools/roadmap.star")?;
    let bus = modules
        .get("tools/bus_routing.star")
        .context("missing tools/bus_routing.star")?;
    let mcp = modules
        .get("tools/mcp_contracts.star")
        .context("missing tools/mcp_contracts.star")?;

    let mut rng = SplitMix64(seed);
    let mut store = call_json(creds, "_empty_cairn_store_for_trace", &[]).unwrap_or_else(|_| {
        serde_json::json!({"sessions": {}, "entries": {}, "log": []})
    });
    let _ = call_json(
        cairn,
        "cairn_open",
        &[
            store.clone(),
            serde_json::json!("s1"),
            serde_json::json!("walk"),
            serde_json::json!("2026-12-06T00:00:00Z"),
            serde_json::json!("manual"),
        ],
    )
    .map(|r| {
        if let Some(st) = r.get("store") {
            store = st.clone();
        }
    });

    let parent_wall = serde_json::json!({
        "read": ["/usr", "/bin", "/Users/glenn/NexusWorkspaces/emma"],
        "write": ["/Users/glenn/NexusWorkspaces/emma", "/tmp/emma"],
        "egress": ["api.anthropic.com"],
        "allow_ssh": false,
        "allow_secrets_exec": false
    });

    let rm_sexp = r#"(:schema 1 :root "root" :page (:roadmaps ("a1")) :nodes ((:id "root" :type :work-set :children ("t1")) (:id "t1" :type :task :title "T1" :state :done :evidence ("ok")) (:id "a1" :type :roadmap :title "Area 1" :rows (("r1" "Row 1")) :columns (("done" "done")) :cells (("r1" "done" "t1")))))"#;
    let rm_md = "Header Prose 123\n\n<!-- nova-work:a1:start -->\nstale\n<!-- nova-work:a1:end -->\n\nFooter Prose 456\n";

    let mut records: Vec<String> = Vec::new();
    records.push(
        "[op |-> \"init\", owner |-> \"glenn\", domain |-> \"robot\", wantMas |-> FALSE, \
         childWidened |-> FALSE, proseMutated |-> FALSE, quietPeerLeaked |-> FALSE, \
         entryExists |-> FALSE, entryDiff |-> FALSE, cairnConflict |-> FALSE, cairnOverwritten |-> FALSE]"
            .to_owned(),
    );

    if faulty == Some("overwrite") {
        records.push(
            "[op |-> \"cairn_append\", owner |-> \"glenn\", domain |-> \"robot\", wantMas |-> FALSE, \
             childWidened |-> FALSE, proseMutated |-> FALSE, quietPeerLeaked |-> FALSE, \
             entryExists |-> TRUE, entryDiff |-> TRUE, cairnConflict |-> FALSE, cairnOverwritten |-> TRUE]"
                .to_owned(),
        );
    }

    let mut cur_owner = "glenn".to_owned();
    let mut cur_dom = "robot".to_owned();
    let mut cur_want_mas = false;
    let mut entry_exists = false;
    let mut cur_entry_diff = false;
    let mut cur_conflict = false;

    let fmt_rec = |op: &str, own: &str, dom: &str, wmas: bool, ex: bool, df: bool, cf: bool| {
        format!(
            "[op |-> \"{op}\", owner |-> \"{own}\", domain |-> \"{dom}\", wantMas |-> {}, \
             childWidened |-> FALSE, proseMutated |-> FALSE, quietPeerLeaked |-> FALSE, \
             entryExists |-> {}, entryDiff |-> {}, cairnConflict |-> {}, cairnOverwritten |-> FALSE]",
            tla_bool(wmas),
            tla_bool(ex),
            tla_bool(df),
            tla_bool(cf),
        )
    };

    while records.len() <= steps + 2 {
        match rng.below(7) {
            0 => {
                let owner = if rng.below(2) == 0 { "glenn" } else { "patrick" };
                let org = if rng.below(2) == 0 { "mas-bandwidth" } else { "robotgamedevelopers" };
                let want_mas = rng.below(2) == 1;
                let ask = serde_json::json!({
                    "ai": "emma",
                    "owner": owner,
                    "workspace_org": org,
                    "is_admin": true,
                    "is_child": false,
                    "op": "ssh",
                    "target": if want_mas { "space" } else { "vision" },
                    "key_requested": if want_mas { "ID_EMMA_MAS" } else { "ID_EMMA" }
                });
                let res = call_json(creds, "resolve_credentials", &[ask, serde_json::json!({})])?;
                let mas_allowed = owner == "glenn" && org == "mas-bandwidth";
                if want_mas && !mas_allowed {
                    ensure!(res.get("outcome").and_then(|x| x.as_str()) == Some("refused"));
                }
                let keys = res.get("keys").and_then(|v| v.as_array()).cloned().unwrap_or_default();
                let loaded_mas = keys.iter().any(|k| k.as_str().is_some_and(|x| x.ends_with("_MAS")));
                ensure!(!loaded_mas || mas_allowed);
                cur_owner = owner.to_owned();
                cur_dom = if org == "mas-bandwidth" { "mas" } else { "robot" }.to_owned();
                cur_want_mas = want_mas;
                records.push(fmt_rec("cred_ssh", &cur_owner, &cur_dom, cur_want_mas, entry_exists, cur_entry_diff, cur_conflict));
            }
            1 => {
                let widen = rng.below(2) == 1;
                let req = serde_json::json!({
                    "read": if widen { vec!["/etc/shadow"] } else { vec!["/usr"] },
                    "write": if widen { vec!["/Users/glenn/Music"] } else { vec!["/tmp/emma"] },
                    "egress": ["api.anthropic.com"],
                    "allow_ssh": false,
                    "allow_secrets_exec": false
                });
                let res = call_json(wall, "narrow_child_wall", &[parent_wall.clone(), req])?;
                let ok = res.get("ok").and_then(|b| b.as_bool()).unwrap_or(false);
                ensure!(!(widen && ok));
                records.push(fmt_rec("child_wall", &cur_owner, &cur_dom, cur_want_mas, entry_exists, cur_entry_diff, cur_conflict));
            }
            2 => {
                let parsed = call_json(roadmap, "parse_roadmap", &[serde_json::json!(rm_sexp), serde_json::json!([])])?;
                let rendered = call_json(
                    roadmap,
                    "render_markdown",
                    &[parsed["roadmap"].clone(), serde_json::json!(rm_md), serde_json::json!("docs/roadmap.sexp")],
                )?;
                let out_md = rendered["markdown"].as_str().unwrap_or("");
                ensure!(out_md.starts_with("Header Prose 123\n\n<!-- nova-work:a1:start -->"));
                ensure!(out_md.ends_with("<!-- nova-work:a1:end -->\n\nFooter Prose 456\n"));
                records.push(fmt_rec("roadmap_render", &cur_owner, &cur_dom, cur_want_mas, entry_exists, cur_entry_diff, cur_conflict));
            }
            3 => {
                let is_peer = rng.below(2) == 1;
                let has_question = rng.below(3) == 0;
                let turn = serde_json::json!({
                    "origin": if is_peer { "peer" } else { "person" },
                    "human_steered": false,
                    "end_text": if has_question { "Need input?" } else { "" },
                });
                let vis = call_json(bus, "finish_turn_visibility", &[turn, serde_json::json!("fold")])?;
                let ping = vis.get("ping_human").and_then(|v| v.as_bool()).unwrap_or(true);
                ensure!(!(is_peer && !has_question && ping));
                records.push(fmt_rec("peer_turn", &cur_owner, &cur_dom, cur_want_mas, entry_exists, cur_entry_diff, cur_conflict));
            }
            4 => {
                let is_child = rng.below(2) == 1;
                let has_raw = rng.below(2) == 1;
                let caller = serde_json::json!({
                    "ai": "emma",
                    "owner": "glenn",
                    "account": "glenn",
                    "session_id": "s1",
                    "is_admin": true,
                    "is_child": is_child
                });
                let mut args = serde_json::json!({"action": "set", "name": "API_KEY"});
                if has_raw {
                    args["value"] = serde_json::json!("RAW_LEAK");
                }
                let res = call_json(mcp, "decide_secrets_set_prompt", &[caller, args])?;
                let ok = res.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
                ensure!(!((is_child || has_raw) && ok));
                records.push(fmt_rec("secrets_set", &cur_owner, &cur_dom, cur_want_mas, entry_exists, cur_entry_diff, cur_conflict));
            }
            5 => {
                let is_child = rng.below(2) == 1;
                let spoof_steal = rng.below(2) == 1;
                let caller = serde_json::json!({
                    "ai": "emma",
                    "owner": "glenn",
                    "account": "glenn",
                    "session_id": "s1",
                    "is_admin": true,
                    "is_child": is_child
                });
                let mut args = serde_json::json!({"name": "  Hydrogen Pro ", "brief": "Check S4"});
                if spoof_steal {
                    args["focus_steal"] = serde_json::json!(true);
                }
                let res = call_json(mcp, "decide_session_open", &[caller, args])?;
                let ok = res.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
                ensure!(!((is_child || spoof_steal) && ok));
                if ok {
                    ensure!(res.get("focus_steal").and_then(|v| v.as_bool()) == Some(false));
                    ensure!(res.get("auto_close_on_turn_end").and_then(|v| v.as_bool()) == Some(false));
                }
                records.push(fmt_rec("session_open", &cur_owner, &cur_dom, cur_want_mas, entry_exists, cur_entry_diff, cur_conflict));
            }
            _ => {
                let diff = entry_exists && rng.below(2) == 1;
                let text = if diff { "changed words" } else { "initial words" };
                let res = call_json(
                    cairn,
                    "cairn_append",
                    &[
                        store.clone(),
                        serde_json::json!("s1"),
                        serde_json::json!("e1"),
                        serde_json::json!(text),
                        serde_json::json!("walk"),
                        serde_json::json!("2026-12-06T00:00:01Z"),
                        serde_json::json!("manual"),
                    ],
                )?;
                let conflict = res.get("outcome").and_then(|v| v.as_str()) == Some("conflict");
                ensure!(!(entry_exists && diff && !conflict));
                if let Some(st) = res.get("store")
                    && !conflict
                {
                    store = st.clone();
                    entry_exists = true;
                }
                cur_entry_diff = diff;
                cur_conflict = conflict;
                records.push(fmt_rec("cairn_append", &cur_owner, &cur_dom, cur_want_mas, entry_exists, cur_entry_diff, cur_conflict));
            }
        }
    }

    let body = format!(
        "---- MODULE GamePolicyBusTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n  {}\n>>\n====\n",
        records.join(",\n  ")
    );
    fs::write(out_path, body)?;
    println!("records {}", records.len().saturating_sub(1));
    Ok(())
}

pub fn run_cli() -> Result<()> {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.len() >= 2 && args[0] == "test" {
        let max_ms = args.get(2).and_then(|s| s.parse::<u128>().ok());
        return cmd_test(Path::new(&args[1]), max_ms);
    }
    if args.len() == 5 && args[0] == "eval" {
        return cmd_eval(Path::new(&args[1]), &args[2], &args[3], &args[4]);
    }
    if args.len() >= 5 && args[0] == "trace" {
        let faulty = args.get(5).and_then(|s| s.strip_prefix("--faulty-"));
        return cmd_trace(
            Path::new(&args[1]),
            args[2].parse()?,
            args[3].parse()?,
            Path::new(&args[4]),
            faulty,
        );
    }
    bail!(
        "usage: nexus-game <test GAME_DIR [MAX_MS] | eval GAME_DIR MOD FN JSON | trace GAME_DIR SEED STEPS OUT.tla [--faulty-KIND]>"
    );
}

// ---------------------------------------------------------------------------
// C FFI Bridge for C++ Host Drivers, Fuzzers, and Hot-Path Benchmarks
// ---------------------------------------------------------------------------

pub struct NexusGameBundle {
    modules: BTreeMap<String, FrozenModule>,
}

pub type NexusGameSliceCb =
    unsafe extern "C" fn(ctx: *mut c_void, ok: i32, ptr: *const c_char, len: usize);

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
        return Err(format!("{label} exceeds {max_len} byte frame limit"));
    }
    let bytes = unsafe { slice::from_raw_parts(ptr as *const u8, len) };
    if bytes.contains(&0) {
        return Err(format!("embedded NUL byte in {label}"));
    }
    str::from_utf8(bytes).map_err(|_| format!("invalid UTF-8 in {label}"))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_game_bundle_load(
    root_ptr: *const c_char,
    root_len: usize,
    err_ctx: *mut c_void,
    err_cb: Option<NexusGameSliceCb>,
) -> *mut NexusGameBundle {
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<*mut NexusGameBundle, String> {
        let root_s = checked_slice(root_ptr, root_len, "root_dir", 4096)?;
        let modules = load_all(Path::new(root_s)).map_err(|e| e.to_string())?;
        Ok(Box::into_raw(Box::new(NexusGameBundle { modules })))
    }));
    match outcome {
        Ok(Ok(ptr)) => ptr,
        Ok(Err(e)) => {
            if let Some(cb) = err_cb {
                unsafe { cb(err_ctx, 0, e.as_ptr() as *const c_char, e.len()) };
            }
            std::ptr::null_mut()
        }
        Err(_) => {
            if let Some(cb) = err_cb {
                let msg = b"panic in nexus_game_bundle_load";
                unsafe { cb(err_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
            }
            std::ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_game_bundle_free(bundle: *mut NexusGameBundle) {
    if !bundle.is_null() {
        unsafe { drop(Box::from_raw(bundle)) };
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_game_bundle_frozen_heap_bytes(
    bundle: *const NexusGameBundle,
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
pub unsafe extern "C" fn nexus_game_call_slice(
    bundle: *const NexusGameBundle,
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
    out_cb: Option<NexusGameSliceCb>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        if bundle.is_null() {
            return Err("null NexusGameBundle".to_owned());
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
        let args = match parsed {
            JsonValue::Array(arr) => arr,
            other => vec![other],
        };
        let lim = HostEvalLimits {
            max_ticks: if max_ticks == 0 { 1_500_000 } else { max_ticks },
            max_heap_bytes: if max_heap_bytes == 0 {
                16 * 1024 * 1024
            } else {
                max_heap_bytes
            },
            max_callstack_depth: if max_callstack_depth == 0 {
                64
            } else {
                max_callstack_depth
            },
        };
        call_json_str_with_limits(fm, fn_name, &args, lim).map_err(|e| e.to_string())
    }));

    match outcome {
        Ok(Ok(json)) => unsafe { cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len()) },
        Ok(Err(err)) => unsafe { cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len()) },
        Err(_) => {
            let msg = b"panic in nexus_game_call_slice";
            unsafe { cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_game_eval_adhoc(
    script_ptr: *const c_char,
    script_len: usize,
    max_ticks: u64,
    max_heap_bytes: usize,
    max_callstack_depth: usize,
    out_ctx: *mut c_void,
    out_cb: Option<NexusGameSliceCb>,
) {
    let Some(cb) = out_cb else {
        return;
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        let src = checked_slice(script_ptr, script_len, "script", 256 * 1024)?;
        let ast = AstModule::parse("adhoc.star", src.to_owned(), &Dialect::Standard)
            .map_err(|e| format!("parse: {e}"))?;
        let globals = starlark_globals();
        let lim = HostEvalLimits {
            max_ticks: if max_ticks == 0 { 5_000 } else { max_ticks },
            max_heap_bytes: if max_heap_bytes == 0 {
                512 * 1024
            } else {
                max_heap_bytes
            },
            max_callstack_depth: if max_callstack_depth == 0 {
                24
            } else {
                max_callstack_depth
            },
        };
        Module::with_temp_heap(|m| -> Result<String, String> {
            let mut eval = Evaluator::new(&m);
            apply_limits(&mut eval, lim).map_err(|e| e.to_string())?;
            let val = eval.eval_module(ast, &globals).map_err(|e| format!("eval: {e}"))?;
            serde_json::to_string(&val).map_err(|e| e.to_string())
        })
    }));

    match outcome {
        Ok(Ok(json)) => unsafe { cb(out_ctx, 1, json.as_ptr() as *const c_char, json.len()) },
        Ok(Err(err)) => unsafe { cb(out_ctx, 0, err.as_ptr() as *const c_char, err.len()) },
        Err(_) => {
            let msg = b"panic in nexus_game_eval_adhoc";
            unsafe { cb(out_ctx, 0, msg.as_ptr() as *const c_char, msg.len()) };
        }
    }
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
        let globals = starlark_globals();
        let ast = AstModule::parse("dos.star", src.to_owned(), &Dialect::Standard).unwrap();
        let frozen = Module::with_temp_heap(|m| -> Result<FrozenModule> {
            {
                let mut eval = Evaluator::new(&m);
                bounded(&mut eval)?;
                eval.eval_module(ast, &globals).map_err(|e| anyhow!("{e}"))?;
            }
            m.freeze().map_err(|e| anyhow!("{e:?}"))
        })
        .expect("compile dos.star");
        for fn_name in ["dag_return", "deep_return", "dag_json", "dag_str", "str_amp"] {
            let err = call_json_str_with_limits(&frozen, fn_name, &[], HostEvalLimits::default())
                .expect_err(&format!("{fn_name} must be rejected"));
            let msg = format!("{err}");
            assert!(
                msg.contains("depth") || msg.contains("budget"),
                "{fn_name}: expected depth/budget error, got: {msg}"
            );
        }
    }
}
