package main

// up and restore: run without the store's passwords, and run as long as they take.
//
// nova-sprint refuses up when the database passwords are in its environment ("up is the one verb run without database
// credentials (each phase gets its own from nova-secrets): env -u NOVA_PG_ADMIN_PASSWORD -u NOVA_SPRINT_PG_PASSWORD
// nova-sprint up"), and restore is run the same way. The server's sprint service injects NOVA_SPRINT_PG_PASSWORD
// through its nova-secrets exec prefix, so the helper runs both verbs as `<prefix> /usr/bin/env -u ... -u ...
// nova-sprint <verb>`: whatever nova-secrets injects, nova-sprint starts without either password.
//
// up re-verifies ten steps and can take longer than one tool call may (the driver ends a call at 615 s); ending it
// there would cut a step in the middle. So the helper never runs them under the call's deadline: it starts each in a
// runner of its own (this program, `run-detached`, in a new session, so nothing that ends the call's process group
// reaches it), which writes nova-sprint's output to a log and its exit status to a file when it ends, under the
// server's directory: sprint-runs/<ai>.<verb>.{pid,log,exit}. The call then waits for it, up to kAttach:
//
//   - it ended: the call returns its output and exit status, as any verb's, and its files go;
//   - it runs on: the call says so, with its output so far, and the run goes on; the next call of the same verb by
//     the same AI starts nothing new and says how the run stands: still running (its output so far), or ended (its
//     output and exit status, once; its files then go, and the call after that starts a new run).
//
// A runner gives nova-sprint at most kRunLimit, then ends it and says so in the exit file.

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// detachedVerbs run in a runner of their own, without the database passwords.
var detachedVerbs = []string{"up", "restore"}

// kWithoutPasswords is the wrapper nova-sprint's own refusal names for up.
var kWithoutPasswords = []string{"/usr/bin/env", "-u", "NOVA_PG_ADMIN_PASSWORD", "-u", "NOVA_SPRINT_PG_PASSWORD"}

// kRunsDir is the runs' directory, beside the server's services.json.
const kRunsDir = "sprint-runs"

func runsDir(services string) string { return filepath.Join(filepath.Dir(services), kRunsDir) }

// kAttach is how long a call waits for its run: under the call's own deadline (kDeadline), so the call answers.
const kAttach = 9 * time.Minute

// attachWait is kAttach; the functional test shortens it.
var attachWait = kAttach

// kRunLimit bounds one run of up or restore.
const kRunLimit = 3 * time.Hour

// kTail is how much of a run's log a call that finds it still running returns.
const kTail = 8 << 10

// withoutPasswords is argv (prefix, nova-sprint, its arguments) with the wrapper put before nova-sprint, and env
// without the two passwords.
func withoutPasswords(l launcher, argv, env []string) ([]string, []string) {
	i := len(l.Prefix)
	out := append(append(append([]string{}, argv[:i]...), kWithoutPasswords...), argv[i:]...)
	kept := make([]string, 0, len(env))
	for _, e := range env {
		if !strings.HasPrefix(e, "NOVA_PG_ADMIN_PASSWORD=") && !strings.HasPrefix(e, "NOVA_SPRINT_PG_PASSWORD=") {
			kept = append(kept, e)
		}
	}
	return out, kept
}

// runFiles are one run's files: <dir>/<ai>.<verb>.{pid,log,exit}.
type runFiles struct{ base string }

func (f runFiles) pid() string  { return f.base + ".pid" }
func (f runFiles) log() string  { return f.base + ".log" }
func (f runFiles) exit() string { return f.base + ".exit" }

func (f runFiles) clear() {
	for _, p := range []string{f.exit(), f.log(), f.pid()} {
		_ = os.Remove(p)
	}
}

// runKnown is whether a run of f is known (its pid file); clearEnded removes an ended run's files once told. The
// trace walk's faulty runs replace them (walk_detach_test.go).
var (
	runKnown   = func(f runFiles) bool { _, err := os.Lstat(f.pid()); return err == nil }
	clearEnded = runFiles.clear
)

// detacher starts and watches runs; the unit tests replace it (no process, no real time).
type detacher struct {
	// start starts the runner for argv with env in dir, its files at f, and returns its process id.
	start func(f runFiles, argv, env []string, dir string) (int, error)
	// alive is whether process pid is still running.
	alive func(pid int) bool
	// wait waits until f's exit file exists, ctx ends or budget passes; it returns whether the file exists.
	wait func(ctx context.Context, f runFiles, budget time.Duration) bool
}

var detach = detacher{start: startRunner, alive: alive, wait: waitExit}

// runDetached is one call of a detached verb as ai.
func runDetached(ctx context.Context, c caller, ai, verb string, argv, env []string, dir string) (result, bool, error) {
	if c.Runs == "" {
		return result{}, false, fmt.Errorf("%s runs on in this server's directory, and no directory of the server's is known to this call", verb)
	}
	if err := os.MkdirAll(c.Runs, 0o700); err != nil {
		return result{}, false, fmt.Errorf("%s cannot be started: the server's %s directory: %v", verb, kRunsDir, err)
	}
	f := runFiles{base: filepath.Join(c.Runs, ai+"."+strings.ReplaceAll(verb, " ", "-"))}
	if runKnown(f) {
		// A run of this verb by this AI is already known: say how it stands, and start nothing.
		return report(f, verb, false)
	}
	pid, err := detach.start(f, argv, env, dir)
	if err != nil {
		f.clear()
		return result{}, false, fmt.Errorf("%s could not be started: %v", verb, err)
	}
	_ = pid
	detach.wait(ctx, f, attachWait)
	return report(f, verb, true)
}

// report is how run f stands: ended (its output and exit status; its files go), running (its output so far), or
// gone with no exit status (its runner was ended; its files go). It says whether the run has ended.
func report(f runFiles, verb string, started bool) (result, bool, error) {
	if b, err := os.ReadFile(f.exit()); err == nil {
		out := readCapped(f.log(), kMaxOutput)
		rest, line := withoutStarted(out)
		if line != nil {
			_, _ = startedLog.Write(line)
		}
		code, note := parseExit(b)
		clearEnded(f)
		if !started {
			rest = append([]byte(fmt.Sprintf("nexus: your %s run has ended; what it printed, and its exit status:\n", verb)), rest...)
		}
		if note != "" {
			rest = append(rest, "\nnexus: "+note+"\n"...)
		}
		return result{Output: rest, Code: code}, true, nil
	}
	pidText, _ := os.ReadFile(f.pid())
	pid, err := strconv.Atoi(strings.TrimSpace(string(pidText)))
	if err != nil || !detach.alive(pid) {
		out, _ := withoutStarted(readCapped(f.log(), kMaxOutput))
		f.clear()
		return result{Output: append(out, fmt.Sprintf("\nnexus: your %s run ended with no exit status (its runner was ended, as by a restart of this machine); what it printed is above. Call %s again to run it again.\n", verb, verb)...), Code: 1}, true, nil
	}
	tail, _ := withoutStarted(tailOf(f.log(), kTail))
	head := fmt.Sprintf("nexus: your %s run (process %d) is still running and keeps running after this call; call nexus_sprint %s again to see how it stands, and once it has ended, its output and exit status. Its output so far:\n", verb, pid, verb)
	if started {
		head = fmt.Sprintf("nexus: %s is still running after %s (process %d), and keeps running after this call; call nexus_sprint %s again to see how it stands, and once it has ended, its output and exit status. Its output so far:\n", verb, attachWait, pid, verb)
	}
	return result{Output: append([]byte(head), tail...)}, false, nil
}

// parseExit reads an exit file: the exit status, then an optional note.
func parseExit(b []byte) (int, string) {
	code, note, _ := strings.Cut(strings.TrimSpace(string(b)), " ")
	n, err := strconv.Atoi(code)
	if err != nil {
		return 2, "the run's exit file does not read"
	}
	return n, note
}

func readCapped(name string, most int) []byte {
	f, err := os.Open(name)
	if err != nil {
		return nil
	}
	defer f.Close()
	b, _ := io.ReadAll(io.LimitReader(f, int64(most)))
	return b
}

func tailOf(name string, most int64) []byte {
	f, err := os.Open(name)
	if err != nil {
		return nil
	}
	defer f.Close()
	if info, err := f.Stat(); err == nil && info.Size() > most {
		_, _ = f.Seek(-most, io.SeekEnd)
	}
	b, _ := io.ReadAll(io.LimitReader(f, most))
	return b
}

// startRunner starts this program as the runner of argv, in a new session with no terminal, and records its pid.
func startRunner(f runFiles, argv, env []string, dir string) (int, error) {
	self, err := os.Executable()
	if err != nil {
		return 0, err
	}
	cmd := exec.Command(self, append([]string{"run-detached", f.base, "--"}, argv...)...)
	cmd.Env, cmd.Dir = env, dir
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true}
	if err := cmd.Start(); err != nil {
		return 0, err
	}
	pid := cmd.Process.Pid
	if err := writeAtomic(f.pid(), strconv.Itoa(pid)+"\n"); err != nil {
		_ = cmd.Process.Kill()
		return 0, err
	}
	_ = cmd.Process.Release()
	return pid, nil
}

func alive(pid int) bool { return pid > 0 && syscall.Kill(pid, 0) == nil }

func waitExit(ctx context.Context, f runFiles, budget time.Duration) bool {
	end := time.NewTimer(budget)
	defer end.Stop()
	tick := time.NewTicker(time.Second)
	defer tick.Stop()
	for {
		if _, err := os.Stat(f.exit()); err == nil {
			return true
		}
		select {
		case <-ctx.Done():
			return false
		case <-end.C:
			return false
		case <-tick.C:
		}
	}
}

func writeAtomic(name, text string) error {
	tmp, err := os.CreateTemp(filepath.Dir(name), "."+filepath.Base(name)+".*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if _, err := tmp.WriteString(text); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), name)
}

// runnerMain is `run-detached <base> -- <argv>`: runs argv with this process's environment, its output to <base>.log,
// and writes <base>.exit when it ends: its exit status, or 2 and why it could not run or was ended.
func runnerMain(args []string) int {
	if len(args) < 3 || args[1] != "--" {
		fmt.Fprintln(os.Stderr, "expected run-detached <base> -- <argv>")
		return 2
	}
	f := runFiles{base: args[0]}
	log, err := os.OpenFile(f.log(), os.O_CREATE|os.O_TRUNC|os.O_WRONLY, 0o600)
	if err != nil {
		_ = writeAtomic(f.exit(), "2 the run's log could not be opened: "+oneLine(err.Error())+"\n")
		return 2
	}
	defer log.Close()
	ctx, cancel := context.WithTimeout(context.Background(), kRunLimit)
	defer cancel()
	cmd := exec.CommandContext(ctx, args[2], args[3:]...)
	cmd.Stdout, cmd.Stderr = log, log
	cmd.WaitDelay = 10 * time.Second
	err = cmd.Run()
	var exit *exec.ExitError
	switch {
	case ctx.Err() != nil:
		return finish(f, 2, fmt.Sprintf("it did not end within %s and was ended", kRunLimit))
	case errors.As(err, &exit) && exit.ExitCode() < 0:
		return finish(f, 2, "it was ended by a signal")
	case errors.As(err, &exit):
		return finish(f, exit.ExitCode(), "")
	case err != nil:
		return finish(f, 2, "it could not be run: "+oneLine(err.Error()))
	}
	return finish(f, 0, "")
}

func finish(f runFiles, code int, note string) int {
	text := strconv.Itoa(code)
	if note != "" {
		text += " " + note
	}
	_ = writeAtomic(f.exit(), text+"\n")
	return code
}

func oneLine(s string) string { return string(bytes.ReplaceAll([]byte(s), []byte("\n"), []byte(" "))) }
