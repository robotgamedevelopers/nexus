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
	// xcrun metal: the Metal Toolchain is a cryptex cryptexd mounts here (com.apple.MobileAsset.MetalToolchain-*)
	"/private/var/run/com.apple.security.cryptexd/mnt",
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
	// sandbox-exec takes only the literal "localhost" as a host here, and it admits
	// both 127.0.0.1 and ::1.
	for _, port := range w.netPorts {
		netLines = append(netLines, fmt.Sprintf(`(allow network-outbound (remote ip "localhost:%d"))`, port))
	}
	// After every grant, so none reaches it: the command removes or renames no --write directory, and no directory
	// between a --write and a path the wall names inside it (heldNames). A grant of a directory otherwise covers
	// the directory's own name, and every rule here is written against a name. The plain literal, whatever stands at
	// the name: measured on macOS 27.3 beside (require-all (vnode-type DIRECTORY) (literal ...)), the two refuse the
	// same rename, rmdir and rename-over and leave the same work inside alone; the literal needs no file type to hold.
	for i, p := range heldNames(w) {
		denies = append(denies, fmt.Sprintf(`(deny file-write-unlink (literal (param "HELD%d")))`, i))
		params = append(params, fmt.Sprintf("HELD%d=%s", i, p))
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
	fill := map[string]string{
		"@@SYSTEMROOTS@@": strings.Join(sysRoots, "\n"), "@@OPTROOTS@@": strings.Join(optRoots, "\n"), "@@ANCESTORS@@": strings.Join(anc, "\n"),
		"@@READS@@": strings.Join(reads, "\n"), "@@WRITES@@": strings.Join(writes, "\n"),
		"@@NET@@": strings.Join(netLines, "\n"), "@@DENIES@@": strings.Join(denies, "\n"),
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

// heldNames is every name the command may not remove or rename, sorted, once each:
// each --write directory, and each directory between a --write and a path the wall
// names inside it (another --write, a --deny, a --deny-write, a --deny-sockets). A
// rule is written against a name: were the command to move a --write away, a link
// could stand at its name when a wall is next built on it; were it to move a directory
// that holds a denied path, the path would no longer be the one denied. What is inside
// a --write stays the command's to create, change, rename and delete.
func heldNames(w *wall) []string {
	var out []string
	add := func(p string) {
		if !slices.Contains(out, p) {
			out = append(out, p)
		}
	}
	inside := func(p, root string) bool { return strings.HasPrefix(p, strings.TrimSuffix(root, "/")+"/") }
	for _, root := range w.writes {
		add(root)
		for _, p := range slices.Concat(w.writes, w.denies, w.denyWrites, w.denySockets) {
			if !inside(p, root) {
				continue
			}
			for d := filepath.Dir(p); inside(d, root); d = filepath.Dir(d) {
				add(d)
			}
		}
	}
	slices.Sort(out)
	return out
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
