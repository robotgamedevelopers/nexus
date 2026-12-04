//go:build functional

package main

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func dialHow(how, addr string) error {
	if how != "tcp" {
		return os.ErrInvalid
	}
	return dialTCP(addr)
}

// TestFunctionalNoSSHClientsAndKeysOnMacOS (n2-ai-no-ssh): under --no-ssh the system's ssh neither runs nor reads (so
// it cannot be copied out and run under another name), and a key file named ID_* in a granted directory is not read;
// without the flag the same commands run (the control). A file with a dot after ID_ is no key, and is read.
func TestFunctionalNoSSHClientsAndKeysOnMacOS(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	require.NoError(t, os.WriteFile(filepath.Join(job, "ID_TEST"), []byte("PRIVATE KEY"), 0o600))
	// Seatbelt matches the regex without regard to case (APFS's names), so id_ed25519 is denied too; a name with a dot
	// after ID_ is not a key (id_map.go, id_rsa.pub) and is read and written as before.
	require.NoError(t, os.WriteFile(filepath.Join(job, "id_map.go"), []byte("package ids"), 0o600))
	_, out, stderr := sandbox(t, job, "--write", job, "--no-ssh", "--", "/bin/sh", "-c", "cat id_map.go && echo x >> id_map.go && echo ok")
	assert.Contains(t, out, "package ids", stderr)
	assert.Contains(t, out, "ok", stderr)
	for _, c := range []struct{ name, script, out string }{
		{"run ssh", "/usr/bin/ssh -V 2>&1", "OpenSSH"},
		{"run scp", "/usr/bin/scp 2>&1; true", "usage: scp"},
		{"copy ssh out", "cat /usr/bin/ssh > copy && echo copied", "copied"},
		{"read an ID_ key", "cat ID_TEST", "PRIVATE KEY"},
	} {
		code, out, stderr := sandbox(t, job, "--write", job, "--", "/bin/sh", "-c", c.script)
		assert.Equal(t, 0, code, "%s without --no-ssh: %s", c.name, stderr)
		assert.Contains(t, out, c.out, "%s without --no-ssh", c.name)
		_, out, stderr = sandbox(t, job, "--write", job, "--no-ssh", "--", "/bin/sh", "-c", c.script)
		assert.NotContains(t, out, c.out, "%s under --no-ssh: %s", c.name, stderr)
		assert.Contains(t, stderr+out, "Operation not permitted", "%s: the wall denied it", c.name)
	}
}
