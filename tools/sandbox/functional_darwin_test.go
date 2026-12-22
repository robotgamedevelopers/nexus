//go:build functional

package main

import (
	"context"
	"os"
	"os/exec"
	"os/user"
	"path/filepath"
	"slices"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// TestFunctionalPlantedSandboxExecIsIgnored puts a fake sandbox-exec first on PATH. It
// is straight-line (it records that it ran and exits 0, applying no wall), so it can never
// spin. The wall must still be the real /usr/bin/sandbox-exec: check names it, the
// write outside the grant is refused, and the fake never ran. Each child runs in its
// own process group under a deadline, and the group is killed when the test ends, so
// nothing it starts outlives it.
func TestFunctionalPlantedSandboxExecIsIgnored(t *testing.T) {
	t.Parallel()
	job, out := scratch(t)
	fake := filepath.Join(filepath.Dir(job), "fake")
	ran := filepath.Join(fake, "ran")
	require.NoError(t, os.Mkdir(fake, 0o700))
	require.NoError(t, os.WriteFile(filepath.Join(fake, "sandbox-exec"), []byte("#!/bin/sh\n: > "+ran+"\n"), 0o700))
	run := func(args ...string) (string, error) {
		ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
		defer cancel()
		cmd := exec.CommandContext(ctx, bin(t), args...)
		cmd.Env, cmd.Dir = []string{"PATH=" + fake + ":/usr/bin:/bin", "HOME=" + job}, job
		cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
		killGroup := func() error { return syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL) }
		cmd.Cancel, cmd.WaitDelay = killGroup, time.Second
		t.Cleanup(func() {
			if cmd.Process != nil {
				_ = killGroup() // ignored: the group is normally gone already
			}
		})
		b, err := cmd.CombinedOutput()
		return string(b), err
	}
	got, err := run("check")
	require.NoError(t, err, got)
	assert.Contains(t, got, "(/usr/bin/sandbox-exec)")
	got, err = run("--write", job, "--", "/bin/sh", "-c", "echo hi > "+filepath.Join(out, "bad"))
	var ee *exec.ExitError
	require.ErrorAs(t, err, &ee, "the walled write must fail: "+got)
	assert.NotContains(t, got, "SANDBOX REFUSED", "the wall ran and denied the write; it did not refuse to start")
	assert.NotContains(t, got, "run: nova-sandbox -h", "the invocation was not malformed")
	assert.NoFileExists(t, filepath.Join(out, "bad"), "the real profile refused the write: "+got)
	assert.NoFileExists(t, ran, "the planted sandbox-exec ran: "+got)
}

// TestFunctionalWalksStopAtTheAllowList walks the machine from inside the wall the way an AI's command did on
// 2026-11-30 (find / -name tla2tools.jar put up macOS's "access your Apple Music" prompt): find from /, from the real
// home directory, from the data volume's firmlink and from ../../.. above the job, and mdfind. The wall is an
// allow-list (darwinRoots, models/ProcessWall.tla): every directory outside it is denied by the sandbox itself, at
// /Users, /Volumes, /Library and /System, so the walk never learns a private folder's name and macOS's privacy check
// is never asked. Asserted: every path listed is on the allow-list; each top-level root outside it fails with the
// sandbox's own denial; and the unified log holds no sandbox approval request (the step before a TCC prompt) and no
// prompt since the test began, from the walks' own processes.
func TestFunctionalWalksStopAtTheAllowList(t *testing.T) {
	job, _ := scratch(t)
	u, err := user.Current()
	require.NoError(t, err)
	start := time.Now().Add(-time.Second).Format("2006-01-02 15:04:05")
	allowed := func(p string) bool {
		if p == "/" || underAny(p, darwinRoots) || underAny(p, []string{job}) {
			return true
		}
		return false
	}
	walks := []struct {
		name string
		argv []string
		deny []string // each must be denied by the sandbox
	}{
		{"find /", []string{"/usr/bin/find", "/", "-maxdepth", "3", "-name", "tla2tools.jar"}, []string{"/Users", "/Volumes", "/Library", "/System", "/private"}},
		{"find ~", []string{"/usr/bin/find", u.HomeDir, "-maxdepth", "2"}, []string{u.HomeDir}},
		{"find the firmlink", []string{"/usr/bin/find", "/System/Volumes/Data", "-maxdepth", "3"}, []string{"/System/Volumes/Data"}},
		{"find ../../..", []string{"/usr/bin/find", "../../..", "-maxdepth", "2"}, nil},
		{"ls -R ~", []string{"/bin/ls", "-R", u.HomeDir}, []string{u.HomeDir}},
		{"mdfind", []string{"/usr/bin/mdfind", "-name", "tla2tools.jar"}, nil},
	}
	for _, w := range walks {
		_, out, errText := sandbox(t, job, append([]string{"--write", job, "--"}, w.argv...)...)
		for _, line := range strings.Split(strings.TrimSpace(out), "\n") {
			// find names its own start first, read or not (stat is allowed on a granted path's ancestors).
			if line == "" || strings.HasPrefix(line, "WALL ") || slices.Contains(w.argv, line) {
				continue
			}
			p := line
			if !filepath.IsAbs(p) {
				p = filepath.Clean(filepath.Join(job, p))
			}
			assert.True(t, allowed(strings.TrimSuffix(p, ":")), "%s listed %s, outside the allow-list", w.name, line)
		}
		for _, d := range w.deny {
			assert.Contains(t, errText, d+": Operation not permitted", "%s: the sandbox denies %s itself", w.name, d)
		}
	}
	logged, err := exec.Command("/usr/bin/log", "show", "--start", start, "--style", "compact", "--predicate",
		`sender == "Sandbox" AND eventMessage CONTAINS "approval request"`).CombinedOutput()
	require.NoError(t, err, string(logged))
	for _, line := range strings.Split(string(logged), "\n") {
		// Only the walks' own processes: another app's request on the machine is not this test's.
		assert.False(t, strings.Contains(line, "request from find ") || strings.Contains(line, "request from ls ") || strings.Contains(line, "request from mdfind "),
			"macOS's privacy check was asked: %s", line)
	}
}

// TestFunctionalMetalToolchainCryptexReads: xcrun metal runs the Metal Toolchain, a cryptex cryptexd mounts under
// /private/var/run/com.apple.security.cryptexd/mnt (re-c5b0af52: Prax's shader step failed walled). Inside the wall the
// toolchain's own metal runs; the rest of /private/var/run stays unlisted. Skipped where no toolchain is mounted.
func TestFunctionalMetalToolchainCryptexReads(t *testing.T) {
	t.Parallel()
	const mnt = "/private/var/run/com.apple.security.cryptexd/mnt"
	found, _ := filepath.Glob(mnt + "/com.apple.MobileAsset.MetalToolchain-*/Metal.xctoolchain/usr/bin/metal")
	if len(found) == 0 {
		t.Skip("no Metal Toolchain cryptex mounted on this machine")
	}
	job, _ := scratch(t)
	code, out, errText := sandbox(t, job, "--write", job, "--", found[0], "--version")
	require.Equal(t, 0, code, out+errText)
	assert.Contains(t, out+errText, "Apple metal", "the toolchain's metal ran walled")
	code, _, errText = sandbox(t, job, "--write", job, "--", "/bin/ls", "/private/var/run")
	assert.NotEqual(t, 0, code, "/private/var/run itself is not listed")
	assert.Contains(t, errText, "Operation not permitted")
}

// TestFunctionalNoRenameOverAWriteRoot: rename(2) of an empty directory over an empty --write would replace the
// directory at the name; the wall refuses it as it refuses the rename away, and the --write is the directory it was.
func TestFunctionalNoRenameOverAWriteRoot(t *testing.T) {
	t.Parallel()
	w1, _ := scratch(t)
	w2 := filepath.Join(filepath.Dir(w1), "second")
	require.NoError(t, os.Mkdir(w2, 0o700))
	require.NoError(t, os.Mkdir(filepath.Join(w1, "e"), 0o700))
	id := dirIdentity(t, w2)
	code, _, stderr := sandbox(t, w1, "--write", w1, "--write", w2, "--", "/usr/bin/perl", "-e",
		`rename($ARGV[0], $ARGV[1]) or die "rename: $!\n"`, filepath.Join(w1, "e"), w2)
	assert.NotEqual(t, 0, code, "renaming a directory over a --write is refused: "+stderr)
	assert.Contains(t, stderr, "rename: Operation not permitted")
	assert.Equal(t, id, dirIdentity(t, w2))
	assert.DirExists(t, filepath.Join(w1, "e"))
}

// TestFunctionalADirectoryAboveADeniedPathStays: a --deny-write inside a --write is denied by its name, so the
// directories between the --write and it keep their names: the command cannot rename one and write what it held under
// the new name. A directory beside them is renamed as before.
func TestFunctionalADirectoryAboveADeniedPathStays(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	keep := filepath.Join(job, "mid", "keep")
	require.NoError(t, os.MkdirAll(keep, 0o700))
	require.NoError(t, os.Mkdir(filepath.Join(job, "beside"), 0o700))
	kept := filepath.Join(keep, "f")
	require.NoError(t, os.WriteFile(kept, []byte("kept"), 0o600))
	run := func(script string) (int, string) {
		code, stdout, stderr := sandbox(t, job, "--write", job, "--deny-write", keep, "--", "/bin/sh", "-c", script)
		return code, stdout + stderr
	}
	code, got := run("echo changed > " + kept)
	assert.NotEqual(t, 0, code, "the denied file is not written: "+got)
	code, got = run("mv " + filepath.Join(job, "mid") + " " + filepath.Join(job, "mid2") + " && echo changed > " + filepath.Join(job, "mid2", "keep", "f"))
	assert.NotEqual(t, 0, code, "the directory above the denied path is not renamed: "+got)
	assert.NoDirExists(t, filepath.Join(job, "mid2"))
	b, err := os.ReadFile(kept)
	require.NoError(t, err)
	assert.Equal(t, "kept", string(b))
	code, got = run("mv " + filepath.Join(job, "beside") + " " + filepath.Join(job, "beside2") + " && echo new > " + filepath.Join(job, "mid", "new") + " && rm " + filepath.Join(job, "mid", "new"))
	assert.Equal(t, 0, code, "a directory beside it is renamed, and one above it is written in, as before: "+got)
}
