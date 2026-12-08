package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"github.com/stretchr/testify/require"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
)

func noteCall(store string, args map[string]any) (string, error) {
	raw, _ := json.Marshal(args)
	var out bytes.Buffer
	err := handleNote(store, bytes.NewReader(raw), &out)
	return out.String(), err
}

func TestSessionNotes(t *testing.T) {
	root := t.TempDir()
	a, b := filepath.Join(root, "1"), filepath.Join(root, "2")
	put := map[string]any{"action": "append", "entry": "checkpoint", "text": "  lanterns\nη\t\n"}
	get := map[string]any{"action": "receipt", "entry": "checkpoint"}
	for _, expected := range []string{"Saved checkpoint", "Already saved checkpoint"} {
		out, err := noteCall(a, put)
		require.NoError(t, err)
		require.Equal(t, expected, out)
	}
	out, err := noteCall(a, get)
	require.NoError(t, err)
	require.Equal(t, put["text"], out)
	_, err = noteCall(b, get)
	require.Error(t, err)
	put["text"] = "elsewhere"
	_, err = noteCall(a, put)
	require.Error(t, err)
	_, err = noteCall(b, put)
	require.NoError(t, err)
	for _, store := range []string{a, b} {
		out, err = noteCall(store, map[string]any{"action": "search", "query": "lanterns"})
		require.NoError(t, err)
		require.Equal(t, store == a, strings.Contains(out, "checkpoint"))
	}
	for _, args := range []map[string]any{{"action": "receipt", "entry": "../2"}, {"action": "index", "store": b}, {"action": "search", "query": "x", "limit": 0}} {
		_, err = noteCall(a, args)
		require.Error(t, err)
	}
}

func TestConcurrentNotes(t *testing.T) {
	store := t.TempDir()
	var wg sync.WaitGroup
	errs := make(chan error, 12)
	for i := 0; i < 12; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			_, err := noteCall(store, map[string]any{"action": "append", "entry": fmt.Sprint(i), "text": "content"})
			errs <- err
		}(i)
	}
	wg.Wait()
	close(errs)
	for err := range errs {
		require.NoError(t, err)
	}
	out, err := noteCall(store, map[string]any{"action": "index"})
	require.NoError(t, err)
	require.Len(t, strings.Fields(out), 12)
}

func TestInspectionCorpus(t *testing.T) {
	root := t.TempDir()
	docs := map[string]string{"nested/lantern.md": "# Workshop\n\nAmber lantern lights the workshop bench.\n"}
	for _, action := range []string{"stats", "verify", "document-search", "version", "open", "self-talk"} {
		out, err := noteCall(root, map[string]any{"action": action, "files": docs, "query": "amber lantern workshop", "text": "Amber lantern lights the workshop bench."})
		require.NoError(t, err, action)
		if action == "document-search" {
			require.Contains(t, out, "lantern.md")
		}
	}
	for _, name := range []string{"../outside.md", "/absolute.md", "notes.txt"} {
		_, err := noteCall(root, map[string]any{"action": "stats", "files": map[string]string{name: "Hello world"}})
		require.Error(t, err)
	}
	_, err := noteCall(root, map[string]any{"action": "verify", "files": map[string]string{"a.md": "# Note\n\n[[missing]]\n"}})
	require.Error(t, err)
}

// The supplied documents are built under the server's own state, beside the session store, never in the shared
// temporary directory, and nothing of them is left after the call.
func TestSuppliedCorpusIsBuiltBesideTheStore(t *testing.T) {
	tmp := t.TempDir()
	require.NoError(t, os.Chmod(tmp, 0o500))
	defer os.Chmod(tmp, 0o700)
	t.Setenv("TMPDIR", tmp)
	state := t.TempDir()
	store := filepath.Join(state, "7")
	docs := map[string]string{"nested/lantern.md": "# Workshop\n\nAmber lantern lights the workshop bench.\n"}
	for _, action := range []string{"stats", "verify", "check", "document-search"} {
		out, err := noteCall(store, map[string]any{"action": action, "files": docs, "query": "amber lantern", "text": "Amber lantern lights the workshop bench."})
		require.NoError(t, err, action)
		if action == "document-search" {
			require.Contains(t, out, "lantern.md")
		}
	}
	left, err := os.ReadDir(state)
	require.NoError(t, err)
	require.Len(t, left, 1, "only the store is left in the server's state")
	require.Equal(t, "7", left[0].Name())
	// The store's own notes never take in the supplied documents.
	out, err := noteCall(store, map[string]any{"action": "document-search", "query": "amber lantern"})
	require.True(t, err != nil || !strings.Contains(out, "lantern.md"), out)
}

// A document is written only as a new regular file in a directory the call made: a link already in the tree, to a
// directory or a file, is never written through.
func TestCorpusNeverWritesThroughALink(t *testing.T) {
	root, outside := t.TempDir(), t.TempDir()
	require.NoError(t, os.Symlink(outside, filepath.Join(root, "sub")))
	require.NoError(t, os.Symlink(filepath.Join(outside, "x.md"), filepath.Join(root, "x.md")))
	for _, name := range []string{"sub/a.md", "sub/deeper/a.md", "x.md"} {
		require.Error(t, writeCorpus(root, map[string]string{name: "planted"}), name)
	}
	entries, err := os.ReadDir(outside)
	require.NoError(t, err)
	require.Empty(t, entries)
	// Nested names in a fresh tree still work.
	fresh := t.TempDir()
	require.NoError(t, writeCorpus(fresh, map[string]string{"a/b/c.md": "# C\n", "a/d.md": "# D\n", "e.md": "# E\n"}))
	data, err := os.ReadFile(filepath.Join(fresh, "a", "b", "c.md"))
	require.NoError(t, err)
	require.Equal(t, "# C\n", string(data))
}

// A refused call names what nexus_cairn takes (Emma, 2026-12-02: action "list" got "unknown note action", and an args
// field "invalid note arguments", neither saying what would work).
func TestNoteRefusalsNameWhatTheToolTakes(t *testing.T) {
	store := filepath.Join(t.TempDir(), "1")
	_, err := noteCall(store, map[string]any{"action": "list"})
	require.ErrorContains(t, err, `unknown note action "list"`)
	require.ErrorContains(t, err, "index (recent IDs)")
	_, err = noteCall(store, map[string]any{"action": "receipt", "entry": "x", "args": []string{"--text"}})
	require.ErrorContains(t, err, `"args"`)
	require.ErrorContains(t, err, "nexus_cairn takes action, entry, text")
}

// Concurrent creators of one name all get the file, and none is told it is missing: on macOS openat(O_CREATE) on a
// directory descriptor alone fails some of them with ENOENT (openOrCreate in store.go). Many fresh directories make the
// race likely in one run; a planted plain root.OpenFile is red here on that platform.
func TestOpenFileCreateRace(t *testing.T) {
	for round := 0; round < 100; round++ {
		h, err := openRootStore(t.TempDir(), false, false)
		require.NoError(t, err)
		var wg sync.WaitGroup
		errs := make(chan error, 12)
		for i := 0; i < 12; i++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				f, err := h.openFile(".nexus.lock", os.O_CREATE|os.O_RDWR, 0600)
				if err == nil {
					err = f.Close()
				}
				errs <- err
			}()
		}
		wg.Wait()
		close(errs)
		for err := range errs {
			require.NoError(t, err)
		}
		h.close()
	}
}

// The reason for a refused lock reaches the caller as the operating system's words, without any path.
func TestLockRefusalNamesCause(t *testing.T) {
	dir := t.TempDir()
	require.NoError(t, os.Mkdir(filepath.Join(dir, ".nexus.lock"), 0700))
	h, err := openRootStore(dir, false, false)
	require.NoError(t, err)
	defer h.close()
	_, err = lockStoreRoot(h, false)
	require.EqualError(t, err, "cannot open session lock: is a directory")
	require.NotContains(t, err.Error(), dir)
}
