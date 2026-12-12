//go:build linux

package main

import (
	"os"
	"os/exec"
	"slices"
	"syscall"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"golang.org/x/sys/unix"
)

// TestRelayPrepare: the child starts in a user and network namespace of its own, its uid
// and gid mapped to themselves, with only the three in-namespace capabilities it needs,
// and is told which descriptor is its end of the relay socket. Nothing is started.
func TestRelayPrepare(t *testing.T) {
	t.Parallel()
	r, w, err := os.Pipe() // stands in for the socket's child end; prepare only places it
	require.NoError(t, err)
	t.Cleanup(func() { _, _ = r.Close(), w.Close() })
	dial := w // stands in for the --dial-fd socket
	h := &relayHook{child: r}
	cmd := exec.Command("/nonexistent")
	cmd.SysProcAttr = procAttr()
	cmd.ExtraFiles = []*os.File{dial} // --dial-fd is descriptor 3
	h.prepare(cmd)
	a := cmd.SysProcAttr
	assert.Equal(t, uintptr(syscall.CLONE_NEWUSER|syscall.CLONE_NEWNET), a.Cloneflags)
	assert.Equal(t, []syscall.SysProcIDMap{{ContainerID: os.Geteuid(), HostID: os.Geteuid(), Size: 1}}, a.UidMappings)
	assert.Equal(t, []syscall.SysProcIDMap{{ContainerID: os.Getegid(), HostID: os.Getegid(), Size: 1}}, a.GidMappings)
	assert.False(t, a.GidMappingsEnableSetgroups)
	assert.Equal(t, []uintptr{unix.CAP_NET_ADMIN, unix.CAP_NET_BIND_SERVICE, unix.CAP_SETPCAP}, a.AmbientCaps)
	assert.Equal(t, syscall.SIGKILL, a.Pdeathsig, "the waiter's death still kills the child")
	assert.Equal(t, []*os.File{dial, r}, cmd.ExtraFiles)
	assert.True(t, slices.Contains(cmd.Env, relayFdEnv+"=4"), "the relay end follows the dial socket: %v", cmd.Env)
}

func TestRelayHookOnlyForNetAllow(t *testing.T) {
	t.Parallel()
	h, rf := relayHookFor(&wall{netDeny: true})
	assert.Nil(t, h)
	assert.Nil(t, rf)
	h, rf = relayHookFor(&wall{netTCP: []uint16{443}})
	assert.Nil(t, h, "--net-tcp names any host by design, and is not relayed")
	assert.Nil(t, rf)
}
