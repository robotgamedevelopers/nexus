//go:build linux

package main

import (
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"golang.org/x/sys/unix"
)

// The kernel side of the --net-allow relay; the design and the handshake are netns.go's.

// relayDialTimeout bounds the relay's connect outside, to a loopback address of this
// machine: a listener there answers at once or not at all.
const relayDialTimeout = 10 * time.Second

// namespaceAttr puts a child in a user and network namespace of its own: this process's
// uid and gid mapped to themselves (setgroups denied, as an unprivileged map must be),
// and CAP_NET_ADMIN, CAP_NET_BIND_SERVICE and CAP_SETPCAP there, ambient across the exec,
// for the child to set lo up, listen on a named port below 1024, and then empty its
// bounding set. None is a capability outside the namespace.
func namespaceAttr(a *syscall.SysProcAttr) {
	a.Cloneflags |= syscall.CLONE_NEWUSER | syscall.CLONE_NEWNET
	a.UidMappings = []syscall.SysProcIDMap{{ContainerID: os.Geteuid(), HostID: os.Geteuid(), Size: 1}}
	a.GidMappings = []syscall.SysProcIDMap{{ContainerID: os.Getegid(), HostID: os.Getegid(), Size: 1}}
	a.GidMappingsEnableSetgroups = false
	a.AmbientCaps = []uintptr{unix.CAP_NET_ADMIN, unix.CAP_NET_BIND_SERVICE, unix.CAP_SETPCAP}
}

// restrictSysctl is Ubuntu's switch for unprivileged user namespaces.
const restrictSysctl = "/proc/sys/kernel/apparmor_restrict_unprivileged_userns"

func refuseUserns(err error) refusal {
	b, _ := os.ReadFile(restrictSysctl)
	self, _ := os.Executable()
	return usernsRefusal(err, string(b), self)
}

// relayHook is the parent's side: the socket it receives the listeners on, and every
// listener and connection it holds, closed when the child is done.
type relayHook struct {
	want          []relayAddr
	parent, child *os.File
	mu            sync.Mutex
	closers       []io.Closer
	closed        bool
	stderr        io.Writer
}

func relayHookFor(w *wall) (childHook, *refusal) {
	if !w.netDeny || len(w.netAllow) == 0 {
		return nil, nil
	}
	// SOCK_SEQPACKET: each message arrives whole, with the descriptor it carries.
	fds, err := unix.Socketpair(unix.AF_UNIX, unix.SOCK_SEQPACKET|unix.SOCK_CLOEXEC, 0)
	if err != nil {
		r := refuse("sandbox_failed", "--net-allow: the relay socket could not be made: %v", err)
		return nil, &r
	}
	want, _ := relayAddrs(w.netAllow)
	return &relayHook{want: want, parent: os.NewFile(uintptr(fds[0]), "relay"), child: os.NewFile(uintptr(fds[1]), "relay-child")}, nil
}

func (h *relayHook) prepare(cmd *exec.Cmd) {
	if cmd.SysProcAttr == nil {
		cmd.SysProcAttr = &syscall.SysProcAttr{}
	}
	namespaceAttr(cmd.SysProcAttr)
	cmd.ExtraFiles = append(cmd.ExtraFiles, h.child)
	cmd.Env = append(cmd.Env, relayFdEnv+"="+strconv.Itoa(2+len(cmd.ExtraFiles)))
}

func (h *relayHook) startFailed(err error) refusal { return refuseUserns(err) }

func (h *relayHook) started(stderr io.Writer) {
	h.stderr = stderr
	_ = h.child.Close()
	go func() {
		ls, err := readRelay(h.recv, h.want)
		for _, l := range ls {
			h.serve(l)
		}
		// An early end is the child refusing, and it says why itself; anything else is this relay's to say.
		if err != nil && !strings.Contains(err.Error(), "ended before") {
			fmt.Fprintf(stderr, "nova-sandbox: --net-allow relay: %v\n", err)
		}
	}()
}

// recv is one message from the child, and the descriptor it carries (-1 for none).
func (h *relayHook) recv() ([]byte, int, error) {
	buf, oob := make([]byte, 16), make([]byte, unix.CmsgSpace(4*4))
	n, oobn, _, _, err := unix.Recvmsg(int(h.parent.Fd()), buf, oob, unix.MSG_CMSG_CLOEXEC)
	if err != nil {
		return nil, -1, err
	}
	fd := -1
	if oobn > 0 {
		msgs, err := unix.ParseSocketControlMessage(oob[:oobn])
		if err != nil {
			return nil, -1, err
		}
		for _, m := range msgs {
			fds, err := unix.ParseUnixRights(&m)
			if err != nil {
				return nil, -1, err
			}
			for _, f := range fds {
				if fd < 0 {
					fd = f
				} else {
					_ = unix.Close(f) // one descriptor per message; any more is closed, never held
				}
			}
		}
	}
	if n == 0 && fd < 0 {
		return nil, -1, io.EOF
	}
	return buf[:n], fd, nil
}

func (h *relayHook) hold(c io.Closer) bool {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.closed {
		_ = c.Close() // the command is gone already
		return false
	}
	h.closers = append(h.closers, c)
	return true
}

// serve accepts on one listener inside the namespace and connects each connection to the
// same address and port outside, until the listener is closed.
func (h *relayHook) serve(rl relayListener) {
	l, err := net.FileListener(os.NewFile(uintptr(rl.fd), "relay-"+rl.addr.String()))
	_ = unix.Close(rl.fd) // FileListener holds its own duplicate
	if err != nil {
		fmt.Fprintf(h.stderr, "nova-sandbox: --net-allow relay: %s: %v\n", rl.addr, err)
		return
	}
	if !h.hold(l) {
		return
	}
	target := rl.addr.String()
	go func() {
		for {
			in, err := l.Accept()
			if err != nil {
				return
			}
			if !h.hold(in) {
				return
			}
			go h.pipe(in, target)
		}
	}()
}

// pipe connects one accepted connection to target outside; a target that does not
// answer closes it, so the command sees the connection end.
func (h *relayHook) pipe(in net.Conn, target string) {
	out, err := net.DialTimeout("tcp", target, relayDialTimeout)
	if err != nil {
		_ = in.Close()
		return
	}
	if !h.hold(out) {
		_ = in.Close()
		return
	}
	half := func(dst, src net.Conn) {
		_, _ = io.Copy(dst, src)
		if t, ok := dst.(*net.TCPConn); ok {
			_ = t.CloseWrite()
		}
	}
	var both sync.WaitGroup
	both.Add(2)
	go func() { defer both.Done(); half(out, in) }()
	go func() { defer both.Done(); half(in, out) }()
	both.Wait()
	_, _ = in.Close(), out.Close()
}

// done closes every listener and connection the relay holds: the command is gone.
func (h *relayHook) done() {
	h.mu.Lock()
	cs := h.closers
	h.closers, h.closed = nil, true
	h.mu.Unlock()
	_ = h.child.Close()
	_ = h.parent.Close() // ends a readRelay still waiting
	for _, c := range cs {
		_ = c.Close()
	}
}

// enterRelay is the child's side, run first in execWall on the thread that execs: it
// makes the listeners and hands them over (setupRelay), and drops every capability.
func enterRelay(w *wall) []refusal {
	v := os.Getenv(relayFdEnv)
	fd, err := strconv.Atoi(v)
	if v == "" || err != nil || fd < 3 {
		return []refusal{refuse("sandbox_failed", "--net-allow needs the relay nova-sandbox makes for its own child; run nova-sandbox itself, never its hidden child")}
	}
	defer unix.Close(fd)
	return setupRelay(kernelOps{ch: fd}, w.netAllow, refuseUserns)
}

// kernelOps is relayOps on the real kernel, inside the wall's namespace.
type kernelOps struct{ ch int }

func (kernelOps) loUp() error {
	s, err := unix.Socket(unix.AF_INET, unix.SOCK_DGRAM|unix.SOCK_CLOEXEC, 0)
	if err != nil {
		return err
	}
	defer unix.Close(s)
	ifr, err := unix.NewIfreq("lo")
	if err != nil {
		return err
	}
	if err := unix.IoctlIfreq(s, unix.SIOCGIFFLAGS, ifr); err != nil {
		return err
	}
	ifr.SetUint16(ifr.Uint16() | unix.IFF_UP)
	return unix.IoctlIfreq(s, unix.SIOCSIFFLAGS, ifr)
}

func (kernelOps) interfaces() ([]string, error) {
	ifs, err := net.Interfaces()
	if err != nil {
		return nil, err
	}
	var names []string
	for _, i := range ifs {
		names = append(names, i.Name)
	}
	return names, nil
}

func (kernelOps) listen(a relayAddr) (int, error) {
	fam := unix.AF_INET
	if a.v6 {
		fam = unix.AF_INET6
	}
	s, err := unix.Socket(fam, unix.SOCK_STREAM|unix.SOCK_CLOEXEC, 0)
	if err != nil {
		return -1, err
	}
	var sa unix.Sockaddr = &unix.SockaddrInet4{Port: int(a.port), Addr: [4]byte{127, 0, 0, 1}}
	if a.v6 {
		if err := unix.SetsockoptInt(s, unix.IPPROTO_IPV6, unix.IPV6_V6ONLY, 1); err != nil {
			unix.Close(s)
			return -1, err
		}
		sa = &unix.SockaddrInet6{Port: int(a.port), Addr: [16]byte{15: 1}}
	}
	if err := unix.Bind(s, sa); err != nil {
		unix.Close(s)
		return -1, err
	}
	if err := unix.Listen(s, 128); err != nil {
		unix.Close(s)
		return -1, err
	}
	return s, nil
}

func (o kernelOps) send(hdr []byte, fd int) error {
	var rights []byte
	if fd >= 0 {
		rights = unix.UnixRights(fd)
	}
	return unix.Sendmsg(o.ch, hdr, rights, nil, 0)
}

func (kernelOps) closeFd(fd int) { _ = unix.Close(fd) }

// dropCaps empties this thread's capability sets: the bounding set first (it needs
// CAP_SETPCAP), then the ambient set, then effective, permitted and inheritable. The
// thread is the one that execs, so the command starts with none, even as uid 0.
func (kernelOps) dropCaps() error {
	last := capLastCap()
	for c := 0; c <= last; c++ {
		if err := unix.Prctl(unix.PR_CAPBSET_DROP, uintptr(c), 0, 0, 0); err != nil && !errors.Is(err, unix.EINVAL) {
			return fmt.Errorf("bounding set, capability %d: %v", c, err)
		}
	}
	if err := unix.Prctl(unix.PR_CAP_AMBIENT, unix.PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0); err != nil {
		return fmt.Errorf("ambient set: %v", err)
	}
	hdr := unix.CapUserHeader{Version: unix.LINUX_CAPABILITY_VERSION_3}
	var data [2]unix.CapUserData
	if err := unix.Capset(&hdr, &data[0]); err != nil {
		return fmt.Errorf("capset: %v", err)
	}
	return nil
}

// capLastCap is the kernel's highest capability number, or 63 when it cannot be read
// (a drop of an unknown one is EINVAL, and skipped).
func capLastCap() int {
	b, err := os.ReadFile("/proc/sys/kernel/cap_last_cap")
	if n, perr := strconv.Atoi(strings.TrimSpace(string(b))); err == nil && perr == nil {
		return n
	}
	return 63
}

// relayCheck says whether this kernel gives this program the relay's namespace: it starts
// itself in one and sets lo up there, as a --net-allow child does first.
func relayCheck() error {
	self, err := os.Executable()
	if err != nil {
		return err
	}
	cmd := exec.Command(self, clientVerb, "lo-up", "-")
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL}
	namespaceAttr(cmd.SysProcAttr)
	out, err := cmd.CombinedOutput()
	if err != nil {
		if msg := strings.TrimSpace(string(out)); msg != "" {
			return errors.New(msg)
		}
	}
	return err
}

// loUpClient is the check's act inside the namespace: lo up, or why not, on stdout.
func loUpClient() error {
	err := kernelOps{}.loUp()
	if err != nil {
		fmt.Printf("lo up: %v", err)
	}
	return err
}
