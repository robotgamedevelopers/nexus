package main

import (
	"errors"
	"fmt"
	"io/fs"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
)

// refusal is one reason the wall will not start. Every independent problem is
// reported at once, one line each.
type refusal struct{ reason, text string }

func refuse(reason, format string, a ...any) refusal {
	return refusal{reason, fmt.Sprintf(format, a...)}
}

// spec is the command line as given.
type spec struct {
	reads, writes, netAllow, passEnv []string
	denies                           []string // --deny: never reachable, even inside a grant
	denyWrites                       []string // --deny-write: never writable, even inside a --write grant
	denySockets                      []string // --deny-sockets: no unix socket in it reachable, even inside a --write
	execs                            []string // --exec: the only files that run
	netTCP                           []string // --net-tcp: the only TCP ports connected to, on any host
	dialFd                           string   // --dial-fd: the caller's socket the command reaches it by
	netDeny, gpu                     bool
	argv                             []string
	outer                            *outerWall // the caller's outer wall (outer.go), or nil
}

// wall is a checked spec: every path absolute, existing and symlink-free.
type wall struct {
	reads, writes []string
	linkSpellings []string // the caller's spelling where it differs from the resolved path
	denies        []string // --deny, as given (cleaned) and as it resolves: never reachable, even inside a grant
	denyWrites    []string // --deny-write, as given (cleaned) and as it resolves: never writable, even inside a --write grant
	denySockets   []string // --deny-sockets, as given (cleaned) and as it resolves: no unix socket reachable there
	optRoots      []string // darwin: the active developer directory the /usr/bin shims read
	netDeny, gpu  bool
	noUnix        bool     // no unix socket even inside a --write: the caller named an outer wall (outer.go)
	netPorts      []uint16 // --net-allow, loopback only
	execs         []string // --exec as resolved, and the ELF interpreter each names: the only files that run
	netTCP        []uint16 // --net-tcp: TCP connects to these ports only, any host; no TCP bind
	netEphemeral  bool     // --net-tcp ephemeral: bind and listen on an ephemeral port, connect to that range
	ephemeralLow  uint16   // the host's ephemeral range, set by planLinux for --net-tcp ephemeral
	ephemeralHigh uint16
	dialFd        int      // --dial-fd: the caller's unix stream socket, the command's descriptor 3; 0 none
	passEnv       []string // --env names, beyond PATH, HOME, LANG and TERM
	command       string
	argv          []string
}

func resolveNearest(p string) (string, error) {
	p = filepath.Clean(p)
	var tail []string
	cur := p
	for {
		if got, err := filepath.EvalSymlinks(cur); err == nil {
			for i := len(tail) - 1; i >= 0; i-- {
				got = filepath.Join(got, tail[i])
			}
			return got, nil
		} else if !errors.Is(err, os.ErrNotExist) {
			return "", err
		}
		parent := filepath.Dir(cur)
		if parent == cur {
			return p, nil
		}
		tail = append(tail, filepath.Base(cur))
		cur = parent
	}
}

// build checks s for goos and returns the wall, or every refusal it holds. It creates
// nothing.
func build(s spec, goos string) (*wall, []refusal) {
	var bad []refusal
	w := &wall{netDeny: s.netDeny, gpu: s.gpu, noUnix: s.outer != nil}
	if s.gpu && goos != "darwin" {
		bad = append(bad, refuse("bad_gpu", "--gpu is macOS only; on Linux grant the device directory itself, e.g. --write /dev/dri"))
	}
	bad = append(bad, buildLinuxOnly(s, goos, w)...)
	if len(s.netAllow) > 0 && !s.netDeny {
		bad = append(bad, refuse("bad_net", "--net-allow reopens a port under --net-deny and means nothing without it"))
	}
	for _, hp := range s.netAllow {
		host, port, err := net.SplitHostPort(hp)
		ip := net.ParseIP(host)
		n, perr := strconv.ParseUint(port, 10, 16)
		switch {
		case err != nil || perr != nil || n == 0:
			bad = append(bad, refuse("bad_net", "--net-allow wants host:port and got %s", hp))
		case !strings.EqualFold(host, "localhost") && (ip == nil || !ip.IsLoopback()):
			bad = append(bad, refuse("bad_net", "--net-allow %s is not loopback; the kernel filters by port only, so a remote host cannot be named honestly", hp))
		default:
			w.netPorts = append(w.netPorts, uint16(n))
		}
	}
	for _, raw := range s.denies {
		c := filepath.Clean(raw)
		switch {
		case !filepath.IsAbs(raw):
			bad = append(bad, refuse("bad_deny", "--deny %q is not an absolute path", raw))
			continue
		case c == "/":
			bad = append(bad, refuse("bad_deny", "--deny / would deny everything; name the directory to keep out"))
			continue
		case badPath("", c) != "":
			bad = append(bad, refuse("bad_deny", "--deny %s %s", c, badPath("", c)))
			continue
		}
		forms := []string{c}
		if got, err := filepath.EvalSymlinks(c); err == nil && got != c {
			forms = append(forms, got)
		}
		for _, f := range forms {
			if !slices.Contains(w.denies, f) {
				w.denies = append(w.denies, f)
			}
		}
	}
	for _, raw := range s.denyWrites {
		c := filepath.Clean(raw)
		switch {
		case !filepath.IsAbs(raw):
			bad = append(bad, refuse("bad_deny_write", "--deny-write %q is not an absolute path", raw))
			continue
		case c == "/":
			bad = append(bad, refuse("bad_deny_write", "--deny-write / would deny everything; name the directory to keep read-only"))
			continue
		case badPath(goos, c) != "":
			bad = append(bad, refuse("bad_deny_write", "--deny-write %s %s", c, badPath(goos, c)))
			continue
		}
		forms := []string{c}
		if got, err := resolveNearest(c); err == nil && got != c {
			if msg := badPath(goos, got); msg != "" {
				bad = append(bad, refuse("bad_deny_write", "--deny-write %s resolves to %s (%s)", c, got, msg))
				continue
			}
			forms = append(forms, got)
		}
		for _, f := range forms {
			if !slices.Contains(w.denyWrites, f) {
				w.denyWrites = append(w.denyWrites, f)
			}
		}
	}
	for _, raw := range s.denySockets {
		c := filepath.Clean(raw)
		switch {
		case !filepath.IsAbs(raw):
			bad = append(bad, refuse("bad_deny_sockets", "--deny-sockets %q is not an absolute path", raw))
			continue
		case c == "/":
			bad = append(bad, refuse("bad_deny_sockets", "--deny-sockets / would close every unix socket; name the shared directory, such as /tmp"))
			continue
		case badPath("", c) != "":
			bad = append(bad, refuse("bad_deny_sockets", "--deny-sockets %s %s", c, badPath("", c)))
			continue
		}
		forms := []string{c}
		if got, err := filepath.EvalSymlinks(c); err == nil && got != c {
			forms = append(forms, got)
		}
		for _, f := range forms {
			if !slices.Contains(w.denySockets, f) {
				w.denySockets = append(w.denySockets, f)
			}
		}
	}
	resolveAll := func(flag string, raw []string, dst *[]string, outer []string) {
		for _, r := range raw {
			got, rf := resolveDir(goos, flag, r)
			if rf != nil {
				bad = append(bad, *rf)
				continue
			}
			if underAny(got, w.denies) || underAny(filepath.Clean(r), w.denies) {
				bad = append(bad, refuse("bad_"+strings.TrimPrefix(flag, "--"), "%s %s is inside a --deny directory (%s), which is never reachable", flag, r, strings.Join(w.denies, " ")))
				continue
			}
			if flag == "--write" && (underAny(got, w.denyWrites) || underAny(filepath.Clean(r), w.denyWrites)) {
				bad = append(bad, refuse("bad_write", "--write %s is inside a --deny-write directory (%s), which is never writable", r, strings.Join(w.denyWrites, " ")))
				continue
			}
			if s.outer != nil && !s.outer.holds(got, outer, flag == "--read") {
				bad = append(bad, refuse("bad_"+strings.TrimPrefix(flag, "--"), "%s %s resolves to %s, outside the wall the caller named (%s; a root that is a link, or has one in its path, holds nothing, and ~/.ssh, ~/.nexus, ~/.config/nova-bus and the credential stores are never inside it)", flag, r, got, map[string]string{"--read": outerReadVariable, "--write": outerWriteVariable}[flag]))
				continue
			}
			c := filepath.Clean(r)
			if m := badPath(goos, c); m != "" { // the spelling is a literal in the profile too
				bad = append(bad, refuse("bad_"+strings.TrimPrefix(flag, "--"), "%s %s %s", flag, c, m))
				continue
			}
			*dst = append(*dst, got)
			if c != got && !slices.Contains(w.linkSpellings, c) {
				w.linkSpellings = append(w.linkSpellings, c)
			}
		}
	}
	var outerReads, outerWrites []string
	if s.outer != nil {
		outerReads, outerWrites = s.outer.reads, s.outer.writes
	}
	resolveAll("--read", s.reads, &w.reads, outerReads)
	resolveAll("--write", s.writes, &w.writes, outerWrites)
	if goos == "darwin" {
		w.optRoots = developerDir("/var/db/xcode_select_link")
	} else {
		// Landlock only grants: it cannot take a directory back out of a grant, so a --deny inside one refuses the
		// start rather than leave it reachable. Grant the directories beside it instead.
		for _, d := range w.denies {
			for _, g := range w.reach(goos) {
				if d == g || strings.HasPrefix(d, strings.TrimSuffix(g, "/")+"/") {
					bad = append(bad, refuse("deny_inside", "--deny %s lies inside %s, and Linux cannot keep a directory out of a grant; grant the directories beside it instead", d, g))
					break
				}
			}
		}
		for _, d := range w.denyWrites {
			for _, g := range w.writes {
				if d == g || strings.HasPrefix(d, strings.TrimSuffix(g, "/")+"/") {
					bad = append(bad, refuse("deny_inside", "--deny-write %s lies inside %s, and Linux cannot keep a directory out of a --write grant", d, g))
					break
				}
			}
		}
	}
	for _, n := range s.passEnv {
		if !envNameOK(n) {
			bad = append(bad, refuse("bad_env", "--env wants a name of letters, digits and underscores, got %q", n))
		} else if !slices.Contains(w.passEnv, n) {
			w.passEnv = append(w.passEnv, n)
		}
	}
	if len(s.argv) > 0 {
		spelled, target, rf := resolveCommand(s.argv[0])
		switch {
		case rf != nil:
			bad = append(bad, *rf)
		case len(w.execs) > 0 && !slices.Contains(w.execs, target):
			bad = append(bad, refuse("bad_exec", "%s is not among the --exec files, the only ones that run; name it with --exec", target))
		case len(w.execs) == 0 && !underAny(target, w.reach(goos)):
			bad = append(bad, refuse("bad_read", "%s is under no system root, --read or --write; name its directory with --read", target))
		case badPath(goos, spelled) != "":
			bad = append(bad, refuse("bad_read", "the command %s %s", spelled, badPath(goos, spelled)))
		default:
			// The exec target is the caller's spelling made absolute, symlinks kept, and
			// argv is the caller's verbatim: a multi-call binary, a venv python, a
			// cc->clang shim or a #! script reached through a link sees the name it was
			// invoked as. Only the checks above use the resolved target.
			w.command, w.argv = spelled, s.argv
			if spelled != target && !slices.Contains(w.linkSpellings, spelled) {
				w.linkSpellings = append(w.linkSpellings, spelled) // macOS reads a link it follows
			}
		}
	}
	if len(bad) > 0 {
		return nil, bad
	}
	return w, nil
}

func systemRoots(goos string) []string {
	if goos == "darwin" {
		return darwinRoots
	}
	return linuxReadRoots
}

// reach is every directory the wall lets the command see: the system roots and every grant.
func (w *wall) reach(goos string) []string {
	return slices.Concat(systemRoots(goos), w.optRoots, w.reads, w.writes)
}

// resolveDir checks one caller directory: absolute, existing, a directory, and
// carrying nothing the generated rules cannot. It returns the symlink-free path.
// A --write directory is granted only as itself (writeRootRefusal): never as what
// a link at its name, or in its path, resolves to.
func resolveDir(goos, flag, raw string) (string, *refusal) {
	reason := "bad_" + strings.TrimPrefix(flag, "--")
	fail := func(format string, a ...any) (string, *refusal) {
		r := refuse(reason, "%s "+format, append([]any{flag}, a...)...)
		return "", &r
	}
	if !filepath.IsAbs(raw) {
		return fail("%q is not an absolute path", raw)
	}
	fi, err := os.Stat(raw)
	if err != nil || !fi.IsDir() {
		if flag == "--write" && os.IsNotExist(err) {
			return fail("%s is not an existing directory; mkdir -p %s", raw, raw)
		}
		return fail("%s is not an existing directory; none is created", raw)
	}
	resolved, err := filepath.EvalSymlinks(raw)
	if err != nil {
		return fail("%s could not be resolved: %v", raw, err)
	}
	if flag == "--write" {
		if why := writeRootRefusal(goos, raw, resolved); why != "" {
			return fail("%s %s", raw, why)
		}
	}
	if m := badPath(goos, resolved); m != "" {
		return fail("%s %s", resolved, m)
	}
	return resolved, nil
}

// writeRootRefusal says why the --write directory raw, which resolves to resolved, is
// not granted, or "". A write root is granted by its name at every start, and whoever
// writes inside a directory could once move it and leave a link at its name, so the
// wall grants one only while it is its own real path: the directory itself, no link at
// its name or in its path. The link is never followed to what it names. On macOS the
// system's own links at the root (darwinAliases) are not a link in this sense.
func writeRootRefusal(goos, raw, resolved string) string {
	named := filepath.Clean(raw)
	if isOwnRealPath(goos, named, resolved) {
		return ""
	}
	if fi, err := os.Lstat(named); err == nil && fi.Mode()&os.ModeSymlink != 0 {
		return fmt.Sprintf("is a symbolic link (to %s), and a directory the wall writes is granted only as itself: name the directory, never a link to it", resolved)
	}
	return fmt.Sprintf("is not its own real path (it is %s; a link stands in its path), and a directory the wall writes is granted only as itself: name it by its real path", resolved)
}

// isOwnRealPath reports whether the path named, which resolves to resolved, is its
// own real path: the same, or on macOS the same but for the system's link in its
// first component.
func isOwnRealPath(goos, named, resolved string) bool {
	return resolved == named || resolved == darwinAlias(goos, named)
}

// darwinAliases are macOS's own links at the root, which only the system writes: a
// path through one names the same directory as its real path under /private.
var darwinAliases = []string{"/tmp", "/var", "/etc"}

// darwinAlias is p as macOS resolves its first component (/tmp/x is /private/tmp/x),
// or p itself: on another system, or under no alias.
func darwinAlias(goos, p string) string {
	if goos != "darwin" {
		return p
	}
	for _, a := range darwinAliases {
		if p == a || strings.HasPrefix(p, a+"/") {
			return "/private" + p
		}
	}
	return p
}

// badPath says why a path cannot go into the generated rules, or "". On darwin a path
// is written into the profile text (the ancestor literals), so a quote, backslash or
// paren could rewrite the profile: such a path is refused, not quoted. A control
// character is refused everywhere.
func badPath(goos, p string) string {
	if i := strings.IndexAny(p, "\"\\()"); goos == "darwin" && i >= 0 {
		return fmt.Sprintf("holds %q, which the generated profile cannot carry", string(p[i]))
	}
	if strings.ContainsFunc(p, func(r rune) bool { return r < 0x20 || r == 0x7f }) {
		return "holds a control character, which the generated rules cannot carry"
	}
	return ""
}

func underAny(p string, roots []string) bool {
	return slices.ContainsFunc(roots, func(d string) bool { return p == d || strings.HasPrefix(p, strings.TrimSuffix(d, "/")+"/") })
}

// wallLine is the one stderr line a run prints once the wall has been built.
// System roots are not listed. net=denied only when --net-deny was set.
func wallLine(w *wall) string {
	net := "open"
	if w.netDeny {
		net = "denied"
	}
	if len(w.netTCP) > 0 || w.netEphemeral {
		var ports []string
		for _, p := range w.netTCP {
			ports = append(ports, strconv.Itoa(int(p)))
		}
		if w.netEphemeral {
			ports = append(ports, "ephemeral")
		}
		net = "tcp:" + strings.Join(ports, ",")
	}
	if len(w.execs) > 0 {
		net += " exec=" + strings.Join(w.execs, ",")
	}
	if w.dialFd > 0 {
		net += " dial=3"
	}
	if len(w.reads)+len(w.writes) == 0 {
		return "WALL grants=none net=" + net
	}
	s := "WALL"
	if len(w.reads) > 0 {
		s += " read=" + strings.Join(w.reads, ",")
	}
	if len(w.writes) > 0 {
		s += " write=" + strings.Join(w.writes, ",")
	}
	return s + " net=" + net
}

// outsideCwd reports a working directory outside the system roots and every grant.
// The text names a directory to cd into, or tells the caller to --read this one.
func outsideCwd(dir string, w *wall, goos string) (refusal, bool) {
	if underAny(dir, w.reach(goos)) {
		return refusal{}, false
	}
	grant := "a granted directory"
	switch {
	case len(w.writes) > 0:
		grant = w.writes[0]
	case len(w.reads) > 0:
		grant = w.reads[0]
	}
	return refuse("cwd", "%s is outside the wall; cd %s or add --read %s", dir, grant, dir), true
}

// resolveCommand finds the command on PATH and checks it can run, outside the wall:
// sandbox-exec's own exec failure is an exit 71 that cannot be told from the command's.
// It returns the caller's spelling made absolute (symlinks kept) and the resolved
// target. A name on no PATH entry or a path that does not exist is not_found (127); an
// existing file that cannot be executed is not_executable (126).
func resolveCommand(name string) (spelled, target string, _ *refusal) {
	found, err := exec.LookPath(name)
	if strings.Contains(name, "/") {
		found, err = name, nil
	}
	if err == nil {
		found, err = filepath.Abs(found)
	}
	fi, serr := os.Stat(found)
	if err != nil || errors.Is(serr, fs.ErrNotExist) {
		r := refuse("not_found", "%s is on no PATH entry or does not exist", name)
		return "", "", &r
	}
	if serr != nil || fi.IsDir() || fi.Mode().Perm()&0o111 == 0 {
		r := refuse("not_executable", "%s is not an executable file", found)
		return "", "", &r
	}
	target, err = filepath.EvalSymlinks(found)
	if err != nil {
		target = found
	}
	return found, target, nil
}

// developerDir is the directory the xcode-select link points at, when it is not under
// a fixed root: the /usr/bin compiler and git shims read it to find the tools. The
// shims also read Info.plist and SharedFrameworks beside Developer, so the grant is
// its parent. A quoted literal carries parentheses; a quote or backslash it cannot.
func developerDir(link string) []string {
	t, err := os.Readlink(link)
	if err != nil || t == "" {
		return nil
	}
	if !filepath.IsAbs(t) {
		t = filepath.Join(filepath.Dir(link), t)
	}
	if got, err := filepath.EvalSymlinks(t); err == nil {
		t = got
	}
	t = strings.TrimSuffix(t, "/Developer")
	if fi, err := os.Stat(t); err != nil || !fi.IsDir() || t == "/" || underAny(t, darwinRoots) || strings.ContainsAny(t, `"\`) || badPath("", t) != "" {
		return nil
	}
	return []string{t}
}

// envNameOK is a letter or underscore, then letters, digits and underscores.
var envNameOK = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*$`).MatchString

var posIntOK = regexp.MustCompile(`^[1-9][0-9]*$`).MatchString

var reserveCountVars = map[string]bool{
	"NOVA_RESERVE_CPUS": true, "GOMAXPROCS": true, "CARGO_BUILD_JOBS": true,
	"RAYON_NUM_THREADS": true, "CMAKE_BUILD_PARALLEL_LEVEL": true,
}

// passedEnv keeps PATH, HOME, LANG, TERM, positive-integer nova-reserve thread
// counts and extra. Never nil: syscall.Exec inherits a nil env.
func passedEnv(env, extra []string) []string {
	keep := map[string]bool{"PATH": true, "HOME": true, "LANG": true, "TERM": true}
	for _, n := range extra {
		keep[n] = true
	}
	out, seen := []string{}, map[string]bool{}
	for _, e := range env {
		if n, v, ok := strings.Cut(e, "="); ok && !seen[n] && (keep[n] || (reserveCountVars[n] && posIntOK(v))) {
			seen[n], out = true, append(out, e)
		}
	}
	return out
}
func missingEnv(env, names []string) (bad []refusal) {
	have := map[string]bool{}
	for _, e := range env {
		if n, _, ok := strings.Cut(e, "="); ok {
			have[n] = true
		}
	}
	for _, n := range names {
		if !envNameOK(n) || have[n] {
			continue
		}
		have[n] = true
		bad = append(bad, refuse("bad_env", "--env %s is not set; set it in the environment, the value is never an argument", n))
	}
	return bad
}
