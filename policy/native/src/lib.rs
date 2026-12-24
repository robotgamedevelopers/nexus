//! Both native hosts call the same ABI. Its only values are a bundled Starlark
//! module, an event name, and JSON. A module can load only sources in its bundle.
//! Built by cmake/policy.cmake, which runs cargo without the job's CC and CFLAGS.
use anyhow::{Context, Result, anyhow, bail, ensure};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use starlark::environment::{FrozenModule, Globals, Module};
use starlark::eval::{Evaluator, ReturnFileLoader};
use starlark::syntax::{AstModule, Dialect};
use starlark::values::FrozenHeapName;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::ffi::{CStr, CString, c_char};
use std::io::{Read, Write};
use std::path::Path;
use std::sync::{Arc, Mutex, mpsc};
use std::thread::{self, JoinHandle};
use std::time::Duration;

pub mod ui_layer;

pub const LIMIT: usize = 2 * 1024 * 1024;

// The window's verdict on the client bundle it last read, beside the bundle (docs/ui-configuration.md, "Changing the UI
// live"): `{"bundle": stamp, "applied": bool, "why": text}`. The window writes it when it takes an edit or refuses one;
// `nexus-policy apply client` reads it for the bundle it wrote, so whoever made the edit gets the window's reason back
// (the owner, 2026-12-04: "yes. if you can't update it, you fall back and try again.").
pub const VERDICT_FILE: &str = "policy.verdict.json";

// A bundle's stamp in a verdict: FNV-1a over its bytes, 16 hex digits. Names the bytes, never a secret.
pub fn stamp(bytes: &[u8]) -> String {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for b in bytes {
        h ^= u64::from(*b);
        h = h.wrapping_mul(0x0000_0100_0000_01b3);
    }
    format!("{h:016x}")
}

// The verdict in `dir` for the bundle stamped `stamp`: Some((applied, why)) once the window has said, None while the
// file is absent, unreadable or about another bundle.
pub fn verdict_for(dir: &Path, stamp: &str) -> Option<(bool, String)> {
    verdict_in(&std::fs::read(dir.join(VERDICT_FILE)).ok()?, stamp)
}

// The same, from the file's text.
fn verdict_in(text: &[u8], stamp: &str) -> Option<(bool, String)> {
    let v: Value = serde_json::from_slice(text).ok()?;
    if v.get("bundle")?.as_str()? != stamp {
        return None;
    }
    Some((v.get("applied")?.as_bool()?, v.get("why").and_then(Value::as_str).unwrap_or("").to_owned()))
}

fn verdict_text(stamp: &str, applied: bool, why: &str) -> Result<Vec<u8>> {
    Ok(serde_json::to_vec(&json!({"bundle": stamp, "applied": applied, "why": why}))?)
}

// A command registers before the rename. Keep its stamped answer until the command exits,
// even if the worker refuses a server bundle between two polls of the latest verdict.
// A private directory per invocation lets two commands wait for identical bytes, and dropping
// it removes the reply too. The writer never recreates a departed command's directory.
pub fn await_verdict(dir: &Path, stamp: &str) -> Result<tempfile::TempDir> {
    Ok(tempfile::Builder::new().prefix(&reply_prefix(stamp)).tempdir_in(dir)?)
}

fn reply_prefix(stamp: &str) -> String {
    format!(".policy-wait-{stamp}-")
}

fn write_verdict(dir: &Path, stamp: &str, applied: bool, why: &str) -> Result<()> {
    publish_verdict(dir, stamp, applied, why)?;
    let prefix = reply_prefix(stamp);
    for entry in std::fs::read_dir(dir)? {
        let entry = entry?;
        if !entry.file_name().as_encoded_bytes().starts_with(prefix.as_bytes()) {
            continue;
        }
        // Skip links. A waiter may already have received the latest verdict and exited.
        let path = entry.path();
        match std::fs::symlink_metadata(&path) {
            Ok(meta) if meta.is_dir() => (),
            Ok(_) => continue,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => continue,
            Err(e) => return Err(e.into()),
        }
        if let Err(e) = publish_verdict(&path, stamp, applied, why)
            && path.try_exists()?
        {
            return Err(e);
        }
    }
    Ok(())
}

// Writes the verdict whole or not at all (a rename).
fn publish_verdict(dir: &Path, stamp: &str, applied: bool, why: &str) -> Result<()> {
    let tmp = stage_verdict(dir, stamp, applied, why)?;
    tmp.persist(dir.join(VERDICT_FILE)).context("publishing the policy verdict")?;
    Ok(())
}

// A refusal on the server-bundle worker and a verdict on the frame thread can overlap. Each owns
// its staging file until the rename, even if the other publishes first.
fn stage_verdict(dir: &Path, stamp: &str, applied: bool, why: &str) -> Result<tempfile::NamedTempFile> {
    let mut tmp = tempfile::NamedTempFile::new_in(dir)?;
    tmp.write_all(&verdict_text(stamp, applied, why)?)?;
    Ok(tmp)
}

const BUNDLE_FILE: &str = "policy.bundle.json";

// UiBundle.tla Deliver and LocalEdit: the final comparison and rename are one step relative to
// nexus-policy apply. Lock a stable sibling, since replacing the bundle changes its inode.
// Neither compilation nor the wait for a verdict runs under this lock.
fn publish_bundle(
    dir: &Path,
    expected: Option<&str>,
    replace: impl FnOnce(&Path) -> Result<()>,
) -> Result<bool> {
    let lock = std::fs::File::options()
        .read(true).write(true).create(true).truncate(false)
        .open(dir.join("policy.bundle.lock"))?;
    lock.lock().context("locking the policy bundle")?;
    let path = dir.join(BUNDLE_FILE);
    if let Some(expected) = expected {
        // Match uiBundleStamp: absence and an empty file both have the empty stamp.
        let current = match read(&path) {
            Ok(bytes) if !bytes.is_empty() => stamp(&bytes),
            Ok(_) => String::new(),
            Err(e) if e.downcast_ref::<std::io::Error>()
                .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) => String::new(),
            Err(e) => return Err(e.context("checking the current policy bundle")),
        };
        if current != expected {
            return Ok(false);
        }
    }
    replace(&path)?;
    Ok(true)
}

pub fn apply_bundle(dir: &Path, bytes: &[u8]) -> Result<()> {
    let mut tmp = tempfile::NamedTempFile::new_in(dir)?;
    tmp.write_all(bytes)?;
    tmp.as_file().sync_all()?;
    publish_bundle(dir, None, |path| {
        tmp.persist(path)?;
        Ok(())
    })?;
    #[cfg(unix)]
    std::fs::File::open(dir)?.sync_all()?;
    Ok(())
}

// policy/rules/config.json, built in beside the modules (build.rs watches ../rules).
pub(crate) const SHIPPED_CONFIG: &str = include_str!("../../rules/config.json");

// A Value map silently keeps the last occurrence of a name. Check dashboard names before
// converting to Value, both at profile import and when a window reads a server bundle.
fn config_value<'de, D: serde::Deserializer<'de>>(d: D) -> std::result::Result<Value, D::Error> {
    #[derive(Deserialize)]
    struct Config {
        #[serde(default, deserialize_with = "named_dashboards")]
        dashboards: Option<Value>,
        #[serde(flatten)]
        rest: serde_json::Map<String, Value>,
    }
    let Config { dashboards, mut rest } = Config::deserialize(d)?;
    if let Some(entries) = dashboards {
        rest.insert("dashboards".into(), entries);
    }
    Ok(Value::Object(rest))
}

fn named_dashboards<'de, D: serde::Deserializer<'de>>(d: D) -> std::result::Result<Option<Value>, D::Error> {
    struct Names;
    impl<'de> serde::de::Visitor<'de> for Names {
        type Value = Value;
        fn expecting(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            f.write_str("a map of unique dashboard names")
        }
        fn visit_map<M: serde::de::MapAccess<'de>>(self, mut map: M) -> std::result::Result<Value, M::Error> {
            let mut names = serde_json::Map::new();
            while let Some((name, entry)) = map.next_entry::<String, Value>()? {
                if names.contains_key(&name) {
                    return Err(serde::de::Error::custom(format!("duplicate dashboard name {name:?}")));
                }
                names.insert(name, entry);
            }
            Ok(Value::Object(names))
        }
    }
    d.deserialize_map(Names).map(Some)
}

pub fn read_config(bytes: &[u8]) -> Result<Value> {
    let mut d = serde_json::Deserializer::from_slice(bytes);
    let value = config_value(&mut d)?;
    d.end()?;
    Ok(value)
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Bundle {
    pub version: u32,
    pub side: String,
    pub sources: BTreeMap<String, String>,
    #[serde(deserialize_with = "config_value")]
    pub config: Value,
}

fn defaults(side: &str) -> Result<Bundle> {
    let files: &[(&str, &str)] = include!(concat!(env!("OUT_DIR"), "/rules.rs"));
    let other = if side == "server" {
        "client.star"
    } else {
        "server.star"
    };
    Ok(Bundle {
        version: 1,
        side: side.to_owned(),
        sources: files
            .iter()
            .filter(|(name, _)| *name != other)
            .map(|(name, text)| (name.to_string(), text.to_string()))
            .collect(),
        // The shipped config.json is the defaults' config, as `nexus-policy apply` passes it with the
        // shipped modules: a host with no applied bundle (a new install, iOS) runs exactly what an
        // apply of the shipped profile would.
        config: read_config(SHIPPED_CONFIG.as_bytes()).context("the shipped policy/rules/config.json")?,
    })
}

// What `nexus-policy apply <side> policy/rules` writes from this build's commit: the side's entry point and every
// module it loads, with the shipped config.json. An applied bundle that is anything else runs in place of the rules
// this binary packages, so the hosts say so when they start.
const PACKAGED_CONFIG: &str = include_str!("../../rules/config.json");

pub fn packaged(side: &str) -> Result<Bundle> {
    let files: &[(&str, &str)] = include!(concat!(env!("OUT_DIR"), "/rules.rs"));
    let all: BTreeMap<&str, &str> = files.iter().copied().collect();
    let mut sources = BTreeMap::new();
    let mut pending = vec![format!("{side}.star")];
    while let Some(name) = pending.pop() {
        if sources.contains_key(&name) {
            continue;
        }
        let text = all
            .get(name.as_str())
            .ok_or_else(|| anyhow!("the packaged rules lack {name}"))?;
        let ast = AstModule::parse(&name, text.to_string(), &Dialect::Standard)
            .map_err(|e| anyhow!("{e}"))?;
        pending.extend(ast.loads().into_iter().map(|l| l.module_id.to_owned()));
        sources.insert(name, text.to_string());
    }
    Ok(Bundle {
        version: 1,
        side: side.to_owned(),
        sources,
        config: read_config(PACKAGED_CONFIG.as_bytes()).context("reading the packaged config.json")?,
    })
}

// The first way an applied bundle differs from the packaged one, by content, or None when they are the same.
pub fn difference(applied: &[u8], side: &str) -> Result<Option<String>> {
    let expected = packaged(side)?;
    let applied: Bundle = match serde_json::from_slice(applied) {
        Ok(bundle) => bundle,
        Err(e) => return Ok(Some(format!("it is not a policy bundle ({e})"))),
    };
    if applied.version != expected.version || applied.side != expected.side {
        return Ok(Some(format!("it is not a version 1 {side} bundle")));
    }
    for (name, text) in &expected.sources {
        match applied.sources.get(name) {
            None => return Ok(Some(format!("it lacks {name}"))),
            Some(t) if t != text => return Ok(Some(format!("its {name} differs"))),
            Some(_) => {}
        }
    }
    if let Some(name) = applied.sources.keys().find(|n| !expected.sources.contains_key(*n)) {
        return Ok(Some(format!("it has {name}, which this build does not package")));
    }
    if applied.config != expected.config {
        return Ok(Some("its config differs from policy/rules/config.json".to_owned()));
    }
    Ok(None)
}

pub fn read(path: &Path) -> Result<Vec<u8>> {
    ensure!(
        path.symlink_metadata()?.is_file(),
        "expected a regular file: {}",
        path.display()
    );
    let mut data = Vec::new();
    std::fs::File::open(path)?
        .take(LIMIT as u64 + 1)
        .read_to_end(&mut data)?;
    ensure!(data.len() <= LIMIT, "file exceeds {LIMIT} bytes");
    Ok(data)
}

fn bounded(eval: &mut Evaluator) -> Result<()> {
    eval.set_max_tick_count(50_000)?;
    eval.set_max_heap_size(2 * 1024 * 1024)?;
    Ok(())
}

fn compile(
    name: &str,
    bundle: &Bundle,
    done: &mut HashMap<String, FrozenModule>,
    visiting: &mut HashSet<String>,
    counted: &mut usize,
) -> Result<FrozenModule> {
    let opposite = if bundle.side == "server" {
        "client"
    } else {
        "server"
    };
    ensure!(
        name != format!("{opposite}.star") && !name.starts_with(&format!("{opposite}/")),
        "{} cannot import {name}",
        bundle.side
    );
    if let Some(module) = done.get(name) {
        return Ok(module.clone());
    }
    ensure!(visiting.insert(name.to_owned()), "cyclic load of {name}");
    let source = bundle
        .sources
        .get(name)
        .ok_or_else(|| anyhow!("module {name} is absent from the bundle"))?;
    let ast =
        AstModule::parse(name, source.clone(), &Dialect::Standard).map_err(|e| anyhow!("{e}"))?;
    let mut imports = Vec::new();
    for load in ast.loads() {
        imports.push((
            load.module_id.to_owned(),
            compile(load.module_id, bundle, done, visiting, counted)?,
        ));
    }
    let frozen = Module::with_temp_heap(|module| -> Result<_> {
        let loader = ReturnFileLoader {
            modules: &imports.iter().map(|(n, m)| (n.as_str(), m)).collect(),
        };
        {
            let mut eval = Evaluator::new(&module);
            bounded(&mut eval)?;
            eval.set_loader(&loader);
            eval.eval_module(ast, &Globals::standard())
                .map_err(|e| anyhow!("{e}"))?;
            // What the heap limit counted at the module's end (Evaluator::check_heap_size_limit).
            *counted = (*counted)
                .max(eval.heap().peak_allocated_bytes() + eval.frozen_heap().allocated_bytes());
        }
        module
            .freeze_named(FrozenHeapName::User(Box::new(name.to_owned())))
            .map_err(|e| anyhow!("{e:?}"))
    })?;
    visiting.remove(name);
    done.insert(name.to_owned(), frozen.clone());
    Ok(frozen)
}

// A bundle's modules compiled on a thread of their own, which ends with the compile. Starlark keeps the unused tails
// of each thread's frozen-heap chunks for the next frozen heap made on that thread (its per-thread chunk cache), and a
// heap counts every chunk it takes whole: a compile on a thread that had compiled before (a window's main thread, the
// policy watcher) counted chunks earlier heaps left, and the heap limit (bounded) read them as this policy's memory.
// The shipped client rules counted from 130 KiB to 523 KiB, by what had run on the thread before, the server's from
// 96 KiB to 585 KiB, and once past the 2 MiB limit on a macOS runner (travel_keys_unit, 2026-12-04: "Heap memory limit
// of 2097152 bytes exceeded"). A fresh thread isolates the bundle from earlier compiles. Its modules still share a
// chunk cache, so the shipped load order matters. The stack is the main thread's 8 MiB.
fn compile_alone(side: &str, bundle: &Bundle, counted: &mut usize) -> Result<FrozenModule> {
    thread::scope(|scope| {
        thread::Builder::new()
            .name("nexus-policy-compile".into())
            .stack_size(8 * 1024 * 1024)
            .spawn_scoped(scope, || {
                compile(&format!("{side}.star"), bundle, &mut HashMap::new(), &mut HashSet::new(), counted)
            })?
            .join()
            .unwrap_or_else(|_| Err(anyhow!("policy compiler panicked")))
    })
}

pub struct Program {
    module: FrozenModule,
    config: Value,
    application: FrozenModule,
    // The most memory the heap limit counted for one of its modules' compiles (compile_alone), read by the tests.
    #[cfg_attr(not(test), allow(dead_code))]
    counted: usize,
}

// The names a policy read and wrote before nexus called its AIs "AI" (docs/policy.md, "Names before AI"): the tab
// kind and context key "friend", now "ai", and the directory "nova_friends", now "nova_ais". The host no longer
// produces them, so a policy using them would quietly never match: it is refused, naming the place and the new name.
// The words stay here only.
const OLD_NAMES: [(&str, &str); 2] = [("friend", "ai"), ("nova_friends", "nova_ais")];

fn old_name_in_config(value: &Value, at: &str) -> Option<String> {
    match value {
        Value::String(text) => OLD_NAMES
            .iter()
            .find(|(old, _)| text == old)
            .map(|(old, new)| format!("config.json{at} is \"{old}\"; it is \"{new}\" now")),
        Value::Array(items) => items
            .iter()
            .enumerate()
            .find_map(|(i, v)| old_name_in_config(v, &format!("{at}[{i}]"))),
        Value::Object(map) => map.iter().find_map(|(k, v)| {
            OLD_NAMES
                .iter()
                .find(|(old, _)| k == old)
                .map(|(old, new)| format!("config.json{at} has the key \"{old}\"; it is \"{new}\" now"))
                .or_else(|| old_name_in_config(v, &format!("{at}.{k}")))
        }),
        _ => None,
    }
}

fn old_names(bundle: &Bundle) -> Result<()> {
    for (file, text) in &bundle.sources {
        for (n, line) in text.lines().enumerate() {
            for (old, new) in OLD_NAMES {
                if line.contains(&format!("\"{old}\"")) || line.contains(&format!("'{old}'")) {
                    bail!(
                        "{file}:{}: \"{old}\" is \"{new}\" since nexus calls its AIs \"AI\"; rename it there \
                         (docs/policy.md, \"Names before AI\") and apply the policy again",
                        n + 1
                    );
                }
            }
        }
    }
    // "nova_ais" is nova-config's snapshot, put in by the host (compile_directory_revision), not the fork's.
    let mut config = bundle.config.clone();
    if let Some(map) = config.as_object_mut() {
        map.remove("nova_ais");
    }
    if let Some(found) = old_name_in_config(&config, "") {
        bail!(
            "{found}, since nexus calls its AIs \"AI\"; rename it there (docs/policy.md, \"Names before AI\") \
             and apply the policy again"
        );
    }
    Ok(())
}

impl Program {
    pub fn new(bundle: Bundle, side: &str) -> Result<Self> {
        ensure!(
            matches!(side, "client" | "server") && bundle.side == side && bundle.version == 1,
            "expected a version 1 {side} policy"
        );
        old_names(&bundle)?;
        ensure!(
            bundle.config.is_object() && bundle.sources.len() <= 128,
            "expected a config object and at most 128 source files"
        );
        let mut counted = 0;
        let module = compile_alone(side, &bundle, &mut counted)?;
        let decider = module.get_option("decide")?;
        let handler = module.get_option("handle")?;
        ensure!(
            decider.is_some() || handler.is_some(),
            "export handle(event, state, config) or decide(event, context, config)"
        );
        for function in [&decider, &handler].into_iter().flatten() {
            ensure!(
                function.value().get_type() == "function",
                "application entry points must be functions"
            );
        }
        let fallback = if decider.is_none() || handler.is_none() {
            compile_alone(side, &defaults(side)?, &mut counted)?
        } else {
            module.clone()
        };
        Ok(Self {
            application: if handler.is_some() {
                module.clone()
            } else {
                fallback.clone()
            },
            module: if decider.is_some() { module } else { fallback },
            config: bundle.config,
            counted,
        })
    }

    pub fn decide(&self, event: &str, context: Value) -> Result<String> {
        let (entry, event) = match event.strip_prefix("app.") {
            Some(name) => ("handle", name),
            None => ("decide", event),
        };
        self.call(entry, event, context)
    }

    fn call(&self, entry: &str, event: &str, context: Value) -> Result<String> {
        ensure!(context.is_object(), "context must be a JSON object");
        Module::with_temp_heap(|module| {
            let source = if entry == "handle" {
                &self.application
            } else {
                &self.module
            };
            let function = module.heap().access_owned_frozen_value(&source.get(entry)?);
            let heap = module.heap();
            let args = [
                heap.alloc(event),
                heap.alloc(context),
                heap.alloc(&self.config),
            ];
            let mut eval = Evaluator::new(&module);
            bounded(&mut eval)?;
            let answer = eval
                .eval_function(function, &args, &[])
                .map_err(|e| anyhow!("{e}"))?;
            let mut output = Vec::new();
            serde_json::to_writer(Limited(&mut output), &answer)?;
            Ok(String::from_utf8(output)?)
        })
    }
}

struct Limited<'a>(&'a mut Vec<u8>);
impl Write for Limited<'_> {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        if self.0.len() + buf.len() > 256 * 1024 {
            return Err(std::io::Error::other("answer exceeds 256 KiB"));
        }
        self.0.extend_from_slice(buf);
        Ok(buf.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

fn message(s: String) -> *mut c_char {
    CString::new(s.replace('\0', " ")).unwrap().into_raw()
}

unsafe fn arg<'a>(s: *const c_char) -> Result<&'a str> {
    if s.is_null() {
        bail!("missing argument");
    }
    Ok(unsafe { CStr::from_ptr(s) }.to_str()?)
}

pub struct Host {
    side: String,
    active: Option<(Option<Vec<u8>>, Program)>,
    // The program in use before the last one adopted (refresh, adopt): what reject goes back to when the window finds
    // the new one's answer invalid, so a bad edit is refused whole and the last good program stays.
    previous: Option<(Option<Vec<u8>>, Program)>,
    watch: Option<Watch>,
    generation: u64,
    // The bundle's path (watch, adopt), and the stamps of the bundles of `active` and `previous`, for the verdict.
    path: Option<String>,
    stamp: Option<String>,
    previous_stamp: Option<String>,
}

// What the window's policy reader last read: the bundle, the Nova AI directory beside it, and the person's
// customization layer beside it (ui_layer.rs).
type Input = (Option<Vec<u8>>, Option<Vec<u8>>, Option<Vec<u8>>);

// The reader's memory between reads. It compiles an input once: one it applied is not compiled again, and neither is
// one it rejected, until the files change (an invalid bundle was compiled every 250 ms until it was edited).
struct Reader {
    applied: Input,
    rejected: Option<Input>,
}

impl Reader {
    fn new(applied: Input) -> Self {
        Self {
            applied,
            rejected: None,
        }
    }

    // Some(program) when `now` is new and compiles; None when there is nothing new to compile; the error when `now` is
    // new and does not compile, which is said once.
    fn read<P>(
        &mut self,
        now: Input,
        compile: impl FnOnce(&Input) -> Result<P>,
    ) -> Result<Option<P>> {
        if now == self.applied || self.rejected.as_ref() == Some(&now) {
            return Ok(None);
        }
        match compile(&now) {
            Ok(program) => {
                self.applied = now;
                self.rejected = None;
                Ok(Some(program))
            }
            Err(e) => {
                self.rejected = Some(now);
                Err(e)
            }
        }
    }
}

struct Watch {
    stop: mpsc::Sender<()>,
    thread: Option<JoinHandle<()>>,
    pending: Arc<Mutex<Option<(Program, Option<String>)>>>,
}

impl Drop for Watch {
    fn drop(&mut self) {
        let _ = self.stop.send(());
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

fn read_revision(path: &str) -> Result<Option<Vec<u8>>> {
    Ok(if path.is_empty() {
        None
    } else {
        match read(Path::new(path)) {
            Ok(bytes) => Some(bytes),
            Err(e)
                if e.downcast_ref::<std::io::Error>()
                    .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) =>
            {
                None
            }
            Err(e) => return Err(e.context(format!("reading {path}"))),
        }
    })
}

fn compile_revision(bytes: &Option<Vec<u8>>, side: &str) -> Result<Program> {
    compile_inputs(bytes, side, None, None)
}

// The bundle (none: the packaged rules), with the Nova AI directory put in its config and the person's customization
// layer merged over its config (ui_layer.rs), compiled.
fn compile_inputs(
    bytes: &Option<Vec<u8>>,
    side: &str,
    directory: Option<&[u8]>,
    layer: Option<&[u8]>,
) -> Result<Program> {
    let mut bundle = match bytes {
        Some(bytes) => serde_json::from_slice(bytes).context("reading policy bundle")?,
        None => defaults(side)?,
    };
    if let Some(directory) = directory {
        let mut data: Value =
            serde_json::from_slice(directory).context("reading Nova AI directory")?;
        ensure!(data.is_object(), "expected a Nova AI directory object");
        // nova-config's snapshot keys its rows "friends"; the word stays only at this boundary, and policy reads "ais".
        if let Some(rows) = data.as_object_mut().and_then(|o| o.remove("friends")) {
            data["ais"] = rows;
        }
        bundle.config["nova_ais"] = data;
    }
    if layer.is_some() {
        let settings = ui_layer::read_layer(layer)?;
        ui_layer::merge(&mut bundle.config, &settings);
    }
    Program::new(bundle, side)
}

impl Host {
    fn load(&mut self, path: &str) -> Result<()> {
        let revision = read_revision(path)?;
        if self
            .active
            .as_ref()
            .is_none_or(|(bytes, _)| *bytes != revision)
        {
            let program = compile_revision(&revision, &self.side)?;
            self.active = Some((revision, program));
        }
        Ok(())
    }

    // Load the initial window application before its first frame. A worker owns all
    // subsequent filesystem access and compilation. Only frozen modules cross threads.
    fn watch(&mut self, path: String) -> Result<()> {
        let (stop, stopping) = mpsc::channel();
        let pending = Arc::new(Mutex::new(None));
        let publish = Arc::clone(&pending);
        self.load("")?;
        if let Err(e) = self.load(&path) {
            eprintln!("nexus: client policy: {e:#}");
        }
        let side = self.side.clone();
        let initial = self.active.as_ref().unwrap().0.clone();
        self.path = Some(path.clone());
        self.stamp = initial.as_deref().map(stamp);
        // nova-config friend watch writes nova-friends.json: its name, so the word stays only at this boundary.
        let directory_path = Path::new(&path).with_file_name("nova-friends.json");
        let directory_path = directory_path
            .to_str()
            .context("invalid directory path")?
            .to_owned();
        let layer_path = Path::new(&path).with_file_name(ui_layer::LAYER_FILE);
        let layer_path = layer_path.to_str().context("invalid layer path")?.to_owned();
        let mut initial_directory = None;
        let mut initial_layer = None;
        let initial_load = (|| -> Result<()> {
            let directory = read_revision(&directory_path)?;
            let layer = read_revision(&layer_path)?;
            if directory.is_some() || layer.is_some() {
                let program = compile_inputs(&initial, &side, directory.as_deref(), layer.as_deref())?;
                self.active = Some((initial.clone(), program));
                initial_directory = directory;
                initial_layer = layer;
            }
            Ok(())
        })();
        if let Err(e) = initial_load {
            eprintln!("nexus: Nova AI directory or customization layer: {e:#}");
        }
        let worker = thread::Builder::new()
            .name("nexus-policy".into())
            .spawn(move || {
                let mut reader = Reader::new((initial, initial_directory, initial_layer));
                let mut last_error = None;
                while matches!(
                    stopping.recv_timeout(Duration::from_millis(250)),
                    Err(mpsc::RecvTimeoutError::Timeout)
                ) {
                    let result = (|| -> Result<()> {
                        let now = (
                            read_revision(&path)?,
                            read_revision(&directory_path)?,
                            read_revision(&layer_path)?,
                        );
                        let read = now.0.as_deref().map(stamp);
                        if let Some(program) = reader.read(now, |(bytes, directory, layer)| {
                            compile_inputs(bytes, &side, directory.as_deref(), layer.as_deref())
                        })? {
                            *publish.lock().unwrap() = Some((program, read));
                        }
                        Ok(())
                    })();
                    let error = result.err().map(|e| format!("{e:#}"));
                    if error != last_error
                        && let Some(e) = &error
                    {
                        eprintln!("nexus: client policy: {e}");
                    }
                    last_error = error;
                }
            })?;
        self.watch = Some(Watch {
            stop,
            thread: Some(worker),
            pending,
        });
        Ok(())
    }

    fn refresh(&mut self) -> u64 {
        if let Some(watch) = &self.watch
            && let Ok(mut pending) = watch.pending.try_lock()
            && let Some((program, read)) = pending.take()
        {
            self.previous = self.active.replace((None, program));
            self.previous_stamp = std::mem::replace(&mut self.stamp, read);
            self.generation += 1;
        }
        self.generation
    }

    // Adopt the bundle at path now, on the caller's thread, as the watcher would at its next read: compiled with the
    // customization layer beside it (or the layer's text given), then in use from the next decide, the generation moved
    // on. For a caller with no watcher (tests, and a change checked before it is written: no thread, no time).
    fn adopt(&mut self, path: &str, layer: Option<&str>) -> Result<u64> {
        let layer = match layer {
            Some(text) => Some(text.as_bytes().to_vec()),
            None if path.is_empty() => None,
            None => read_revision(
                Path::new(path).with_file_name(ui_layer::LAYER_FILE).to_str().context("invalid layer path")?,
            )?,
        };
        let bytes = read_revision(path)?;
        let program = compile_inputs(&bytes, &self.side, None, layer.as_deref())?;
        self.previous = self.active.replace((None, program));
        self.previous_stamp = std::mem::replace(&mut self.stamp, bytes.as_deref().map(stamp));
        if !path.is_empty() {
            self.path = Some(path.to_owned());
        }
        self.generation += 1;
        Ok(self.generation)
    }

    // Go back to the program in use before the last one adopted; false when there is none. The generation stays: the
    // watcher's reader keeps the refused bundle as read, so it is not adopted again until its files change.
    fn reject(&mut self) -> bool {
        match self.previous.take() {
            Some(previous) => {
                self.active = Some(previous);
                self.stamp = self.previous_stamp.take();
                true
            }
            None => false,
        }
    }

    // The window's verdict on the program in use (its bundle read from `path`): taken, or refused and why. Written
    // beside the bundle for `nexus-policy apply` (VERDICT_FILE); nothing when there is no bundle (the packaged rules).
    fn verdict(&self, applied: bool, why: &str) -> Result<()> {
        if let (Some(path), Some(stamp)) = (&self.path, &self.stamp) {
            let dir = Path::new(path).parent().filter(|d| !d.as_os_str().is_empty()).unwrap_or(Path::new("."));
            write_verdict(dir, stamp, applied, why)?;
        }
        Ok(())
    }

    fn decide(&mut self, path: &str, event: &str, context: Value) -> Result<String> {
        if self.watch.is_none() {
            self.load(path)?;
        }
        self.active.as_ref().unwrap().1.decide(event, context)
    }
}

// C++ owns one host per process and calls it from its owner thread. The caller
// owns returned strings and releases them with nexus_star_free_v1.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_open_v1(
    side: *const c_char,
    err: *mut *mut c_char,
) -> *mut Host {
    let result = std::panic::catch_unwind(|| unsafe {
        let side = arg(side)?;
        ensure!(matches!(side, "client" | "server"), "unknown policy side");
        Ok(Host {
            side: side.to_string(),
            active: None,
            previous: None,
            watch: None,
            generation: 0,
            path: None,
            stamp: None,
            previous_stamp: None,
        })
    })
    .unwrap_or_else(|_| Err(anyhow!("policy compiler panicked")));
    match result {
        Ok(p) => Box::into_raw(Box::new(p)),
        Err(e) => {
            unsafe { *err = message(format!("{e:#}")) };
            std::ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_watch_v1(p: *mut Host, path: *const c_char) -> *mut c_char {
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe {
        (*p).watch(arg(path)?.to_owned())
    }))
    .unwrap_or_else(|_| Err(anyhow!("policy watcher panicked")));
    result
        .err()
        .map(|e| message(format!("{e:#}")))
        .unwrap_or(std::ptr::null_mut())
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_refresh_v1(p: *mut Host) -> u64 {
    unsafe { (*p).refresh() }
}

// The new generation, or 0 with `err` saying why the bundle at `path` was not adopted (the program in use stays).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_adopt_v1(
    p: *mut Host,
    path: *const c_char,
    layer: *const c_char,
    err: *mut *mut c_char,
) -> u64 {
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe {
        let layer = if layer.is_null() { None } else { Some(arg(layer)?) };
        (*p).adopt(arg(path)?, layer)
    }))
    .unwrap_or_else(|_| Err(anyhow!("policy adoption panicked")));
    match result {
        Ok(generation) => generation,
        Err(e) => {
            unsafe { *err = message(format!("{e:#}")) };
            0
        }
    }
}

// The validated server file is published only over the version checked by the window.
// False with no error means that an intervening local apply owns the bundle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_publish_v1(
    home: *const c_char,
    expected: *const c_char,
    err: *mut *mut c_char,
) -> bool {
    let result = std::panic::catch_unwind(|| unsafe {
        let dir = Path::new(arg(home)?);
        publish_bundle(dir, Some(arg(expected)?), |path| {
            std::fs::rename(dir.join("policy.bundle.json.server"), path)
                .context("installing the checked server bundle")
        })
    })
    .unwrap_or_else(|_| Err(anyhow!("policy publication panicked")));
    match result {
        Ok(taken) => taken,
        Err(e) => {
            unsafe { *err = message(format!("{e:#}")) };
            false
        }
    }
}

// The window's verdict on the program in use, written beside its bundle (Host::verdict); null, or why it could not be.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_verdict_v1(p: *mut Host, applied: bool, why: *const c_char) -> *mut c_char {
    let result = (|| -> Result<()> {
        let host = unsafe { p.as_ref() }.context("no policy host")?;
        host.verdict(applied, unsafe { arg(why) }?)
    })();
    match result {
        Ok(()) => std::ptr::null_mut(),
        Err(e) => message(format!("{e:#}")),
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_reject_v1(p: *mut Host) -> bool {
    unsafe { (*p).reject() }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_call_v1(
    p: *mut Host,
    path: *const c_char,
    event: *const c_char,
    json: *const c_char,
    err: *mut *mut c_char,
) -> *mut c_char {
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe {
        (*p).decide(arg(path)?, arg(event)?, serde_json::from_str(arg(json)?)?)
    }))
    .unwrap_or_else(|_| Err(anyhow!("policy evaluation panicked")));
    match result {
        Ok(s) => message(s),
        Err(e) => {
            unsafe { *err = message(format!("{e:#}")) };
            std::ptr::null_mut()
        }
    }
}

// The person's customization layer in the client home `dir` (ui_layer.rs, docs/ui-configuration.md "Changing the UI by
// talking to an AI"). `request` is JSON: {"verb": "show", "key"?} | {"verb": "history"} | {"verb": "set", "key",
// "value", "who", "ai", "time"} | {"verb": "unset", "key", ...} | {"verb": "undo", ...}. A change is planned, then
// checked by `check` with the whole candidate layer's text (the window's own validator: it answers null when the
// window takes it, or why not, a string the caller keeps alive until its next call), and only then written: the layer
// atomically, then one line of history. The running window adopts it at its next frame. The answer is JSON, never
// null: {"ok": true, ...} or {"ok": false, "why": "..."}; a refused change writes nothing.
pub type UiCheck = unsafe extern "C" fn(*mut std::ffi::c_void, *const c_char) -> *const c_char;

fn ui_call(dir: &str, request: &Value, mut check: impl FnMut(&str) -> Option<String>) -> Result<Value> {
    let dir = Path::new(dir);
    let path = |name: &str| -> Result<String> {
        Ok(dir.join(name).to_str().context("invalid client directory")?.to_owned())
    };
    let layer_path = path(ui_layer::LAYER_FILE)?;
    let history_path = path(ui_layer::HISTORY_FILE)?;
    let settings = ui_layer::read_layer(read_revision(&layer_path)?.as_deref())?;
    let history_bytes = read_revision(&history_path)?;
    let history = ui_layer::read_history(
        history_bytes.as_deref().map(std::str::from_utf8).transpose().context("ui-layer-history.jsonl is not UTF-8")?,
    )?;
    match request.get("verb").and_then(Value::as_str) {
        Some("show") => {
            // The config under the layer: the applied bundle's, else the packaged one.
            let shipped = match read_revision(&path("policy.bundle.json")?)? {
                Some(bytes) => serde_json::from_slice::<Bundle>(&bytes).context("reading policy.bundle.json")?.config,
                None => serde_json::from_str(SHIPPED_CONFIG)?,
            };
            let key = request.get("key").and_then(Value::as_str).filter(|k| !k.is_empty());
            Ok(json!({"ok": true, "show": ui_layer::show(&shipped, &settings, key)?}))
        }
        Some("history") => Ok(json!({"ok": true, "history": history})),
        _ => {
            let plan = ui_layer::plan(&settings, &history, request)?;
            let text = ui_layer::layer_text(&plan.settings);
            if let Some(why) = check(&text) {
                bail!("the window refuses it: {why}. Nothing changed; the last good setting stays");
            }
            let mut file = tempfile::NamedTempFile::new_in(dir).context("writing ui-layer.json")?;
            file.write_all(text.as_bytes()).context("writing ui-layer.json")?;
            file.as_file().sync_all().context("writing ui-layer.json")?;
            file.persist(&layer_path).context("writing ui-layer.json")?;
            let mut log = std::fs::OpenOptions::new()
                .create(true)
                .append(true)
                .open(&history_path)
                .context("writing ui-layer-history.jsonl")?;
            writeln!(log, "{}", plan.entry).context("writing ui-layer-history.jsonl")?;
            Ok(json!({"ok": true, "text": plan.text, "entry": plan.entry}))
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_ui_v1(
    dir: *const c_char,
    request: *const c_char,
    check: Option<UiCheck>,
    context: *mut std::ffi::c_void,
) -> *mut c_char {
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe {
        let request: Value = serde_json::from_str(arg(request)?).context("the request is not JSON")?;
        ui_call(arg(dir)?, &request, |candidate| {
            let check = check?;
            let text = CString::new(candidate).ok()?;
            let why = check(context, text.as_ptr());
            if why.is_null() { None } else { Some(CStr::from_ptr(why).to_string_lossy().into_owned()) }
        })
    }))
    .unwrap_or_else(|_| Err(anyhow!("the customization layer panicked")));
    message(
        match result {
            Ok(answer) => answer,
            Err(e) => json!({"ok": false, "why": format!("{e:#}")}),
        }
        .to_string(),
    )
}

// Null when no bundle is at `path` or it is the one this build packages; otherwise why it is not, one line.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_stale_v1(side: *const c_char, path: *const c_char) -> *mut c_char {
    let result = std::panic::catch_unwind(|| unsafe {
        let side = arg(side)?;
        ensure!(matches!(side, "client" | "server"), "unknown policy side");
        match read_revision(arg(path)?)? {
            None => Ok(None),
            Some(bytes) => difference(&bytes, side),
        }
    })
    .unwrap_or_else(|_| Err(anyhow!("policy comparison panicked")));
    match result {
        Ok(None) => std::ptr::null_mut(),
        Ok(Some(why)) => message(why),
        Err(e) => message(format!("it could not be compared: {e:#}")),
    }
}

// The bundle `nexus-policy apply <side> policy/rules` writes from this build's commit, as JSON.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_packaged_v1(side: *const c_char, err: *mut *mut c_char) -> *mut c_char {
    let result = std::panic::catch_unwind(|| unsafe {
        let side = arg(side)?;
        ensure!(matches!(side, "client" | "server"), "unknown policy side");
        Ok(serde_json::to_string(&packaged(side)?)?)
    })
    .unwrap_or_else(|_| Err(anyhow!("policy packaging panicked")));
    match result {
        Ok(s) => message(s),
        Err(e) => {
            unsafe { *err = message(format!("{e:#}")) };
            std::ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_close_v1(p: *mut Host) {
    if !p.is_null() {
        drop(unsafe { Box::from_raw(p) });
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_free_v1(p: *mut c_char) {
    if !p.is_null() {
        drop(unsafe { CString::from_raw(p) });
    }
}

// Split the two writes at publication to exercise the interleavings without a scheduler.
#[cfg(test)]
mod publication_tests {
    use super::*;

    #[test]
    fn overlapping_verdicts_publish_only_their_own_bytes() -> Result<()> {
        let home = tempfile::tempdir()?;
        let dir = home.path();
        // The former shared staging name might still belong to another writer.
        let occupied = dir.join("policy.verdict.json.tmp");
        std::fs::write(&occupied, b"pending")?;
        let frame = stage_verdict(dir, "local", true, "")?;
        write_verdict(dir, "server", false, "bad setting")?;
        assert_eq!(verdict_for(dir, "server"), Some((false, "bad setting".into())));
        assert_eq!(verdict_for(dir, "local"), None);
        frame.persist(dir.join(VERDICT_FILE))?;
        assert_eq!(verdict_for(dir, "local"), Some((true, String::new())));
        assert_eq!(verdict_for(dir, "server"), None);
        assert_eq!(std::fs::read(occupied)?, b"pending");
        assert_eq!(std::fs::read_dir(dir)?.count(), 2);
        Ok(())
    }

    #[test]
    fn a_waiter_keeps_its_answer_across_unrelated_verdicts() -> Result<()> {
        let home = tempfile::tempdir()?;
        let dir = home.path();
        let mine = stamp(b"local");
        let server = stamp(b"server");
        let first = await_verdict(dir, &mine)?;
        let second = await_verdict(dir, &mine)?;
        let other = await_verdict(dir, &server)?;
        assert_eq!(verdict_for(first.path(), &mine), None);
        write_verdict(dir, &mine, true, "")?;
        assert_eq!(verdict_for(other.path(), &mine), None);
        write_verdict(dir, &server, false, "bad setting")?;
        assert_eq!(verdict_for(dir, &mine), None);
        assert_eq!(verdict_for(other.path(), &server), Some((false, "bad setting".into())));
        assert_eq!(verdict_for(first.path(), &mine), Some((true, String::new())));
        drop(first);
        write_verdict(dir, &server, true, "")?;
        assert_eq!(verdict_for(second.path(), &mine), Some((true, String::new())));
        drop(second);
        drop(other);
        assert_eq!(std::fs::read_dir(dir)?.count(), 1);
        Ok(())
    }

    #[test]
    fn local_apply_wins_on_either_side_of_the_server_commit() -> Result<()> {
        let home = tempfile::tempdir()?;
        let dir = home.path();
        let path = dir.join(BUNDLE_FILE);
        apply_bundle(dir, b"old")?;
        let expected = stamp(b"old");

        // A local apply finished during validation. The server must leave its file alone.
        apply_bundle(dir, b"edit")?;
        assert!(!publish_bundle(dir, Some(&expected), |_| panic!("replaced a local edit"))?);
        assert_eq!(read(&path)?, b"edit");

        // The local writer arrives after comparison, immediately before replacement. Its
        // separate handle cannot acquire the publication lock until the server is done.
        let other = std::fs::File::options().read(true).write(true).open(dir.join("policy.bundle.lock"))?;
        assert!(publish_bundle(dir, Some(&stamp(b"edit")), |target| {
            assert!(matches!(other.try_lock(), Err(std::fs::TryLockError::WouldBlock)));
            std::fs::write(target, b"server")?;
            Ok(())
        })?);
        other.try_lock()?;
        drop(other);
        apply_bundle(dir, b"final")?;
        assert_eq!(read(&path)?, b"final");
        Ok(())
    }
}

// The window's policy reader (Reader): no files, no time, no threads. Run by ctest policy_unit_native.
#[cfg(test)]
mod tests {
    use super::*;

    // Starlark reuses chunks between modules compiled on the same thread. Even when each
    // compile starts on a fresh thread, moving a load can exhaust the shipped heap margin.
    // Review the order alongside the measured bytes below (docs/policy.md).
    #[test]
    fn shipped_policy_load_order() {
        let mut sources = defaults("server").unwrap().sources;
        sources.extend(defaults("client").unwrap().sources);
        // These modules ship independently. Their positions are fixed whenever present.
        let commands = sources.contains_key("commands.star");
        let failures = sources.contains_key("server/failures.star");
        for (name, text) in sources {
            let expected = match name.as_str() {
                "server.star" => {
                    let mut loads = vec!["server/conversation.star", "server/wall.star", "server/fleet.star"];
                    if failures {
                        loads.push("server/failures.star");
                    }
                    loads.extend(["server/github.star", "server/credentials.star", "server/housekeeping.star"]);
                    loads
                }
                "server/conversation.star" if commands => vec!["server/sessions.star", "commands.star"],
                "server/conversation.star" => vec!["server/sessions.star"],
                "server/github.star" => vec!["server/git_hosts.star"],
                "server/credentials.star" => vec!["server/git_hosts.star", "server/credentials_services.star"],
                "client.star" => vec!["client/window.star"],
                "client/window.star" if commands => vec!["commands.star", "client/accounts.star"],
                "client/window.star" => vec!["client/accounts.star"],
                _ => vec![],
            };
            let ast = AstModule::parse(&name, text, &Dialect::Standard).unwrap();
            let actual: Vec<_> = ast.loads().into_iter().map(|load| load.module_id).collect();
            assert_eq!(actual, expected, "{name}: recheck the heap margin before changing the load order");
        }
    }

    #[test]
    fn dashboard_names_are_unique_before_map_conversion() {
        let config = r#"{"dashboards":{"Build":{},"Build":{"style":"p{}"}}}"#;
        assert!(read_config(config.as_bytes()).unwrap_err().to_string().contains("duplicate dashboard name"));
        let bundle = format!(r#"{{"version":1,"side":"client","sources":{{}},"config":{config}}}"#);
        assert!(serde_json::from_str::<Bundle>(&bundle).is_err());
        assert_eq!(read_config(SHIPPED_CONFIG.as_bytes()).unwrap(), serde_json::from_str::<Value>(SHIPPED_CONFIG).unwrap());
    }

    // What a compile's heap limit counts (compile_alone): the same for the same rules, whatever this thread compiled
    // before, and far under the limit. Before, a compile on a thread that had compiled counted the chunks those
    // compiles left: the shipped client rules from 130 KiB to 523 KiB over these rounds, the server's to 585 KiB.
    #[test]
    fn a_compile_counts_its_own_memory_whatever_its_thread_did_before() {
        for side in ["client", "server"] {
            // The process's first compile makes Starlark's own statics, whose leftovers it counts: not this test's.
            Program::new(defaults(side).unwrap(), side).unwrap();
            let first = Program::new(defaults(side).unwrap(), side).unwrap().counted;
            eprintln!("{side} policy compile peak: {first} bytes");
            assert!(first > 0 && first < 512 * 1024, "{side} rules: a compile counted {first} bytes, near the 2 MiB limit");
            let mut kept = Vec::new();
            for round in 0..20 {
                // This thread's chunk cache as a long-lived thread's is: compiles made on it, some kept, some dropped.
                let mut ignored = 0;
                let module = super::compile(
                    &format!("{side}.star"),
                    &defaults(side).unwrap(),
                    &mut HashMap::new(),
                    &mut HashSet::new(),
                    &mut ignored,
                )
                .unwrap();
                if round % 2 == 0 {
                    kept.push(module);
                }
                let again = Program::new(defaults(side).unwrap(), side).unwrap().counted;
                assert_eq!(first, again, "{side} rules, round {round}: a compile counted {again} bytes, first {first}");
            }
        }
    }

    fn input(bundle: &str) -> Input {
        (Some(bundle.as_bytes().to_vec()), None, None)
    }

    // A compiler that counts its calls and refuses any bundle that says "bad".
    fn compile(calls: &mut u32) -> impl FnOnce(&Input) -> Result<String> + '_ {
        move |(bytes, _, _)| {
            *calls += 1;
            let text = String::from_utf8(bytes.clone().unwrap_or_default())?;
            ensure!(!text.contains("bad"), "invalid bundle");
            Ok(text)
        }
    }

    #[test]
    fn a_rejected_input_is_compiled_once_until_it_changes() {
        let mut reader = Reader::new(input("good"));
        let mut calls = 0;
        assert!(reader.read(input("good"), compile(&mut calls)).unwrap().is_none());
        assert_eq!(calls, 0, "the applied input is not compiled again");

        assert!(reader.read(input("bad 1"), compile(&mut calls)).is_err());
        for _ in 0..10 {
            assert!(reader.read(input("bad 1"), compile(&mut calls)).unwrap().is_none());
        }
        assert_eq!(calls, 1, "a rejected input is compiled once");

        assert!(reader.read(input("bad 2"), compile(&mut calls)).is_err());
        assert_eq!(calls, 2, "an edit that is still invalid is compiled, and said");

        let program = reader.read(input("good again"), compile(&mut calls)).unwrap();
        assert_eq!(program.as_deref(), Some("good again"), "a fix is applied at once");
        assert_eq!(calls, 3);

        assert!(reader.read(input("bad 2"), compile(&mut calls)).is_err());
        assert_eq!(calls, 4, "going back to a rejected input after a fix compiles it again");
    }

    #[test]
    fn a_change_to_the_directory_alone_is_compiled() {
        let mut reader = Reader::new(input("good"));
        let mut calls = 0;
        let with_directory = (Some(b"good".to_vec()), Some(b"{}".to_vec()), None);
        assert!(reader.read(with_directory.clone(), compile(&mut calls)).unwrap().is_some());
        assert!(reader.read(with_directory, compile(&mut calls)).unwrap().is_none());
        assert_eq!(calls, 1);
    }

    // A refused edit's reason reaches whoever applied it (nexus-policy apply client): the verdict the window writes is
    // read back for that bundle's stamp alone, a taken one says so, and another bundle's verdict is no answer.
    #[test]
    fn a_verdict_is_read_back_for_its_own_bundle() {
        let bad = stamp(b"{\"bad\":1}");
        let good = stamp(b"{\"good\":1}");
        assert_ne!(bad, good);
        assert_eq!(bad.len(), 16);
        let refused = verdict_text(&bad, false, "transcript_style.scanner_motion must be \"ease\" or \"linear\"").unwrap();
        assert_eq!(
            verdict_in(&refused, &bad),
            Some((false, "transcript_style.scanner_motion must be \"ease\" or \"linear\"".to_owned()))
        );
        assert_eq!(verdict_in(&refused, &good), None);
        assert_eq!(verdict_in(&verdict_text(&good, true, "").unwrap(), &good), Some((true, String::new())));
        assert_eq!(verdict_in(b"not json", &good), None);
    }

    // The person's customization layer is read with the bundle: a change to it alone is compiled and adopted.
    #[test]
    fn a_change_to_the_layer_alone_is_compiled() {
        let mut reader = Reader::new(input("good"));
        let mut calls = 0;
        let with_layer = (Some(b"good".to_vec()), None, Some(b"{}".to_vec()));
        assert!(reader.read(with_layer.clone(), compile(&mut calls)).unwrap().is_some());
        assert!(reader.read(with_layer, compile(&mut calls)).unwrap().is_none());
        assert_eq!(calls, 1);
    }
}
