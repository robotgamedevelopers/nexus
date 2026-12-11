//go:build functional

package main

import (
	"context"
	"errors"
	"net"
	"os"
	"os/exec"
	"os/user"
	"path/filepath"
	"slices"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// TestFunctionalPlantedSandboxExecIsIgnored puts a fake sandbox-exec first on PATH. It
// is straight-line (it records that it ran and exits 0, applying no wall), so it can never
// spin. The wall must still be the real /usr/bin/sandbox-exec: check names it, the
// write outside the grant is refused, and the fake never ran. Each child runs in its
// own process group under a deadline, and the group is killed when the test ends, so
// nothing it starts outlives it.
func TestFunctionalPlantedSandboxExecIsIgnored(t *testing.T) {
	t.Parallel()
	job, out := scratch(t)
	fake := filepath.Join(filepath.Dir(job), "fake")
	ran := filepath.Join(fake, "ran")
	require.NoError(t, os.Mkdir(fake, 0o700))
	require.NoError(t, os.WriteFile(filepath.Join(fake, "sandbox-exec"), []byte("#!/bin/sh\n: > "+ran+"\n"), 0o700))
	run := func(args ...string) (string, error) {
		ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
		defer cancel()
		cmd := exec.CommandContext(ctx, bin(t), args...)
		cmd.Env, cmd.Dir = []string{"PATH=" + fake + ":/usr/bin:/bin", "HOME=" + job}, job
		cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
		killGroup := func() error { return syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL) }
		cmd.Cancel, cmd.WaitDelay = killGroup, time.Second
		t.Cleanup(func() {
			if cmd.Process != nil {
				_ = killGroup() // ignored: the group is normally gone already
			}
		})
		b, err := cmd.CombinedOutput()
		return string(b), err
	}
	got, err := run("check")
	require.NoError(t, err, got)
	assert.Contains(t, got, "(/usr/bin/sandbox-exec)")
	got, err = run("--write", job, "--", "/bin/sh", "-c", "echo hi > "+filepath.Join(out, "bad"))
	var ee *exec.ExitError
	require.ErrorAs(t, err, &ee, "the walled write must fail: "+got)
	assert.NotContains(t, got, "SANDBOX REFUSED", "the wall ran and denied the write; it did not refuse to start")
	assert.NotContains(t, got, "run: nova-sandbox -h", "the invocation was not malformed")
	assert.NoFileExists(t, filepath.Join(out, "bad"), "the real profile refused the write: "+got)
	assert.NoFileExists(t, ran, "the planted sandbox-exec ran: "+got)
}

// TestFunctionalWalksStopAtTheAllowList walks the machine from inside the wall the way an AI's command did on
// 2026-11-30 (find / -name tla2tools.jar put up macOS's "access your Apple Music" prompt): find from /, from the real
// home directory, from the data volume's firmlink and from ../../.. above the job, and mdfind. The wall is an
// allow-list (darwinRoots, models/ProcessWall.tla): every directory outside it is denied by the sandbox itself, at
// /Users, /Volumes, /Library and /System, so the walk never learns a private folder's name and macOS's privacy check
// is never asked. Asserted: every path listed is on the allow-list; each top-level root outside it fails with the
// sandbox's own denial; and the unified log holds no sandbox approval request (the step before a TCC prompt) and no
// prompt since the test began, from the walks' own processes.
func TestFunctionalWalksStopAtTheAllowList(t *testing.T) {
	job, _ := scratch(t)
	u, err := user.Current()
	require.NoError(t, err)
	start := time.Now().Add(-time.Second).Format("2006-01-02 15:04:05")
	allowed := func(p string) bool {
		if p == "/" || underAny(p, darwinRoots) || underAny(p, []string{job}) {
			return true
		}
		return false
	}
	walks := []struct {
		name string
		argv []string
		deny []string // each must be denied by the sandbox
	}{
		{"find /", []string{"/usr/bin/find", "/", "-maxdepth", "3", "-name", "tla2tools.jar"}, []string{"/Users", "/Volumes", "/Library", "/System", "/private"}},
		{"find ~", []string{"/usr/bin/find", u.HomeDir, "-maxdepth", "2"}, []string{u.HomeDir}},
		{"find the firmlink", []string{"/usr/bin/find", "/System/Volumes/Data", "-maxdepth", "3"}, []string{"/System/Volumes/Data"}},
		{"find ../../..", []string{"/usr/bin/find", "../../..", "-maxdepth", "2"}, nil},
		{"ls -R ~", []string{"/bin/ls", "-R", u.HomeDir}, []string{u.HomeDir}},
		{"mdfind", []string{"/usr/bin/mdfind", "-name", "tla2tools.jar"}, nil},
	}
	for _, w := range walks {
		_, out, errText := sandbox(t, job, append([]string{"--write", job, "--"}, w.argv...)...)
		for _, line := range strings.Split(strings.TrimSpace(out), "\n") {
			// find names its own start first, read or not (stat is allowed on a granted path's ancestors).
			if line == "" || strings.HasPrefix(line, "WALL ") || slices.Contains(w.argv, line) {
				continue
			}
			p := line
			if !filepath.IsAbs(p) {
				p = filepath.Clean(filepath.Join(job, p))
			}
			assert.True(t, allowed(strings.TrimSuffix(p, ":")), "%s listed %s, outside the allow-list", w.name, line)
		}
		for _, d := range w.deny {
			assert.Contains(t, errText, d+": Operation not permitted", "%s: the sandbox denies %s itself", w.name, d)
		}
	}
	logged, err := exec.Command("/usr/bin/log", "show", "--start", start, "--style", "compact", "--predicate",
		`sender == "Sandbox" AND eventMessage CONTAINS "approval request"`).CombinedOutput()
	require.NoError(t, err, string(logged))
	for _, line := range strings.Split(string(logged), "\n") {
		// Only the walks' own processes: another app's request on the machine is not this test's.
		assert.False(t, strings.Contains(line, "request from find ") || strings.Contains(line, "request from ls ") || strings.Contains(line, "request from mdfind "),
			"macOS's privacy check was asked: %s", line)
	}
}

// TestFunctionalNoRoot: a walled shell cannot run sudo or any other program that changes privilege. The login's sudo
// may need no password, so the wall is the only barrier (owner, 2026-12-11). Each is exec'd with a flag none of them
// knows, so if the wall ever let one run it would print its usage and change nothing; the shell must report the
// exec refused by the sandbox (Operation not permitted, 126), never the program's own answer.
func TestFunctionalNoRoot(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	code, out, errText := sandbox(t, job, "--write", job, "--", "/bin/sh", "-c", "/usr/bin/sudo -n true; echo rc=$?")
	require.Equal(t, 0, code, errText)
	assert.Contains(t, errText, "/usr/bin/sudo: Operation not permitted", "the sandbox refused the exec")
	assert.Contains(t, out, "rc=126")
	for _, p := range privilegedPrograms {
		if _, err := os.Stat(p); err != nil {
			continue
		}
		code, out, errText = sandbox(t, job, "--read", "/usr", "--write", job, "--", "/bin/sh", "-c", p+" --nexus-wall-test-unknown-flag </dev/null; echo rc=$?")
		require.Equal(t, 0, code, errText)
		assert.Contains(t, errText, p+": Operation not permitted", "%s: the sandbox refused the exec", p)
		assert.Contains(t, out, "rc=126", p)
	}
}

// TestFunctionalNoLocalAddresses: from inside the wall nothing on this machine is reached, on an open network: not
// loopback (a listener on 127.0.0.1 and on ::1 sees no connect, and no datagram arrives), and not any other address of
// its interfaces (the LAN, the tailnet), where the connect is refused by the wall itself (operation not permitted)
// while outside it the same connect reaches the machine (connection refused: nothing listens on port 1). Listeners
// are on loopback only, so no firewall prompt is ever asked. --net-allow reopens the one port it names.
func TestFunctionalNoLocalAddresses(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	self := bin(t)
	dial := func(kind, addr string, extra ...string) (int, string) {
		code, _, errText := sandbox(t, job, append(append([]string{"--read", filepath.Dir(self), "--write", job}, extra...), "--", self, clientVerb, kind, addr)...)
		return code, errText
	}
	for _, network := range []string{"tcp4", "tcp6"} {
		host := map[string]string{"tcp4": "127.0.0.1:0", "tcp6": "[::1]:0"}[network]
		l, err := net.Listen(network, host)
		if err != nil {
			t.Logf("no %s loopback here: %v", network, err)
			continue
		}
		t.Cleanup(func() { _ = l.Close() })
		accepted := make(chan struct{}, 4)
		go acceptClose(l, accepted)
		code, errText := dial("dial", l.Addr().String())
		assert.Equal(t, 1, code, errText)
		assert.Contains(t, errText, "operation not permitted", "%s: the wall refused the connect", l.Addr())
		select {
		case <-accepted:
			t.Errorf("a connect from inside the wall reached %s", l.Addr())
		case <-time.After(300 * time.Millisecond):
		}
		code, errText = dial("dial", l.Addr().String(), "--net-allow", l.Addr().String())
		assert.Equal(t, 0, code, "--net-allow reopens %s: %s", l.Addr(), errText)
	}
	u, err := net.ListenPacket("udp", "127.0.0.1:0")
	require.NoError(t, err)
	t.Cleanup(func() { _ = u.Close() })
	code, errText := dial("udp", u.LocalAddr().String())
	assert.Equal(t, 1, code, "a datagram to loopback is refused: "+errText)
	_ = u.SetReadDeadline(time.Now().Add(300 * time.Millisecond))
	_, _, err = u.ReadFrom(make([]byte, 64))
	assert.Error(t, err, "no datagram arrived")

	addrs, err := net.InterfaceAddrs()
	require.NoError(t, err)
	tried := 0
	for _, a := range addrs {
		ipn, ok := a.(*net.IPNet)
		if !ok || ipn.IP.IsLoopback() || (ipn.IP.To4() == nil && ipn.IP.IsLinkLocalUnicast()) {
			continue // loopback is above; an IPv6 link-local address needs its zone
		}
		addr := net.JoinHostPort(ipn.IP.String(), "1")
		// The control, outside the wall: the machine itself answers that nothing listens. Anything else (a listener
		// there, a timeout) cannot tell the wall's refusal apart, and the address is not tried.
		if c, err := net.DialTimeout("tcp", addr, 3*time.Second); err == nil {
			_ = c.Close()
			continue
		} else if !errors.Is(err, syscall.ECONNREFUSED) {
			continue
		}
		tried++
		code, errText := dial("dial", addr)
		assert.Equal(t, 1, code, errText)
		assert.Contains(t, errText, "operation not permitted", "%s, this machine's own address: the wall refused the connect", addr)
	}
	t.Logf("%d non-loopback addresses of this machine tried", tried)
}
