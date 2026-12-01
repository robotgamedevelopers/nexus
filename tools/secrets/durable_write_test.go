package secrets

import (
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// recordSyncs makes syncFile note each path it syncs, for the length of a test that runs on its own (not parallel).
func recordSyncs(t *testing.T) *[]string {
	var synced []string
	was := syncFile
	syncFile = func(f *os.File) error {
		synced = append(synced, f.Name())
		return was(f)
	}
	t.Cleanup(func() { syncFile = was })
	return &synced
}

func TestWriteFileSyncsAFileOfItsOwnThenItsDirectory(t *testing.T) {
	synced := recordSyncs(t)
	dir := t.TempDir()
	path := filepath.Join(dir, "ada.yaml")
	// What the old fixed temporary name was, held by something else: a write never depends on that name being free.
	squat := filepath.Join(dir, ".ada.yaml.tmp")
	require.NoError(t, os.MkdirAll(filepath.Join(squat, "held"), 0o700))

	require.NoError(t, writeFile(path, []byte("sealed\n"), 0o600))
	b, err := os.ReadFile(path)
	require.NoError(t, err)
	assert.Equal(t, "sealed\n", string(b))
	info, err := os.Stat(path)
	require.NoError(t, err)
	assert.Equal(t, os.FileMode(0o600), info.Mode().Perm())
	require.Len(t, *synced, 2, "the new file's bytes, then the directory the rename changed")
	assert.True(t, strings.HasPrefix(filepath.Base((*synced)[0]), ".ada.yaml.") && filepath.Dir((*synced)[0]) == dir, (*synced)[0])
	assert.Equal(t, dir, (*synced)[1])
	left, err := os.ReadDir(dir)
	require.NoError(t, err)
	assert.Len(t, left, 2, "the file and what was already there; no temporary file left behind")

	require.NoError(t, writeFile(path, []byte("public\n"), 0o644))
	info, err = os.Stat(path)
	require.NoError(t, err)
	assert.Equal(t, os.FileMode(0o644), info.Mode().Perm(), "the mode asked for, on a replace too")
}

func TestBootstrapSyncsTheKeysItMakes(t *testing.T) {
	synced := recordSyncs(t)
	h, dir := fresh(t)
	require.Equal(t, 0, h.main("set", "TAILSCALE_API_KEY", "--sops", "sops"), h.stderr.String())
	for _, p := range []string{filepath.Join(dir, "recovery.key"), h.key, filepath.Dir(h.key)} {
		assert.Contains(t, *synced, p, "a crash after the backup line never leaves %s empty", p)
	}
}
