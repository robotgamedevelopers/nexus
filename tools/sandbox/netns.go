package main

import (
	"errors"
	"fmt"
	"io"
	"net"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// The --net-allow relay (Linux). Landlock names a TCP port and never an address, so a
// port it opens is open on every address, remote hosts included. Under --net-allow the
// command therefore runs in a user and network namespace of its own, whose only
// interface is lo: nothing inside reaches out but through the relay. Before the wall is
// applied, the hidden child (inside the namespace, with CAP_NET_ADMIN there and nothing
// outside it) brings lo up and listens on each named pair (127.0.0.1:P, [::1]:P, or both
// for localhost:P); it hands those listeners to the parent over a unix socket, closes its
// own copies, drops every capability, and only then applies Landlock and seccomp and
// execs the command. The parent, in the host's namespace, accepts on them and connects
// each one to the same address and port outside. The command holds no listener, no
// capability and no route out. The handshake is models/SandboxRelay.tla.
//
// A kernel that refuses an unprivileged user namespace (Ubuntu's
// kernel.apparmor_restrict_unprivileged_userns=1 with no AppArmor profile allowing
// userns for this program) makes --net-allow refuse, exit 125: the wall never falls back
// to opening the port on every address.

// relayFdEnv names, in the hidden child's environment, its end of the relay socket.
const relayFdEnv = "NOVA_SANDBOX_RELAY_FD"

// relayAddr is one address the wall's namespace listens on, and the address outside it
// the relay connects to: the same loopback address and port, in the host's namespace.
type relayAddr struct {
	v6   bool
	port uint16
}

func (a relayAddr) String() string {
	if a.v6 {
		return fmt.Sprintf("[::1]:%d", a.port)
	}
	return fmt.Sprintf("127.0.0.1:%d", a.port)
}

// relayAddrs is every address the namespace listens on for list, IPv4 first. optional
// marks a localhost pair's IPv6 half, which a namespace with no ::1 skips; a pair that
// names [::1] itself is never optional.
func relayAddrs(list []loopbackPort) (addrs []relayAddr, optional []bool) {
	for _, lp := range list {
		if lp.family&loopV4 != 0 {
			addrs, optional = append(addrs, relayAddr{false, lp.port}), append(optional, false)
		}
		if lp.family&loopV6 != 0 {
			addrs, optional = append(addrs, relayAddr{true, lp.port}), append(optional, lp.family == loopBoth)
		}
	}
	return
}

// The wire between child and parent: one message per listener, three bytes (4 or 6, then
// the port, big-endian) carrying the listener's descriptor; then relayEnd, alone.
var relayEnd = []byte{0}

func encodeRelayAddr(a relayAddr) []byte {
	fam := byte(4)
	if a.v6 {
		fam = 6
	}
	return []byte{fam, byte(a.port >> 8), byte(a.port)}
}

func decodeRelayAddr(b []byte) (relayAddr, error) {
	if len(b) != 3 || (b[0] != 4 && b[0] != 6) {
		return relayAddr{}, fmt.Errorf("a relay header of %d bytes is not one", len(b))
	}
	return relayAddr{b[0] == 6, uint16(b[1])<<8 | uint16(b[2])}, nil
}

// relayOps is what the child's setup does to the kernel; netns_linux.go's is the real
// one, and the unit tests drive setupRelay with a recording one.
type relayOps interface {
	loUp() error                     // set lo up (SIOCSIFFLAGS)
	interfaces() ([]string, error)   // the namespace's interface names
	listen(a relayAddr) (int, error) // a listening TCP socket on a
	send(hdr []byte, fd int) error   // one message, with fd attached when fd >= 0
	closeFd(fd int)                  // close a descriptor of the child's
	dropCaps() error                 // empty the bounding, ambient, effective, permitted and inheritable sets
}

// setupRelay is the child's side of the handshake, in order: lo up; the namespace holds
// lo alone; each listener made, sent and closed; the end sent; every capability dropped.
// A refusal leaves no command run: the child exits, the parent sees the end of the
// socket and reports the child's status.
//
// nsRefusal says why when the namespace gives the child no capability to set lo up:
// Ubuntu's AppArmor restriction lets the namespace be made and then denies every
// capability in it, so this, and not the start, is where that kernel says no.
func setupRelay(ops relayOps, list []loopbackPort, nsRefusal func(error) refusal) []refusal {
	fail := func(format string, a ...any) []refusal {
		return []refusal{refuse("sandbox_failed", "--net-allow: "+format, a...)}
	}
	if err := ops.loUp(); err != nil {
		if errors.Is(err, syscall.EPERM) || errors.Is(err, syscall.EACCES) {
			return []refusal{nsRefusal(err)}
		}
		return fail("the wall's network namespace could not set lo up: %v", err)
	}
	names, err := ops.interfaces()
	if err != nil {
		return fail("the wall's network namespace could not list its interfaces: %v", err)
	}
	if !slices.Equal(names, []string{"lo"}) {
		return fail("the command is not in a network namespace of its own (its interfaces are %s, not lo alone); run nova-sandbox itself, never its hidden child", strings.Join(names, " "))
	}
	addrs, optional := relayAddrs(list)
	for i, a := range addrs {
		fd, err := ops.listen(a)
		if err != nil {
			if optional[i] && errors.Is(err, syscall.EADDRNOTAVAIL) {
				continue // localhost on a namespace with no ::1: its IPv4 half stands
			}
			return fail("the wall's network namespace could not listen on %s: %v", a, err)
		}
		err = ops.send(encodeRelayAddr(a), fd)
		ops.closeFd(fd)
		if err != nil {
			return fail("the listener on %s could not be handed to the relay: %v", a, err)
		}
	}
	if err := ops.send(relayEnd, -1); err != nil {
		return fail("the relay could not be told the listeners are all sent: %v", err)
	}
	if err := ops.dropCaps(); err != nil {
		return fail("the namespace's capabilities could not be dropped: %v", err)
	}
	return nil
}

// relayListener is one listener the parent received, with the address it relays to.
type relayListener struct {
	addr relayAddr
	fd   int
}

// readRelay is the parent's side: it takes listeners until the end, and only for an
// address it named itself (want), each at most once. recv gives one message and its
// descriptor (-1 for none), and io.EOF when the child closed the socket. On any error
// the listeners taken so far are returned with it, for the caller to close.
//
// check proves a received descriptor is what its header says: a listening TCP socket on
// that very loopback address and port (netns_linux.go asks the kernel; listenerMatches
// judges). A descriptor that is anything else is closed and ends the taking.
func readRelay(recv func() ([]byte, int, error), want []relayAddr, check func(relayAddr, int) error) ([]relayListener, error) {
	var got []relayListener
	for {
		hdr, fd, err := recv()
		switch {
		case err == io.EOF:
			return got, errors.New("the wall's child ended before it sent every listener")
		case err != nil:
			return got, err
		case slices.Equal(hdr, relayEnd) && fd < 0:
			return got, nil
		}
		a, err := decodeRelayAddr(hdr)
		if err == nil && fd < 0 {
			err = fmt.Errorf("the header for %s came with no listener", a)
		}
		if err == nil && !slices.Contains(want, a) {
			err = fmt.Errorf("%s is no pair --net-allow named", a)
		}
		if err == nil && slices.ContainsFunc(got, func(l relayListener) bool { return l.addr == a }) {
			err = fmt.Errorf("%s was sent twice", a)
		}
		if err == nil {
			if cerr := check(a, fd); cerr != nil {
				err = fmt.Errorf("the descriptor sent for %s %v", a, cerr)
			}
		}
		if err != nil {
			if fd >= 0 {
				_ = syscall.Close(fd)
			}
			return got, err
		}
		got = append(got, relayListener{a, fd})
	}
}

// usernsRefusal is the refusal when the kernel will not make the wall's namespace. restrict
// is /proc/sys/kernel/apparmor_restrict_unprivileged_userns as read ("" when absent);
// self is this program's path, which an AppArmor profile would name.
func usernsRefusal(err error, restrict, self string) refusal {
	why := fmt.Sprintf("this kernel refused it a usable user and network namespace (%v)", err)
	if strings.TrimSpace(restrict) == "1" {
		why = fmt.Sprintf("this kernel gives a program no capability in a user namespace it makes unless an AppArmor "+
			"profile allows it userns (kernel.apparmor_restrict_unprivileged_userns=1), and none allows %s (%v); a profile "+
			"attached to that path, root's and writable by no one else, that allows userns (the fleet's sandbox-apparmor play) lets it", self, err)
	}
	return refuse("net_unenforceable", "--net-allow on Linux runs the command in a network namespace of its own, "+
		"where only the named loopback pairs are relayed out, and %s; the wall refuses rather than open the port on "+
		"every address, which is all Landlock can name", why)
}

// listenerMatches says why a descriptor's kernel facts are not a listener on a, or nil:
// its family, a stream socket of TCP, listening, bound to a's loopback address and port.
func listenerMatches(a relayAddr, family, sockType, protocol int, listening bool, ip net.IP, port int) error {
	wantFamily, wantIP := syscall.AF_INET, net.IPv4(127, 0, 0, 1)
	if a.v6 {
		wantFamily, wantIP = syscall.AF_INET6, net.IPv6loopback
	}
	switch {
	case family != wantFamily:
		return fmt.Errorf("is of address family %d, not %d", family, wantFamily)
	case sockType != syscall.SOCK_STREAM || protocol != syscall.IPPROTO_TCP:
		return fmt.Errorf("is not a TCP stream socket (type %d, protocol %d)", sockType, protocol)
	case !listening:
		return errors.New("is not listening")
	case !ip.Equal(wantIP) || port != int(a.port):
		return fmt.Errorf("is bound to %s, not %s", net.JoinHostPort(ip.String(), strconv.Itoa(port)), a)
	}
	return nil
}

// startRefusal is why the child could not be started in its namespace. Only the kernel
// refusing the namespace itself (EPERM, EACCES; ENOSPC, user.max_user_namespaces
// spent) is the --net-allow refusal; anything else is named as the failure it is.
func startRefusal(err error, restrict, self string) refusal {
	switch {
	case errors.Is(err, syscall.EPERM), errors.Is(err, syscall.EACCES), errors.Is(err, syscall.ENOSPC):
		return usernsRefusal(err, restrict, self)
	}
	var errno syscall.Errno
	name := "no errno"
	if errors.As(err, &errno) {
		name = errnoName(errno)
	}
	return refuse("sandbox_failed", "--net-allow: the wall's child could not be started in its namespace: %v (%s)", err, name)
}

// errnoName is an errno's symbol, for a refusal a reader can search for.
func errnoName(e syscall.Errno) string {
	names := map[syscall.Errno]string{syscall.ENOENT: "ENOENT", syscall.EAGAIN: "EAGAIN", syscall.ENOMEM: "ENOMEM",
		syscall.EINVAL: "EINVAL", syscall.ENOEXEC: "ENOEXEC", syscall.EMFILE: "EMFILE", syscall.ENFILE: "ENFILE",
		syscall.E2BIG: "E2BIG", syscall.ENOSYS: "ENOSYS", syscall.EBADF: "EBADF", syscall.EFAULT: "EFAULT"}
	if n, ok := names[e]; ok {
		return n
	}
	return "errno " + strconv.Itoa(int(e))
}

// relayAccept is one relay listener's accept loop. acquire takes a slot (false: the relay is stopping, so stop); each
// accepted connection goes to handle, which gives its slot back with release when it ends. An error other than the
// listener's own close (descriptors spent, EMFILE; buffers short, ENOBUFS; a peer gone before the accept,
// ECONNABORTED) is passing: the slot goes back, the loop pauses (5 ms, doubling to at most 1 s, from 5 ms again after
// a connection) and accepts again. Stopping on one would leave the listener open and unaccepted, so every later connect
// waits out its own timeout.
func relayAccept(accept func() (net.Conn, error), acquire func() bool, release func(), handle func(net.Conn),
	pause func(time.Duration)) {
	const first, most = 5 * time.Millisecond, time.Second
	wait := first
	for acquire() {
		c, err := accept()
		if err == nil {
			wait = first
			handle(c)
			continue
		}
		release()
		if errors.Is(err, net.ErrClosed) {
			return
		}
		pause(wait)
		wait = min(2*wait, most)
	}
}
