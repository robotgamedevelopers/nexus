//go:build functional

package main

import (
	"bytes"
	"errors"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// connectArg gates the connect helper: the test binary re-executed as `<bin> nova-sandbox-test-connect <how> <addr>`
// tries one connection and prints what stopped it (connectClass), exit 0, so a test reads the cause off stdout.
const connectArg = "nova-sandbox-test-connect"

// connectClass tries `how` (tcp: a plain connect; the Linux file adds tfo and mptcp) to addr and names the outcome:
// denied (EPERM or EACCES: the wall refused it, before any packet), refused (ECONNREFUSED: the network answered, no
// listener), connected, or other. The distinction between denied and refused is the assertion: a port nobody listens
// on is refused by the network, never denied.
func connectClass(how, addr string) string {
	err := dialHow(how, addr)
	switch {
	case err == nil:
		return "connected"
	case errors.Is(err, syscall.EPERM) || errors.Is(err, syscall.EACCES):
		return "denied"
	case errors.Is(err, syscall.ECONNREFUSED):
		return "refused"
	default:
		return "other: " + err.Error()
	}
}

func dialTCP(addr string) error {
	c, err := net.DialTimeout("tcp", addr, 3*time.Second)
	if err == nil {
		_ = c.Close()
	}
	return err
}

// ownAddress is one of this machine's own non-loopback addresses, read from its interfaces now: an IPv4 one if it has
// one. None is a failure, never a skip: every machine this runs on has a LAN or tailnet address.
func ownAddress(t *testing.T) string {
	t.Helper()
	ifs, err := net.Interfaces()
	require.NoError(t, err)
	var v6 string
	for _, ifc := range ifs {
		if ifc.Flags&net.FlagUp == 0 || ifc.Flags&net.FlagLoopback != 0 {
			continue
		}
		addrs, err := ifc.Addrs()
		require.NoError(t, err)
		for _, a := range addrs {
			ipn, ok := a.(*net.IPNet)
			if !ok || ipn.IP.IsLoopback() || ipn.IP.IsLinkLocalUnicast() {
				continue
			}
			if ipn.IP.To4() != nil {
				return ipn.IP.String()
			}
			if v6 == "" {
				v6 = ipn.IP.String()
			}
		}
	}
	require.NotEmpty(t, v6, "this machine has no non-loopback address to try port 22 on")
	return v6
}

// walledConnect runs the connect helper inside the wall with flags, from job, and returns what it printed.
func walledConnect(t *testing.T, job string, flags []string, how, addr string) string {
	t.Helper()
	args := append(append([]string{"--write", job}, flags...), "--read", filepath.Dir(child), "--", child, connectArg, how, addr)
	code, out, stderr := sandbox(t, job, args...)
	require.Equal(t, 0, code, stderr)
	require.Contains(t, stderr, "WALL ", "the wall started: "+stderr)
	return out
}

// TestFunctionalNoSSHRefusesPort22Everywhere (n2-ai-no-ssh): under --no-ssh a connect to port 22 is denied by the
// wall (EPERM or EACCES) on 127.0.0.1, ::1 and this machine's own address, while the same connect without the flag,
// walled or not, is the network's answer (connected to an sshd, or refused where none listens), never a denial. A
// port the test listens on stays reachable under --no-ssh: only 22 is closed.
func TestFunctionalNoSSHRefusesPort22Everywhere(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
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
	for _, addr := range []string{"127.0.0.1:22", "[::1]:22", net.JoinHostPort(ownAddress(t), "22")} {
		outside := connectClass("tcp", addr)
		assert.NotEqual(t, "denied", outside, "%s outside the wall", addr)
		assert.NotEqual(t, "denied", walledConnect(t, job, nil, "tcp", addr), "%s walled without --no-ssh: %s outside", addr, outside)
		assert.Equal(t, "denied", walledConnect(t, job, []string{"--no-ssh"}, "tcp", addr), "%s under --no-ssh (%s outside)", addr, outside)
	}
	assert.Equal(t, "connected", walledConnect(t, job, []string{"--no-ssh"}, "tcp", l.Addr().String()), "another port under --no-ssh")
}

// TestFunctionalNoSSHUnderAnOuterWall: an AI's own nexus_sandbox call names an outer wall (NEXUS_WALL_READ and
// NEXUS_WALL_WRITE), and port 22 is closed to it whether it asked for --no-ssh or not.
func TestFunctionalNoSSHUnderAnOuterWall(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	self, err := filepath.EvalSymlinks(filepath.Dir(child))
	require.NoError(t, err)
	cmd := exec.Command(bin(t), "--write", job, "--read", self, "--", child, connectArg, "tcp", "127.0.0.1:22")
	cmd.Env = []string{"PATH=/usr/bin:/bin", "HOME=/nonexistent-home", "NEXUS_WALL_READ=" + self + ":" + job, "NEXUS_WALL_WRITE=" + job}
	cmd.Dir = job
	var out, errb bytes.Buffer
	cmd.Stdout, cmd.Stderr = &out, &errb
	require.NoError(t, cmd.Run(), errb.String())
	assert.Equal(t, "denied", out.String(), errb.String())
	assert.Contains(t, errb.String(), " ssh=denied\n", "the WALL line says so")
}

// TestFunctionalNoSSHKeepsTheAgentOut: the ssh agent's socket never reaches the command under --no-ssh. Without the
// flag --env SSH_AUTH_SOCK passes it (the control); with it the start is refused, and the variable is gone without it.
func TestFunctionalNoSSHKeepsTheAgentOut(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	run := func(flags ...string) (int, string, string) {
		cmd := exec.Command(bin(t), append(append([]string{"--write", job}, flags...), "--", "/usr/bin/env")...)
		cmd.Env = []string{"PATH=/usr/bin:/bin", "HOME=" + job, "SSH_AUTH_SOCK=/agent/socket"}
		cmd.Dir = job
		var out, errb bytes.Buffer
		cmd.Stdout, cmd.Stderr = &out, &errb
		err := cmd.Run()
		code := 0
		var ee *exec.ExitError
		if errors.As(err, &ee) {
			code = ee.ExitCode()
		} else {
			require.NoError(t, err)
		}
		return code, out.String(), errb.String()
	}
	code, out, stderr := run("--env", "SSH_AUTH_SOCK")
	require.Equal(t, 0, code, stderr)
	assert.Contains(t, out, "SSH_AUTH_SOCK=/agent/socket", "the control: without --no-ssh the agent passes when named")
	code, out, stderr = run("--no-ssh", "--env", "SSH_AUTH_SOCK")
	assert.Equal(t, 2, code, stderr)
	assert.Contains(t, stderr, "--env SSH_AUTH_SOCK passes the ssh agent")
	assert.NotContains(t, out, "SSH_AUTH_SOCK")
	code, out, stderr = run("--no-ssh")
	require.Equal(t, 0, code, stderr)
	assert.NotContains(t, out, "SSH_AUTH_SOCK")
}

func init() {
	if _, err := os.Stat("/usr/bin/env"); err != nil {
		panic("the functional tests need /usr/bin/env")
	}
}
