package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

const poll = time.Second

func running(pid int) bool {
	err := syscall.Kill(pid, 0)
	return err == nil || errors.Is(err, syscall.EPERM)
}

type cappedOutput struct {
	mu        sync.Mutex
	data      bytes.Buffer
	truncated bool
}

func (w *cappedOutput) Write(p []byte) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	n := len(p)
	space := 262144 - w.data.Len()
	if n > space {
		p = p[:space]
		w.truncated = true
	}
	_, err := w.data.Write(p)
	return n, err
}
func under(root, p string) bool {
	return root == p || strings.HasPrefix(p, root+string(filepath.Separator))
}
func runProject(dir, owner, project string, r request, out io.Writer) error {
	if len(r.Argv) == 0 || len(r.Argv) > 256 || r.Argv[0] == "" || r.Lease != "" || r.Minutes != nil {
		return errors.New("supply argv for a project job")
	}
	if r.Action == "sandbox" && (r.Exclusive != nil || r.Slots != nil || r.WaitSeconds != nil) {
		return errors.New("reservation options require run")
	}
	seconds := 60
	if r.Seconds != nil {
		seconds = *r.Seconds
	}
	wait := 0
	if r.WaitSeconds != nil {
		wait = *r.WaitSeconds
	}
	if seconds < 1 || seconds > 7200 || wait < 0 || wait > 3600 {
		return errors.New("invalid job duration")
	}
	if !filepath.IsAbs(project) || filepath.Base(dir) != "reserve" {
		return errors.New("invalid project binding")
	}
	if err := os.MkdirAll(dir, 0700); err != nil {
		return err
	}
	root, err := filepath.EvalSymlinks(filepath.Dir(dir))
	if err != nil {
		return err
	}
	project, err = filepath.EvalSymlinks(project)
	if err != nil {
		return err
	}
	// A project must not contain Nexus state or be inside it.
	if project == "/" || under(project, root) || under(root, project) {
		return errors.New("project overlaps server state")
	}
	// Every AI may run its project's command here, with no grant: the command runs only inside the packaged wall
	// below (its project and a fresh scratch directory writable, the network closed, a minimal environment), which is
	// narrower than nexus_sandbox run, which every AI may call. The wall is the gate; a grant on top of it only kept
	// the AIs from reserve run (the 2026-12-01 dogfood: "requires explicit sandbox.run capability" on every AI).
	self, err := os.Executable()
	if err != nil {
		return err
	}
	wall := filepath.Join(filepath.Dir(self), "nexus-sandbox")
	if _, err = os.Stat(wall); err != nil {
		return errors.New("packaged sandbox unavailable")
	}
	if runtime.GOOS == "linux" {
		check := exec.Command(wall, "check")
		check.Env = []string{"PATH=/usr/bin:/bin"}
		v, err := check.Output()
		abi := 0
		for _, field := range strings.Fields(string(v)) {
			if strings.HasPrefix(field, "abi=") {
				abi, _ = strconv.Atoi(strings.TrimPrefix(field, "abi="))
				break
			}
		}
		if err != nil || abi < 6 {
			return errors.New("project jobs require signal isolation (Landlock ABI 6 or newer)")
		}
	}
	parent := os.Getppid()
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGTERM, syscall.SIGHUP, syscall.SIGINT)
	defer stop()
	minutes := 1
	var held string
	if r.Action == "run" {
		until := time.Now().Add(time.Duration(wait) * time.Second)
		for {
			if ctx.Err() != nil || os.Getppid() != parent {
				return errors.New("project run cancelled")
			}
			var buf bytes.Buffer
			err = operate(dir, owner, request{Action: "acquire", Minutes: &minutes, Exclusive: r.Exclusive, Slots: r.Slots, job: true}, &buf)
			if err != nil {
				return err
			}
			var result reply
			if err = json.Unmarshal(buf.Bytes(), &result); err != nil {
				return err
			}
			if result.State == "held" && result.Held != nil {
				held = result.Held.Lease
				break
			}
			if !time.Now().Before(until) {
				// No slot is not the command's failure: a distinct exit and a plain line (main noSlotExit).
				want := 1
				if r.Exclusive != nil && *r.Exclusive {
					want = result.Capacity
				} else if r.Slots != nil {
					want = *r.Slots
				}
				return noSlot{want: want, free: result.Available, capacity: result.Capacity, waited: wait}
			}
			time.Sleep(100 * time.Millisecond)
		}
		defer func() { _ = operate(dir, owner, request{Action: "release", Lease: held, job: true}, io.Discard) }()
	}
	tmp, err := os.MkdirTemp("", "nexus-project-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmp)
	args := append([]string{"--write", project, "--write", tmp, "--env", "TMPDIR", "--net-deny", "--"}, r.Argv...)
	cmd := exec.Command(wall, args...)
	cmd.Dir = project
	cmd.Env = []string{"PATH=/usr/bin:/bin", "HOME=" + tmp, "TMPDIR=" + tmp, "LANG=C"}
	buf := new(cappedOutput)
	cmd.Stdout = buf
	cmd.Stderr = buf
	cmd.WaitDelay = time.Second
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	if err := cmd.Start(); err != nil {
		return err
	}
	pid := cmd.Process.Pid
	untie, err := watchdog(pid)
	if err != nil {
		_ = syscall.Kill(-pid, syscall.SIGKILL)
		_ = cmd.Wait()
		return err
	}
	defer untie()
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	tick := time.NewTicker(250 * time.Millisecond)
	defer tick.Stop()
	deadline := time.Now().Add(time.Duration(seconds) * time.Second)
	renew := time.Now().Add(15 * time.Second)
	reason := ""
	for {
		select {
		case cmdErr := <-done:
			_ = syscall.Kill(-pid, syscall.SIGKILL)
			if reason != "" {
				return errors.New(reason)
			}
			if cmd.ProcessState == nil {
				return fmt.Errorf("project job: %w", cmdErr)
			}
			return json.NewEncoder(out).Encode(map[string]any{"state": "finished", "exit": cmd.ProcessState.ExitCode(), "output": buf.data.String(), "truncated": buf.truncated})
		case <-tick.C:
			if reason != "" {
				continue
			}
			switch {
			case ctx.Err() != nil || os.Getppid() != parent:
				reason = "caller stopped"
			case time.Now().After(deadline):
				reason = "project job timed out"
			case held != "" && time.Now().After(renew):
				if err := operate(dir, owner, request{Action: "renew", Lease: held, Minutes: &minutes, job: true}, io.Discard); err != nil {
					reason = "reservation lost"
				}
				renew = time.Now().Add(15 * time.Second)
			}
			if reason != "" {
				_ = syscall.Kill(-pid, syscall.SIGKILL)
			}
		}
	}
}
