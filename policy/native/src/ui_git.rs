//! The client's private, bare preference archive. Build a one-file tree from the validated bytes.
//! There is no work tree or index to pick up adjacent files, local edits or a caller's staged changes.
//! The window still reads ui-layer.json. A crash between advancing the ref and replacing the file can
//! leave an approved revision in history before the window sees it. Never replay it over a local edit.
use crate::ui_layer::LAYER_FILE;
use anyhow::{Context, Result, ensure};
use serde_json::{Value, json};
use std::fs::File;
use std::io::{ErrorKind, Write};
use std::path::Path;
use std::process::{Command, Stdio};

const REPO: &str = ".ui-layer.git";
const BRANCH: &str = "refs/heads/main";

/// Hold this guard from before reading the layer through history publication.
pub(crate) struct WriterLock(File);

impl Drop for WriterLock {
    fn drop(&mut self) {
        // A concurrent Git spawn can temporarily share this open file description
        // between fork and exec. Closing our descriptor alone can leave the lock
        // held until that child runs. Explicitly unlock before closing instead.
        let _ = self.0.unlock();
    }
}

pub(crate) fn lock(dir: &Path) -> Result<WriterLock> {
    let file = File::options()
        .create(true)
        .truncate(false)
        .read(true)
        .write(true)
        .open(dir.join(".ui-layer.lock"))
        .context("opening the window settings lock")?;
    file.try_lock().context("window settings are busy, try again")?;
    Ok(WriterLock(file))
}

struct Git<'a> {
    dir: &'a Path,
    program: &'a str,
}

impl Git<'_> {
    fn run(&self, args: &[&str], input: &[u8]) -> Result<String> {
        let mut cmd = Command::new(self.program);
        cmd.current_dir(self.dir).env_clear();
        for key in ["PATH", "SystemRoot", "TEMP", "TMP", "TMPDIR"] {
            if let Some(v) = std::env::var_os(key) {
                cmd.env(key, v);
            }
        }
        cmd.env("GIT_DIR", REPO)
            .env("GIT_CONFIG_NOSYSTEM", "1")
            .env("GIT_CONFIG_GLOBAL", if cfg!(windows) { "NUL" } else { "/dev/null" })
            .env("GIT_TERMINAL_PROMPT", "0")
            .args(["-c", "user.name=nexus", "-c", "user.email=nexus@localhost", "-c", "commit.gpgSign=false"])
            .args(["-c", "core.filesRefLockTimeout=0"])
            .args(args)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        #[cfg(test)]
        cmd.env("GIT_AUTHOR_DATE", "2026-01-01T00:00:00Z").env("GIT_COMMITTER_DATE", "2026-01-01T00:00:00Z");
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            cmd.creation_flags(0x08000000); // CREATE_NO_WINDOW
        }
        let mut child = cmd.spawn().context("starting Git for window settings")?;
        let written = child.stdin.take().context("Git input")?.write_all(input);
        let out = child.wait_with_output().context("recording window settings")?;
        ensure!(out.status.success(), "git {} failed: {}", args[0], String::from_utf8_lossy(&out.stderr).trim());
        written.context("writing Git input")?;
        Ok(String::from_utf8(out.stdout)?.trim().to_owned())
    }

    fn parent(&self) -> Result<String> {
        if !self.dir.join(REPO).join("HEAD").try_exists()? {
            self.run(&["init", "--bare", "--quiet", "--template=", "--initial-branch=main"], &[])?;
        }
        self.run(&["for-each-ref", "--format=%(objectname)", BRANCH], &[])
    }

    fn record(&self, parent: &str, text: &str, entry: &Value) -> Result<String> {
        let blob = self.run(&["hash-object", "-w", "--stdin"], text.as_bytes())?;
        let tree = self.run(&["mktree"], format!("100644 blob {blob}\t{LAYER_FILE}\n").as_bytes())?;
        let mut args = vec!["commit-tree", &tree];
        if !parent.is_empty() {
            args.extend(["-p", parent]);
        }
        let by = json!({"who": entry["who"], "ai": entry["ai"], "time": entry["time"]});
        let id = self.run(&args, format!("Update window settings\n\n{by}\n").as_bytes())?;
        // An empty expected parent requires a previously absent ref.
        self.run(&["update-ref", BRANCH, &id, parent], &[])?;
        Ok(id)
    }
}

/// Called once the window accepts the whole layer. False signals file-only publication.
pub(crate) fn publish(dir: &Path, layer_text: &str, entry: &Value) -> Result<bool> {
    publish_with(Git { dir, program: "git" }, layer_text, entry, cfg!(any(target_os = "ios", target_os = "android")))
}

fn publish_with(git: Git<'_>, text: &str, entry: &Value, file_only: bool) -> Result<bool> {
    let mut file = tempfile::NamedTempFile::new_in(git.dir).context("creating a temporary window layer")?;
    file.write_all(text.as_bytes()).context("writing ui-layer.json")?;
    file.as_file().sync_all().context("syncing ui-layer.json")?;
    let path = git.dir.join(LAYER_FILE);
    let parent = if file_only {
        None
    } else {
        match git.parent() {
            Ok(parent) => Some(parent),
            Err(e) if e.downcast_ref::<std::io::Error>().is_some_and(|e| e.kind() == ErrorKind::NotFound) => None,
            Err(e) => return Err(e),
        }
    };
    let Some(parent) = parent else {
        file.persist(path).context("writing ui-layer.json")?;
        return Ok(false);
    };
    let id = git.record(&parent, text, entry)?;
    if let Err(e) = file.persist(path) {
        if parent.is_empty() {
            git.run(&["update-ref", "-d", BRANCH, &id], &[])?;
        } else {
            git.run(&["update-ref", BRANCH, &parent, &id], &[])?;
        }
        return Err(e).context("writing ui-layer.json");
    }
    Ok(true)
}

#[cfg(all(test, not(any(target_os = "ios", target_os = "android"))))]
mod tests {
    use super::*;
    use std::fs;

    const FIRST: &str = r#"{"version":1,"settings":{"overlay_opacity":0.6}}"#;
    const SECOND: &str = r#"{"version":1,"settings":{"overlay_opacity":0.7}}"#;

    #[cfg(unix)]
    #[test]
    fn a_duplicated_descriptor_does_not_extend_the_writer_lock() -> Result<()> {
        let root = tempfile::tempdir()?;
        let dir = root.path();
        let guard = lock(dir)?;
        // Model the child between fork and exec, without scheduling or sleeps.
        let inherited = guard.0.try_clone()?;
        assert!(lock(dir).is_err());
        drop(guard);
        let _next = lock(dir)?;
        drop(inherited);
        assert!(lock(dir).is_err());
        Ok(())
    }

    #[test]
    fn history_holds_only_the_approved_layer() -> Result<()> {
        let root = tempfile::tempdir()?;
        let dir = root.path();
        let git = Git { dir, program: "git" };
        let entry = json!({"who":"tester", "ai":"example", "time":"2026-01-01T00:00:00Z", "extra":"omit me"});
        let guard = lock(dir)?;
        assert!(lock(dir).is_err());
        fs::write(dir.join("policy.bundle.json"), "unrelated")?;
        fs::write(dir.join("ui-layer-history.jsonl"), "unrelated")?;
        assert!(publish(dir, FIRST, &entry)?);
        assert!(publish(dir, SECOND, &entry)?);
        assert_eq!(git.run(&["ls-tree", "--name-only", "HEAD"], &[])?, LAYER_FILE);
        assert_eq!(git.run(&["show", "HEAD^:ui-layer.json"], &[])?, FIRST);
        assert_eq!(git.run(&["show", "HEAD:ui-layer.json"], &[])?, SECOND);
        assert_eq!(fs::read_to_string(dir.join(LAYER_FILE))?, SECOND);
        let message = git.run(&["log", "-1", "--format=%B"], &[])?;
        assert!(message.contains("tester") && message.contains("example") && !message.contains("omit me"));
        drop(guard);
        let _guard = lock(dir)?;
        Ok(())
    }

    #[test]
    fn failed_ref_update_keeps_last_good_and_failed_file_replace_restores_ref() -> Result<()> {
        let root = tempfile::tempdir()?;
        let dir = root.path();
        let git = Git { dir, program: "git" };
        assert!(publish(dir, FIRST, &Value::Null)?);
        let before = git.parent()?;
        let busy = dir.join(REPO).join("refs/heads/main.lock");
        fs::write(&busy, "")?;
        assert!(publish(dir, SECOND, &Value::Null).is_err());
        assert_eq!(fs::read_to_string(dir.join(LAYER_FILE))?, FIRST);
        fs::remove_file(busy)?;
        assert_eq!(git.parent()?, before);

        let path = dir.join(LAYER_FILE);
        fs::remove_file(&path)?;
        fs::create_dir(&path)?;
        assert!(publish(dir, SECOND, &Value::Null).is_err());
        assert_eq!(git.parent()?, before);
        Ok(())
    }

    #[test]
    fn missing_git_preserves_atomic_file_path_and_reports_it() -> Result<()> {
        let root = tempfile::tempdir()?;
        let dir = root.path();
        let git = Git { dir, program: "nexus-absent-test-git" };
        assert!(!publish_with(git, FIRST, &Value::Null, false)?);
        assert_eq!(fs::read_to_string(dir.join(LAYER_FILE))?, FIRST);
        assert!(!dir.join(REPO).exists());
        Ok(())
    }
}
