package main

// The wall around nexus_secrets exec for an AI the server walls (every AI but the admin, whose driver runs unwalled by
// design): the command runs inside the packaged nova-sandbox (nexus-sandbox, beside this helper), writing only the AI's
// own directory and its own temporary directory, starting in one of them, and never reaching the server's directory,
// ~/.nexus, the secrets store or the login's keys (docs/secrets.md, "nexus_secrets exec and the wall"). The network is
// left as it is: exec is how a granted AI runs gh or git against a forge with a token. A machine where the wall cannot
// be applied runs no walled command: nova-sandbox refuses (exit 125), and a build with no nexus-sandbox refuses here.

import (
	"bytes"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
)

const (
	wallReadVariable  = "NEXUS_WALL_READ"
	wallWriteVariable = "NEXUS_WALL_WRITE"
	wallDenyVariable  = "NEXUS_WALL_DENY"
)

var protectedProjectPaths = []string{".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"}
var protectedLinkCheckPaths = []string{".git", ".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"}

// execWall is one walled exec: the sandbox to run, and what it grants and denies.
type execWall struct {
	sandbox string   // nexus-sandbox
	home    string   // the server login's home: nexus-sandbox's HOME, where its floor (~/.ssh, ~/.nexus, ...) is
	own     string   // the AI's own directory (the session's), resolved
	temp    string   // its own temporary directory, resolved, or ""
	denied  []string // never reachable, even inside a grant
	wallEnv []string // NEXUS_WALL_READ / NEXUS_WALL_WRITE forwarded to nexus-sandbox (outerWallOf)
	goos    string   // runtime.GOOS or a test's OS
}

func extractWallEnv(env []string) []string {
	var out []string
	for _, name := range []string{wallReadVariable, wallWriteVariable, wallDenyVariable} {
		for i := len(env) - 1; i >= 0; i-- {
			if strings.HasPrefix(env[i], name+"=") {
				out = append(out, env[i])
				break
			}
		}
	}
	return out
}

func wallReal(p string) string {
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
		real := wallReal(r)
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
	roots map[string]map[string]snapEntry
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
		return
	}
	var keys []string
	for k := range want {
		keys = append(keys, k)
	}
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

// aiTempDir is the AI's own temporary directory under tmpRoot, as the server names it (src/policy/host.cpp aiTemp):
// nexus-ai-<the directory's name, at most 32 safe characters>-<FNV-1a of the directory as given, 8 hex>.
func aiTempDir(tmpRoot, cwd string) string {
	if !filepath.IsAbs(tmpRoot) || !filepath.IsAbs(cwd) {
		return ""
	}
	h := uint32(2166136261)
	for i := 0; i < len(cwd); i++ {
		h = (h ^ uint32(cwd[i])) * 16777619
	}
	base := ""
	if !strings.HasSuffix(cwd, "/") {
		base = filepath.Base(cwd)
	}
	var name strings.Builder
	for i := 0; i < len(base) && name.Len() < 32; i++ {
		c := base[i]
		if c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '-' || c == '_' || c == '.' {
			name.WriteByte(c)
		} else {
			name.WriteByte('_')
		}
	}
	if name.Len() == 0 {
		name.WriteString("ai")
	}
	root := tmpRoot
	for len(root) > 1 && strings.HasSuffix(root, "/") {
		root = root[:len(root)-1]
	}
	return fmt.Sprintf("%s/nexus-ai-%s-%08x", root, name.String(), h)
}

// ownTempOf is the AI's own temporary directory under the first of roots where the server made it: a directory of this
// login's, not a link, that no one else can enter (as src/server/drivers.cpp ownTemp checks it); "" where there is none.
func ownTempOf(roots []string, project string) string {
	for _, r := range roots {
		real, err := filepath.EvalSymlinks(r)
		if err != nil {
			continue
		}
		dir := aiTempDir(real, project)
		var st syscall.Stat_t
		if dir == "" || syscall.Lstat(dir, &st) != nil {
			continue
		}
		if st.Mode&syscall.S_IFMT == syscall.S_IFDIR && st.Uid == uint32(os.Geteuid()) && st.Mode&0o077 == 0 {
			return dir
		}
	}
	return ""
}

// inside says whether path is dir or under it.
func inside(path, dir string) bool {
	return path == dir || strings.HasPrefix(path, strings.TrimSuffix(dir, "/")+"/")
}

// wallFor checks a walled exec before anything is decrypted: the AI's own directory (project), the directory the
// command starts in (dir), and the sandbox. server is the server's directory (the vault binding's root). It returns the
// wall, or the refusal line.
func wallFor(h storeExecHost, project, dir, server string) (*execWall, string) {
	refuse := func(format string, a ...any) (*execWall, string) {
		return nil, "SECRETS EXEC REFUSED reason=wall: " + fmt.Sprintf(format, a...) + "\n"
	}
	if h.sandboxPath == "" {
		return refuse("this server build has no nexus-sandbox beside nexus-secrets, so the command cannot be walled " +
			"and does not run (docs/secrets.md, \"nexus_secrets exec and the wall\")")
	}
	own, err := filepath.EvalSymlinks(project)
	if project == "" || err != nil || !filepath.IsAbs(own) {
		return refuse("this session has no work directory of its own to run the command in")
	}
	home := filepath.Clean(h.home)
	homeReal, err := filepath.EvalSymlinks(home)
	if err != nil {
		homeReal = home
	}
	for _, hm := range []string{home, homeReal} {
		if own == "/" || inside(hm, own) {
			return refuse("the work directory %s holds the server login's home, so no wall can keep the store out of it", project)
		}
	}
	goos := h.goos
	if goos == "" {
		goos = runtime.GOOS
	}
	w := &execWall{sandbox: h.sandboxPath, home: home, own: own, temp: ownTempOf(h.tempRoots, project), goos: goos}
	if err := checkNoProtectedSymlinks(own); err != nil {
		return refuse("%v", err)
	}
	homes := []string{home}
	if homeReal != home {
		homes = append(homes, homeReal)
	}
	_, okR := wallList(h.wallEnv, wallReadVariable)
	writeRoots, okW := wallList(h.wallEnv, wallWriteVariable)
	if okR || okW {
		if !okR || !okW {
			return refuse("this server named an incomplete process wall (" + wallReadVariable + ", " + wallWriteVariable + ")")
		}
		if !withinWall(filepath.Clean(project), writeRoots, homes) || !withinWall(own, writeRoots, homes) {
			return refuse("the work directory %s is outside %s", project, wallWriteVariable)
		}
		if w.temp != "" && !withinWall(w.temp, writeRoots, homes) {
			w.temp = ""
		}
		for _, name := range []string{wallReadVariable, wallWriteVariable} {
			for i := len(h.wallEnv) - 1; i >= 0; i-- {
				if strings.HasPrefix(h.wallEnv[i], name+"=") {
					w.wallEnv = append(w.wallEnv, h.wallEnv[i])
					break
				}
			}
		}
	}
	start, err := filepath.EvalSymlinks(dir)
	if err != nil || !(inside(start, own) || (w.temp != "" && inside(start, w.temp))) {
		where := project
		if w.temp != "" {
			where += " or " + w.temp
		}
		return refuse("the working directory %q is outside this AI's own directories; give a cwd inside %s", dir, where)
	}
	denyInputs := []string{server, server + "-vault-wrap"} // the running server's, and its key's folder beside it
	for _, d := range nexusDirs {
		denyInputs = append(denyInputs, filepath.Join(home, d), filepath.Join(homeReal, d))
	}
	denyInputs = append(denyInputs,
		filepath.Join(home, ".config", "nova-secrets"), filepath.Join(home, ".config", "nova-bus"), filepath.Join(home, ".ssh"))
	extraDenies, _ := wallList(h.wallEnv, wallDenyVariable)
	denyInputs = append(denyInputs, extraDenies...)
	for _, d := range denyInputs {
		if d = filepath.Clean(d); filepath.IsAbs(d) && d != "/" {
			forms := []string{d}
			if real, err := filepath.EvalSymlinks(d); err == nil && real != d {
				forms = append(forms, real)
			}
			for _, f := range forms {
				dup := false
				for _, have := range w.denied {
					dup = dup || have == f
				}
				if !dup {
					w.denied = append(w.denied, f)
				}
			}
		}
	}
	for _, d := range w.denied {
		if inside(own, d) || (w.temp != "" && inside(w.temp, d)) || inside(start, d) {
			return refuse("the work directory %s is inside %s, which the wall keeps every command out of", project, d)
		}
	}
	return w, ""
}

// wrap is argv and env run through the sandbox: every name env holds is passed on by name (never as an argument), and
// the command's HOME and TMPDIR point inside a grant (its own temporary directory, else its own directory).
//
// nova-sandbox itself runs with the login's HOME, and the command gets its own HOME from /usr/bin/env inside the wall:
// nova-sandbox reads HOME as the login's home, where its floor is (~/.ssh, ~/.nexus and the credential stores), and a
// root of NEXUS_WALL_WRITE at or above HOME holds nothing. Handed the temporary directory as HOME, it refused that very
// directory's --write (bad_write), so no granted AI ran any command under the server's wall (re-23b95788, 2026-12-19),
// and its floor guarded a place under the temporary directory instead of the login's own.
func (w *execWall) wrap(argv, env []string) ([]string, []string) {
	scratch := w.temp
	if scratch == "" {
		scratch = w.own
	}
	var out []string
	for _, kv := range env {
		if k, _, _ := strings.Cut(kv, "="); k != "HOME" && k != "TMPDIR" && k != wallReadVariable && k != wallWriteVariable {
			out = append(out, kv)
		}
	}
	out = append(out, "HOME="+w.home, "TMPDIR="+scratch)
	args := []string{w.sandbox}
	for _, d := range w.denied {
		args = append(args, "--deny", d)
	}
	args = append(args, "--write", w.own)
	if w.temp != "" {
		args = append(args, "--write", w.temp)
	}
	if w.goos == "darwin" {
		for _, rel := range protectedProjectPaths {
			args = append(args, "--deny-write", filepath.Join(w.own, rel))
		}
	}
	for _, kv := range out {
		switch k, _, _ := strings.Cut(kv, "="); k {
		case "PATH", "HOME", "LANG", "TERM":
		default:
			args = append(args, "--env", k)
		}
	}
	out = append(out, w.wallEnv...)
	args = append(args, "--", envProgram, "HOME="+scratch)
	return append(args, argv...), out
}

// envProgram sets the command's own HOME inside the wall (wrap). It reads a first word holding "=" as one more
// variable, so a walled command's first word never holds one (storeExec refuses it before anything is decrypted).
const envProgram = "/usr/bin/env"
