//go:build functional

package main

import (
	"bytes"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync/atomic"
	"syscall"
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

// TestExecRunsOnlyTheNamedFiles: under --exec only the named program runs (its ELF interpreter beside it); what it
// tries to start is refused by the kernel, though it lies under a system root.
func TestExecRunsOnlyTheNamedFiles(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	sh, err := filepath.EvalSymlinks("/bin/sh")
	require.NoError(t, err)
	code, _, stderr := sandbox(t, job, "--write", job, "--exec", sh, "--", sh, "-c", "exit 7")
	assert.Equal(t, 7, code, stderr)
	assert.Contains(t, stderr, "exec="+sh)
	code, _, stderr = sandbox(t, job, "--write", job, "--exec", sh, "--", sh, "-c", "/bin/true")
	assert.Equal(t, 126, code, "the shell could not run /bin/true: %s", stderr)
	code, _, stderr = sandbox(t, job, "--write", job, "--", sh, "-c", "/bin/true")
	assert.Equal(t, 0, code, "the control: without --exec it runs: %s", stderr)
	// A file the command wrote cannot be run either: --write is written without execute.
	require.NoError(t, os.WriteFile(filepath.Join(job, "x"), []byte("#!/bin/sh\nexit 0\n"), 0o755))
	code, _, _ = sandbox(t, job, "--write", job, "--exec", sh, "--", sh, "-c", filepath.Join(job, "x"))
	assert.Equal(t, 126, code)
	code, _, stderr = sandbox(t, job, "--write", job, "--exec", sh, "--", "/bin/true")
	assert.Equal(t, 2, code, "a command that is not an --exec file is refused before it starts")
	assert.Contains(t, stderr, "bad_exec")
}

// tcpPy connects to 127.0.0.1:port and prints ok or the error's name.
func tcpPy(port int) string {
	return fmt.Sprintf(`import socket as s
try:
    s.create_connection(("127.0.0.1", %d), timeout=2).close(); print("ok")
except OSError as e:
    print(type(e).__name__)`, port)
}

func listener(t *testing.T) int {
	t.Helper()
	l, err := net.Listen("tcp", "127.0.0.1:0")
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
	return l.Addr().(*net.TCPAddr).Port
}

// TestNetTCPConnectsOnlyToItsPorts: --net-tcp reaches its port and no other TCP port, binds and listens on none, and
// leaves UDP open (the resolver's).
func TestNetTCPConnectsOnlyToItsPorts(t *testing.T) {
	t.Parallel()
	_, err := exec.LookPath("python3")
	require.NoError(t, err, "python3 is on every Linux host this runs on")
	job, _ := scratch(t)
	named, other := listener(t), listener(t)
	wall := []string{"--write", job, "--net-tcp", fmt.Sprint(named), "--"}
	_, out, stderr := sandbox(t, job, append(wall, "python3", "-c", tcpPy(named))...)
	assert.Equal(t, "ok\n", out, stderr)
	assert.Contains(t, stderr, fmt.Sprintf("net=tcp:%d", named))
	_, out, _ = sandbox(t, job, append(wall, "python3", "-c", tcpPy(other))...)
	assert.Equal(t, "PermissionError\n", out, "a port --net-tcp does not name is refused")
	_, out, _ = sandbox(t, job, "--write", job, "--", "python3", "-c", tcpPy(other))
	assert.Equal(t, "ok\n", out, "the control: without --net-tcp the port is reached")
	addr, got := udpListener(t)
	host, port, _ := net.SplitHostPort(addr)
	udp := fmt.Sprintf(`import socket as s
s.socket(s.AF_INET, s.SOCK_DGRAM).sendto(b"x", (%q, %s)); print("sent")`, host, port)
	_, out, stderr = sandbox(t, job, append(wall, "python3", "-c", udp)...)
	assert.Equal(t, "sent\n", out, stderr)
	assert.True(t, got(3*time.Second), "UDP stays open under --net-tcp")
	for _, py := range []string{
		`import socket as s; l = s.socket(); l.bind(("127.0.0.1", 0)); print("bound")`,
		`import socket as s; l = s.socket(); l.listen(1); print("listening")`,
	} {
		_, out, stderr = sandbox(t, job, append(wall, "python3", "-c", py)...)
		assert.Empty(t, out, "no TCP bind or listen under --net-tcp")
		assert.Contains(t, stderr, "PermissionError")
	}
	code, _, stderr := sandbox(t, job, "--write", job, "--net-tcp", "443", "--net-deny", "--", "true")
	assert.Equal(t, 2, code, stderr)
}

// TestNetTCPEphemeralListensOnItsOwnPort: --net-tcp ephemeral lets a program listen on an ephemeral port and connect
// to it (Antigravity's language server), and still reaches no port below the range a local service listens on.
func TestNetTCPEphemeralListensOnItsOwnPort(t *testing.T) {
	t.Parallel()
	_, err := exec.LookPath("python3")
	require.NoError(t, err, "python3 is on every Linux host this runs on")
	job, _ := scratch(t)
	low, _ := ephemeralRange("/proc/sys/net/ipv4/ip_local_port_range")
	require.NotZero(t, low)
	// A local service below the range (as ssh, a database or a dev server listens).
	var below net.Listener
	for p := int(low) - 1; p > 1024 && below == nil; p-- {
		below, _ = net.Listen("tcp", fmt.Sprintf("127.0.0.1:%d", p))
	}
	require.NotNil(t, below, "a free port below the ephemeral range")
	t.Cleanup(func() { _ = below.Close() })
	wall := []string{"--write", job, "--net-tcp", "443", "--net-tcp", "ephemeral", "--"}
	own := `import socket as s
l = s.socket(); l.bind(("127.0.0.1", 0)); l.listen(1)
c = s.create_connection(l.getsockname(), timeout=2); a, _ = l.accept(); c.sendall(b"hi"); print(a.recv(2).decode())`
	_, out, stderr := sandbox(t, job, append(wall, "python3", "-c", own)...)
	assert.Equal(t, "hi\n", out, stderr)
	assert.Contains(t, stderr, "net=tcp:443,ephemeral")
	_, out, _ = sandbox(t, job, append(wall, "python3", "-c", tcpPy(below.Addr().(*net.TCPAddr).Port))...)
	assert.Equal(t, "PermissionError\n", out, "a local service below the ephemeral range is not reached")
	fixed := fmt.Sprintf(`import socket as s; l = s.socket(); l.bind(("127.0.0.1", %d)); print("bound")`, low-1)
	_, out, stderr = sandbox(t, job, append(wall, "python3", "-c", fixed)...)
	assert.Empty(t, out, "a fixed port is not bound")
	assert.Contains(t, stderr, "PermissionError")
}

// TestDialReachesTheCaller: under --dial-fd, nova-sandbox dial inside the wall (here started by a shell, as a harness
// starts an MCP server) hands the caller one end of a new connection and relays its stdin and stdout over it.
func TestDialReachesTheCaller(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	pair, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM|syscall.SOCK_CLOEXEC, 0)
	require.NoError(t, err)
	mine := os.NewFile(uintptr(pair[0]), "caller")
	theirs := os.NewFile(uintptr(pair[1]), "dial")
	t.Cleanup(func() { _ = mine.Close() })
	served := make(chan string, 1)
	go func() {
		buf, oob := make([]byte, 1), make([]byte, syscall.CmsgSpace(4))
		_, oobn, _, _, err := syscall.Recvmsg(pair[0], buf, oob, 0)
		if err != nil {
			served <- "recvmsg: " + err.Error()
			return
		}
		msgs, _ := syscall.ParseSocketControlMessage(oob[:oobn])
		fds, _ := syscall.ParseUnixRights(&msgs[0])
		conn := os.NewFile(uintptr(fds[0]), "conn")
		line := make([]byte, 5)
		_, _ = io.ReadFull(conn, line)
		_, _ = conn.Write([]byte("back:" + string(line)))
		_ = conn.Close()
		served <- string(line)
	}()
	sh, err := filepath.EvalSymlinks("/bin/sh")
	require.NoError(t, err)
	b := bin(t)
	cmd := exec.Command(b, "--write", job, "--exec", sh, "--exec", b, "--dial-fd", "3", "--", sh, "-c", "printf hello | "+b+" dial")
	cmd.Env, cmd.Dir, cmd.ExtraFiles = []string{"PATH=/usr/bin:/bin", "HOME=" + job}, job, []*os.File{theirs}
	var out, errb bytes.Buffer
	cmd.Stdout, cmd.Stderr = &out, &errb
	require.NoError(t, cmd.Run(), errb.String())
	_ = theirs.Close()
	assert.Equal(t, "hello", <-served)
	assert.Equal(t, "back:hello", out.String())
	assert.Contains(t, errb.String(), "dial=3")

	// A descriptor that is not a unix stream socket is never carried in.
	f, err := os.Open("/dev/null")
	require.NoError(t, err)
	t.Cleanup(func() { _ = f.Close() })
	cmd = exec.Command(b, "--write", job, "--dial-fd", "3", "--", "true")
	cmd.Env, cmd.Dir, cmd.ExtraFiles = []string{"PATH=/usr/bin:/bin", "HOME=" + job}, job, []*os.File{f}
	errb.Reset()
	cmd.Stdout, cmd.Stderr = nil, &errb
	err = cmd.Run()
	var ee *exec.ExitError
	require.ErrorAs(t, err, &ee)
	assert.Equal(t, 2, ee.ExitCode())
	assert.Contains(t, errb.String(), "not an open socket")
	// Outside a wall with --dial-fd, dial says why it cannot.
	code, _, stderr := sandbox(t, job, "--write", job, "--exec", b, "--", b, "dial")
	assert.Equal(t, 1, code)
	assert.Contains(t, stderr, "run it inside a wall started with --dial-fd")
}

// TestSetuidGivesNoRoot: the wall sets no_new_privs before the command starts (wall_linux.go), so a setuid program
// runs without its privilege: sudo inside the wall cannot become root, even where the login's sudo needs no password
// (owner, 2026-12-11: "No other AIs should be able to get root."). Landlock only grants, so Linux cannot deny sudo's
// exec by name as macOS does; no_new_privs is the wall here. The control is the same sudo outside the wall; a host
// where it does not run as root without a password proves nothing, and says so.
func TestSetuidGivesNoRoot(t *testing.T) {
	t.Parallel()
	const sudo = "/usr/bin/sudo"
	if _, err := os.Stat(sudo); err != nil {
		t.Skip("no " + sudo + " here")
	}
	if out, err := exec.Command(sudo, "-n", "/usr/bin/id", "-u").Output(); err != nil || strings.TrimSpace(string(out)) != "0" {
		t.Skip("sudo -n does not reach root outside the wall here, so the step proves nothing")
	}
	job, _ := scratch(t)
	code, out, errText := sandbox(t, job, "--write", job, "--", "/bin/sh", "-c", sudo+" -n /usr/bin/id -u; echo rc=$?")
	require.Equal(t, 0, code, errText)
	assert.NotContains(t, strings.Fields(out), "0", "sudo inside the wall became root: "+out+errText)
	assert.NotContains(t, out, "rc=0", "sudo inside the wall must fail: "+out+errText)
}
