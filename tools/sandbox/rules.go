package main

import (
	"os"
	"path/filepath"
)

// The Landlock access bits of uapi/linux/landlock.h, in ABI order.
const (
	fsExecute         = 1 << 0
	fsWriteFile       = 1 << 1
	fsReadFile        = 1 << 2
	fsReadDir         = 1 << 3
	fsMakeAll         = 0x1FF0 // REMOVE_DIR through MAKE_SYM, bits 4-12
	fsRefer           = 1 << 13
	fsTruncate        = 1 << 14
	fsIoctlDev        = 1 << 15
	netBindTCP        = 1 << 0
	netConnectTCP     = 1 << 1
	scopeAbstractUnix = 1 << 0
	scopeSignal       = 1 << 1
)

// linuxReadRoots is what a command needs to run, read-only, skipped if absent. /proc
// and not /proc/self: that resolves at open time to the tool's own pid. Another
// process's environment, memory, maps and descriptors there are still refused: at abi 6
// Landlock refuses the ptrace access they need to any process outside the wall. Not /opt,
// where software and reference trees the caller never named live (a command there needs
// --read), and not /dev whole: its devices are named below.
var linuxReadRoots = []string{"/usr", "/bin", "/sbin", "/lib", "/lib64", "/etc", "/run/systemd/resolve", "/proc"}

// linuxReadFiles are the devices a command reads, each a file rule.
var linuxReadFiles = []string{"/dev/zero", "/dev/full", "/dev/random", "/dev/urandom"}

// linuxWriteFiles are the devices a command writes.
var linuxWriteFiles = []string{"/dev/null", "/dev/tty"}

// linuxWriteDirs are writable system directories, skipped if absent, each without
// listing (shmMask). /dev/shm is shared with every process on the host and POSIX shared
// memory and semaphores (Python multiprocessing and others) live there: the command
// makes, uses and removes its own objects by name, and cannot list the directory to
// find another process's.
var linuxWriteDirs = []string{"/dev/shm"}

// minABI is the oldest Landlock ABI the wall runs on: 6 (kernel 6.12) scopes signals and
// abstract unix sockets to the wall. Below it a command could signal any process of
// the login, so the wall refuses rather than stand weaker than it says.
const minABI = 6

// readMask is what a root and every --read gets; a --write gets every handled right.
const readMask = fsExecute | fsReadFile | fsReadDir

// handledFS is every filesystem access the ABI defines. An access the ruleset does not
// handle is an access the kernel does not check, so the whole set is handled and the
// rules grant back what is allowed.
func handledFS(abi int) uint64 {
	fs := uint64(fsExecute | fsWriteFile | fsReadFile | fsReadDir | fsMakeAll)
	if abi >= 2 {
		fs |= fsRefer
	}
	if abi >= 3 {
		fs |= fsTruncate
	}
	if abi >= 5 {
		fs |= fsIoctlDev
	}
	return fs
}

// fileMask is what a rule on a file may carry; the kernel rejects directory-only
// rights on a non-directory.
func fileMask(abi int) uint64 {
	return (fsExecute | fsReadFile | fsWriteFile | fsTruncate | fsIoctlDev) & handledFS(abi)
}

// rule is one Landlock path grant. must says a failure to add it is a refusal: the
// system roots are skip-if-absent, the caller's paths are not.
type rule struct {
	path string
	mask uint64
	must bool
}

// ruleset is the whole wall: what to handle and what to grant back.
type ruleset struct {
	fs, net, scope uint64
	rules          []rule
	connectPorts   []uint16
}

// buildRuleset turns a wall into the ruleset for abi. resolverFile is the resolved file
// path of /etc/resolv.conf when it lies outside every static root, or "".
// Network is handled only under --net-deny: handling an access and adding no rule for
// it is how Landlock denies.
func buildRuleset(w *wall, abi int, resolverFile string) *ruleset {
	rs := &ruleset{fs: handledFS(abi)}
	if abi >= 4 && w.netDeny {
		rs.net, rs.connectPorts = netBindTCP|netConnectTCP, w.netPorts
	}
	if abi >= 6 {
		rs.scope = scopeAbstractUnix | scopeSignal
	}
	for _, r := range linuxReadRoots {
		rs.rules = append(rs.rules, rule{path: r, mask: readMask})
	}
	if !w.netDeny && resolverFile != "" && !underAny(resolverFile, linuxReadRoots) {
		rs.rules = append(rs.rules, rule{path: resolverFile, mask: fsReadFile})
	}
	for _, f := range linuxReadFiles {
		rs.rules = append(rs.rules, rule{path: f, mask: fsReadFile})
	}
	for _, f := range linuxWriteFiles {
		rs.rules = append(rs.rules, rule{path: f, mask: fileMask(abi)})
	}
	for _, d := range linuxWriteDirs {
		rs.rules = append(rs.rules, rule{path: d, mask: rs.fs &^ (fsReadDir | fsExecute)})
	}
	for _, r := range w.reads {
		rs.rules = append(rs.rules, rule{path: r, mask: readMask, must: true})
	}
	for _, d := range w.writes {
		rs.rules = append(rs.rules, rule{path: d, mask: rs.fs, must: true})
	}
	return rs
}

// maxABI is the highest Landlock ABI this tool knows; a newer kernel accepts a ruleset
// built for an older one.
const maxABI = 6

// linuxHost is what the kernel offers the wall.
type linuxHost struct {
	landlock     bool
	abi          int // the kernel's Landlock ABI
	seccomp      bool
	resolverFile string
}

// linuxPlan is the wall as it will be applied: the ruleset at the ABI used, and the
// seccomp filter.
type linuxPlan struct {
	abi    int // the ABI the ruleset is built for: the kernel's, capped at maxABI
	rs     *ruleset
	filter filterOpts
}

// planLinux decides the wall for host, or refuses: it never plans a wall weaker than
// the flags say. It is pure: what it reads of the host comes in as h.
func planLinux(w *wall, h linuxHost) (*linuxPlan, []refusal) {
	if !h.landlock {
		return nil, []refusal{refuse("no_sandbox", "this kernel has no landlock; this tool does not run a command it cannot contain")}
	}
	var bad []refusal
	used := min(h.abi, maxABI)
	if h.abi < minABI {
		bad = append(bad, refuse("abi_too_old", "the wall needs landlock abi %d (kernel 6.12) to keep the command's signals inside it, and this kernel reports abi %d; this tool does not run a command it cannot contain", minABI, h.abi))
	}
	if w.netDeny && used < 4 {
		bad = append(bad, refuse("net_unenforceable", "--net-deny needs landlock abi 4 (kernel 6.7) and this kernel reports abi %d", h.abi))
	}
	// Landlock fences TCP only; UDP, raw and every other family are closed by the
	// seccomp filter, so --net-deny without it would be weaker than it says.
	if w.netDeny && !h.seccomp {
		bad = append(bad, refuse("net_unenforceable", "net-deny needs seccomp on this kernel: landlock fences TCP only, and without the seccomp filter UDP and raw sockets would stay open"))
	}
	// The unix-socket escape (Landlock does not path-check a unix connect) is closed by
	// the seccomp filter. Without seccomp the wall refuses rather than stand weaker than
	// it says.
	if !h.seccomp {
		bad = append(bad, refuse("no_seccomp", "this kernel has no seccomp filter mode, so the same-uid unix-socket escape cannot be closed; this tool does not run a command it cannot contain"))
	}
	if len(bad) > 0 {
		return nil, bad
	}
	return &linuxPlan{abi: used, rs: buildRuleset(w, used, h.resolverFile), filter: filterOptsOf(w)}, nil
}

// resolverFileOf is the resolved path of the resolver config at conf, or "": some
// distributions keep /etc/resolv.conf symlinked outside every static root (e.g. /run/resolv.conf).
// Returning the file path (not its parent directory) avoids granting read access to all of /run.
func resolverFileOf(conf string) string {
	resolved, err := filepath.EvalSymlinks(conf)
	if err != nil || resolved == "" || resolved == "/" || resolved == "." {
		return ""
	}
	info, err := os.Stat(resolved)
	if err != nil || !info.Mode().IsRegular() {
		return ""
	}
	return resolved
}
