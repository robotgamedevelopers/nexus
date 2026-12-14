//go:build linux

package main

import (
	"errors"
	"fmt"
	"os"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"unsafe"

	"golang.org/x/sys/unix"
)

// Landlock is the LSM an unprivileged process applies to itself; the kernel keeps it
// across fork and execve, so the command cannot lift it. The tool restricts its own
// thread and then execs the command in place: no tool process stays behind, signals go
// straight to the command, and its exit status is the tool's.
const backendName = "landlock"

const (
	sysCreateRuleset = 444
	sysAddRule       = 445
	sysRestrictSelf  = 446
	ruleTypePath     = 1
	ruleTypeNetPort  = 2
)

type rulesetAttr struct{ fs, net, scope uint64 } // grew twice: send the size the ABI knows

type pathBeneath struct {
	access uint64
	fd     int32
	_      [4]byte // the kernel's struct is packed to 12 bytes and reads only those
}

type netPort struct{ access, port uint64 }

func attrSize(abi int) uintptr {
	switch {
	case abi >= 6:
		return 24
	case abi >= 4:
		return 16
	}
	return 8
}

// landlockABI is the kernel's Landlock version; not there at all is one answer: no.
func landlockABI() (int, bool) {
	n, _, errno := syscall.Syscall(sysCreateRuleset, 0, 0, 1)
	return int(n), errno == 0 && int(n) >= 1
}

// host is what this kernel offers the wall.
func host() linuxHost {
	abi, ok := landlockABI()
	low, high := ephemeralRange("/proc/sys/net/ipv4/ip_local_port_range")
	return linuxHost{landlock: ok, abi: abi, seccomp: seccompAvailable(), resolverFile: resolverFileOf("/etc/resolv.conf"),
		ephemeralLow: low, ephemeralHigh: high}
}

// wallCheck says whether the wall can be built here: abi, whether --net-deny is
// enforceable, a note, and a non-nil error if the backend is not usable.
func wallCheck() (abi string, netOK bool, note string, err error) {
	h := host()
	if !h.landlock {
		return "-", false, "", fmt.Errorf("no landlock in this kernel: below 5.13, not compiled in, or not in the boot-time lsm= list")
	}
	if !h.seccomp {
		return strconv.Itoa(h.abi), false, "", fmt.Errorf("no seccomp filter mode in this kernel, so the unix-socket escape cannot be closed and every run is refused")
	}
	if h.abi < minABI {
		return strconv.Itoa(h.abi), false, "", fmt.Errorf("landlock abi %d is below %d (kernel 6.12), so the command's signals cannot be kept inside the wall and every run is refused", h.abi, minABI)
	}
	note = "landlock abi " + strconv.Itoa(h.abi) + "; seccomp available; net-deny landlock_tcp+seccomp; signals and abstract unix sockets scoped to the wall"
	return strconv.Itoa(h.abi), true, note, nil
}

// execWall applies the wall and execs the command. It returns only on failure.
func execWall(w *wall, env []string) []refusal {
	fail := func(reason, format string, a ...any) []refusal { return []refusal{refuse(reason, format, a...)} }
	p, bad := planLinux(w, host())
	if len(bad) > 0 {
		return bad
	}
	rs := p.rs
	attr := rulesetAttr{rs.fs, rs.net, rs.scope}
	fd, _, errno := syscall.Syscall(sysCreateRuleset, uintptr(unsafe.Pointer(&attr)), attrSize(p.abi), 0)
	if errno != 0 {
		return fail("sandbox_failed", "the landlock ruleset could not be created at abi %d: %v", p.abi, errno)
	}
	defer syscall.Close(int(fd))
	for _, ru := range rs.rules {
		if err := addPath(int(fd), ru, p.abi); err != nil && ru.must {
			return fail("sandbox_failed", "%s could not be added to the landlock ruleset: %v", ru.path, err)
		}
	}
	for _, port := range rs.bindPorts {
		a := netPort{netBindTCP, uint64(port)}
		if _, _, errno := syscall.Syscall6(sysAddRule, fd, ruleTypeNetPort, uintptr(unsafe.Pointer(&a)), 0, 0, 0); errno != 0 {
			return fail("sandbox_failed", "TCP bind port %d could not be added: %v", port, errno)
		}
	}
	for _, port := range rs.connectPorts {
		a := netPort{netConnectTCP, uint64(port)}
		if _, _, errno := syscall.Syscall6(sysAddRule, fd, ruleTypeNetPort, uintptr(unsafe.Pointer(&a)), 0, 0, 0); errno != 0 {
			return fail("sandbox_failed", "TCP port %d could not be added: %v", port, errno)
		}
	}
	if err := closeInheritedFDs(fdDir()); err != nil {
		return fail("sandbox_failed", "inherited descriptors could not be closed: %v", err)
	}
	if err := keepDialFd(w); err != nil {
		return fail("sandbox_failed", "the --dial-fd socket could not be kept: %v", err)
	}
	// Restriction is per thread and Go moves goroutines between threads: pin this one
	// to the thread that is restricted, so the exec happens on it. It is never
	// unlocked; the thread dies with the exec.
	runtime.LockOSThread()
	if _, _, errno := syscall.RawSyscall(syscall.SYS_PRCTL, 38, 1, 0); errno != 0 { // PR_SET_NO_NEW_PRIVS
		return fail("sandbox_failed", "no_new_privs: %v", errno)
	}
	if _, _, errno := syscall.Syscall(sysRestrictSelf, fd, 0, 0); errno != 0 {
		return fail("sandbox_failed", "landlock_restrict_self at abi %d: %v", p.abi, errno)
	}
	// seccomp after Landlock and on the same locked thread, so it too is in force at
	// exec.
	if err := installSeccomp(p.filter); err != nil {
		return fail("sandbox_failed", "the seccomp filter could not be installed: %v", err)
	}
	err := syscall.Exec(w.command, w.argv, env)
	return fail("sandbox_failed", "%s could not be started inside the wall: %v", w.command, err)
}

// addPath grants mask beneath ru.path. The descriptor is O_PATH, which needs no read
// permission on the directory itself.
func addPath(rulesetFd int, ru rule, abi int) error {
	fd, err := openRule(ru)
	if err != nil {
		return err
	}
	defer syscall.Close(fd)
	// A caller's path was checked symlink-free when the wall was built; the descriptor is what is granted, so it must
	// still be that path, not one a link put there since.
	if ru.must {
		if err := stillAt(fd, ru.path); err != nil {
			return err
		}
	}
	mask := ru.mask
	var st syscall.Stat_t
	if syscall.Fstat(fd, &st) == nil && st.Mode&syscall.S_IFMT != syscall.S_IFDIR {
		mask &= fileMask(abi)
	}
	a := pathBeneath{access: mask, fd: int32(fd)}
	if _, _, errno := syscall.Syscall6(sysAddRule, uintptr(rulesetFd), ruleTypePath, uintptr(unsafe.Pointer(&a)), 0, 0, 0); errno != 0 {
		return errno
	}
	return nil
}

// openRule opens ru.path O_PATH. A caller's path (ru.must), checked symlink-free when the wall was built, is opened
// with openat2 RESOLVE_NO_SYMLINKS, so the kernel refuses it (ELOOP) if any component of it is a link now, rather than
// following one put there since. A kernel without openat2 (before 5.6), or one whose seccomp profile refuses it, falls
// back to a plain open, which addPath's stillAt check then holds to the checked path.
func openRule(ru rule) (int, error) {
	if ru.must {
		how := unix.OpenHow{Flags: unix.O_PATH | unix.O_CLOEXEC, Resolve: unix.RESOLVE_NO_SYMLINKS}
		fd, err := unix.Openat2(unix.AT_FDCWD, ru.path, &how)
		if err == nil {
			return fd, nil
		}
		if !openat2Missing(err) {
			return -1, err
		}
	}
	return syscall.Open(ru.path, 0x200000|syscall.O_CLOEXEC, 0) // O_PATH
}

// openat2Missing says whether openat2 failed for want of the call itself (no such call, the seccomp profile of a
// container refusing it, or an older struct size), not for the path.
func openat2Missing(err error) bool {
	return errors.Is(err, unix.ENOSYS) || errors.Is(err, unix.EPERM) || errors.Is(err, unix.E2BIG)
}

// stillAt says whether the open descriptor fd is the directory at path itself, as the kernel names it.
func stillAt(fd int, path string) error {
	got, err := os.Readlink("/proc/self/fd/" + strconv.Itoa(fd))
	if err != nil {
		return fmt.Errorf("what was opened could not be named: %v", err)
	}
	if got != path {
		return fmt.Errorf("it is now %s: it changed after it was checked", got)
	}
	return nil
}

// ephemeralRange is the kernel's ephemeral port range as the file says it ("32768\t60999"), or 0, 0.
func ephemeralRange(path string) (low, high uint16) {
	b, err := os.ReadFile(path)
	if err != nil {
		return 0, 0
	}
	f := strings.Fields(string(b))
	if len(f) != 2 {
		return 0, 0
	}
	l, err1 := strconv.ParseUint(f[0], 10, 16)
	h, err2 := strconv.ParseUint(f[1], 10, 16)
	if err1 != nil || err2 != nil || l == 0 || h < l {
		return 0, 0
	}
	return uint16(l), uint16(h)
}
