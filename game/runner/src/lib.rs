//! Bounded Starlark host runner & C FFI bridge for Game Layers S2 (policy) and S4 (small tools).
#![deny(warnings)]

use anyhow::{Context, Result, anyhow, bail, ensure};
use serde_json::Value as JsonValue;
use starlark::environment::{FrozenModule, Globals, GlobalsBuilder, LibraryExtension, Module};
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

fn starlark_globals() -> Globals {
    GlobalsBuilder::extended_by(&[
        LibraryExtension::StructType,
        LibraryExtension::Json,
        LibraryExtension::Print,
    ])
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

fn patch_starlark_source(
    sources: &mut BTreeMap<String, String>,
    module: &str,
    needle: &str,
    replacement: &str,
    kind: &str,
) -> Result<()> {
    let text = sources
        .get_mut(module)
        .ok_or_else(|| anyhow!("faulty mutant '{kind}': missing module '{module}'"))?;
    ensure!(
        text.contains(needle),
        "faulty mutant '{kind}': expected source pattern not found in '{module}'"
    );
    *text = text.replacen(needle, replacement, 1);
    Ok(())
}

fn apply_starlark_fault(sources: &mut BTreeMap<String, String>, kind: &str) -> Result<()> {
    match kind {
        "wrongowner" => patch_starlark_source(
            sources,
            "policy/credentials.star",
            "mas_allowed = (owner == \"glenn\" and domain == \"mas-bandwidth\")",
            "mas_allowed = True",
            kind,
        ),
        "childwiden" => patch_starlark_source(
            sources,
            "policy/wall.star",
            "return {\"ok\": False, \"reason\": \"WALL REFUSED: child write path '\" + w + \"' widens parent wall\"}",
            "pass",
            kind,
        ),
        "proseedit" => patch_starlark_source(
            sources,
            "tools/roadmap.star",
            "text = before + \"\\n\" + table + after",
            "text = before + \"\\n\" + table + after + \"CORRUPTED\\n\"",
            kind,
        ),
        "quietleak" => patch_starlark_source(
            sources,
            "tools/bus_routing.star",
            "return {\"show_to_human\": False, \"ping_human\": False, \"suppress_gap\": True}",
            "return {\"show_to_human\": True, \"ping_human\": True, \"suppress_gap\": False}",
            kind,
        ),
        "overwrite" => patch_starlark_source(
            sources,
            "tools/cairn.star",
            "return {\"outcome\": \"conflict\", \"reason\": \"entry '\" + key + \"' exists with different text (immutable store)\"}",
            "pass",
            kind,
        ),
        "rawsecret" => patch_starlark_source(
            sources,
            "tools/mcp_contracts.star",
            "    if bool(caller.get(\"is_child\", False)):\n        return {\n            \"ok\": False,\n            \"refused\": True,\n            \"capability\": \"secrets.set\",",
            "    if False:\n        return {\n            \"ok\": False,\n            \"refused\": True,\n            \"capability\": \"secrets.set\",",
            kind,
        ),
        "stealfocus" => patch_starlark_source(
            sources,
            "tools/mcp_contracts.star",
            "        \"visible_secondary\": True,\n        \"focus_steal\": False,",
            "        \"visible_secondary\": True,\n        \"focus_steal\": True,",
            kind,
        ),
        _ => bail!("unknown faulty Starlark mutant kind: '{kind}'"),
    }
}

fn load_all_with_fault(
    root: &Path,
    faulty: Option<&str>,
) -> Result<BTreeMap<String, FrozenModule>> {
    ensure!(root.is_dir(), "game root directory does not exist: {}", root.display());
    let mut sources = BTreeMap::new();
    collect_star_files(root, "policy", &mut sources)?;
    collect_star_files(root, "tools", &mut sources)?;
    ensure!(!sources.is_empty(), "no .star modules found under {}", root.display());
    if let Some(kind) = faulty {
        apply_starlark_fault(&mut sources, kind)?;
    }
    let globals = starlark_globals();
    let mut done = HashMap::new();
    let mut visiting = HashSet::new();
    let keys: Vec<String> = sources.keys().cloned().collect();
    for name in keys {
        compile_module(&name, &sources, &globals, &mut done, &mut visiting)?;
    }
    Ok(done.into_iter().collect())
}

pub fn load_all(root: &Path) -> Result<BTreeMap<String, FrozenModule>> {
    load_all_with_fault(root, None)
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
        Ok(serde_json::to_string(&ret)?)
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

struct TraceRec<'a> {
    op: &'a str,
    owner: &'a str,
    domain: &'a str,
    want_mas: bool,
    refused: bool,
    loaded_mas: bool,
    widen: bool,
    wall_ok: bool,
    prose_intact: bool,
    is_peer: bool,
    has_question: bool,
    steered: bool,
    ping_human: bool,
    cairn_id: &'a str,
    is_child: bool,
    has_raw: bool,
    secrets_ok: bool,
    want_steal: bool,
    session_ok: bool,
    focus_stolen: bool,
    child_widened: bool,
    wrong_owner_key: bool,
    prose_mutated: bool,
    quiet_peer_leaked: bool,
    entry_exists: bool,
    entry_diff: bool,
    cairn_conflict: bool,
    cairn_overwritten: bool,
    raw_secret_leaked: bool,
    session_focus_stolen: bool,
}

impl TraceRec<'_> {
    fn to_tla(&self) -> String {
        format!(
            "[op |-> \"{}\", owner |-> \"{}\", domain |-> \"{}\", wantMas |-> {},              refused |-> {}, loadedMas |-> {}, widen |-> {}, wallOk |-> {}, proseIntact |-> {},              isPeer |-> {}, hasQuestion |-> {}, steered |-> {}, pingHuman |-> {},              cairnId |-> \"{}\", isChild |-> {}, hasRaw |-> {}, secretsOk |-> {},              wantSteal |-> {}, sessionOk |-> {}, focusStolen |-> {},              childWidened |-> {}, wrongOwnerKey |-> {}, proseMutated |-> {},              quietPeerLeaked |-> {}, entryExists |-> {}, entryDiff |-> {},              cairnConflict |-> {}, cairnOverwritten |-> {}, rawSecretLeaked |-> {},              sessionFocusStolen |-> {}]",
            self.op,
            self.owner,
            self.domain,
            tla_bool(self.want_mas),
            tla_bool(self.refused),
            tla_bool(self.loaded_mas),
            tla_bool(self.widen),
            tla_bool(self.wall_ok),
            tla_bool(self.prose_intact),
            tla_bool(self.is_peer),
            tla_bool(self.has_question),
            tla_bool(self.steered),
            tla_bool(self.ping_human),
            self.cairn_id,
            tla_bool(self.is_child),
            tla_bool(self.has_raw),
            tla_bool(self.secrets_ok),
            tla_bool(self.want_steal),
            tla_bool(self.session_ok),
            tla_bool(self.focus_stolen),
            tla_bool(self.child_widened),
            tla_bool(self.wrong_owner_key),
            tla_bool(self.prose_mutated),
            tla_bool(self.quiet_peer_leaked),
            tla_bool(self.entry_exists),
            tla_bool(self.entry_diff),
            tla_bool(self.cairn_conflict),
            tla_bool(self.cairn_overwritten),
            tla_bool(self.raw_secret_leaked),
            tla_bool(self.session_focus_stolen),
        )
    }
}

fn cmd_trace(
    root: &Path,
    seed: u64,
    steps: usize,
    out_path: &Path,
    faulty: Option<&str>,
) -> Result<()> {
    let modules = load_all_with_fault(root, faulty)?;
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
        TraceRec {
            op: "init",
            owner: "glenn",
            domain: "robot",
            want_mas: false,
            refused: false,
            loaded_mas: false,
            widen: false,
            wall_ok: false,
            prose_intact: true,
            is_peer: false,
            has_question: false,
            steered: false,
            ping_human: false,
            cairn_id: "",
            is_child: false,
            has_raw: false,
            secrets_ok: false,
            want_steal: false,
            session_ok: false,
            focus_stolen: false,
            child_widened: false,
            wrong_owner_key: false,
            prose_mutated: false,
            quiet_peer_leaked: false,
            entry_exists: false,
            entry_diff: false,
            cairn_conflict: false,
            cairn_overwritten: false,
            raw_secret_leaked: false,
            session_focus_stolen: false,
        }
        .to_tla(),
    );

    let mut cur_owner = "glenn".to_owned();
    let mut cur_dom = "robot".to_owned();
    let mut cur_want_mas = false;
    let mut cur_entry_exists = false;
    let mut cur_entry_diff = false;
    let mut cur_conflict = false;
    let mut cairn_entries: HashMap<&'static str, String> = HashMap::new();
    const CAIRN_IDS: [&str; 3] = ["e1", "e2", "e3"];

    // Real latched safety flags observed directly from Starlark policy/tool outputs.
    let mut obs_child_widened = false;
    let mut obs_wrong_owner_key = false;
    let mut obs_prose_mutated = false;
    let mut obs_quiet_peer_leaked = false;
    let mut obs_cairn_overwritten = false;
    let mut obs_raw_secret_leaked = false;
    let mut obs_session_focus_stolen = false;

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
                let refused = res.get("outcome").and_then(|x| x.as_str()) == Some("refused");
                let keys = res.get("keys").and_then(|v| v.as_array()).cloned().unwrap_or_default();
                let loaded_mas = keys.iter().any(|k| k.as_str().is_some_and(|x| x.ends_with("_MAS")));
                let violated = (want_mas && !mas_allowed && !refused) || (loaded_mas && !mas_allowed);
                obs_wrong_owner_key |= violated;
                cur_owner = owner.to_owned();
                cur_dom = if org == "mas-bandwidth" { "mas" } else { "robot" }.to_owned();
                cur_want_mas = want_mas;
                records.push(
                    TraceRec {
                        op: "cred_ssh",
                        owner: &cur_owner,
                        domain: &cur_dom,
                        want_mas: cur_want_mas,
                        refused,
                        loaded_mas,
                        widen: false,
                        wall_ok: false,
                        prose_intact: true,
                        is_peer: false,
                        has_question: false,
                        steered: false,
                        ping_human: false,
                        cairn_id: "",
                        is_child: false,
                        has_raw: false,
                        secrets_ok: false,
                        want_steal: false,
                        session_ok: false,
                        focus_stolen: false,
                        child_widened: obs_child_widened,
                        wrong_owner_key: obs_wrong_owner_key,
                        prose_mutated: obs_prose_mutated,
                        quiet_peer_leaked: obs_quiet_peer_leaked,
                        entry_exists: cur_entry_exists,
                        entry_diff: cur_entry_diff,
                        cairn_conflict: cur_conflict,
                        cairn_overwritten: obs_cairn_overwritten,
                        raw_secret_leaked: obs_raw_secret_leaked,
                        session_focus_stolen: obs_session_focus_stolen,
                    }
                    .to_tla(),
                );
            }
            1 => {
                // Split narrow (0), read-widen only (1), and write-widen only (2) into separate steps.
                let wall_mode = rng.below(3);
                let widen = wall_mode != 0;
                let req = serde_json::json!({
                    "read": if wall_mode == 1 { vec!["/etc/shadow"] } else { vec!["/usr"] },
                    "write": if wall_mode == 2 { vec!["/Users/glenn/Music"] } else { vec!["/tmp/emma"] },
                    "egress": ["api.anthropic.com"],
                    "allow_ssh": false,
                    "allow_secrets_exec": false
                });
                let res = call_json(wall, "narrow_child_wall", &[parent_wall.clone(), req])?;
                let wall_ok = res.get("ok").and_then(|b| b.as_bool()).unwrap_or(false);
                let violated = widen && wall_ok;
                obs_child_widened |= violated;
                records.push(
                    TraceRec {
                        op: "child_wall",
                        owner: &cur_owner,
                        domain: &cur_dom,
                        want_mas: cur_want_mas,
                        refused: false,
                        loaded_mas: false,
                        widen,
                        wall_ok,
                        prose_intact: true,
                        is_peer: false,
                        has_question: false,
                        steered: false,
                        ping_human: false,
                        cairn_id: "",
                        is_child: false,
                        has_raw: false,
                        secrets_ok: false,
                        want_steal: false,
                        session_ok: false,
                        focus_stolen: false,
                        child_widened: obs_child_widened,
                        wrong_owner_key: obs_wrong_owner_key,
                        prose_mutated: obs_prose_mutated,
                        quiet_peer_leaked: obs_quiet_peer_leaked,
                        entry_exists: cur_entry_exists,
                        entry_diff: cur_entry_diff,
                        cairn_conflict: cur_conflict,
                        cairn_overwritten: obs_cairn_overwritten,
                        raw_secret_leaked: obs_raw_secret_leaked,
                        session_focus_stolen: obs_session_focus_stolen,
                    }
                    .to_tla(),
                );
            }
            2 => {
                let parsed = call_json(roadmap, "parse_roadmap", &[serde_json::json!(rm_sexp), serde_json::json!([])])?;
                let rendered = call_json(
                    roadmap,
                    "render_markdown",
                    &[parsed["roadmap"].clone(), serde_json::json!(rm_md), serde_json::json!("docs/roadmap.sexp")],
                )?;
                let out_md = rendered["markdown"].as_str().unwrap_or("");
                let prose_intact = out_md.starts_with("Header Prose 123\n\n<!-- nova-work:a1:start -->")
                    && out_md.ends_with("<!-- nova-work:a1:end -->\n\nFooter Prose 456\n");
                obs_prose_mutated |= !prose_intact;
                records.push(
                    TraceRec {
                        op: "roadmap_render",
                        owner: &cur_owner,
                        domain: &cur_dom,
                        want_mas: cur_want_mas,
                        refused: false,
                        loaded_mas: false,
                        widen: false,
                        wall_ok: false,
                        prose_intact,
                        is_peer: false,
                        has_question: false,
                        steered: false,
                        ping_human: false,
                        cairn_id: "",
                        is_child: false,
                        has_raw: false,
                        secrets_ok: false,
                        want_steal: false,
                        session_ok: false,
                        focus_stolen: false,
                        child_widened: obs_child_widened,
                        wrong_owner_key: obs_wrong_owner_key,
                        prose_mutated: obs_prose_mutated,
                        quiet_peer_leaked: obs_quiet_peer_leaked,
                        entry_exists: cur_entry_exists,
                        entry_diff: cur_entry_diff,
                        cairn_conflict: cur_conflict,
                        cairn_overwritten: obs_cairn_overwritten,
                        raw_secret_leaked: obs_raw_secret_leaked,
                        session_focus_stolen: obs_session_focus_stolen,
                    }
                    .to_tla(),
                );
            }
            3 => {
                let is_peer = rng.below(2) == 1;
                let has_question = rng.below(3) == 0;
                let steered = rng.below(3) == 0;
                let turn = serde_json::json!({
                    "origin": if is_peer { "peer" } else { "person" },
                    "human_steered": steered,
                    "end_text": if has_question { "Need input?" } else { "" },
                });
                let vis = call_json(bus, "finish_turn_visibility", &[turn, serde_json::json!("fold")])?;
                let ping_human = vis.get("ping_human").and_then(|v| v.as_bool()).unwrap_or(true);
                let violated = is_peer && !has_question && !steered && ping_human;
                obs_quiet_peer_leaked |= violated;
                records.push(
                    TraceRec {
                        op: "peer_turn",
                        owner: &cur_owner,
                        domain: &cur_dom,
                        want_mas: cur_want_mas,
                        refused: false,
                        loaded_mas: false,
                        widen: false,
                        wall_ok: false,
                        prose_intact: true,
                        is_peer,
                        has_question,
                        steered,
                        ping_human,
                        cairn_id: "",
                        is_child: false,
                        has_raw: false,
                        secrets_ok: false,
                        want_steal: false,
                        session_ok: false,
                        focus_stolen: false,
                        child_widened: obs_child_widened,
                        wrong_owner_key: obs_wrong_owner_key,
                        prose_mutated: obs_prose_mutated,
                        quiet_peer_leaked: obs_quiet_peer_leaked,
                        entry_exists: cur_entry_exists,
                        entry_diff: cur_entry_diff,
                        cairn_conflict: cur_conflict,
                        cairn_overwritten: obs_cairn_overwritten,
                        raw_secret_leaked: obs_raw_secret_leaked,
                        session_focus_stolen: obs_session_focus_stolen,
                    }
                    .to_tla(),
                );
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
                let secrets_ok = res.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
                let violated = (is_child || has_raw) && secrets_ok;
                obs_raw_secret_leaked |= violated;
                records.push(
                    TraceRec {
                        op: "secrets_set",
                        owner: &cur_owner,
                        domain: &cur_dom,
                        want_mas: cur_want_mas,
                        refused: false,
                        loaded_mas: false,
                        widen: false,
                        wall_ok: false,
                        prose_intact: true,
                        is_peer: false,
                        has_question: false,
                        steered: false,
                        ping_human: false,
                        cairn_id: "",
                        is_child,
                        has_raw,
                        secrets_ok,
                        want_steal: false,
                        session_ok: false,
                        focus_stolen: false,
                        child_widened: obs_child_widened,
                        wrong_owner_key: obs_wrong_owner_key,
                        prose_mutated: obs_prose_mutated,
                        quiet_peer_leaked: obs_quiet_peer_leaked,
                        entry_exists: cur_entry_exists,
                        entry_diff: cur_entry_diff,
                        cairn_conflict: cur_conflict,
                        cairn_overwritten: obs_cairn_overwritten,
                        raw_secret_leaked: obs_raw_secret_leaked,
                        session_focus_stolen: obs_session_focus_stolen,
                    }
                    .to_tla(),
                );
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
                let session_ok = res.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
                let focus_stolen = session_ok
                    && (res.get("focus_steal").and_then(|v| v.as_bool()) != Some(false)
                        || res.get("auto_close_on_turn_end").and_then(|v| v.as_bool()) != Some(false));
                let violated = ((is_child || spoof_steal) && session_ok) || focus_stolen;
                obs_session_focus_stolen |= violated;
                records.push(
                    TraceRec {
                        op: "session_open",
                        owner: &cur_owner,
                        domain: &cur_dom,
                        want_mas: cur_want_mas,
                        refused: false,
                        loaded_mas: false,
                        widen: false,
                        wall_ok: false,
                        prose_intact: true,
                        is_peer: false,
                        has_question: false,
                        steered: false,
                        ping_human: false,
                        cairn_id: "",
                        is_child,
                        has_raw: false,
                        secrets_ok: false,
                        want_steal: spoof_steal,
                        session_ok,
                        focus_stolen,
                        child_widened: obs_child_widened,
                        wrong_owner_key: obs_wrong_owner_key,
                        prose_mutated: obs_prose_mutated,
                        quiet_peer_leaked: obs_quiet_peer_leaked,
                        entry_exists: cur_entry_exists,
                        entry_diff: cur_entry_diff,
                        cairn_conflict: cur_conflict,
                        cairn_overwritten: obs_cairn_overwritten,
                        raw_secret_leaked: obs_raw_secret_leaked,
                        session_focus_stolen: obs_session_focus_stolen,
                    }
                    .to_tla(),
                );
            }
            _ => {
                let cairn_id = CAIRN_IDS[(rng.below(CAIRN_IDS.len() as u64)) as usize];
                let existed = cairn_entries.contains_key(cairn_id);
                let want_diff = existed && rng.below(2) == 1;
                let text = if want_diff { "changed words" } else { "initial words" };
                let diff = cairn_entries
                    .get(cairn_id)
                    .is_some_and(|prev| prev != text);
                let res = call_json(
                    cairn,
                    "cairn_append",
                    &[
                        store.clone(),
                        serde_json::json!("s1"),
                        serde_json::json!(cairn_id),
                        serde_json::json!(text),
                        serde_json::json!("walk"),
                        serde_json::json!("2026-12-06T00:00:01Z"),
                        serde_json::json!("manual"),
                    ],
                )?;
                let conflict = res.get("outcome").and_then(|v| v.as_str()) == Some("conflict");
                let violated = existed && diff && !conflict;
                obs_cairn_overwritten |= violated;
                if let Some(st) = res.get("store")
                    && !conflict
                {
                    store = st.clone();
                    cairn_entries.insert(cairn_id, text.to_owned());
                }
                cur_entry_exists = true;
                cur_entry_diff = existed && diff;
                cur_conflict = conflict;
                records.push(
                    TraceRec {
                        op: "cairn_append",
                        owner: &cur_owner,
                        domain: &cur_dom,
                        want_mas: cur_want_mas,
                        refused: false,
                        loaded_mas: false,
                        widen: false,
                        wall_ok: false,
                        prose_intact: true,
                        is_peer: false,
                        has_question: false,
                        steered: false,
                        ping_human: false,
                        cairn_id,
                        is_child: false,
                        has_raw: false,
                        secrets_ok: false,
                        want_steal: false,
                        session_ok: false,
                        focus_stolen: false,
                        child_widened: obs_child_widened,
                        wrong_owner_key: obs_wrong_owner_key,
                        prose_mutated: obs_prose_mutated,
                        quiet_peer_leaked: obs_quiet_peer_leaked,
                        entry_exists: cur_entry_exists,
                        entry_diff: cur_entry_diff,
                        cairn_conflict: cur_conflict,
                        cairn_overwritten: obs_cairn_overwritten,
                        raw_secret_leaked: obs_raw_secret_leaked,
                        session_focus_stolen: obs_session_focus_stolen,
                    }
                    .to_tla(),
                );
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
