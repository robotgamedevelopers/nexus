//go:build functional

package main

// FUNCTIONAL: these tests start real TCP listeners on loopback (and on one of the
// machine's own non-loopback addresses, when it has one) and run the wall against them.
// Nothing leaves the machine; every file is under the test's temporary directory.

import (
	"fmt"
	"net"
	"path/filepath"
	"runtime"
	"strconv"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// counted is a listener the test accepts on itself, after the walled command exits: the
// far side is the judge of whether a connect got through, whatever the command says.
type counted struct {
	addr string
	l    *net.TCPListener
}

func listenCounted(t *testing.T, network, addr string) (*counted, error) {
	l, err := net.Listen(network, addr)
	if err != nil {
		return nil, err
	}
	t.Cleanup(func() { _ = l.Close() })
	return &counted{addr: l.Addr().String(), l: l.(*net.TCPListener)}, nil
}

// arrived says whether a connection is waiting on the listener, and takes it. A connect the
// wall let through completed its handshake before the command exited, so it is already in
// the kernel's accept queue when this is asked: no goroutine has to be scheduled first, and
// a loaded machine cannot make an escaped connect look refused. wait bounds the accept
// when the queue is empty; it is not what an arrival depends on.
func (c *counted) arrived(wait time.Duration) bool {
	_ = c.l.SetDeadline(time.Now().Add(wait))
	conn, err := c.l.Accept()
	if err != nil {
		return false
	}
	_ = conn.Close()
	return true
}

// loopbackPair listens on 127.0.0.1 and, when the host has IPv6 loopback, on ::1 at the
// same port, so one --net-allow port can be dialled on each family. v6 is nil when ::1
// cannot be listened on.
func loopbackPair(t *testing.T) (port int, v4, v6 *counted) {
	t.Helper()
	for range 20 {
		c, err := listenCounted(t, "tcp4", "127.0.0.1:0")
		require.NoError(t, err)
		_, p, _ := net.SplitHostPort(c.addr)
		port, _ = strconv.Atoi(p)
		if d, err := listenCounted(t, "tcp6", fmt.Sprintf("[::1]:%d", port)); err == nil {
			return port, c, d
		}
		// The port was taken on ::1: try another, unless ::1 takes no listener at all.
		l, err := net.Listen("tcp6", "[::1]:0")
		if err != nil {
			return port, c, nil // no IPv6 loopback on this host
		}
		_ = l.Close()
	}
	t.Fatal("no port was free on both 127.0.0.1 and ::1")
	return
}

// ownListener listens on one of the machine's own non-loopback IPv4 addresses at port
// and proves it with a control: a dial from outside the wall that the listener accepts.
// A machine whose own address does not take its own connect (a link that comes and goes)
// gives "" and the step is not run, never judged.
func ownListener(t *testing.T, port int) (*counted, string) {
	t.Helper()
	addrs, _ := net.InterfaceAddrs()
	for _, a := range addrs {
		n, ok := a.(*net.IPNet)
		if !ok || n.IP.IsLoopback() || n.IP.IsLinkLocalUnicast() || n.IP.To4() == nil {
			continue
		}
		l, err := listenCounted(t, "tcp4", net.JoinHostPort(n.IP.String(), strconv.Itoa(port)))
		if err != nil {
			continue
		}
		if c, err := net.DialTimeout("tcp4", l.addr, 3*time.Second); err == nil {
			_ = c.Close()
			if l.arrived(10 * time.Second) {
				return l, ""
			}
		}
	}
	return nil, "no non-loopback IPv4 address of this machine took its own connect"
}

// TestNetAllowReachesOnlyTheNamedPair runs a connect inside the wall to two loopback
// ports, one named by --net-allow and one not, on each family. The named pair is
// reached, the other port never is, and the family is the pair's own: 127.0.0.1:P does
// not open [::1]:P. macOS also opens P on the machine's own IPv4 addresses
// (sandbox-exec's localhost), its one widening; Linux relays the pair alone out of the
// command's own namespace, so the machine's own address is refused there. Both are
// asserted, so that a change to either is seen.
func TestNetAllowReachesOnlyTheNamedPair(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	if relayNotRun(t, job, "TestNetAllowReachesOnlyTheNamedPair") {
		return
	}
	self := bin(t)
	port, a4, a6 := loopbackPair(t)
	_, b4, b6 := loopbackPair(t)
	linux := runtime.GOOS == "linux"

	dial := func(allow []string, to *counted, wait time.Duration) (int, bool) {
		t.Helper()
		args := []string{"--read", filepath.Dir(self), "--write", job, "--net-deny"}
		for _, a := range allow {
			args = append(args, "--net-allow", a)
		}
		code, _, stderr := sandbox(t, job, append(args, "--", self, clientVerb, "dial", to.addr)...)
		if code == 125 {
			t.Skip("--net-deny is not enforceable on this machine: " + stderr)
		}
		return code, to.arrived(wait)
	}
	reached := func(what string, allow []string, to *counted) {
		t.Helper()
		code, got := dial(allow, to, 10*time.Second)
		assert.Equal(t, 0, code, "%s: allowed %v, dialled %s", what, allow, to.addr)
		assert.True(t, got, "%s: the listener at %s saw the connect", what, to.addr)
	}
	refused := func(what string, allow []string, to *counted) {
		t.Helper()
		code, got := dial(allow, to, 500*time.Millisecond)
		assert.Equal(t, 1, code, "%s: allowed %v, dialled %s", what, allow, to.addr)
		assert.False(t, got, "%s: nothing reached %s", what, to.addr)
	}

	v4 := []string{fmt.Sprintf("127.0.0.1:%d", port)}
	reached("named IPv4 pair", v4, a4)
	refused("unnamed port, IPv4", v4, b4)
	if a6 != nil {
		v6 := []string{fmt.Sprintf("[::1]:%d", port)}
		reached("named IPv6 pair", v6, a6)
		refused("unnamed port, IPv6", v6, b6)
		refused("unnamed port, IPv4, under an IPv6 pair", v6, b4)
		refused("unnamed port, IPv6, under an IPv4 pair", v4, b6)
		refused("127.0.0.1:P does not open [::1]:P", v4, a6)
		refused("[::1]:P does not open 127.0.0.1:P", v6, a4)
		both := []string{fmt.Sprintf("localhost:%d", port)}
		reached("localhost, IPv4", both, a4)
		reached("localhost, IPv6", both, a6)
		refused("localhost, unnamed port", both, b4)
		refused("localhost, unnamed port, IPv6", both, b6)
	} else {
		t.Log("no IPv6 loopback on this host: the ::1 steps were not run")
	}

	// The machine's own address on the allowed port. Linux relays the named pair alone
	// out of the command's own namespace, so the address is not reached; macOS's
	// localhost is every address of this machine, of the pair's family: its widening.
	if o, why := ownListener(t, port); o == nil {
		t.Logf("%s: the own-address step was not run", why)
	} else {
		own, _, _ := net.SplitHostPort(o.addr)
		if linux {
			refused("Linux: the machine's own address is not the named pair", v4, o)
		} else {
			reached("macOS: the port opens on the machine's own address, of the pair's family", v4, o)
		}
		refused("the machine's own address, on a port not named", v4, mustListen(t, own, b4))
		if a6 != nil && !linux {
			refused("macOS: an IPv6 pair does not open the machine's own IPv4 address", []string{fmt.Sprintf("[::1]:%d", port)}, o)
		}
	}
}

// mustListen listens on host at the port of like; the test fails, never skips, when it cannot.
func mustListen(t *testing.T, host string, like *counted) *counted {
	t.Helper()
	_, p, _ := net.SplitHostPort(like.addr)
	c, err := listenCounted(t, "tcp4", net.JoinHostPort(host, p))
	require.NoError(t, err)
	return c
}

// TestNetAllowRefusesMalformed: a malformed --net-allow is refused before anything runs,
// with exit 2 and the reason.
func TestNetAllowRefusesMalformed(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	for _, entry := range []string{"localhost:0", "localhost:70000", "localhost:*", "*:80", "localhost:80-81", "10.0.0.1:80", "127.0.0.2:80", "::1:80"} {
		code, out, stderr := sandbox(t, job, "--net-deny", "--net-allow", entry, "--", "/bin/sh", "-c", "echo ran")
		assert.Equal(t, 2, code, entry)
		assert.NotContains(t, out, "ran", entry)
		assert.Contains(t, stderr, "--net-allow", entry)
	}
}
