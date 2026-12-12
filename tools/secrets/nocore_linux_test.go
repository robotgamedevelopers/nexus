//go:build linux

package main

import (
	"bytes"
	"encoding/json"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"golang.org/x/sys/unix"
)

// The helper process decrypts a seat whole (mcp-call: names, exec, registry; popup: set, show): it writes no core and
// no other process of the login reads its memory (audit r1, secrets-tool). Each entry is checked in a fresh process,
// since what one sets lasts for the process.
func TestVaultHelperEntriesWriteNoCoreAndAreNotDumpable(t *testing.T) {
	if entry := os.Getenv("NOVA_SECRETS_NOCORE_ENTRY"); entry != "" {
		root := t.TempDir()
		switch entry {
		case "mcp-call":
			raw, _ := json.Marshal(map[string]any{"action": "names"})
			_ = mcpVaultOn(func() (storeExecHost, error) { return storeExecHost{}, nil },
				[]string{filepath.Join(root, "vault", "rowan", "work")}, bytes.NewReader(raw), io.Discard)
		case "popup":
			_ = popup([]string{root, "rowan", "work", "names"}, strings.NewReader(""), io.Discard)
		}
		d, err := unix.PrctlRetInt(unix.PR_GET_DUMPABLE, 0, 0, 0, 0)
		require.NoError(t, err)
		var rl unix.Rlimit
		require.NoError(t, unix.Getrlimit(unix.RLIMIT_CORE, &rl))
		assert.Equal(t, 0, d, "%s: PR_GET_DUMPABLE", entry)
		assert.Equal(t, unix.Rlimit{}, rl, "%s: RLIMIT_CORE soft and hard", entry)
		return
	}
	for _, entry := range []string{"mcp-call", "popup"} {
		cmd := exec.Command(os.Args[0], "-test.run=^TestVaultHelperEntriesWriteNoCoreAndAreNotDumpable$", "-test.count=1")
		cmd.Env = append(os.Environ(), "NOVA_SECRETS_NOCORE_ENTRY="+entry)
		out, err := cmd.CombinedOutput()
		assert.NoError(t, err, "%s:\n%s", entry, out)
	}
}
