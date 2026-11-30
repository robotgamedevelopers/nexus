//go:build functional

package main

import (
	"bytes"
	"net"
	"os"
	"os/exec"
	"path/filepath"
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
