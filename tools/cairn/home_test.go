package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"
)

// A call as a driver makes it for an AI whose ais.json names its own Cairn store (docs/one-home.md).
func ownCall(store, session, previous string, args map[string]any) (string, error) {
	raw, _ := json.Marshal(args)
	var out bytes.Buffer
	err := handleNoteIn(store, session, previous, bytes.NewReader(raw), &out)
	return out.String(), err
}

func TestOwnStoreIsTheNovaCairnLayout(t *testing.T) {
	store := filepath.Join(t.TempDir(), "cairns")
	out, err := ownCall(store, "nexus-7", "", map[string]any{"action": "append", "entry": "wake", "text": "woke at home"})
	require.NoError(t, err)
	require.Equal(t, "Saved wake", out)
	for _, p := range []string{"sessions/nexus-7.md", "entries/nexus-7/wake.json", "log.jsonl"} {
		require.FileExists(t, filepath.Join(store, p))
	}
	// Nothing of nexus's own in the AI's repository: the lock is on the directory.
	require.NoFileExists(t, filepath.Join(store, ".nexus.lock"))
	// nova-cairn reads what nexus wrote, as the AI's own tools do outside nexus.
	var o, e bytes.Buffer
	require.Equal(t, 0, run([]string{"index", "--store", store}, strings.NewReader(""), &o, &e), e.String())
	require.Contains(t, o.String(), "wake")
	require.Contains(t, o.String(), "nexus-7")
}

func TestOwnStoreSessionsAreSeparateButSearchedTogether(t *testing.T) {
	store := filepath.Join(t.TempDir(), "cairns")
	_, err := ownCall(store, "nexus-7", "", map[string]any{"action": "append", "entry": "lantern", "text": "the lantern is in the shed"})
	require.NoError(t, err)
	// Another nexus session of the same AI: its index and receipt are its own; search finds the whole store.
	out, err := ownCall(store, "nexus-8", "", map[string]any{"action": "index"})
	require.NoError(t, err)
	require.Equal(t, "No notes yet.", out)
	_, err = ownCall(store, "nexus-8", "", map[string]any{"action": "receipt", "entry": "lantern"})
	require.Error(t, err)
	out, err = ownCall(store, "nexus-8", "", map[string]any{"action": "search", "query": "lantern shed"})
	require.NoError(t, err)
	require.Contains(t, out, "lantern")
	// A session the AI kept outside nexus with nova-cairn is searched too.
	var o, e bytes.Buffer
	require.Equal(t, 0, run([]string{"append", "--store", store, "--session", "2026-11-30", "--entry", "kite",
		"--source", "me", "--publish", "never", "--text", "the kite string is red"}, strings.NewReader(""), &o, &e), e.String())
	out, err = ownCall(store, "nexus-8", "", map[string]any{"action": "search", "query": "kite string"})
	require.NoError(t, err)
	require.Contains(t, out, "kite")
}

func TestPreviousStoreStaysReadableAndImportsOnce(t *testing.T) {
	root := t.TempDir()
	previous, store := filepath.Join(root, "server-cairn", "7"), filepath.Join(root, "home", "cairns")
	_, err := noteCall(previous, map[string]any{"action": "append", "entry": "old", "text": "kept before the move"})
	require.NoError(t, err)
	_, err = noteCall(previous, map[string]any{"action": "append", "entry": "clash", "text": "nexus's text"})
	require.NoError(t, err)
	// Readable from the new home before any import, and never written there.
	out, err := ownCall(store, "nexus-7", previous, map[string]any{"action": "receipt", "entry": "old"})
	require.NoError(t, err)
	require.Equal(t, "kept before the move", out)
	out, err = ownCall(store, "nexus-7", previous, map[string]any{"action": "index"})
	require.NoError(t, err)
	require.Contains(t, out, "old")
	out, err = ownCall(store, "nexus-7", previous, map[string]any{"action": "search", "query": "before move"})
	require.NoError(t, err)
	require.Contains(t, out, "old")
	_, err = ownCall(store, "nexus-7", previous, map[string]any{"action": "append", "entry": "clash", "text": "home's text"})
	require.NoError(t, err)
	// The copy-in is offered, never forced: only "import" copies, each note once, and a clash is left and named.
	_, err = os.Stat(filepath.Join(store, "entries", "nexus-7", "old.json"))
	require.True(t, os.IsNotExist(err))
	out, err = ownCall(store, "nexus-7", previous, map[string]any{"action": "import"})
	require.NoError(t, err)
	require.Contains(t, out, "Copied 1 notes")
	require.Contains(t, out, "clash")
	require.FileExists(t, filepath.Join(store, "entries", "nexus-7", "old.json"))
	out, err = ownCall(store, "nexus-7", previous, map[string]any{"action": "import"})
	require.NoError(t, err)
	require.Contains(t, out, "Copied 0 notes")
	require.Contains(t, out, "1 already there")
	// The previous store is unchanged.
	out, err = noteCall(previous, map[string]any{"action": "receipt", "entry": "clash"})
	require.NoError(t, err)
	require.Equal(t, "nexus's text", out)
}

func TestImportWithoutOwnStoreSaysSo(t *testing.T) {
	out, err := noteCall(filepath.Join(t.TempDir(), "1"), map[string]any{"action": "import"})
	require.NoError(t, err)
	require.Contains(t, out, "Nothing to import")
}

func TestOwnStoreRefusesBadSessionAndRelativePrevious(t *testing.T) {
	store := filepath.Join(t.TempDir(), "cairns")
	_, err := ownCall(store, "../x", "", map[string]any{"action": "index"})
	require.Error(t, err)
	_, err = ownCall(store, "nexus-1", "relative", map[string]any{"action": "index"})
	require.Error(t, err)
}

func TestMcpCallTakesSessionAndPrevious(t *testing.T) {
	root := t.TempDir()
	store := filepath.Join(root, "cairns")
	var o, e bytes.Buffer
	in := strings.NewReader(`{"action":"append","entry":"a","text":"b"}`)
	require.Equal(t, 0, run([]string{"mcp-call", store, "nexus-3", filepath.Join(root, "prev")}, in, &o, &e), e.String())
	require.FileExists(t, filepath.Join(store, "entries", "nexus-3", "a.json"))
	require.Equal(t, 2, run([]string{"mcp-call", store, "a", "b", "c"}, strings.NewReader("{}"), &o, &e))
}
