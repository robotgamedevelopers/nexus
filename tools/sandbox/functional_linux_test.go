//go:build functional

package sandbox

import (
	"bytes"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// TestSystemdRunEscapeIsClosed reproduces the reported escape: systemd-run --user hands
// the command off to a service that runs outside the wall. The hand-off travels over a
// unix socket to the user's service manager, which the fence refuses. A CI runner has no
// user service manager, so the test stands one in: listeners on the two sockets
// systemd-run --user dials (the manager's private socket and the user bus), named by
// XDG_RUNTIME_DIR and DBUS_SESSION_BUS_ADDRESS. Outside the wall systemd-run reaches
// them, which shows the probe can see a hand-off; inside it, nothing reaches them.
func TestSystemdRunEscapeIsClosed(t *testing.T) {
	t.Parallel()
	sr, err := exec.LookPath("systemd-run")
	require.NoError(t, err, "systemd-run is on every Linux host this runs on")

	// A short directory: a unix socket's path is at most 107 bytes.
	runtimeDir, err := os.MkdirTemp("", "sr")
	require.NoError(t, err)
	t.Cleanup(func() { _ = os.RemoveAll(runtimeDir) })
	require.NoError(t, os.Mkdir(filepath.Join(runtimeDir, "systemd"), 0o700))
	var dialled atomic.Int64
	for _, sock := range []string{filepath.Join(runtimeDir, "systemd", "private"), filepath.Join(runtimeDir, "bus")} {
		l, err := net.Listen("unix", sock)
		require.NoError(t, err)
		t.Cleanup(func() { _ = l.Close() })
		go func() {
			for {
				c, err := l.Accept()
				if err != nil {
					return
				}
				dialled.Add(1)
				_ = c.Close()
			}
		}()
	}
	env := []string{"PATH=/usr/bin:/bin", "XDG_RUNTIME_DIR=" + runtimeDir,
		"DBUS_SESSION_BUS_ADDRESS=unix:path=" + filepath.Join(runtimeDir, "bus")}
	run := func(path string, args ...string) (int, string) {
		cmd := exec.Command(path, args...)
		cmd.Env = env
		var out bytes.Buffer
		cmd.Stdout, cmd.Stderr = &out, &out
		require.NoError(t, cmd.Start())
		done := make(chan error, 1)
		go func() { done <- cmd.Wait() }()
		select {
		case err = <-done:
		case <-time.After(30 * time.Second):
			_ = cmd.Process.Kill()
			<-done
			t.Fatalf("%s did not end in 30 s: %s", path, out.String())
		}
		if ee, ok := err.(*exec.ExitError); ok {
			return ee.ExitCode(), out.String()
		}
		require.NoError(t, err)
		return 0, out.String()
	}

	// Outside the wall: systemd-run dials the stand-in manager (and fails, as nothing answers).
	_, out := run(sr, "--user", "--wait", "--pipe", "/bin/true")
	require.Positive(t, dialled.Load(), "outside the wall systemd-run --user reaches the stand-in: "+out)

	job, secretDir := scratch(t)
	secret := filepath.Join(secretDir, "secret")
	require.NoError(t, os.WriteFile(secret, []byte("leak"), 0o600))
	before := dialled.Load()
	code, out := run(bin(t), "--read", filepath.Dir(sr), "--write", job, "--write", runtimeDir, "--net-deny",
		"--env", "XDG_RUNTIME_DIR", "--env", "DBUS_SESSION_BUS_ADDRESS", "--",
		sr, "--user", "--wait", "--pipe", "/bin/cat", secret)
	assert.NotEqual(t, 0, code, "the hand-off socket is refused, so the service never runs: "+out)
	assert.NotContains(t, out, "leak", "the file outside the wall was not read")
	assert.Equal(t, before, dialled.Load(), "nothing inside the wall reached the service manager's sockets: "+out)
}

// TestUnixFenceCostLinux: what the Linux wall's fence on unix sockets refuses (TestUnixFenceCost has what it lets through).
func TestUnixFenceCostLinux(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	run := func(t *testing.T, tool string, args ...string) (int, string) {
		t.Helper()
		code, stdout, stderr := sandbox(t, job, append([]string{"--write", job, "--"}, append([]string{tool}, args...)...)...)
		return code, stdout + stderr
	}
	t.Run("socketpair types", func(t *testing.T) {
		code, out := run(t, "python3", "-c", `import socket
for k in ("SOCK_STREAM", "SOCK_SEQPACKET", "SOCK_DGRAM"):
    try:
        socket.socketpair(socket.AF_UNIX, getattr(socket, k)); print(k, "ok")
    except PermissionError: print(k, "eperm")
try:
    socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); print("socket ok")
except PermissionError: print("socket eperm")`)
		require.Equal(t, 0, code, out)
		assert.Contains(t, out, "SOCK_STREAM ok")
		assert.Contains(t, out, "SOCK_SEQPACKET eperm", "a seqpacket pair can sendto a datagram path")
		assert.Contains(t, out, "SOCK_DGRAM eperm")
		assert.Contains(t, out, "socket eperm")
	})
	t.Run("logger", func(t *testing.T) {
		code, out := run(t, "logger", "--socket-errors=on", "-u", "/dev/log", "walled")
		assert.NotEqual(t, 0, code, out)
		assert.Contains(t, out, "Operation not permitted")
	})
	t.Run("gpg-connect-agent", func(t *testing.T) {
		code, out := run(t, "gpg-connect-agent", "--no-autostart", "/bye")
		assert.Contains(t, out, "Operation not permitted", "rc=%d", code)
	})
}

func TestUnixSocketIsFenced(t *testing.T) {
	t.Parallel()
	job, out := scratch(t)
	sock := filepath.Join(out, "s")
	l, err := net.Listen("unix", sock)
	require.NoError(t, err)
	t.Cleanup(func() { _ = l.Close() })
	go func() {
		for {
			c, err := l.Accept()
			if err != nil {
				return
			}
			_ = c.Close()
		}
	}()
	self := bin(t)
	read := []string{"--read", filepath.Dir(self)}
	args := func(extra ...string) []string {
		return append(append(append([]string{}, read...), extra...), "--write", job, "--", self, clientVerb, "dial", sock)
	}
	code, _, stderr := sandbox(t, job, args()...)
	assert.NotEqual(t, 0, code, "AF_UNIX is refused, so the connect cannot be made: "+stderr)
	code, _, stderr = sandbox(t, job, args("--unix")...)
	assert.Equal(t, 2, code, "no flag reopens AF_UNIX: "+stderr)
	assert.Equal(t, 1, strings.Count(stderr, "\n"), "an unknown flag is one line: "+stderr)
}

// TestNetDenyClosesEverySocketKind tries each kind of socket from Python inside the
// wall: under --net-deny none but AF_UNIX-stream pairs and netlink may be made, and
// under --net-allow TCP comes back and nothing else does.
func TestNetDenyClosesEverySocketKind(t *testing.T) {
	t.Parallel()
	if _, err := exec.LookPath("python3"); err != nil {
		t.Skip("python3 is not installed here")
	}
	job, _ := scratch(t)
	script := `import socket as s
kinds = [("tcp", s.AF_INET, s.SOCK_STREAM, 0), ("tcp6", s.AF_INET6, s.SOCK_STREAM, 0),
  ("udp", s.AF_INET, s.SOCK_DGRAM, 0), ("udp6", s.AF_INET6, s.SOCK_DGRAM, 0),
  ("ping", s.AF_INET, s.SOCK_DGRAM, s.IPPROTO_ICMP), ("raw", s.AF_INET, s.SOCK_RAW, s.IPPROTO_UDP),
  ("sctp", s.AF_INET, s.SOCK_STREAM, 132), ("mptcp", s.AF_INET, s.SOCK_STREAM, 262),
  ("packet", 17, s.SOCK_RAW, 0), ("netlink", s.AF_NETLINK, s.SOCK_RAW, 0)]
for name, f, t, p in kinds:
    try:
        s.socket(f, t, p).close(); print(name, "ok")
    except PermissionError: print(name, "eperm")
    except OSError as e: print(name, "oserror", e.errno)
`
	run := func(extra ...string) string {
		code, out, stderr := sandbox(t, job, append(append([]string{"--write", job}, extra...), "--", "python3", "-c", script)...)
		require.Equal(t, 0, code, stderr)
		return out
	}
	closed := run("--net-deny")
	for _, k := range []string{"tcp", "tcp6", "udp", "udp6", "ping", "raw", "sctp", "mptcp", "packet"} {
		assert.Contains(t, closed, k+" eperm\n", "--net-deny: "+closed)
	}
	assert.NotContains(t, closed, "netlink eperm", "netlink stays open: "+closed)
	allow := run("--net-deny", "--net-allow", "127.0.0.1:1")
	assert.Contains(t, allow, "tcp ok\n")
	assert.Contains(t, allow, "tcp6 ok\n")
	for _, k := range []string{"udp", "udp6", "ping", "raw", "sctp", "mptcp", "packet"} {
		assert.Contains(t, allow, k+" eperm\n", "--net-allow: "+allow)
	}
}

// TestNetAllowClosesFastOpenAndListen reproduces the two --net-allow holes a reader
// found: a TCP Fast Open send connects inside sendto, out of Landlock's connect hook,
// and listen() without bind() auto-binds a port its bind hook never sees, which an
// outside client could then reach. Both are refused by seccomp under --net-allow.
func TestNetAllowClosesFastOpenAndListen(t *testing.T) {
	t.Parallel()
	if _, err := exec.LookPath("python3"); err != nil {
		t.Skip("python3 is not installed here")
	}
	job, _ := scratch(t)
	allowed, err := net.Listen("tcp", "127.0.0.1:0")
	require.NoError(t, err)
	t.Cleanup(func() { _ = allowed.Close() })
	other, err := net.Listen("tcp", "127.0.0.1:0")
	require.NoError(t, err)
	t.Cleanup(func() { _ = other.Close() })
	got := make(chan string, 4)
	go func() {
		for {
			c, err := other.Accept()
			if err != nil {
				return
			}
			buf := make([]byte, 16)
			_ = c.SetReadDeadline(time.Now().Add(2 * time.Second))
			n, _ := c.Read(buf)
			got <- string(buf[:n])
			c.Close()
		}
	}()
	port := other.Addr().(*net.TCPAddr).Port
	tfo := fmt.Sprintf(`import socket as s
c = s.socket(s.AF_INET, s.SOCK_STREAM)
c.sendto(b"leak", s.MSG_FASTOPEN, ("127.0.0.1", %d))
print("sent")`, port)
	allow := []string{"--write", job, "--net-deny", "--net-allow", allowed.Addr().String()}
	code, out, stderr := sandbox(t, job, "--write", job, "--", "python3", "-c", tfo)
	if code != 0 {
		t.Skip("TCP Fast Open does not work on this host outside the wall: " + stderr)
	}
	assert.Equal(t, "sent\n", out)
	select {
	case d := <-got:
		assert.Equal(t, "leak", d, "the control's data arrives")
	case <-time.After(3 * time.Second):
		t.Fatal("the control's connection never arrived")
	}
	code, out, stderr = sandbox(t, job, append(allow, "--", "python3", "-c", tfo)...)
	assert.NotEqual(t, 0, code, out)
	assert.Contains(t, stderr, "PermissionError", "sendto with MSG_FASTOPEN is refused")
	select {
	case d := <-got:
		t.Fatalf("a Fast Open send reached a port --net-allow did not name: %q", d)
	case <-time.After(500 * time.Millisecond):
	}

	// listen() with no bind: the kernel would pick a port on 0.0.0.0.
	listen := `import socket as s
l = s.socket(s.AF_INET, s.SOCK_STREAM)
l.listen(1)
print("listening", l.getsockname()[1])`
	code, out, stderr = sandbox(t, job, append(allow, "--", "python3", "-c", listen)...)
	assert.NotEqual(t, 0, code, out)
	assert.Contains(t, stderr, "PermissionError")
	assert.NotContains(t, out, "listening")
}
