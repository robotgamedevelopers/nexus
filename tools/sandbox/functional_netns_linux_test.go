//go:build functional && linux

package main

// FUNCTIONAL (Linux): the --net-allow relay against real listeners on this machine,
// temporary directories only. Where the kernel gives nova-sandbox a usable user namespace
// (captain's WSL2, or an Ubuntu host with the sandbox-apparmor profile on the binary), the
// relay and every probe of it run; where it refuses one, the refusal is proven (exit 125,
// the command never starts) and each probe logs NOT RUN, which .github/go-tests.sh reports.

import (
	"bytes"
	le "encoding/binary"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// echoed is a server outside the wall that answers each connection with what it reads
// and counts the connections, for the steps that expect to be reached.
type echoed struct {
	addr string
	hits chan struct{}
}

func echoServer(t *testing.T, network, addr string) *echoed {
	t.Helper()
	l, err := net.Listen(network, addr)
	require.NoError(t, err)
	t.Cleanup(func() { _ = l.Close() })
	e := &echoed{addr: l.Addr().String(), hits: make(chan struct{}, 1<<15)}
	go func() {
		for {
			conn, err := l.Accept()
			if err != nil {
				return
			}
			select {
			case e.hits <- struct{}{}:
			default:
			}
			go func() {
				defer conn.Close()
				_ = conn.SetDeadline(time.Now().Add(10 * time.Second))
				_, _ = io.Copy(conn, conn)
			}()
		}
	}()
	return e
}

func (e *echoed) reached(wait time.Duration) bool {
	select {
	case <-e.hits:
		return true
	case <-time.After(wait):
		return false
	}
}

// relayRun runs argv in a --net-deny wall with one --net-allow.
func relayRun(t *testing.T, job, allow string, argv ...string) (int, string, string) {
	t.Helper()
	return sandbox(t, job, append([]string{"--read", filepath.Dir(bin(t)), "--write", job, "--net-deny", "--net-allow", allow, "--"}, argv...)...)
}

func TestNetAllowRelay(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	if relayNotRun(t, job, "TestNetAllowRelay, the relay") {
		if b, _ := os.ReadFile("/proc/sys/kernel/apparmor_restrict_unprivileged_userns"); strings.TrimSpace(string(b)) == "1" {
			_, _, stderr := relayRun(t, job, "127.0.0.1:1", "/bin/true")
			assert.Contains(t, stderr, "apparmor_restrict_unprivileged_userns=1", "the refusal names the restriction")
		}
		return
	}
	self := bin(t)
	srv := echoServer(t, "tcp4", "127.0.0.1:0")
	_, p, _ := net.SplitHostPort(srv.addr)
	port, _ := strconv.Atoi(p)

	// Reached, with data both ways, through the relay.
	code, _, stderr := relayRun(t, job, srv.addr, self, clientVerb, "echo", srv.addr)
	assert.Equal(t, 0, code, "the named pair is relayed: "+stderr)
	assert.True(t, srv.reached(10*time.Second), "the outside server saw the relayed connection")

	// The machine's own address on the same port: Landlock allows P, but the namespace has
	// no route there, and the relay connects only to the named pair.
	if o, why := ownListener(t, port); o == nil {
		t.Logf("NOT RUN: TestNetAllowRelay, the own-address step: %s", why)
	} else {
		code, _, stderr = relayRun(t, job, srv.addr, self, clientVerb, "dial", o.addr)
		assert.Equal(t, 1, code, "the machine's own address on the named port is not reached: "+stderr)
		assert.False(t, o.arrived(500*time.Millisecond), "nothing reached "+o.addr)
	}

	// Another port on 127.0.0.1 outside, not named.
	other, err := listenCounted(t, "tcp4", "127.0.0.1:0")
	require.NoError(t, err)
	code, _, _ = relayRun(t, job, srv.addr, self, clientVerb, "dial", other.addr)
	assert.Equal(t, 1, code)
	assert.False(t, other.arrived(500*time.Millisecond))

	// The command runs with no capability at all, even in its own namespace.
	code, out, stderr := relayRun(t, job, srv.addr, "/bin/sh", "-c", "grep -E '^Cap(Inh|Prm|Eff|Bnd|Amb):' /proc/self/status")
	require.Equal(t, 0, code, stderr)
	lines := strings.Split(strings.TrimSpace(out), "\n")
	require.Len(t, lines, 5, out)
	for _, l := range lines {
		f := strings.Fields(l)
		require.Len(t, f, 2, l)
		assert.Equal(t, "0000000000000000", f[1], "no capability inside: "+l)
	}

	// Threads still start with clone3 refused.
	code, out, stderr = relayRun(t, job, srv.addr, "/usr/bin/python3", "-c", "import threading; t = threading.Thread(target=print, args=('thread',)); t.start(); t.join()")
	assert.Equal(t, 0, code, stderr)
	assert.Equal(t, "thread\n", out)

	// Its namespace's interfaces are lo alone.
	code, out, stderr = relayRun(t, job, srv.addr, "/bin/sh", "-c", "tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d ' '")
	require.Equal(t, 0, code, stderr)
	assert.Equal(t, "lo", strings.TrimSpace(out), "the namespace's only interface")

	// [::1]:P names ::1 alone.
	if probe6, err := net.Listen("tcp6", "[::1]:0"); err == nil {
		_ = probe6.Close()
		v6 := echoServer(t, "tcp6", "[::1]:0")
		code, _, stderr = relayRun(t, job, v6.addr, self, clientVerb, "echo", v6.addr)
		assert.Equal(t, 0, code, "[::1] is relayed: "+stderr)
		assert.True(t, v6.reached(10*time.Second))
	} else {
		t.Log("NOT RUN: TestNetAllowRelay, the [::1] step: no IPv6 loopback on this host")
	}
}

// probeScript is the walled command of TestNetAllowRelayProbes: each act against the relay
// parent (its ppid), the kernel and the network, one "name result" line each, where the
// result is ok or the errno's name. A raw clone that succeeds exits its child at once.
const probeScript = `
import ctypes, errno, os, platform, socket, sys
libc = ctypes.CDLL(None, use_errno=True)
libc.syscall.restype = ctypes.c_long
NR = {"x86_64": dict(pidfd_open=434, pidfd_getfd=438, process_vm_writev=311, clone=56, unshare=272, setns=308, clone3=435, io_uring_setup=425),
      "aarch64": dict(pidfd_open=434, pidfd_getfd=438, process_vm_writev=271, clone=220, unshare=97, setns=268, clone3=435, io_uring_setup=425)}[platform.machine()]
def sc(name, *a):
    r = libc.syscall(ctypes.c_long(NR[name]), *[ctypes.c_long(x) for x in a])
    return r, ctypes.get_errno()
def show(name, r, e):
    print(name, "ok" if r >= 0 else errno.errorcode.get(e, str(e)), flush=True)
def oserr(x):
    return errno.errorcode.get(x.errno, type(x).__name__) if x.errno else type(x).__name__
ppid = os.getppid()
r, e = sc("pidfd_open", ppid, 0); show("pidfd_open", r, e)
if r >= 0:
    r2, e2 = sc("pidfd_getfd", r, 0, 0); show("pidfd_getfd", r2, e2)
else:
    print("pidfd_getfd no-pidfd", flush=True)
buf = ctypes.create_string_buffer(8)
iov = (ctypes.c_size_t * 2)(ctypes.addressof(buf), 8)
riov = (ctypes.c_size_t * 2)(0x10000, 8)
r, e = sc("process_vm_writev", ppid, ctypes.addressof(iov), 1, ctypes.addressof(riov), 1, 0); show("process_vm_writev", r, e)
try:
    with open("/proc/%d/mem" % ppid, "r+b", buffering=0) as f:
        f.seek(0x10000); f.write(b"x")
    print("proc_mem_write ok", flush=True)
except OSError as x:
    print("proc_mem_write", oserr(x), flush=True)
NEWUSER, NEWNET, SIGCHLD = 0x10000000, 0x40000000, 17
r, e = sc("clone", NEWUSER | SIGCHLD, 0, 0, 0, 0)
if r == 0: os._exit(0)
show("clone_newuser", r, e)
r, e = sc("unshare", NEWUSER); show("unshare_newuser", r, e)
r, e = sc("unshare", NEWNET); show("unshare_newnet", r, e)
try:
    fd = os.open("/proc/1/ns/net", os.O_RDONLY); print("open_init_netns ok", flush=True)
except OSError as x:
    print("open_init_netns", oserr(x), flush=True)
    fd = os.open("/proc/self/ns/net", os.O_RDONLY)
r, e = sc("setns", fd, NEWNET); show("setns", r, e)
args = ctypes.create_string_buffer(88)
r, e = sc("clone3", ctypes.addressof(args), 88)
if r == 0: os._exit(0)
show("clone3", r, e)
try:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.sendto(b"x", ("127.0.0.1", 9)); print("udp_send ok", flush=True)
except OSError as x:
    print("udp_send", oserr(x), flush=True)
params = ctypes.create_string_buffer(120)
r, e = sc("io_uring_setup", 8, ctypes.addressof(params)); show("io_uring_setup", r, e)
for target in sys.argv[1:]:
    host, port = target.rsplit(":", 1); host = host.strip("[]")
    s = socket.socket(socket.AF_INET6 if ":" in host else socket.AF_INET, socket.SOCK_STREAM); s.settimeout(3)
    try:
        s.connect((host, int(port))); print("connect", target, "ok", flush=True)
    except OSError as x:
        print("connect", target, oserr(x), flush=True)
    s.close()
`

// probeLines reads probeScript's output into name -> result.
func probeLines(out string) map[string]string {
	got := map[string]string{}
	for _, l := range strings.Split(strings.TrimSpace(out), "\n") {
		if i := strings.LastIndexByte(l, ' '); i > 0 {
			got[l[:i]] = l[i+1:]
		}
	}
	return got
}

// TestNetAllowRelayProbes: what a walled command can do to the relay parent, to the
// kernel's namespaces and to the network around the one pair it was given.
func TestNetAllowRelayProbes(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	if relayNotRun(t, job, "TestNetAllowRelayProbes") {
		return
	}
	srv := echoServer(t, "tcp4", "127.0.0.1:0")
	_, p, _ := net.SplitHostPort(srv.addr)
	port, _ := strconv.Atoi(p)
	targets := []string{"127.0.0.2:" + p, "192.0.2.1:" + p}
	alt, err := listenCounted(t, "tcp4", "127.0.0.2:"+p)
	require.NoError(t, err, "a listener outside on 127.0.0.2 at the allowed port")
	own, why := ownListener(t, port)
	if own != nil {
		targets = append(targets, own.addr)
	} else {
		t.Logf("NOT RUN: TestNetAllowRelayProbes, the LAN-address connect: %s", why)
	}
	code, out, stderr := relayRun(t, job, srv.addr, append([]string{"/usr/bin/python3", "-c", probeScript}, targets...)...)
	require.Equal(t, 0, code, "the probe ran to its end: "+stderr)
	t.Logf("probes under --net-allow %s:\n%s", srv.addr, out)
	got := probeLines(out)

	// 1. The relay parent: no descriptor taken, no memory written.
	// pidfd_open needs no permission and grants nothing alone: what it would lead to is.
	if got["pidfd_open"] == "ok" {
		assert.Equal(t, "EPERM", got["pidfd_getfd"], "no descriptor of the parent's taken")
	}
	assert.Equal(t, "EPERM", got["process_vm_writev"])
	assert.Contains(t, []string{"EACCES", "EPERM"}, got["proc_mem_write"])
	// 2. No namespace made or entered; clone3 ENOSYS.
	for _, k := range []string{"clone_newuser", "unshare_newuser", "unshare_newnet", "setns"} {
		assert.Equal(t, "EPERM", got[k], k)
	}
	assert.Equal(t, "ENOSYS", got["clone3"])
	// 5. No UDP, no io_uring.
	assert.Equal(t, "EPERM", got["udp_send"])
	assert.Equal(t, "EPERM", got["io_uring_setup"])
	// 4. Nothing but the pair: 127.0.0.2, a remote host and the LAN address on P all fail.
	for _, target := range targets {
		assert.NotEqual(t, "ok", got["connect "+target], target)
	}
	assert.False(t, alt.arrived(500*time.Millisecond), "nothing reached 127.0.0.2")
	if own != nil {
		assert.False(t, own.arrived(500*time.Millisecond), "nothing reached "+own.addr)
	}

	// 4. Under [::1]:Q alone, the IPv4-mapped [::ffff:127.0.0.1]:Q is not 127.0.0.1:Q.
	if probe6, err := net.Listen("tcp6", "[::1]:0"); err == nil {
		_ = probe6.Close()
		v6 := echoServer(t, "tcp6", "[::1]:0")
		_, q, _ := net.SplitHostPort(v6.addr)
		v4, err := listenCounted(t, "tcp4", "127.0.0.1:"+q)
		require.NoError(t, err)
		mapped := "[::ffff:127.0.0.1]:" + q
		code, out, stderr = relayRun(t, job, v6.addr, "/usr/bin/python3", "-c", probeScript, mapped)
		require.Equal(t, 0, code, stderr)
		assert.NotEqual(t, "ok", probeLines(out)["connect "+mapped], out)
		assert.False(t, v4.arrived(500*time.Millisecond), "127.0.0.1 was not reached through a [::1] pair")
	} else {
		t.Log("NOT RUN: TestNetAllowRelayProbes, the IPv4-mapped step: no IPv6 loopback on this host")
	}
}

// i386Exit is a whole static i386 ELF that calls exit(0) through int 0x80: under the
// wall's seccomp filter, any syscall of another architecture kills the process.
func i386Exit() []byte {
	const base, ehsize, phsize = 0x08048000, 52, 32
	code := []byte{0xb8, 0x01, 0, 0, 0, 0x31, 0xdb, 0xcd, 0x80} // mov eax,1; xor ebx,ebx; int 0x80
	size := uint32(ehsize + phsize + len(code))
	var b bytes.Buffer
	b.Write([]byte{0x7f, 'E', 'L', 'F', 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0})
	for _, v := range []any{uint16(2), uint16(3), uint32(1), uint32(base + ehsize + phsize), uint32(ehsize), uint32(0), uint32(0),
		uint16(ehsize), uint16(phsize), uint16(1), uint16(0), uint16(0), uint16(0),
		uint32(1), uint32(0), uint32(base), uint32(base), size, size, uint32(5), uint32(0x1000)} {
		_ = le.Write(&b, le.LittleEndian, v)
	}
	b.Write(code)
	return b.Bytes()
}

// TestNetAllowRelayKillsOtherArchitectures: an i386 binary and an x32 syscall are both
// killed (SIGSYS, exit 159) inside the relay's wall.
func TestNetAllowRelayKillsOtherArchitectures(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	if relayNotRun(t, job, "TestNetAllowRelayKillsOtherArchitectures") {
		return
	}
	if out, _ := exec.Command("uname", "-m").Output(); strings.TrimSpace(string(out)) != "x86_64" {
		t.Logf("NOT RUN: TestNetAllowRelayKillsOtherArchitectures: i386 and x32 are x86_64's; this is %s", strings.TrimSpace(string(out)))
		return
	}
	srv := echoServer(t, "tcp4", "127.0.0.1:0")
	elf := filepath.Join(job, "i386-exit")
	require.NoError(t, os.WriteFile(elf, i386Exit(), 0o700))
	code, _, stderr := relayRun(t, job, srv.addr, elf)
	if code == 125 && strings.Contains(stderr, "exec format error") {
		t.Log("NOT RUN: TestNetAllowRelayKillsOtherArchitectures, the i386 step: this kernel runs no i386 binary at all")
	} else {
		assert.Equal(t, 159, code, "the i386 binary's first syscall is killed: "+stderr)
		assert.Contains(t, stderr, "killed by signal 31")
	}
	code, _, stderr = relayRun(t, job, srv.addr, "/usr/bin/python3", "-c", "import ctypes; ctypes.CDLL(None).syscall(0x40000000 | 39); print('survived')")
	assert.Equal(t, 159, code, "an x32 syscall is killed: "+stderr)
	assert.Contains(t, stderr, "killed by signal 31")
}

// procStat is a process's descriptor count and resident set, in KiB.
func procStat(pid int) (fds, rssKiB int) {
	if ents, err := os.ReadDir("/proc/" + strconv.Itoa(pid) + "/fd"); err == nil {
		fds = len(ents)
	}
	b, _ := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/status")
	for _, l := range strings.Split(string(b), "\n") {
		if f := strings.Fields(l); len(f) >= 2 && f[0] == "VmRSS:" {
			rssKiB, _ = strconv.Atoi(f[1])
		}
	}
	return
}

// TestNetAllowRelayStaysBounded: a walled loop of 10,000 connects, then 300 connections
// held open at once, against the relay. The parent's descriptors stay under the cap
// (relayMaxConns, two each) and its resident set stays flat; the samples are logged.
func TestNetAllowRelayStaysBounded(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	if relayNotRun(t, job, "TestNetAllowRelayStaysBounded") {
		return
	}
	srv := echoServer(t, "tcp4", "127.0.0.1:0")
	script := `
import socket, sys, time
host, port = sys.argv[1].rsplit(":", 1); port = int(port)
import errno
start, failed, why = time.time(), 0, {}
for i in range(10000):
    if time.time() - start > 60:
        print("loop stopped at", i, "after 60 s;", failed, "connects failed", flush=True); break
    s = socket.socket(); s.settimeout(3)  # one SYN retransmit (1 s): a loopback tuple still in TIME_WAIT can drop the first
    t0 = time.time()
    try: s.connect((host, port))
    except OSError as x:
        failed += 1
        k = (errno.errorcode.get(x.errno, type(x).__name__) if x.errno else type(x).__name__)
        why[k] = why.get(k, 0) + 1
        if failed <= 3: print("connect", i, "failed after %.3f s:" % (time.time() - t0), k, flush=True)
    s.close()
else:
    print("loop done;", failed, "connects failed", why, flush=True)
held = []
for i in range(300):
    s = socket.socket(); s.settimeout(0.05)
    try: s.connect((host, port))
    except OSError: pass
    held.append(s)
time.sleep(1)
print("held", len(held), flush=True)
`
	cmd := exec.Command(bin(t), "--read", filepath.Dir(bin(t)), "--write", job, "--net-deny", "--net-allow", srv.addr, "--", "/usr/bin/python3", "-c", script, srv.addr)
	cmd.Env, cmd.Dir = []string{"PATH=/usr/bin:/bin", "HOME=" + job, "TMPDIR=" + job}, job
	cmd.SysProcAttr = testProcAttr()
	var out, errb bytes.Buffer
	cmd.Stdout, cmd.Stderr = &out, &errb
	require.NoError(t, cmd.Start())
	deadline := time.After(90 * time.Second) // the loop stops itself at 60 s: past this the relay is stuck
	time.Sleep(50 * time.Millisecond)
	baseFds, baseRSS := procStat(cmd.Process.Pid)
	maxFds, maxRSS := baseFds, baseRSS
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	var waitErr error
	var series []string
	n := 0
sample:
	for {
		select {
		case waitErr = <-done:
			break sample
		case <-deadline:
			// A stuck relay shows where: SIGQUIT makes the Go parent print every goroutine to its stderr.
			_ = cmd.Process.Signal(syscall.SIGQUIT)
			select {
			case <-done:
			case <-time.After(5 * time.Second):
				_ = cmd.Process.Kill()
				<-done
			}
			t.Fatalf("the relay run was still going after 90 s (stdout %q); its goroutines:\n%s", out.String(), errb.String())
		case <-time.After(50 * time.Millisecond):
			f, r := procStat(cmd.Process.Pid)
			maxFds, maxRSS = max(maxFds, f), max(maxRSS, r)
			if n++; n%40 == 0 { // every 2 s: the series shows whether it grows with the connections made
				series = append(series, strconv.Itoa(f)+"/"+strconv.Itoa(r))
			}
		}
	}
	t.Logf("relay parent every 2 s, fds/RSS KiB: %s", strings.Join(series, " "))
	require.NoError(t, waitErr, errb.String())
	assert.Contains(t, out.String(), "loop done; 0 connects failed", "every relayed connect succeeded, within 60 s: "+errb.String())
	assert.Contains(t, out.String(), "held 300")
	t.Logf("relay parent: fds %d at start, %d at most; RSS %d KiB at start, %d KiB at most", baseFds, maxFds, baseRSS, maxRSS)
	assert.LessOrEqual(t, maxFds, 2*relayMaxConns+32, "descriptors stay under the cap: two per connection, and the process's own")
	assert.Less(t, maxRSS-baseRSS, 48*1024, "the resident set grows by less than 48 MiB, bounded by the cap, not the connections made")
}

// TestNetAllowRelayAsRoot: run as root, the command still has every capability set empty,
// its bounding set too.
func TestNetAllowRelayAsRoot(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	if relayNotRun(t, job, "TestNetAllowRelayAsRoot") {
		return
	}
	if os.Geteuid() != 0 {
		t.Log("NOT RUN: TestNetAllowRelayAsRoot: this test runs as uid " + strconv.Itoa(os.Geteuid()) + ", not root")
		return
	}
	srv := echoServer(t, "tcp4", "127.0.0.1:0")
	code, out, stderr := relayRun(t, job, srv.addr, "/bin/sh", "-c", "grep -E '^Cap(Inh|Prm|Eff|Bnd|Amb):' /proc/self/status")
	require.Equal(t, 0, code, stderr)
	for _, l := range strings.Split(strings.TrimSpace(out), "\n") {
		assert.True(t, strings.HasSuffix(l, "0000000000000000"), "no capability as root: "+l)
	}
}
