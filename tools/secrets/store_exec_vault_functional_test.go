//go:build functional

package main

import (
	"bytes"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// TestExecReadsARealVault makes a vault the way /secrets set does (popup set: real sops, age-keygen and git, an owner
// seat and recovery key made in the slot) and reads it back with readVault, the reader nexus_secrets exec uses for a
// name the store lacks. lockedSlot runs the server build's own nexus-sops and nexus-age-keygen beside the helper: here,
// links beside this test binary. The value is a fake.
func TestExecReadsARealVault(t *testing.T) {
	sops, err := exec.LookPath("sops")
	if err != nil {
		t.Skip("sops not on PATH")
	}
	ageKeygen, err := exec.LookPath("age-keygen")
	if err != nil {
		t.Skip("age-keygen not on PATH")
	}
	self, err := os.Executable()
	require.NoError(t, err)
	self, err = filepath.EvalSymlinks(self)
	require.NoError(t, err)
	for name, target := range map[string]string{"nexus-sops": sops, "nexus-age-keygen": ageKeygen} {
		link := filepath.Join(filepath.Dir(self), name)
		_ = os.Remove(link) // ignored: absent on a first run
		require.NoError(t, os.Symlink(target, link))
	}
	root := t.TempDir()
	require.NoError(t, os.Chmod(root, 0o700))
	var out bytes.Buffer
	require.NoError(t, popup([]string{root, "rowan", "work", "set", "ROBOT_USER"}, strings.NewReader(fakeVaultUser+"\n"), &out))

	got, err := readVault(root, "rowan", "work", []string{"ROBOT_USER", "NOT_THERE"})
	require.NoError(t, err)
	assert.Equal(t, map[string]string{"ROBOT_USER": fakeVaultUser}, got)

	got, err = readVault(root, "stella", "work", []string{"ROBOT_USER"})
	require.NoError(t, err)
	assert.Empty(t, got, "another AI's slot is its own: never made, it holds nothing")

	// The value is sealed on disk: no file of the slot holds it in clear.
	require.NoError(t, filepath.Walk(filepath.Join(root, "vault"), func(p string, info os.FileInfo, err error) error {
		if err != nil || info.IsDir() {
			return err
		}
		data, err := os.ReadFile(p)
		if err == nil {
			assert.NotContains(t, string(data), fakeVaultUser, p)
		}
		return err
	}))
}
