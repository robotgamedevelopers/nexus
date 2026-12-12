package main

import (
	_ "embed"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
)

//go:embed darwin.sb.tmpl
var darwinTemplate string

// darwinRoots are the system roots the template grants read as subpaths (@@SYSTEMROOTS@@):
// a command under one needs no --read, and an optional root under one is not granted
// twice. An allow-list: /opt only at /opt/homebrew and /opt/local (/opt/* is
// user-writable), /System and /Library only at the parts programs run from, never whole
// (/System/Volumes/Data is every home directory; /Library holds the TCC database). The
// same list is SystemRoots in models/ProcessWall.cfg (TestDarwinRootsAreTheModels).
var darwinRoots = []string{
	"/usr", "/bin", "/sbin", "/opt/homebrew", "/opt/local",
	"/System/Library", "/System/Cryptexes", "/System/Volumes/Preboot/Cryptexes", "/System/iOSSupport", "/System/DriverKit",
	"/Library/Developer", "/Library/Frameworks", "/Library/Apple", "/Library/Java",
	"/Library/Preferences/com.apple.dt.Xcode.plist", // xcrun reads the Xcode licence agreement here
	"/private/etc", "/private/var/select", "/private/var/db/timezone", "/dev",
}

// privilegedPrograms are the macOS programs that change privilege or the accounts that hold it: sudo, su, login and
// newgrp change who runs; authopen and security_authtrampoline run as root on an authorization; dscl, dseditgroup,
// dsenableroot and sysadminctl edit users and groups (the admin group among them); visudo edits sudo's rules. The
// profile denies their exec by name (@@NOROOT@@), last, whatever the grants. Seatbelt also refuses every setuid
// exec, so this is the second wall, not the only one. The same list is MCPrivileged in models/MCProcessWallReach.tla
// (TestDarwinPrivilegedAreTheModels).
var privilegedPrograms = []string{
	"/usr/bin/sudo", "/usr/bin/su", "/usr/bin/login", "/usr/bin/newgrp",
	"/usr/libexec/authopen", "/usr/libexec/security_authtrampoline",
	"/usr/bin/dscl", "/usr/sbin/dseditgroup", "/usr/sbin/dsenableroot", "/usr/sbin/sysadminctl", "/usr/sbin/visudo",
}

// metalGrants is --gpu: the Metal IOKit clients and XPC services by name, never a
// blanket iokit-open or mach-lookup.
const metalGrants = `
(allow iokit-open (iokit-user-client-class "AGXDeviceUserClient" "IOSurfaceRootUserClient"))
(allow mach-lookup (xpc-service-name "com.apple.MTLCompilerService" "com.apple.coremedia.videoencoder" "com.apple.coremedia.videodecoder"))
`

// darwinProfile fills the template for one run and returns the text and the -D
// parameters it names. Caller paths enter as parameters, except the ancestor and
// link literals, written as is, which is why badPath refuses profile metacharacters.
func darwinProfile(w *wall) (text string, params []string, err error) {
	var sysRoots, optRoots, anc, reads, writes, netLines, denies []string
	for _, r := range darwinRoots {
		sysRoots = append(sysRoots, fmt.Sprintf("(allow file-read* (subpath \"%s\"))", r))
	}
	for _, r := range w.optRoots {
		optRoots = append(optRoots, fmt.Sprintf("(allow file-read* (subpath \"%s\"))", r))
	}
	for _, d := range ancestors(slices.Concat(w.reads, w.writes, w.optRoots)...) {
		anc = append(anc, fmt.Sprintf("(allow file-read-metadata (literal \"%s\"))", d))
	}
	for i, r := range w.reads {
		reads = append(reads, fmt.Sprintf(`(allow file-read* (subpath (param "READ%d")))`, i))
		params = append(params, fmt.Sprintf("READ%d=%s", i, r))
	}
	// Following a symlink needs read on the link: the caller's own spelling of a granted
	// path, and each link among its ancestors, is a literal.
	for _, l := range linkLiterals(w.linkSpellings) {
		reads = append(reads, fmt.Sprintf("(allow file-read* (literal \"%s\"))", l))
	}
	for i, d := range w.writes {
		writes = append(writes, fmt.Sprintf(`(allow file-read* file-write* (subpath (param "WRITE%d")))`, i))
		// A unix socket inside a --write is reachable (project_shell reaches its GitHub grant's sockets so), unless the
		// caller named an outer wall: an AI's own grants (nexus_sandbox) reach no unix socket, as on Linux.
		if !w.noUnix {
			writes = append(writes, fmt.Sprintf(`(allow network-outbound (subpath (param "WRITE%d")))`, i))
		}
		params = append(params, fmt.Sprintf("WRITE%d=%s", i, d))
	}
	if !w.netDeny {
		// DNS is the mDNSResponder socket, so it goes with the network.
		netLines = append(netLines, `(allow network-outbound (remote ip) (literal "/private/var/run/mDNSResponder"))`)
	}
	// No TCP or UDP to this machine's own addresses, open network or not: postgres, redis, sshd and every other
	// service listening here trust a local caller (the 2026-12-11 audit reached a superuser postgres on 127.0.0.1 and
	// on the tailnet address from inside this wall). sandbox-exec takes only "*" or "localhost" as a host, and
	// "localhost" was measured to match every address of this machine: 127.0.0.1, ::1, 0.0.0.0, the LAN, link-local
	// and tailnet addresses of its interfaces, while another host on the LAN stays reachable. It comes after the IP
	// allow above, so it wins (the last rule that matches decides).
	netLines = append(netLines, `(deny network-outbound (remote ip "localhost:*"))`)
	// Each --net-allow port reopened, after the deny: on every address of this machine, as "localhost" means.
	for _, port := range w.netPorts {
		netLines = append(netLines, fmt.Sprintf(`(allow network-outbound (remote ip "localhost:%d"))`, port))
	}
	// Last, so nothing above grants into it: a --deny-write stays readable where granted and denies writes; a --deny
	// is never read, written, run or connected to, even inside a grant.
	for i, p := range w.denyWrites {
		denies = append(denies, fmt.Sprintf(`(deny file-write* (subpath (param "DENYWRITE%d")))`, i))
		params = append(params, fmt.Sprintf("DENYWRITE%d=%s", i, p))
	}
	for i, p := range w.denies {
		denies = append(denies, fmt.Sprintf(`(deny file-read* file-write* process-exec* network-outbound (subpath (param "DENY%d")))`, i))
		params = append(params, fmt.Sprintf("DENY%d=%s", i, p))
	}
	// After the denies, last of all: a --deny-sockets keeps its directory's files as granted and takes back only its
	// unix sockets (project_shell's /tmp: tmux's and the ssh agent's sockets are there).
	for i, p := range w.denySockets {
		denies = append(denies, fmt.Sprintf(`(deny network-outbound (subpath (param "NOSOCK%d")))`, i))
		params = append(params, fmt.Sprintf("NOSOCK%d=%s", i, p))
	}
	var progs []string
	for _, p := range privilegedPrograms {
		progs = append(progs, fmt.Sprintf(`(literal "%s")`, p))
	}
	noRoot := "(deny process-exec* " + strings.Join(progs, " ") + ")"
	fill := map[string]string{
		"@@SYSTEMROOTS@@": strings.Join(sysRoots, "\n"), "@@OPTROOTS@@": strings.Join(optRoots, "\n"), "@@ANCESTORS@@": strings.Join(anc, "\n"),
		"@@READS@@": strings.Join(reads, "\n"), "@@WRITES@@": strings.Join(writes, "\n"),
		"@@NET@@": strings.Join(netLines, "\n"), "@@DENIES@@": strings.Join(denies, "\n"), "@@NOROOT@@": noRoot,
	}
	var out strings.Builder
	used := 0
	for _, line := range strings.Split(darwinTemplate, "\n") {
		body, ok := fill[line]
		if !ok {
			out.WriteString(line + "\n")
			continue
		}
		used++
		if body != "" {
			out.WriteString(body + "\n")
		}
	}
	if used != len(fill) {
		return "", nil, fmt.Errorf("darwin.sb.tmpl and the generator have diverged: %d of %d markers found", used, len(fill))
	}
	text = out.String()
	if w.gpu {
		text += metalGrants
	}
	return text, params, nil
}

// ancestors is every proper ancestor of paths, "/" excluded, sorted, once each: stat
// on them is what lets mkdir and stat by absolute path reach a granted directory.
func ancestors(paths ...string) []string {
	var out []string
	for _, p := range paths {
		for d := filepath.Dir(filepath.Clean(p)); filepath.Dir(d) != d; d = filepath.Dir(d) {
			if !slices.Contains(out, d) {
				out = append(out, d)
			}
		}
	}
	slices.Sort(out)
	return out
}

// linkLiterals is each spelling and every symlink among its ancestors, once, in order.
func linkLiterals(spellings []string) []string {
	var out []string
	add := func(p string) {
		if !slices.Contains(out, p) {
			out = append(out, p)
		}
	}
	for _, s := range spellings {
		for d := filepath.Dir(s); filepath.Dir(d) != d; d = filepath.Dir(d) {
			if fi, err := os.Lstat(d); err == nil && fi.Mode()&os.ModeSymlink != 0 {
				add(d)
			}
		}
		add(s)
	}
	return out
}
