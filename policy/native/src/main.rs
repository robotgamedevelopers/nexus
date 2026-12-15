use anyhow::{Context, Result, bail, ensure};
use nexus_policy_runtime::{Bundle, LIMIT, Program, apply_bundle, await_verdict, read, stamp, verdict_for};
use std::{
    collections::BTreeMap,
    env,
    io::{self, Read},
    path::{Path, PathBuf},
};

fn bundle(dir: &Path, side: &str) -> Result<Bundle> {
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
        .map_err(|e| anyhow::anyhow!("{e}"))?;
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
        config: nexus_policy_runtime::read_config(&read(&dir.join("config.json"))?)?,
    })
}

fn run() -> Result<()> {
    let args: Vec<String> = env::args().skip(1).collect();
    ensure!(
        (args.len() == 4 && args[0] == "preview")
            || ((args.len() == 3 || args.len() == 4) && args[0] == "apply"),
        "usage: nexus-policy preview client|server RULES EVENT <context.json; nexus-policy apply client|server RULES [HOST-DIR]"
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
        let mut buf = Vec::new();
        io::stdin().take(LIMIT as u64 + 1).read_to_end(&mut buf)?;
        ensure!(buf.len() <= LIMIT, "context too large");
        println!(
            "{}",
            program.decide(&args[3], serde_json::from_slice(&buf)?)?
        );
        return Ok(());
    }
    let dir = if let Some(arg) = args.get(3) {
        PathBuf::from(arg)
    } else {
        let home = env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" })
            .context("missing home directory")?;
        PathBuf::from(home).join(".nexus").join(side)
    };
    if !dir.is_dir() {
        bail!(
            "host directory {} does not exist; start nexus or specify its directory",
            dir.display()
        );
    }
    let path = dir.join("policy.bundle.json");
    let mine = stamp(&bytes);
    let reply = (side == "client").then(|| await_verdict(&dir, &mine)).transpose()?;
    apply_bundle(&dir, &bytes)?;
    if let Some(reply) = reply {
        // The running window reads the bundle within a quarter second and says whether it took it (VERDICT_FILE): a
        // refusal is told here with the window's reason, so the edit can be fixed and applied again; the last good
        // settings stay meanwhile (the owner, 2026-12-04: "yes. if you can't update it, you fall back and try again.").
        let until = std::time::Instant::now() + std::time::Duration::from_secs(3);
        loop {
            // Older windows only write the latest verdict.
            match verdict_for(reply.path(), &mine).or_else(|| verdict_for(&dir, &mine)) {
                Some((true, _)) => {
                    println!("Applied client policy to {}; the window took it", path.display());
                    return Ok(());
                }
                Some((false, why)) => bail!(
                    "the window refused this client policy and keeps the last good settings: {why}. Fix the edit and \
                     apply again"
                ),
                None if std::time::Instant::now() >= until => break,
                None => std::thread::sleep(std::time::Duration::from_millis(100)),
            }
        }
        println!(
            "Applied client policy to {}; no window answered within 3 s (none running here?), so no window has \
             checked it yet: one that runs takes it or refuses it at its next read, and says why on screen",
            path.display()
        );
        return Ok(());
    }
    println!("Applied {} policy to {}", side, path.display());
    Ok(())
}
fn main() {
    if let Err(e) = run() {
        eprintln!("nexus-policy: {e:#}");
        std::process::exit(1);
    }
}
