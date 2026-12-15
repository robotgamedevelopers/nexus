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

// policy/rules/config.json, built in beside the modules (build.rs watches ../rules).
pub(crate) const SHIPPED_CONFIG: &str = include_str!("../../rules/config.json");

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Bundle {
    pub version: u32,
    pub side: String,
    pub sources: BTreeMap<String, String>,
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
        config: serde_json::from_str(SHIPPED_CONFIG).context("the shipped policy/rules/config.json")?,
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
        config: serde_json::from_str(PACKAGED_CONFIG).context("reading the packaged config.json")?,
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
    let lmeta = path.symlink_metadata()?;
    ensure!(
        lmeta.is_file(),
        "expected a regular file: {}",
        path.display()
    );
    let file = std::fs::File::open(path)?;
    let fmeta = file.metadata()?;
    ensure!(
        fmeta.is_file(),
        "expected a regular file after open: {}",
        path.display()
    );
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        ensure!(
            lmeta.dev() == fmeta.dev() && lmeta.ino() == fmeta.ino(),
            "file changed concurrently (possible symlink swap): {}",
            path.display()
        );
    }
    let mut data = Vec::new();
    file.take(LIMIT as u64 + 1).read_to_end(&mut data)?;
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
            compile(load.module_id, bundle, done, visiting)?,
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
        }
        module
            .freeze_named(FrozenHeapName::User(Box::new(name.to_owned())))
            .map_err(|e| anyhow!("{e:?}"))
    })?;
    visiting.remove(name);
    done.insert(name.to_owned(), frozen.clone());
    Ok(frozen)
}

pub struct Program {
    module: FrozenModule,
    config: Value,
    application: FrozenModule,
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
        let module = compile(
            &format!("{side}.star"),
            &bundle,
            &mut HashMap::new(),
            &mut HashSet::new(),
        )?;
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
            compile(
                &format!("{side}.star"),
                &defaults(side)?,
                &mut HashMap::new(),
                &mut HashSet::new(),
            )?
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
    pending: Arc<Mutex<Option<Program>>>,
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
                        if let Some(program) = reader.read(now, |(bytes, directory, layer)| {
                            compile_inputs(bytes, &side, directory.as_deref(), layer.as_deref())
                        })? {
                            *publish.lock().unwrap() = Some(program);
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
            && let Some(program) = pending.take()
        {
            self.previous = self.active.replace((None, program));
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
        let program = compile_inputs(&read_revision(path)?, &self.side, None, layer.as_deref())?;
        self.previous = self.active.replace((None, program));
        self.generation += 1;
        Ok(self.generation)
    }

    // Go back to the program in use before the last one adopted; false when there is none. The generation stays: the
    // watcher's reader keeps the refused bundle as read, so it is not adopted again until its files change.
    fn reject(&mut self) -> bool {
        match self.previous.take() {
            Some(previous) => {
                self.active = Some(previous);
                true
            }
            None => false,
        }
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
        })
    })
    .unwrap_or_else(|_| Err(anyhow!("policy compiler panicked")));
    match result {
        Ok(p) => Box::into_raw(Box::new(p)),
        Err(e) => {
            if !err.is_null() {
                unsafe { *err = message(format!("{e:#}")) };
            }
            std::ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_watch_v1(p: *mut Host, path: *const c_char) -> *mut c_char {
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe {
        ensure!(!p.is_null(), "null policy host");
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
    if p.is_null() {
        return 0;
    }
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe { (*p).refresh() })).unwrap_or(0)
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
        ensure!(!p.is_null(), "null policy host");
        let layer = if layer.is_null() { None } else { Some(arg(layer)?) };
        (*p).adopt(arg(path)?, layer)
    }))
    .unwrap_or_else(|_| Err(anyhow!("policy adoption panicked")));
    match result {
        Ok(generation) => generation,
        Err(e) => {
            if !err.is_null() {
                unsafe { *err = message(format!("{e:#}")) };
            }
            0
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_star_reject_v1(p: *mut Host) -> bool {
    if p.is_null() {
        return false;
    }
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe { (*p).reject() })).unwrap_or(false)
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
        ensure!(!p.is_null(), "null policy host");
        (*p).decide(arg(path)?, arg(event)?, serde_json::from_str(arg(json)?)?)
    }))
    .unwrap_or_else(|_| Err(anyhow!("policy evaluation panicked")));
    match result {
        Ok(s) => message(s),
        Err(e) => {
            if !err.is_null() {
                unsafe { *err = message(format!("{e:#}")) };
            }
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
            let (mut log, created_new) = open_history_log_for_append(&history_path)?;
            if let Err(e) = file.persist(&layer_path) {
                if created_new {
                    let _ = std::fs::remove_file(&history_path);
                }
                return Err(e).context("writing ui-layer.json");
            }
            writeln!(log, "{}", plan.entry).context("writing ui-layer-history.jsonl")?;
            Ok(json!({"ok": true, "text": plan.text, "entry": plan.entry}))
        }
    }
}

fn open_history_log_for_append(history_path: &str) -> Result<(std::fs::File, bool)> {
    match std::fs::symlink_metadata(history_path) {
        Ok(hmeta) => {
            ensure!(
                hmeta.is_file(),
                "ui-layer-history.jsonl must be a regular file, not a symlink"
            );
            let log = std::fs::OpenOptions::new()
                .append(true)
                .open(history_path)
                .context("writing ui-layer-history.jsonl")?;
            let fmeta = log.metadata().context("writing ui-layer-history.jsonl")?;
            ensure!(
                fmeta.is_file(),
                "ui-layer-history.jsonl must be a regular file, not a symlink"
            );
            #[cfg(unix)]
            {
                use std::os::unix::fs::MetadataExt;
                ensure!(
                    hmeta.dev() == fmeta.dev() && hmeta.ino() == fmeta.ino(),
                    "ui-layer-history.jsonl changed concurrently (possible symlink swap)"
                );
            }
            Ok((log, false))
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            let log = std::fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(history_path)
                .context("writing ui-layer-history.jsonl")?;
            Ok((log, true))
        }
        Err(e) => Err(e).context("writing ui-layer-history.jsonl"),
    }
}

unsafe fn run_ui_check_ffi(
    check: Option<UiCheck>,
    context: *mut std::ffi::c_void,
    candidate: &str,
) -> Option<String> {
    let check = check?;
    let Ok(text) = CString::new(candidate) else {
        return Some("candidate layer contains NUL byte".to_owned());
    };
    let why = unsafe { check(context, text.as_ptr()) };
    if why.is_null() {
        None
    } else {
        Some(unsafe { CStr::from_ptr(why) }.to_string_lossy().into_owned())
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
        ui_call(arg(dir)?, &request, |candidate| run_ui_check_ffi(check, context, candidate))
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
            if !err.is_null() {
                unsafe { *err = message(format!("{e:#}")) };
            }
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

// The window's policy reader (Reader): no files, no time, no threads. Run by ctest policy_unit_native.
#[cfg(test)]
mod tests {
    use super::*;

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

    #[test]
    fn ffi_handles_null_host_and_null_err_safely() {
        unsafe {
            assert!(nexus_star_open_v1(std::ptr::null(), std::ptr::null_mut()).is_null());
            assert_eq!(nexus_star_refresh_v1(std::ptr::null_mut()), 0);
            assert!(!nexus_star_reject_v1(std::ptr::null_mut()));
            assert_eq!(
                nexus_star_adopt_v1(std::ptr::null_mut(), std::ptr::null(), std::ptr::null(), std::ptr::null_mut()),
                0
            );
            assert!(
                nexus_star_call_v1(
                    std::ptr::null_mut(),
                    std::ptr::null(),
                    std::ptr::null(),
                    std::ptr::null(),
                    std::ptr::null_mut()
                )
                .is_null()
            );
            assert!(nexus_star_packaged_v1(std::ptr::null(), std::ptr::null_mut()).is_null());
            let w = nexus_star_watch_v1(std::ptr::null_mut(), std::ptr::null());
            assert!(!w.is_null());
            nexus_star_free_v1(w);
        }
    }

    #[test]
    fn ui_check_fails_closed_on_embedded_nul() {
        unsafe extern "C" fn always_ok(_ctx: *mut std::ffi::c_void, _text: *const c_char) -> *const c_char {
            std::ptr::null()
        }
        let why = unsafe { run_ui_check_ffi(Some(always_ok), std::ptr::null_mut(), "bad\0layer") };
        assert!(why.is_some(), "embedded NUL must fail closed, never bypass validator");
    }

    #[cfg(unix)]
    #[test]
    fn ui_call_refuses_symlinked_history_and_read_refuses_symlink() {
        let td = tempfile::tempdir().unwrap();
        let target = td.path().join("outside.txt");
        std::fs::write(&target, b"original").unwrap();
        let link = td.path().join("link.json");
        std::os::unix::fs::symlink(&target, &link).unwrap();
        assert!(read(&link).is_err(), "read() must refuse symlinks");

        let hist_link = td.path().join(ui_layer::HISTORY_FILE);
        std::os::unix::fs::symlink(&target, &hist_link).unwrap();
        let req = json!({
            "verb": "set",
            "key": "transcript_style.scanner_motion",
            "value": "linear",
            "who": "glenn",
            "ai": "emma",
            "time": "2026-12-12T00:00:00Z"
        });
        let res = ui_call(td.path().to_str().unwrap(), &req, |_| None);
        assert!(res.is_err(), "ui_call must refuse symlinked history file");
        assert_eq!(std::fs::read(&target).unwrap(), b"original");
        assert!(!td.path().join(ui_layer::LAYER_FILE).exists());
    }

    #[cfg(unix)]
    #[test]
    fn ui_call_toctou_symlink_swap_during_check_writes_nothing() {
        let td = tempfile::tempdir().unwrap();
        let target = td.path().join("outside.txt");
        std::fs::write(&target, b"original").unwrap();
        let hist_link = td.path().join(ui_layer::HISTORY_FILE);
        let req = json!({
            "verb": "set",
            "key": "transcript_style.scanner_motion",
            "value": "linear",
            "who": "glenn",
            "ai": "emma",
            "time": "2026-12-12T00:00:00Z"
        });
        let res = ui_call(td.path().to_str().unwrap(), &req, |_| {
            std::os::unix::fs::symlink(&target, &hist_link).unwrap();
            None
        });
        assert!(res.is_err(), "ui_call must refuse history symlink planted during check");
        assert_eq!(std::fs::read(&target).unwrap(), b"original");
        assert!(
            !td.path().join(ui_layer::LAYER_FILE).exists(),
            "refused ui_call must not leave ui-layer.json persisted on disk"
        );
    }
}
