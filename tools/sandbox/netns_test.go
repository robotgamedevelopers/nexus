package main

import (
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// Unit tests of the --net-allow relay's setup (netns.go): no namespace, socket or
// descriptor is made; the kernel is a recording fake.

func TestRelayAddrs(t *testing.T) {
	t.Parallel()
	addrs, optional := relayAddrs([]loopbackPort{{loopV4, 80}, {loopV6, 443}, {loopBoth, 5432}})
	assert.Equal(t, []relayAddr{{false, 80}, {true, 443}, {false, 5432}, {true, 5432}}, addrs)
	assert.Equal(t, []bool{false, false, false, true}, optional, "only localhost's IPv6 half may be missing")
	assert.Equal(t, "127.0.0.1:80", relayAddr{false, 80}.String())
	assert.Equal(t, "[::1]:443", relayAddr{true, 443}.String())
	a, o := relayAddrs(nil)
	assert.Empty(t, a)
	assert.Empty(t, o)
}

func TestRelayWire(t *testing.T) {
	t.Parallel()
	for _, a := range []relayAddr{{false, 1}, {true, 65535}, {false, 8080}} {
		got, err := decodeRelayAddr(encodeRelayAddr(a))
		require.NoError(t, err)
		assert.Equal(t, a, got)
	}
	for _, b := range [][]byte{nil, {4}, {4, 0}, {5, 0, 80}, {4, 0, 80, 0}, relayEnd} {
		_, err := decodeRelayAddr(b)
		assert.Error(t, err, "%v", b)
	}
}

// fakeOps records what setupRelay asks of the kernel, in order.
type fakeOps struct {
	calls    []string
	ifaces   []string
	failLo   error
	failList map[relayAddr]error
	failSend error
	failDrop error
	nextFd   int
	open     map[int]bool
	sentFds  []int
	sentHdrs [][]byte
}

func newFakeOps() *fakeOps {
	return &fakeOps{ifaces: []string{"lo"}, failList: map[relayAddr]error{}, nextFd: 10, open: map[int]bool{}}
}

func (f *fakeOps) loUp() error { f.calls = append(f.calls, "lo-up"); return f.failLo }
func (f *fakeOps) interfaces() ([]string, error) {
	f.calls = append(f.calls, "interfaces")
	return f.ifaces, nil
}
func (f *fakeOps) listen(a relayAddr) (int, error) {
	f.calls = append(f.calls, "listen "+a.String())
	if err := f.failList[a]; err != nil {
		return -1, err
	}
	f.nextFd++
	f.open[f.nextFd] = true
	return f.nextFd, nil
}
func (f *fakeOps) send(hdr []byte, fd int) error {
	f.calls = append(f.calls, fmt.Sprintf("send %v fd=%d", hdr, fd))
	if f.failSend != nil {
		return f.failSend
	}
	f.sentHdrs, f.sentFds = append(f.sentHdrs, hdr), append(f.sentFds, fd)
	return nil
}
func (f *fakeOps) closeFd(fd int) {
	f.calls = append(f.calls, fmt.Sprintf("close %d", fd))
	delete(f.open, fd)
}
func (f *fakeOps) dropCaps() error { f.calls = append(f.calls, "drop-caps"); return f.failDrop }

func TestSetupRelayOrder(t *testing.T) {
	t.Parallel()
	f := newFakeOps()
	require.Empty(t, setupRelay(f, []loopbackPort{{loopV4, 80}, {loopBoth, 5432}}, nsRefusal))
	assert.Equal(t, []string{
		"lo-up", "interfaces",
		"listen 127.0.0.1:80", "send [4 0 80] fd=11", "close 11",
		"listen 127.0.0.1:5432", "send [4 21 56] fd=12", "close 12",
		"listen [::1]:5432", "send [6 21 56] fd=13", "close 13",
		"send [0] fd=-1", "drop-caps",
	}, f.calls, "every listener is sent then closed, the end follows, and the capabilities go last")
	assert.Empty(t, f.open, "the child keeps no listener: the command never holds one")
}

func TestSetupRelayRefusals(t *testing.T) {
	t.Parallel()
	pairs := []loopbackPort{{loopV4, 80}}
	cases := []struct {
		name   string
		set    func(*fakeOps)
		pairs  []loopbackPort
		says   string
		listen bool // whether any listener was made
	}{
		{"lo will not come up", func(f *fakeOps) { f.failLo = syscall.ENODEV }, pairs, "set lo up", false},
		{"not a namespace of its own", func(f *fakeOps) { f.ifaces = []string{"lo", "eth0"} }, pairs, "not in a network namespace of its own", false},
		{"no interface at all", func(f *fakeOps) { f.ifaces = nil }, pairs, "not in a network namespace of its own", false},
		{"listen refused", func(f *fakeOps) { f.failList[relayAddr{false, 80}] = syscall.EADDRINUSE }, pairs, "could not listen on 127.0.0.1:80", true},
		{"a named ::1 with no ::1", func(f *fakeOps) { f.failList[relayAddr{true, 80}] = syscall.EADDRNOTAVAIL }, []loopbackPort{{loopV6, 80}}, "could not listen on [::1]:80", true},
		{"the hand-over fails", func(f *fakeOps) { f.failSend = syscall.EPIPE }, pairs, "could not be handed to the relay", true},
		{"capabilities stay", func(f *fakeOps) { f.failDrop = syscall.EPERM }, pairs, "capabilities could not be dropped", true},
	}
	for _, c := range cases {
		f := newFakeOps()
		c.set(f)
		bad := setupRelay(f, c.pairs, nsRefusal)
		require.Len(t, bad, 1, c.name)
		assert.Equal(t, "sandbox_failed", bad[0].reason, c.name)
		assert.Contains(t, bad[0].text, c.says, c.name)
		assert.Contains(t, bad[0].text, "--net-allow", c.name)
		assert.Empty(t, f.open, "%s: no listener is left open", c.name)
		assert.Equal(t, c.listen, strings.Contains(strings.Join(f.calls, ","), "listen"), c.name)
		if c.name != "capabilities stay" {
			assert.NotContains(t, f.calls, "send [0] fd=-1", "%s: no end is sent, so the parent relays nothing", c.name)
		}
	}
}

// nsRefusal stands in for refuseUserns: the kernel is not read in a unit test.
func nsRefusal(err error) refusal { return usernsRefusal(err, "1", "/opt/nova/trial/bin/nova-sandbox") }

// A namespace with no capability in it (Ubuntu's AppArmor restriction) is the namespace
// refusal, exit 125, before any listener is made.
func TestSetupRelayNoCapability(t *testing.T) {
	t.Parallel()
	f := newFakeOps()
	f.failLo = fmt.Errorf("ioctl: %w", syscall.EPERM)
	bad := setupRelay(f, []loopbackPort{{loopV4, 80}}, nsRefusal)
	require.Len(t, bad, 1)
	assert.Equal(t, "net_unenforceable", bad[0].reason)
	assert.Contains(t, bad[0].text, "apparmor_restrict_unprivileged_userns=1")
	assert.Equal(t, []string{"lo-up"}, f.calls, "nothing after lo")
}

// localhost on a namespace with no ::1: its IPv4 half stands, and nothing is refused.
func TestSetupRelayLocalhostWithoutIPv6(t *testing.T) {
	t.Parallel()
	f := newFakeOps()
	f.failList[relayAddr{true, 5432}] = fmt.Errorf("bind: %w", syscall.EADDRNOTAVAIL)
	require.Empty(t, setupRelay(f, []loopbackPort{{loopBoth, 5432}}, nsRefusal))
	assert.Equal(t, [][]byte{{4, 21, 56}, relayEnd}, f.sentHdrs)
}

// fakeRecv plays a child's messages to readRelay.
func fakeRecv(msgs ...any) func() ([]byte, int, error) {
	i := 0
	return func() ([]byte, int, error) {
		if i >= len(msgs) {
			return nil, -1, io.EOF
		}
		m := msgs[i]
		i++
		switch v := m.(type) {
		case error:
			return nil, -1, v
		case relayListener:
			return encodeRelayAddr(v.addr), v.fd, nil
		case []byte:
			return v, -1, nil
		}
		panic("bad message")
	}
}

// okCheck passes every descriptor: readRelay's own rules are under test here.
func okCheck(relayAddr, int) error { return nil }

func TestReadRelay(t *testing.T) {
	t.Parallel()
	want := []relayAddr{{false, 80}, {true, 80}}
	// Descriptors far above any open one: readRelay closes a refused one, and must close nothing real here.
	a, b := relayListener{relayAddr{false, 80}, 1 << 20}, relayListener{relayAddr{true, 80}, 1<<20 + 1}

	got, err := readRelay(fakeRecv(a, b, relayEnd), want, okCheck)
	require.NoError(t, err)
	assert.Equal(t, []relayListener{a, b}, got)

	got, err = readRelay(fakeRecv(a), want, okCheck)
	assert.ErrorContains(t, err, "ended before")
	assert.Equal(t, []relayListener{a}, got, "what was taken is returned, for the caller to close")

	_, err = readRelay(fakeRecv(relayListener{relayAddr{false, 81}, 1<<20 + 2}), want, okCheck)
	assert.ErrorContains(t, err, "no pair --net-allow named", "the parent relays only what it named itself")

	_, err = readRelay(fakeRecv(a, a), want, okCheck)
	assert.ErrorContains(t, err, "sent twice")

	_, err = readRelay(fakeRecv(encodeRelayAddr(relayAddr{false, 80})), want, okCheck)
	assert.ErrorContains(t, err, "no listener")

	_, err = readRelay(fakeRecv([]byte{9, 9}), want, okCheck)
	assert.Error(t, err)

	_, err = readRelay(fakeRecv(errors.New("recvmsg: boom")), want, okCheck)
	assert.ErrorContains(t, err, "boom")
}

func TestUsernsRefusal(t *testing.T) {
	t.Parallel()
	r := usernsRefusal(syscall.EPERM, "1\n", "/opt/nova/trial/bin/nova-sandbox")
	assert.Equal(t, "net_unenforceable", r.reason, "exit 125: the wall refused to start, not a malformed call")
	assert.NotContains(t, usageReasons, r.reason)
	for _, s := range []string{"--net-allow", "apparmor_restrict_unprivileged_userns=1", "/opt/nova/trial/bin/nova-sandbox", "userns", "every address"} {
		assert.Contains(t, r.text, s)
	}
	r = usernsRefusal(syscall.ENOSPC, "", "/x")
	assert.Contains(t, r.text, "refused it a usable user and network namespace")
	assert.Contains(t, r.text, syscall.ENOSPC.Error())
	assert.NotContains(t, r.text, "AppArmor")
}

// A descriptor that is not the listener its header names is refused, and the taking ends.
func TestReadRelayChecksTheDescriptor(t *testing.T) {
	t.Parallel()
	want := []relayAddr{{false, 80}}
	bad := func(relayAddr, int) error { return errors.New("is not listening") }
	got, err := readRelay(fakeRecv(relayListener{relayAddr{false, 80}, 1 << 20}), want, bad)
	assert.ErrorContains(t, err, "the descriptor sent for 127.0.0.1:80 is not listening")
	assert.Empty(t, got)
}

func TestListenerMatches(t *testing.T) {
	t.Parallel()
	v4, v6 := relayAddr{false, 80}, relayAddr{true, 80}
	lo4, lo6 := net.IPv4(127, 0, 0, 1), net.IPv6loopback
	tcp, stream := syscall.IPPROTO_TCP, syscall.SOCK_STREAM
	assert.NoError(t, listenerMatches(v4, syscall.AF_INET, stream, tcp, true, lo4, 80))
	assert.NoError(t, listenerMatches(v6, syscall.AF_INET6, stream, tcp, true, lo6, 80))
	for name, err := range map[string]error{
		"family":       listenerMatches(v4, syscall.AF_INET6, stream, tcp, true, lo6, 80),
		"unix":         listenerMatches(v4, syscall.AF_UNIX, stream, 0, true, nil, -1),
		"datagram":     listenerMatches(v4, syscall.AF_INET, syscall.SOCK_DGRAM, syscall.IPPROTO_UDP, false, lo4, 80),
		"not tcp":      listenerMatches(v4, syscall.AF_INET, stream, 132, true, lo4, 80),
		"connected":    listenerMatches(v4, syscall.AF_INET, stream, tcp, false, lo4, 80),
		"other port":   listenerMatches(v4, syscall.AF_INET, stream, tcp, true, lo4, 81),
		"other addr":   listenerMatches(v4, syscall.AF_INET, stream, tcp, true, net.IPv4(127, 0, 0, 2), 80),
		"any address":  listenerMatches(v4, syscall.AF_INET, stream, tcp, true, net.IPv4zero, 80),
		"v6 any":       listenerMatches(v6, syscall.AF_INET6, stream, tcp, true, net.IPv6unspecified, 80),
		"not a socket": listenerMatches(v4, -1, -1, -1, false, nil, -1),
	} {
		assert.Error(t, err, name)
	}
}

// Only the kernel refusing the namespace is the --net-allow refusal; any other failure to
// start is named as itself.
func TestStartRefusal(t *testing.T) {
	t.Parallel()
	for _, e := range []error{syscall.EPERM, syscall.EACCES, syscall.ENOSPC, fmt.Errorf("fork/exec: %w", syscall.EPERM)} {
		r := startRefusal(e, "1", "/opt/nova/bin/nova-sandbox")
		assert.Equal(t, "net_unenforceable", r.reason, "%v", e)
	}
	for e, name := range map[error]string{syscall.ENOENT: "ENOENT", syscall.EAGAIN: "EAGAIN", syscall.ENOMEM: "ENOMEM",
		fmt.Errorf("fork/exec: %w", syscall.EMFILE): "EMFILE", errors.New("no errno at all"): "no errno", syscall.Errno(200): "errno 200"} {
		r := startRefusal(e, "1", "/x")
		assert.Equal(t, "sandbox_failed", r.reason, "%v", e)
		assert.Contains(t, r.text, name)
		assert.NotContains(t, r.text, "AppArmor", "%v is not a namespace refusal", e)
	}
}

// fakeConn stands in for an accepted connection: relayAccept only hands it on.
type fakeConn struct{ net.Conn }

// An accept that fails for a passing reason (descriptors spent, buffers short, a peer gone before the accept) is retried
// after a pause that grows, and accepting resumes; only the listener's own close stops it. Every slot is given back.
func TestRelayAcceptResumesAfterATransientError(t *testing.T) {
	t.Parallel()
	results := []error{nil, syscall.EMFILE, syscall.EMFILE, nil, syscall.ECONNABORTED, syscall.ENOBUFS, nil, net.ErrClosed}
	i := 0
	accept := func() (net.Conn, error) {
		err := results[i]
		i++
		if err != nil {
			return nil, err
		}
		return fakeConn{}, nil
	}
	var handled int
	var pauses []time.Duration
	slots := 0
	relayAccept(accept,
		func() bool { slots++; return true },
		func() { slots-- },
		func(net.Conn) { handled++ },
		func(d time.Duration) { pauses = append(pauses, d) })
	assert.Equal(t, len(results), i, "it accepted until the listener closed")
	assert.Equal(t, 3, handled, "each accepted connection is handled, after each error too")
	assert.Equal(t, []time.Duration{5 * time.Millisecond, 10 * time.Millisecond, 5 * time.Millisecond, 10 * time.Millisecond}, pauses,
		"the pause doubles while errors run on, and starts again after a connection")
	assert.Equal(t, 3, slots, "a slot is held only by a handled connection (its handler gives it back)")
}

// The pause stops growing at a second; a stop while waiting for a slot ends it at once.
func TestRelayAcceptBacksOffToASecondAndStops(t *testing.T) {
	t.Parallel()
	n := 0
	var pauses []time.Duration
	relayAccept(func() (net.Conn, error) {
		n++
		if n > 12 {
			return nil, net.ErrClosed
		}
		return nil, syscall.EMFILE
	}, func() bool { return true }, func() {}, func(net.Conn) {}, func(d time.Duration) { pauses = append(pauses, d) })
	assert.Equal(t, time.Second, pauses[len(pauses)-1])
	called := false
	relayAccept(func() (net.Conn, error) { called = true; return fakeConn{}, nil }, func() bool { return false }, func() {},
		func(net.Conn) {}, func(time.Duration) {})
	assert.False(t, called, "no slot (the relay is stopping): no accept")
}
