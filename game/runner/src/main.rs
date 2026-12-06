//! Bounded Starlark host runner for Game Layer S2 (policy) and S4 (small tools), built atop starlark-rust 0.14.3.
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
use std::fs;
use std::path::Path;
use std::time::Instant;

fn starlark_globals() -> Globals {
    GlobalsBuilder::extended_by(&[
        LibraryExtension::StructType,
        LibraryExtension::Json,
        LibraryExtension::Print,
    ])
    .build()
}

fn bounded(eval: &mut Evaluator) -> Result<()> {
    eval.set_max_tick_count(1_500_000)?;
    eval.set_max_heap_size(16 * 1024 * 1024)?;
    Ok(())
}

fn json_to_star<'v>(v: &JsonValue, heap: Heap<'v>) -> Result<StarValue<'v>> {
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
                heap.alloc(n.as_f64().unwrap_or(0.0))
            }
        }
        JsonValue::String(s) => heap.alloc(s.as_str()),
        JsonValue::Array(items) => {
            let mut vec = Vec::with_capacity(items.len());
            for item in items {
                vec.push(json_to_star(item, heap)?);
            }
            heap.alloc(AllocList(vec))
        }
        JsonValue::Object(map) => {
            let mut pairs = Vec::with_capacity(map.len());
            for (k, val) in map {
                pairs.push((heap.alloc(k.as_str()), json_to_star(val, heap)?));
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

fn load_all(root: &Path) -> Result<BTreeMap<String, FrozenModule>> {
    let mut sources = BTreeMap::new();
    collect_star_files(root, "policy", &mut sources)?;
    collect_star_files(root, "tools", &mut sources)?;
    let globals = starlark_globals();
    let mut done = HashMap::new();
    let mut visiting = HashSet::new();
    let keys: Vec<String> = sources.keys().cloned().collect();
    for name in keys {
        compile_module(&name, &sources, &globals, &mut done, &mut visiting)?;
    }
    Ok(done.into_iter().collect())
}

fn call_json(module: &FrozenModule, fn_name: &str, args: &[JsonValue]) -> Result<JsonValue> {
    Module::with_temp_heap(|tmp| {
        let owned = tmp
            .heap()
            .access_owned_frozen_value(&module.get(fn_name).map_err(|e| anyhow!("{fn_name}: {e}"))?);
        let heap = tmp.heap();
        let mut star_args = Vec::with_capacity(args.len());
        for a in args {
            star_args.push(json_to_star(a, heap)?);
        }
        let mut eval = Evaluator::new(&tmp);
        bounded(&mut eval)?;
        let ret = eval
            .eval_function(owned, &star_args, &[])
            .map_err(|e| anyhow!("{fn_name}: {e}"))?;
        let text = serde_json::to_string(&ret)?;
        Ok(serde_json::from_str(&text)?)
    })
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

fn count_star_loc(root: &Path, sub: &str) -> Result<usize> {
    let mut sources = BTreeMap::new();
    collect_star_files(root, sub, &mut sources)?;
    let mut lines = 0usize;
    for text in sources.values() {
        let mut in_doc = false;
        for raw in text.lines() {
            let trimmed = raw.trim();
            if trimmed.is_empty() || trimmed.starts_with('#') {
                continue;
            }
            if trimmed.starts_with("\"\"\"") {
                let count_quotes = trimmed.matches("\"\"\"").count();
                if count_quotes == 1 {
                    in_doc = !in_doc;
                }
                continue;
            }
            if in_doc {
                if trimmed.contains("\"\"\"") {
                    in_doc = false;
                }
                continue;
            }
            lines += 1;
        }
    }
    Ok(lines)
}

fn cmd_size(root: &Path, policy_budget: usize, tools_budget: usize) -> Result<()> {
    let p_loc = count_star_loc(root, "policy")?;
    let t_loc = count_star_loc(root, "tools")?;
    println!("game/policy LOC={p_loc}/{policy_budget}, game/tools LOC={t_loc}/{tools_budget}");
    ensure!(
        p_loc <= policy_budget,
        "game/policy LOC {p_loc} exceeds budget {policy_budget}"
    );
    ensure!(
        t_loc <= tools_budget,
        "game/tools LOC {t_loc} exceeds budget {tools_budget}"
    );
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
        match rng.below(5) {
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
                if let Some(st) = res.get("store") {
                    if !conflict {
                        store = st.clone();
                        entry_exists = true;
                    }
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

fn main() -> Result<()> {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.len() >= 2 && args[0] == "test" {
        let max_ms = args.get(2).and_then(|s| s.parse::<u128>().ok());
        return cmd_test(Path::new(&args[1]), max_ms);
    }
    if args.len() == 5 && args[0] == "eval" {
        return cmd_eval(Path::new(&args[1]), &args[2], &args[3], &args[4]);
    }
    if args.len() == 4 && args[0] == "size" {
        return cmd_size(
            Path::new(&args[1]),
            args[2].parse()?,
            args[3].parse()?,
        );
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
        "usage: nexus-game <test GAME_DIR [MAX_MS] | eval GAME_DIR MOD FN JSON | size GAME_DIR P_MAX T_MAX | trace GAME_DIR SEED STEPS OUT.tla [--faulty-KIND]>"
    );
}
