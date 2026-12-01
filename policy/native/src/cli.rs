//! `nexus policy <verb> ...` (and its compatibility name, nexus-policy): preview a fork's rules on one event, or
//! apply them to a host's directory. Part of the one program (docs/builds.md "One program"): the C++ side
//! (src/policy/cli.cpp) reads stdin and the home directory and writes what this returns; nothing here reads the
//! environment, a clock or a stream, so the C ABI is tested whole on files in the test's own directory.
use crate::{Bundle, LIMIT, Program, message, read};
use anyhow::{Context, Result, anyhow, bail, ensure};
use std::collections::BTreeMap;
use std::ffi::{CStr, c_char};
use std::io::Write;
use std::path::{Path, PathBuf};

pub const USAGE: &str = "usage: nexus policy preview client|server RULES EVENT <context.json; \
nexus policy apply client|server RULES [HOST-DIR]";

/// The bundle of `side` from the rules directory `dir`: its entry point and every module it loads, with config.json.
pub fn bundle(dir: &Path, side: &str) -> Result<Bundle> {
    let mut sources = BTreeMap::new();
    let root = dir
        .canonicalize()
        .with_context(|| format!("opening {}", dir.display()))?;
    let mut pending = vec![format!("{side}.star")];
    let mut total = 0;
    while let Some(name) = pending.pop() {
        if sources.contains_key(&name) {
            continue;
        }
        ensure!(
            name.ends_with(".star")
                && name.split('/').all(|part| !part.is_empty()
                    && part != "."
                    && part != ".."
                    && part
                        .bytes()
                        .all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c))),
            "invalid module name {name}"
        );
        let opposite = if side == "server" { "client" } else { "server" };
        ensure!(
            name != format!("{opposite}.star") && !name.starts_with(&format!("{opposite}/")),
            "{side} cannot import {name}"
        );
        let path = root.join(&name);
        ensure!(
            path.canonicalize()
                .with_context(|| format!("loading {name}"))?
                .starts_with(&root),
            "module {name} lies outside the rules directory"
        );
        let source = String::from_utf8(read(&path).with_context(|| format!("reading {name}"))?)?;
        total += source.len();
        ensure!(
            total <= LIMIT && sources.len() < 128,
            "application exceeds bundle limits"
        );
        let ast = starlark::syntax::AstModule::parse(
            &name,
            source.clone(),
            &starlark::syntax::Dialect::Standard,
        )
        .map_err(|e| anyhow!("{e}"))?;
        pending.extend(
            ast.loads()
                .into_iter()
                .map(|load| load.module_id.to_owned()),
        );
        sources.insert(name, source);
    }
    Ok(Bundle {
        version: 1,
        side: side.to_owned(),
        sources,
        config: serde_json::from_slice(&read(&dir.join("config.json"))?)?,
    })
}

/// Whether `args` (the verb first) is a preview, which alone reads stdin: the caller reads it only then.
pub fn reads_input(args: &[String]) -> bool {
    args.first().is_some_and(|verb| verb == "preview")
}

/// One run: `args` without the program's name (the verb first), `input` what stdin held (a preview's context; at
/// most LIMIT + 1 bytes are needed to refuse one too large), `home` the home directory (apply's default host
/// directory is HOME/.nexus/SIDE; None when there is none). The line to print on success.
pub fn run(args: &[String], input: &[u8], home: Option<&Path>) -> Result<String> {
    ensure!(
        (args.len() == 4 && args[0] == "preview")
            || ((args.len() == 3 || args.len() == 4) && args[0] == "apply"),
        "{USAGE}"
    );
    let side = &args[1];
    ensure!(
        matches!(side.as_str(), "client" | "server"),
        "side must be client or server"
    );
    let b = bundle(Path::new(&args[2]), side)?;
    let bytes = serde_json::to_vec(&b)?;
    ensure!(bytes.len() <= LIMIT, "encoded bundle exceeds {LIMIT} bytes");
    let program = Program::new(b, side)?;
    if args[0] == "preview" {
        ensure!(input.len() <= LIMIT, "context too large");
        return program.decide(&args[3], serde_json::from_slice(input)?);
    }
    let dir = match args.get(3) {
        Some(arg) => PathBuf::from(arg),
        None => home
            .context("missing home directory")?
            .join(".nexus")
            .join(side),
    };
    if !dir.is_dir() {
        bail!(
            "host directory {} does not exist; start Nexus or specify its directory",
            dir.display()
        );
    }
    let path = dir.join("policy.bundle.json");
    let mut tmp = tempfile::NamedTempFile::new_in(&dir)?;
    tmp.write_all(&bytes)?;
    tmp.as_file().sync_all()?;
    tmp.persist(&path)?;
    #[cfg(unix)]
    std::fs::File::open(&dir)?.sync_all()?;
    Ok(format!("Applied {} policy to {}", side, path.display()))
}

/// The most stdin a preview needs read: one byte past the limit, so one too large is refused, never cut short.
#[unsafe(no_mangle)]
pub extern "C" fn nexus_policy_input_limit_v1() -> usize {
    LIMIT + 1
}

/// `nexus policy <args...>` in this process. `argv` holds `argc` arguments without the program's name (the verb
/// first); `input` is stdin's bytes (may be null when `input_len` is 0); `home` the home directory or null. Returns
/// the exit status, 0 or 1; on 0 `*out` is the line to print, on 1 `*err` the error, each freed with
/// nexus_star_free_v1.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nexus_policy_cli_v1(
    argc: usize,
    argv: *const *const c_char,
    input: *const u8,
    input_len: usize,
    home: *const c_char,
    out: *mut *mut c_char,
    err: *mut *mut c_char,
) -> i32 {
    let result = std::panic::catch_unwind(|| unsafe {
        ensure!(argc == 0 || !argv.is_null(), "missing arguments");
        let mut args = Vec::with_capacity(argc);
        for i in 0..argc {
            let a = *argv.add(i);
            ensure!(!a.is_null(), "missing argument {i}");
            args.push(CStr::from_ptr(a).to_str().context("an argument is not UTF-8")?.to_owned());
        }
        let input: &[u8] = if input_len == 0 || input.is_null() {
            &[]
        } else {
            std::slice::from_raw_parts(input, input_len)
        };
        let home = if home.is_null() {
            None
        } else {
            Some(PathBuf::from(CStr::from_ptr(home).to_str().context("the home directory is not UTF-8")?))
        };
        run(&args, input, home.as_deref())
    })
    .unwrap_or_else(|_| Err(anyhow!("the policy command panicked")));
    match result {
        Ok(line) => {
            if !out.is_null() {
                unsafe { *out = message(line) };
            }
            0
        }
        Err(e) => {
            if !err.is_null() {
                unsafe { *err = message(format!("{e:#}")) };
            }
            1
        }
    }
}
