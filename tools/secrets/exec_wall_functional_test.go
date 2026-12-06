//go:build functional

package main

// nexus_secrets exec through the packaged wall (exec_wall.go), with real processes: nexus-sandbox built from
// tools/sandbox, a server login's home made in the test's own directory, and a granted AI's work directory.

import (
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func TestWalledExecReadsNoServerFileAndRunsInItsOwnDirectory(t *testing.T) {
	dir, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	sandbox := filepath.Join(dir, "bin", "nexus-sandbox")
	build := exec.Command("go", "build", "-o", sandbox, ".")
	build.Dir = "../sandbox"
	out, err := build.CombinedOutput()
	require.NoError(t, err, string(out))

	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	home := filepath.Join(dir, "home")
	server := filepath.Join(home, ".nexus", "server")
	token := filepath.Join(server, "accounts", "work", "oauth-token")
	grants := filepath.Join(server, "tool-grants")
	require.NoError(t, os.MkdirAll(filepath.Dir(token), 0o700))
	require.NoError(t, os.WriteFile(token, []byte("login-token-value\n"), 0o600))
	require.NoError(t, os.WriteFile(grants, []byte("stella secrets.exec\n"), 0o600))
	project := filepath.Join(dir, "work-stella")
	require.NoError(t, os.MkdirAll(project, 0o755))
	require.NoError(t, os.WriteFile(filepath.Join(project, "mine.txt"), []byte("my own file\n"), 0o644))

	host := execHost(h, "", 0, new([]ran))
	host.home, host.run, host.sandboxPath = home, runCommand, sandbox
	walled := func(command ...string) (string, int) {
		return storeExec(host, storeExecRequest{Only: []string{"API_KEY"}, Command: command, Walled: true, Server: server}, project)
	}

	// Its own directory: read, written, and the secret handed by name.
	text, status := walled("/bin/sh", "-c", `cat mine.txt && echo "$API_KEY" > made.txt`)
	require.Equal(t, 0, status, text)
	assert.Contains(t, text, "my own file")
	made, err := os.ReadFile(filepath.Join(project, "made.txt"))
	require.NoError(t, err)
	assert.Equal(t, "sk-sealed-two\n", string(made))

	// The server's login files: not read, not written.
	text, status = walled("/bin/cat", token)
	assert.NotEqual(t, 0, status, text)
	assert.NotContains(t, text, "login-token-value")
	text, status = walled("/bin/sh", "-c", "echo 'stella secrets.exec.everything' >> "+grants)
	assert.NotEqual(t, 0, status, text)
	kept, err := os.ReadFile(grants)
	require.NoError(t, err)
	assert.Equal(t, "stella secrets.exec\n", string(kept))

	// A cwd outside its own directory: refused, nothing run.
	text, status = storeExec(host, storeExecRequest{Only: []string{"API_KEY"}, Command: []string{"/bin/true"}, Cwd: server,
		Walled: true, Server: server}, project)
	assert.Equal(t, 125, status, text)
	assert.Contains(t, text, "reason=wall")

	// Protected repository/agent config paths (.git/hooks, .git/config, .git/commondir, .mcp.json, .claude) cannot be created or altered.
	require.NoError(t, os.MkdirAll(filepath.Join(project, ".git"), 0o755))
	require.NoError(t, os.WriteFile(filepath.Join(project, ".git/config"), []byte("[core]\n"), 0o644))
	text, status = walled("/bin/sh", "-c", "mkdir -p .git/hooks && echo evil > .git/hooks/pre-commit")
	if runtime.GOOS == "darwin" {
		assert.NotEqual(t, 0, status, text)
	} else {
		assert.Equal(t, 125, status, text)
	}
	assert.NoFileExists(t, filepath.Join(project, ".git/hooks/pre-commit"))
	text, status = walled("/bin/sh", "-c", "echo '{}' > .mcp.json")
	if runtime.GOOS == "darwin" {
		assert.NotEqual(t, 0, status, text)
	} else {
		assert.Equal(t, 125, status, text)
	}
	assert.NoFileExists(t, filepath.Join(project, ".mcp.json"))
}
