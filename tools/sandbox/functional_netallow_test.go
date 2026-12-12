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

// counted is a listener whose accepts are counted: the far side is the judge of
// whether a connect got through, whatever the walled command says.
type counted struct {
	addr     string
	accepted chan struct{}
}

func listenCounted(t *testing.T, network, addr string) (*counted, error) {
	l, err := net.Listen(network, addr)
	if err != nil {
		return nil, err
	}
	t.Cleanup(func() { _ = l.Close() })
	c := &counted{addr: l.Addr().String(), accepted: make(chan struct{}, 16)}
	go acceptClose(l, c.accepted)
	return c, nil
}

// arrived says whether a connection reached the listener within wait. A connect the wall
// let through has been queued by the time the command exits, so the wait is for the
// accept goroutine on a loaded machine, not for the network: a reached step waits long,
// so its accept is never left behind for a later refused step to see.
func (c *counted) arrived(wait time.Duration) bool {
	select {
	case <-c.accepted:
		return true
	case <-time.After(wait):
		return false
	}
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

// ownAddress is one of the machine's own non-loopback unicast addresses, or "".
func ownAddress() string {
	addrs, _ := net.InterfaceAddrs()
	for _, a := range addrs {
		if n, ok := a.(*net.IPNet); ok && !n.IP.IsLoopback() && !n.IP.IsLinkLocalUnicast() && n.IP.To4() != nil {
			return n.IP.String()
		}
	}
	return ""
}

// TestNetAllowReachesOnlyTheNamedPair runs a connect inside the wall to two loopback
// ports, one named by --net-allow and one not, on each family. The named pair is
// reached, the other port never is. On macOS the family is the pair's own: 127.0.0.1:P
// does not open [::1]:P, though it opens P on the machine's own IPv4 addresses
// (sandbox-exec's localhost). On Linux Landlock checks the port alone, so the named
// port opens on every address, both families. Each widening is asserted here, so that
// a change to it is seen.
func TestNetAllowReachesOnlyTheNamedPair(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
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
		if linux {
			reached("Linux: the port opens on the other family too", v4, a6)
			reached("Linux: the port opens on the other family too", v6, a4)
		} else {
			refused("macOS: 127.0.0.1:P does not open [::1]:P", v4, a6)
			refused("macOS: [::1]:P does not open 127.0.0.1:P", v6, a4)
		}
		both := []string{fmt.Sprintf("localhost:%d", port)}
		reached("localhost, IPv4", both, a4)
		reached("localhost, IPv6", both, a6)
		refused("localhost, unnamed port", both, b4)
		refused("localhost, unnamed port, IPv6", both, b6)
	} else {
		t.Log("no IPv6 loopback on this host: the ::1 steps were not run")
	}

	// The machine's own address on the allowed port: each kernel's widening, as the help
	// names it. Linux opens the port on every address; macOS's localhost is every
	// address of this machine, of the pair's family.
	if own := ownAddress(); own == "" {
		t.Log("no non-loopback address on this host: the every-address step was not run")
	} else if o, err := listenCounted(t, "tcp4", net.JoinHostPort(own, strconv.Itoa(port))); err != nil {
		t.Logf("could not listen on %s:%d (%v): the every-address step was not run", own, port, err)
	} else {
		reached("the port opens on the machine's own address, of the pair's family", v4, o)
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
