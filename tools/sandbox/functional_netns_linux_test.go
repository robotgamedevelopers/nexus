//go:build functional && linux

package main

// FUNCTIONAL (Linux): the --net-allow relay against real listeners on this machine,
// temporary directories only. Where the kernel gives nova-sandbox a user namespace, a
// server on 127.0.0.1:P outside is reached from inside (data both ways), and a server on
// the machine's own non-loopback address at the same P is not; where it refuses one, the
// run is refused, exit 125, and the command never starts.

import (
	"io"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// echoServer answers each connection with what it reads, and counts them.
func echoServer(t *testing.T, network, addr string) *counted {
	t.Helper()
	l, err := net.Listen(network, addr)
	require.NoError(t, err)
	t.Cleanup(func() { _ = l.Close() })
	c := &counted{addr: l.Addr().String(), accepted: make(chan struct{}, 16)}
	go func() {
		for {
			conn, err := l.Accept()
			if err != nil {
				return
			}
			c.accepted <- struct{}{}
			go func() {
				defer conn.Close()
				_ = conn.SetDeadline(time.Now().Add(10 * time.Second))
				_, _ = io.Copy(conn, conn)
			}()
		}
	}()
	return c
}

func TestNetAllowRelay(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	self := bin(t)
	run := func(allow string, argv ...string) (int, string, string) {
		t.Helper()
		return sandbox(t, job, append([]string{"--read", filepath.Dir(self), "--write", job, "--net-deny", "--net-allow", allow, "--"}, argv...)...)
	}
	srv := echoServer(t, "tcp4", "127.0.0.1:0")
	_, p, _ := net.SplitHostPort(srv.addr)
	port, _ := strconv.Atoi(p)

	if relayRefused(t) {
		// The refusal path: exit 125 with the reason, and the command never ran.
		marker := filepath.Join(job, "ran")
		code, _, stderr := run(srv.addr, "/bin/sh", "-c", "touch "+marker)
		assert.Equal(t, 125, code, stderr)
		assert.Contains(t, stderr, "user namespace")
		assert.Contains(t, stderr, "every address")
		if b, _ := os.ReadFile("/proc/sys/kernel/apparmor_restrict_unprivileged_userns"); strings.TrimSpace(string(b)) == "1" {
			assert.Contains(t, stderr, "apparmor_restrict_unprivileged_userns=1")
		}
		_, err := os.Stat(marker)
		assert.True(t, os.IsNotExist(err), "the command never started")
		assert.False(t, srv.arrived(500*time.Millisecond))
		t.Log("this kernel gives nova-sandbox no user namespace: the refusal path was run, the relay path was not")
		return
	}

	// Reached, with data both ways, through the relay.
	code, _, stderr := run(srv.addr, self, clientVerb, "echo", srv.addr)
	assert.Equal(t, 0, code, "the named pair is relayed: "+stderr)
	assert.True(t, srv.arrived(10*time.Second), "the outside server saw the relayed connection")

	// The machine's own address on the same port: Landlock allows P, but the namespace has
	// no route there, and the relay connects only to the named pair.
	if o, why := ownEcho(t, port); o == nil {
		t.Logf("%s: the own-address step was not run", why)
	} else {
		code, _, stderr = run(srv.addr, self, clientVerb, "dial", o.addr)
		assert.Equal(t, 1, code, "the machine's own address on the named port is not reached: "+stderr)
		assert.False(t, o.arrived(500*time.Millisecond), "nothing reached "+o.addr)
	}

	// Another port on 127.0.0.1 outside, not named.
	other := echoServer(t, "tcp4", "127.0.0.1:0")
	code, _, _ = run(srv.addr, self, clientVerb, "dial", other.addr)
	assert.Equal(t, 1, code)
	assert.False(t, other.arrived(500*time.Millisecond))

	// The command runs with no capability at all, even in its own namespace.
	code, out, stderr := run(srv.addr, "/bin/sh", "-c", "grep -E '^Cap(Inh|Prm|Eff|Bnd|Amb):' /proc/self/status")
	require.Equal(t, 0, code, stderr)
	lines := strings.Split(strings.TrimSpace(out), "\n")
	require.Len(t, lines, 5, out)
	for _, l := range lines {
		f := strings.Fields(l)
		require.Len(t, f, 2, l)
		assert.Equal(t, "0000000000000000", f[1], "no capability inside: "+l)
	}

	// It makes no namespace of its own (the profile a restricted Ubuntu needs would give it every
	// capability in one), and threads still start with clone3 refused.
	if _, err := os.Stat("/usr/bin/python3"); err == nil {
		code, _, stderr = run(srv.addr, "/usr/bin/python3", "-c", "import os; os.unshare(os.CLONE_NEWUSER | os.CLONE_NEWNET)")
		assert.NotEqual(t, 0, code)
		assert.Contains(t, stderr, "PermissionError", "unshare is refused")
		code, out, stderr = run(srv.addr, "/usr/bin/python3", "-c", "import threading; t = threading.Thread(target=print, args=('thread',)); t.start(); t.join()")
		assert.Equal(t, 0, code, stderr)
		assert.Equal(t, "thread\n", out)
	}

	// Its namespace's interfaces are lo alone.
	code, out, stderr = run(srv.addr, "/bin/sh", "-c", "tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d ' '")
	require.Equal(t, 0, code, stderr)
	assert.Equal(t, "lo", strings.TrimSpace(out), "the namespace's only interface")

	// [::1]:P names ::1 alone: 127.0.0.1:P is not reached through it.
	if probe6, err := net.Listen("tcp6", "[::1]:0"); err == nil {
		_ = probe6.Close()
		v6 := echoServer(t, "tcp6", "[::1]:0")
		code, _, stderr = run(v6.addr, self, clientVerb, "echo", v6.addr)
		assert.Equal(t, 0, code, "[::1] is relayed: "+stderr)
		assert.True(t, v6.arrived(10*time.Second))
		_, p6, _ := net.SplitHostPort(v6.addr)
		if v4, err := net.Listen("tcp4", "127.0.0.1:"+p6); err == nil {
			got := make(chan struct{}, 1)
			go func() {
				if c, err := v4.Accept(); err == nil {
					c.Close()
					got <- struct{}{}
				}
			}()
			code, _, _ = run(v6.addr, self, clientVerb, "dial", "127.0.0.1:"+p6)
			assert.Equal(t, 1, code, "an IPv6 pair does not open 127.0.0.1 on its port")
			select {
			case <-got:
				t.Error("127.0.0.1:" + p6 + " was reached through a [::1] pair")
			case <-time.After(500 * time.Millisecond):
			}
			_ = v4.Close()
		}
	} else {
		t.Log("no IPv6 loopback on this host: the [::1] step was not run")
	}
}

// ownEcho is an echo server on one of the machine's own non-loopback IPv4 addresses at
// port, proven with an unwalled control connect; nil with the reason when none takes one.
func ownEcho(t *testing.T, port int) (*counted, string) {
	t.Helper()
	addrs, _ := net.InterfaceAddrs()
	for _, a := range addrs {
		n, ok := a.(*net.IPNet)
		if !ok || n.IP.IsLoopback() || n.IP.IsLinkLocalUnicast() || n.IP.To4() == nil {
			continue
		}
		l, err := net.Listen("tcp4", net.JoinHostPort(n.IP.String(), strconv.Itoa(port)))
		if err != nil {
			continue
		}
		_ = l.Close()
		c := echoServer(t, "tcp4", net.JoinHostPort(n.IP.String(), strconv.Itoa(port)))
		if conn, err := net.DialTimeout("tcp4", c.addr, 3*time.Second); err == nil {
			_ = conn.Close()
			if c.arrived(10 * time.Second) {
				return c, ""
			}
		}
	}
	return nil, "no non-loopback IPv4 address of this machine took its own connect"
}
