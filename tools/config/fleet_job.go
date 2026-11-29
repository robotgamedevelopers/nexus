package main

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
	"time"

	"nexus.local/capabilities"
)

var jobScope = regexp.MustCompile(`^[0-9]+\.[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$`)
var jobName = regexp.MustCompile(`^[a-z0-9][a-z0-9_-]{0,47}$`)
var jobID = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9_-]{0,63}$`)

type jobProfile struct {
	ApprovedHosts map[string]string
	Steps         []string
	Play          string
	Minutes       int
}
type jobReceipt struct {
	State string `json:"state"`
	Exit  *int   `json:"exit,omitempty"`
}

func ownerPath(path string, directory bool) error {
	info, err := os.Lstat(path)
	if err != nil {
		return err
	}
	if info.IsDir() != directory || (!directory && !info.Mode().IsRegular()) || info.Mode().Perm()&0022 != 0 || info.Sys().(*syscall.Stat_t).Uid != uint32(os.Geteuid()) {
		return errors.New("unsafe fleet configuration")
	}
	return nil
}

func profile(dir, name string) (jobProfile, string, error) {
	var p jobProfile
	if !jobName.MatchString(name) {
		return p, "", errors.New("invalid profile")
	}
	base := filepath.Join(dir, "profiles", name)
	for _, part := range []string{dir, filepath.Dir(base), base} {
		if err := ownerPath(part, true); err != nil {
			return p, "", errors.New("profile unavailable")
		}
	}
	file := filepath.Join(base, "profile.json")
	if err := ownerPath(file, false); err != nil {
		return p, "", errors.New("profile unavailable")
	}
	f, err := os.Open(file)
	if err != nil {
		return p, "", err
	}
	defer f.Close()
	raw, err := io.ReadAll(io.LimitReader(f, 4097))
	if err != nil || len(raw) > 4096 || json.Unmarshal(raw, &p) != nil || !jobName.MatchString(p.Play) || p.Minutes < 1 || p.Minutes > 120 {
		return p, "", errors.New("invalid fleet profile")
	}
	if p.Play == "up" && (len(p.Steps) == 0 || len(p.Steps) > 32) || p.Play != "up" && len(p.Steps) > 0 {
		return p, "", errors.New("invalid fleet sequence")
	}
	for _, step := range p.plays() {
		if !jobName.MatchString(step) || step == "up" || step == "requirements" {
			return p, "", errors.New("invalid fleet play")
		}
	}
	if len(p.ApprovedHosts) > 0 {
		if len(p.ApprovedHosts) > 1024 {
			return p, "", errors.New("inventory too large")
		}
		if _, err := os.Lstat(filepath.Join(base, "inventory.yml")); !errors.Is(err, os.ErrNotExist) {
			return p, "", errors.New("select one inventory source")
		}
		for host, digest := range p.ApprovedHosts {
			if !namePattern.MatchString(host) || !hostDigest.MatchString(digest) {
				return p, "", errors.New("invalid inventory approval")
			}
		}
	} else if err := ownerPath(filepath.Join(base, "inventory.yml"), false); err != nil {
		return p, "", errors.New("profile inventory unavailable")
	}
	return p, base, nil
}

// "up" uses the operator's ordered play sequence and requires each constituent grant.
func (p jobProfile) plays() []string {
	if p.Play == "up" {
		return p.Steps
	}
	return []string{p.Play}
}
func (p jobProfile) allowed(dir, actor, name string) bool {
	if !capabilities.Granted(filepath.Dir(dir), actor, "fleet."+p.Play+"."+name) {
		return false
	}
	for _, play := range p.plays() {
		if !capabilities.Granted(filepath.Dir(dir), actor, "fleet."+play+"."+name) {
			return false
		}
	}
	return true
}

func setReceipt(dir, state string, exit *int) error {
	f, err := os.CreateTemp(dir, ".receipt-")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	err = json.NewEncoder(f).Encode(jobReceipt{state, exit})
	if err == nil {
		err = f.Sync()
	}
	e := f.Close()
	if err == nil {
		err = e
	}
	if err != nil {
		return err
	}
	return os.Rename(f.Name(), filepath.Join(dir, "status"))
}

func fleetJob(dir, actor, scope string, q request, out io.Writer) error {
	if !jobScope.MatchString(scope) || !jobID.MatchString(actor) || !jobName.MatchString(q.Name) || !jobID.MatchString(q.RunID) {
		return errors.New("supply a profile name and a unique runId")
	}
	root := filepath.Join(dir, "runs")
	runDir := filepath.Join(root, actor, scope, q.Name, q.RunID)
	if q.Action == "fleet apply" {
		p, _, err := profile(dir, q.Name)
		if err != nil {
			return err
		}
		if !p.allowed(dir, actor, q.Name) {
			return errors.New("fleet job requires an explicit grant")
		}
		if err := os.MkdirAll(runDir, 0700); err != nil {
			return err
		}
	} else if _, err := os.Stat(runDir); err != nil {
		return errors.New("unknown fleet run")
	}
	lock, err := os.OpenFile(filepath.Join(runDir, "lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return err
	}
	defer lock.Close()
	lockErr := syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB)
	active := errors.Is(lockErr, syscall.EWOULDBLOCK)
	if lockErr != nil && !active {
		return lockErr
	}
	if q.Action == "fleet cancel" && active {
		if err := os.WriteFile(filepath.Join(runDir, "cancel"), nil, 0600); err != nil {
			return err
		}
	}
	raw, err := os.ReadFile(filepath.Join(runDir, "status"))
	if err == nil {
		var r jobReceipt
		if err = json.Unmarshal(raw, &r); err != nil {
			return err
		}
		if !active && (r.State == "starting" || r.State == "running") {
			r.State = "interrupted"
		}
		return json.NewEncoder(out).Encode(r)
	}
	if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	if active {
		return json.NewEncoder(out).Encode(jobReceipt{State: "starting"})
	}
	if q.Action != "fleet apply" {
		return errors.New("unknown fleet run")
	}
	global, err := os.OpenFile(filepath.Join(root, "fleet.lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return err
	}
	defer global.Close()
	if err = syscall.Flock(int(global.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		if errors.Is(err, syscall.EWOULDBLOCK) {
			return json.NewEncoder(out).Encode(jobReceipt{State: "busy"})
		}
		return err
	}
	if err = setReceipt(runDir, "starting", nil); err != nil {
		return err
	}
	exe, err := os.Executable()
	if err != nil {
		return err
	}
	cmd := exec.Command(exe, "fleet-worker", dir, actor, scope, q.Name, q.RunID)
	cmd.Dir = runDir
	cmd.Env = []string{"PATH=/usr/bin:/bin"}
	cmd.ExtraFiles = []*os.File{lock, global}
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true}
	if err = cmd.Start(); err != nil {
		_ = setReceipt(runDir, "failed", nil)
		return err
	}
	_ = cmd.Process.Release()
	return json.NewEncoder(out).Encode(jobReceipt{State: "starting"})
}

func workFleet(dir, actor, scope, name, id string) error {
	if !jobScope.MatchString(scope) || !jobID.MatchString(actor) || !jobName.MatchString(name) || !jobID.MatchString(id) {
		return errors.New("invalid job binding")
	}
	locks := []*os.File{os.NewFile(3, "run lock"), os.NewFile(4, "fleet lock")}
	for _, f := range locks {
		if _, err := f.Stat(); err != nil {
			return err
		}
		defer f.Close()
		syscall.CloseOnExec(int(f.Fd()))
	}
	runDir := filepath.Join(dir, "runs", actor, scope, name, id)
	state := "failed"
	var exit *int
	defer func() { _ = setReceipt(runDir, state, exit) }()
	p, base, err := profile(dir, name)
	if err != nil {
		return err
	}
	allowed := func() bool { return p.allowed(dir, actor, name) }
	if !allowed() {
		state = "revoked"
		return nil
	}
	exe, err := os.Executable()
	if err != nil {
		return err
	}
	bundle := filepath.Join(filepath.Dir(filepath.Dir(exe)), "drivers", "fleet")
	var plays []string
	for _, name := range p.plays() {
		play := filepath.Join(bundle, "plays", name+".yml")
		if _, err := os.Stat(play); err != nil {
			return err
		}
		plays = append(plays, play)
	}
	tmp, err := os.MkdirTemp(runDir, "work-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmp)
	ctx, cancel := context.WithTimeout(context.Background(), time.Duration(p.Minutes)*time.Minute)
	defer cancel()
	inventoryFile := filepath.Join(base, "inventory.yml")
	if len(p.ApprovedHosts) > 0 {
		inventoryFile, err = approvedSnapshot(dir, actor, tmp, p.ApprovedHosts)
		if err != nil {
			state = "inventory_changed"
			return err
		}
	}
	args := []string{"-IB", "-m", "ansible.cli.playbook", "-i", inventoryFile}
	vars := filepath.Join(base, "vars.json")
	if err := ownerPath(vars, false); err == nil {
		args = append(args, "--extra-vars", "@"+vars)
	} else if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	baseArgs := append([]string{}, args...)
	args = append(args, plays...)
	cmd := exec.CommandContext(ctx, filepath.Join(bundle, "python/bin/python3.13"), args...)
	cmd.Env = []string{"HOME=" + tmp, "TMPDIR=" + tmp, "PATH=/usr/bin:/bin", "LANG=C.UTF-8", "ANSIBLE_CONFIG=" + filepath.Join(bundle, "ansible.cfg"), "ANSIBLE_COLLECTIONS_PATH=" + filepath.Join(bundle, "collections"), "ANSIBLE_HOST_PATTERN_MISMATCH=error", "ANSIBLE_LOCALHOST_WARNING=False"}
	cmd.Dir = tmp
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	cmd.Cancel = func() error { return syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL) }
	// A successful Ansible exit with no target is not a successful fleet job.
	// List exactly the same plays and fail before execution if any host set is empty.
	listArgs := append(baseArgs, "--list-hosts")
	listArgs = append(listArgs, plays...)
	list := exec.CommandContext(ctx, cmd.Path, listArgs...)
	list.Dir = tmp
	list.Env = cmd.Env
	hosts, err := list.Output()
	if err != nil || !strings.Contains(string(hosts), "hosts (") || strings.Contains(string(hosts), "hosts (0)") {
		state = "unmatched"
		return errors.New("inventory does not match this play")
	}
	if !allowed() {
		state = "revoked"
		return nil
	}
	if _, err := os.Stat(filepath.Join(runDir, "cancel")); err == nil {
		state = "cancelled"
		return nil
	}
	if err = setReceipt(runDir, "running", nil); err != nil {
		return err
	}
	if err = cmd.Start(); err != nil {
		return err
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	ticker := time.NewTicker(400 * time.Millisecond)
	defer ticker.Stop()
	for {
		select {
		case err := <-done:
			n := cmd.ProcessState.ExitCode()
			exit = &n
			if err == nil && state == "failed" {
				state = "finished"
			} else if ctx.Err() == context.DeadlineExceeded {
				state = "timed_out"
			}
			return err
		case <-ticker.C:
			if state == "cancelled" || state == "revoked" {
				continue
			}
			if _, err := os.Stat(filepath.Join(runDir, "cancel")); err == nil {
				state = "cancelled"
				cancel()
			} else if !allowed() {
				state = "revoked"
				cancel()
			}
		}
	}
}
