package main

// The wall around nexus_secrets exec for an AI the server walls (every AI but the admin, whose driver runs unwalled by
// design): the command runs inside the packaged nova-sandbox (nexus-sandbox, beside this helper), writing only the AI's
// own directory and its own temporary directory, starting in one of them, and never reaching the server's directory,
// ~/.nexus, the secrets store or the login's keys (docs/secrets.md, "nexus_secrets exec and the wall"). The network is
// left as it is: exec is how a granted AI runs gh or git against a forge with a token. A machine where the wall cannot
// be applied runs no walled command: nova-sandbox refuses (exit 125), and a build with no nexus-sandbox refuses here.

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
)

// execWall is one walled exec: the sandbox to run, and what it grants and denies.
type execWall struct {
	sandbox string   // nexus-sandbox
	own     string   // the AI's own directory (the session's), resolved
	temp    string   // its own temporary directory, resolved, or ""
	denied  []string // never reachable, even inside a grant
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
	w := &execWall{sandbox: h.sandboxPath, own: own, temp: ownTempOf(h.tempRoots, project)}
	start, err := filepath.EvalSymlinks(dir)
	if err != nil || !(inside(start, own) || (w.temp != "" && inside(start, w.temp))) {
		where := project
		if w.temp != "" {
			where += " or " + w.temp
		}
		return refuse("the working directory %q is outside this AI's own directories; give a cwd inside %s", dir, where)
	}
	for _, d := range []string{filepath.Join(home, ".nexus"), filepath.Join(homeReal, ".nexus"), server,
		filepath.Join(home, ".config", "nova-secrets"), filepath.Join(home, ".config", "nova-bus"), filepath.Join(home, ".ssh")} {
		if d = filepath.Clean(d); filepath.IsAbs(d) && d != "/" {
			if real, err := filepath.EvalSymlinks(d); err == nil {
				d = real
			}
			dup := false
			for _, have := range w.denied {
				dup = dup || have == d
			}
			if !dup {
				w.denied = append(w.denied, d)
			}
		}
	}
	for _, d := range w.denied {
		if inside(own, d) || (w.temp != "" && inside(w.temp, d)) {
			return refuse("the work directory %s is inside %s, which the wall keeps every command out of", project, d)
		}
	}
	return w, ""
}

// wrap is argv and env run through the sandbox: every name env holds is passed on by name (never as an argument), HOME
// and TMPDIR point inside a grant.
func (w *execWall) wrap(argv, env []string) ([]string, []string) {
	scratch := w.temp
	if scratch == "" {
		scratch = w.own
	}
	var out []string
	for _, kv := range env {
		if k, _, _ := strings.Cut(kv, "="); k != "HOME" && k != "TMPDIR" {
			out = append(out, kv)
		}
	}
	out = append(out, "HOME="+scratch, "TMPDIR="+scratch)
	args := []string{w.sandbox}
	for _, d := range w.denied {
		args = append(args, "--deny", d)
	}
	args = append(args, "--write", w.own)
	if w.temp != "" {
		args = append(args, "--write", w.temp)
	}
	for _, kv := range out {
		switch k, _, _ := strings.Cut(kv, "="); k {
		case "PATH", "HOME", "LANG", "TERM":
		default:
			args = append(args, "--env", k)
		}
	}
	return append(append(args, "--"), argv...), out
}
