package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"os/exec"
	"os/signal"
	"os/user"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

const poll = time.Second

const (
	wallReadVariable  = "NEXUS_WALL_READ"
	wallWriteVariable = "NEXUS_WALL_WRITE"
	wallDenyVariable  = "NEXUS_WALL_DENY"
)

var protectedProjectPaths = []string{".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"}
var protectedLinkCheckPaths = []string{".git", ".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"}

func realPath(p string) string {
	if r, err := filepath.EvalSymlinks(p); err == nil {
		return r
	}
	return filepath.Clean(p)
}

func wallList(env []string, name string) ([]string, bool) {
	for i := len(env) - 1; i >= 0; i-- {
		if v, ok := strings.CutPrefix(env[i], name+"="); ok {
			var out []string
			for _, p := range strings.Split(v, ":") {
				if filepath.IsAbs(p) {
					out = append(out, filepath.Clean(p))
				}
			}
			return out, true
		}
	}
	return nil, false
}

func wallHomes(env []string) []string {
	var home string
	for i := len(env) - 1; i >= 0; i-- {
		if v, ok := strings.CutPrefix(env[i], "HOME="); ok && filepath.IsAbs(v) {
			home = v
			break
		}
	}
	if home == "" {
		if u, err := user.Current(); err == nil && filepath.IsAbs(u.HomeDir) {
			home = u.HomeDir
		}
	}
	if !filepath.IsAbs(home) {
		return nil
	}
	clean := filepath.Clean(home)
	real := realPath(clean)
	if clean == real {
		return []string{clean}
	}
	return []string{clean, real}
}

func floorRoot(root string, homes []string) bool {
	for _, home := range homes {
		if home == root || strings.HasPrefix(home, root+"/") {
			return true
		}
	}
	return root == "/"
}

func withinWall(path string, roots, homes []string) bool {
	for _, r := range roots {
		real := realPath(r)
		if floorRoot(r, homes) || floorRoot(real, homes) {
			continue
		}
		for _, root := range []string{r, real} {
			if path == root || strings.HasPrefix(path, root+"/") {
				return true
			}
		}
	}
	return false
}

func checkReserveWall(paths []string, env []string) (denies []string, wallEnv []string, err error) {
	rawDenies, _ := wallList(env, wallDenyVariable)
	var allDenied []string
	for _, d := range rawDenies {
		denies = append(denies, d)
		allDenied = append(allDenied, d, realPath(d))
	}
	for _, p := range paths {
		clean := filepath.Clean(p)
		real := realPath(clean)
		for _, dd := range allDenied {
			if under(dd, clean) || under(dd, real) {
				return nil, nil, fmt.Errorf("%s is inside %s, a directory this AI is kept out of", p, dd)
			}
		}
	}
	_, okR := wallList(env, wallReadVariable)
	writeRoots, okW := wallList(env, wallWriteVariable)
	if !okR && !okW {
		return denies, nil, nil
	}
	if !okR || !okW {
		return nil, nil, errors.New("this server named an incomplete process wall (" + wallReadVariable + ", " + wallWriteVariable + ")")
	}
	homes := wallHomes(env)
	for _, p := range paths {
		clean := filepath.Clean(p)
		real := realPath(clean)
		if !withinWall(clean, writeRoots, homes) || !withinWall(real, writeRoots, homes) {
			return nil, nil, fmt.Errorf("write %s is outside the process wall (docs/policy.md \"The process wall\")", p)
		}
	}
	for _, name := range []string{wallReadVariable, wallWriteVariable} {
		for i := len(env) - 1; i >= 0; i-- {
			if strings.HasPrefix(env[i], name+"=") {
				wallEnv = append(wallEnv, env[i])
				break
			}
		}
	}
	return denies, wallEnv, nil
}

func makeProjectTemp(project string, env []string) (string, error) {
	writeRoots, okW := wallList(env, wallWriteVariable)
	if !okW {
		return os.MkdirTemp("", "nexus-project-")
	}
	homes := wallHomes(env)
	def := filepath.Clean(os.TempDir())
	if withinWall(def, writeRoots, homes) && withinWall(realPath(def), writeRoots, homes) {
		return os.MkdirTemp("", "nexus-project-")
	}
	projClean, projReal := filepath.Clean(project), realPath(project)
	for _, r := range writeRoots {
		real := realPath(r)
		if floorRoot(r, homes) || floorRoot(real, homes) {
			continue
		}
		if real == projClean || real == projReal || under(projReal, real) || under(real, projReal) {
			continue
		}
		if fi, err := os.Stat(real); err == nil && fi.IsDir() {
			return os.MkdirTemp(real, "nexus-project-")
		}
	}
	return "", fmt.Errorf("temporary directory %s is outside %s", os.TempDir(), wallWriteVariable)
}

func checkNoProtectedSymlinks(project string) error {
	for _, rel := range protectedLinkCheckPaths {
		if fi, err := os.Lstat(filepath.Join(project, rel)); err == nil && fi.Mode()&os.ModeSymlink != 0 {
			return fmt.Errorf("protected path %s cannot be a symbolic link", rel)
		}
	}
	return nil
}

type snapEntry struct {
	isDir  bool
	isLink bool
	mode   fs.FileMode
	target string
	data   []byte
}

type protectedSnapshot struct {
	roots map[string]map[string]snapEntry // protected root rel -> (subpath rel to root -> entry); nil map means absent
}

func readTree(root *os.Root, rel string, out map[string]snapEntry) error {
	fi, err := root.Lstat(rel)
	if err != nil {
		return err
	}
	if fi.Mode()&os.ModeSymlink != 0 {
		t, err := root.Readlink(rel)
		if err != nil {
			return err
		}
		out[rel] = snapEntry{isLink: true, mode: fi.Mode(), target: t}
		return nil
	}
	if fi.IsDir() {
		out[rel] = snapEntry{isDir: true, mode: fi.Mode().Perm()}
		d, err := root.Open(rel)
		if err != nil {
			return err
		}
		names, rerr := d.Readdirnames(-1)
		d.Close()
		if rerr != nil {
			return rerr
		}
		for _, n := range names {
			if err := readTree(root, filepath.Join(rel, n), out); err != nil {
				return err
			}
		}
		return nil
	}
	if fi.Mode().IsRegular() && fi.Size() <= 4<<20 {
		b, err := root.ReadFile(rel)
		if err != nil {
			return err
		}
		out[rel] = snapEntry{mode: fi.Mode().Perm(), data: b}
		return nil
	}
	out[rel] = snapEntry{mode: fi.Mode()}
	return nil
}

func snapshotProtected(project string) (*protectedSnapshot, error) {
	root, err := os.OpenRoot(project)
	if err != nil {
		return nil, err
	}
	defer root.Close()
	snap := &protectedSnapshot{roots: map[string]map[string]snapEntry{}}
	for _, p := range protectedProjectPaths {
		m := map[string]snapEntry{}
		err := readTree(root, p, m)
		if errors.Is(err, fs.ErrNotExist) {
			snap.roots[p] = nil
			continue
		}
		if err != nil {
			return nil, err
		}
		snap.roots[p] = m
	}
	return snap, nil
}

func sameSnap(a, b map[string]snapEntry) bool {
	if (a == nil) != (b == nil) || len(a) != len(b) {
		return false
	}
	for k, va := range a {
		vb, ok := b[k]
		if !ok || va.isDir != vb.isDir || va.isLink != vb.isLink || va.mode != vb.mode || va.target != vb.target || !bytes.Equal(va.data, vb.data) {
			return false
		}
	}
	return true
}

func restoreSnap(root *os.Root, p string, want map[string]snapEntry) {
	_ = root.RemoveAll(p)
	if want == nil {
		// Remove empty .git only if we left nothing? Leave existing parent dirs intact so user's .git remains intact.
		return
	}
	var keys []string
	for k := range want {
		keys = append(keys, k)
	}
	// Shortest paths first so parent directories precede children.
	for i := 0; i < len(keys); i++ {
		for j := i + 1; j < len(keys); j++ {
			if len(keys[j]) < len(keys[i]) || (len(keys[j]) == len(keys[i]) && keys[j] < keys[i]) {
				keys[i], keys[j] = keys[j], keys[i]
			}
		}
	}
	for _, k := range keys {
		e := want[k]
		if dir := filepath.Dir(k); dir != "." {
			_ = root.MkdirAll(dir, 0o755)
		}
		switch {
		case e.isDir:
			_ = root.MkdirAll(k, e.mode)
		case e.isLink:
			_ = root.Symlink(e.target, k)
		default:
			if f, err := root.OpenFile(k, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, e.mode); err == nil {
				_, _ = f.Write(e.data)
				_ = f.Close()
			}
		}
	}
}

func verifyAndRestoreProtected(project string, snap *protectedSnapshot) string {
	if snap == nil {
		return ""
	}
	root, err := os.OpenRoot(project)
	if err != nil {
		return ".git"
	}
	defer root.Close()
	for _, p := range protectedProjectPaths {
		cur := map[string]snapEntry{}
		err := readTree(root, p, cur)
		if errors.Is(err, fs.ErrNotExist) {
			cur = nil
		} else if err != nil {
			restoreSnap(root, p, snap.roots[p])
			return p
		}
		if !sameSnap(snap.roots[p], cur) {
			restoreSnap(root, p, snap.roots[p])
			return p
		}
	}
	return ""
}

func sandboxArgsForProject(project, tmp string, denies []string, goos string, argv []string) []string {
	var args []string
	for _, d := range denies {
		args = append(args, "--deny", d)
	}
	args = append(args, "--write", project, "--write", tmp)
	if goos == "darwin" {
		for _, rel := range protectedProjectPaths {
			args = append(args, "--deny-write", filepath.Join(project, rel))
		}
	}
	args = append(args, "--env", "TMPDIR", "--net-deny", "--")
	return append(args, argv...)
}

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
	if err := checkNoProtectedSymlinks(project); err != nil {
		return err
	}
	if _, _, err := checkReserveWall([]string{project}, os.Environ()); err != nil {
		return err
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
	tmp, err := makeProjectTemp(project, os.Environ())
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmp)
	denies, wallEnv, err := checkReserveWall([]string{project, tmp}, os.Environ())
	if err != nil {
		return err
	}
	var snap *protectedSnapshot
	if runtime.GOOS != "darwin" {
		snap, err = snapshotProtected(project)
		if err != nil {
			return err
		}
	}
	args := sandboxArgsForProject(project, tmp, denies, runtime.GOOS, r.Argv)
	cmd := exec.Command(wall, args...)
	cmd.Dir = project
	cmd.Env = append([]string{"PATH=/usr/bin:/bin", "HOME=" + tmp, "TMPDIR=" + tmp, "LANG=C"}, wallEnv...)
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
				if runtime.GOOS != "darwin" {
					_ = verifyAndRestoreProtected(project, snap)
				}
				return errors.New(reason)
			}
			if runtime.GOOS != "darwin" {
				if mod := verifyAndRestoreProtected(project, snap); mod != "" {
					return fmt.Errorf("protected path %s cannot be modified inside the sandbox", mod)
				}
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
