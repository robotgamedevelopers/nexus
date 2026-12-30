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

// A note of the AI's own store that is there and cannot be read is an error: the previous store's text under the same ID
// is another record's, and is not given for it.
func TestReceiptOfAnUnreadableNoteIsNotThePreviousStoresText(t *testing.T) {
	root := t.TempDir()
	previous, store := filepath.Join(root, "server-cairn", "7"), filepath.Join(root, "home", "cairns")
	receipt := func(id string) (string, error) {
		return ownCall(store, "nexus-7", previous, map[string]any{"action": "receipt", "entry": id})
	}
	_, err := noteCall(previous, map[string]any{"action": "append", "entry": "clash", "text": "nexus's text"})
	require.NoError(t, err)
	_, err = ownCall(store, "nexus-7", previous, map[string]any{"action": "append", "entry": "clash", "text": "home's text"})
	require.NoError(t, err)
	_, unknown := receipt("never")
	require.EqualError(t, unknown, "cannot read this note ID")

	require.NoError(t, os.WriteFile(filepath.Join(store, "entries", "nexus-7", "clash.json"), []byte(`{"id":"cla`), 0o600))
	out, err := receipt("clash")
	require.Error(t, err)
	require.Empty(t, out)
	require.NotEqual(t, unknown.Error(), err.Error())

	// The previous store's own damage is no "no such note" either.
	require.NoError(t, os.WriteFile(filepath.Join(previous, "entries", "notes", "torn.json"), []byte(`{`), 0o600))
	_, err = receipt("torn")
	require.Error(t, err)
	require.NotEqual(t, unknown.Error(), err.Error())
}

// A previous store that is there and cannot be opened is an error to the calls that read it, and to no other: the AI's own
// notes are kept and read as if there were none.
func TestAPreviousStoreThatCannotBeOpenedStopsOnlyWhatNeedsIt(t *testing.T) {
	root := t.TempDir()
	previous, store := filepath.Join(root, "7"), filepath.Join(root, "home", "cairns")
	require.NoError(t, os.WriteFile(previous, []byte("no directory"), 0o600))
	call := func(args map[string]any) (string, error) { return ownCall(store, "nexus-7", previous, args) }
	out, err := call(map[string]any{"action": "append", "entry": "own", "text": "mine"})
	require.NoError(t, err)
	require.Equal(t, "Saved own", out)
	out, err = call(map[string]any{"action": "receipt", "entry": "own"})
	require.NoError(t, err)
	require.Equal(t, "mine", out)
	for _, action := range []string{"open", "stats"} {
		_, err = call(map[string]any{"action": action})
		require.NoError(t, err, action)
	}
	for _, args := range []map[string]any{{"action": "receipt", "entry": "old"}, {"action": "import"}, {"action": "index"},
		{"action": "search", "query": "mine"}} {
		out, err = call(args)
		require.EqualError(t, err, "cannot read nexus's store", args["action"])
		require.Empty(t, out)
	}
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

func TestMcpCallRefusesSymlinksInStore(t *testing.T) {
	outside := t.TempDir()
	secret := filepath.Join(outside, "secret.md")
	require.NoError(t, os.WriteFile(secret, []byte("# Secret\n\nPrivate host secret token alpha.\n"), 0o600))
	secretJSON := filepath.Join(outside, "entry.json")
	require.NoError(t, os.WriteFile(secretJSON, []byte(`{"session":"nexus-1","id":"leak","stamp":"2026-12-01T00:00:00Z","source":"Nexus","publish":"never","text":"secret token alpha"}`), 0o600))
	secretLog := filepath.Join(outside, "log.jsonl")
	require.NoError(t, os.WriteFile(secretLog, []byte("untouched\n"), 0o600))

	// 1. Symlinked store root itself.
	home1 := t.TempDir()
	linkStore := filepath.Join(home1, "cairns")
	require.NoError(t, os.Symlink(outside, linkStore))
	for _, args := range []map[string]any{
		{"action": "open"},
		{"action": "append", "entry": "e1", "text": "payload"},
		{"action": "index"},
		{"action": "search", "query": "secret"},
		{"action": "stats"},
	} {
		_, err := ownCall(linkStore, "nexus-1", "", args)
		require.Error(t, err, args["action"])
	}

	// 2. Missing nested store under a symlinked parent directory inside home.
	home2 := t.TempDir()
	require.NoError(t, os.Symlink(outside, filepath.Join(home2, "sub")))
	nestedStore := filepath.Join(home2, "sub", "cairns")
	_, err := ownCall(nestedStore, "nexus-1", "", map[string]any{"action": "open"})
	require.Error(t, err)
	_, err = os.Stat(filepath.Join(outside, "cairns"))
	require.True(t, os.IsNotExist(err))

	// 3. Symlinked .md note (flat or under sessions/) inside <ai_home>/cairns.
	home3 := t.TempDir()
	store3 := filepath.Join(home3, "cairns")
	_, err = ownCall(store3, "nexus-1", "", map[string]any{"action": "append", "entry": "ok", "text": "harbor brass lantern"})
	require.NoError(t, err)
	require.NoError(t, os.Symlink(secret, filepath.Join(store3, "leak.md")))
	for _, args := range []map[string]any{
		{"action": "search", "query": "secret token alpha"},
		{"action": "document-search", "query": "secret"},
		{"action": "stats"},
		{"action": "check", "text": "Private host secret token alpha."},
		{"action": "verify"},
		{"action": "index"},
		{"action": "receipt", "entry": "x"},
	} {
		// Force receipt check on flat "leak" too.
		if args["action"] == "receipt" {
			args = map[string]any{"action": "receipt", "entry": "a1"}
			_, err = ownCall(store3, "leak", "", args)
		} else {
			_, err = ownCall(store3, "nexus-1", "", args)
		}
		require.Error(t, err, args["action"])
	}

	// 4. Symlinked entries/ entry JSON inside <ai_home>/cairns.
	home4 := t.TempDir()
	store4 := filepath.Join(home4, "cairns")
	_, err = ownCall(store4, "nexus-1", "", map[string]any{"action": "append", "entry": "ok", "text": "harbor brass lantern"})
	require.NoError(t, err)
	require.NoError(t, os.Symlink(secretJSON, filepath.Join(store4, "entries", "nexus-1", "leak.json")))
	for _, args := range []map[string]any{
		{"action": "search", "query": "secret"},
		{"action": "document-search", "query": "secret"},
		{"action": "stats"},
		{"action": "index"},
		{"action": "receipt", "entry": "leak"},
	} {
		_, err = ownCall(store4, "nexus-1", "", args)
		require.Error(t, err, args["action"])
	}

	// 5. Symlinked log.jsonl and symlinked sessions/ inside <ai_home>/cairns.
	home5 := t.TempDir()
	store5 := filepath.Join(home5, "cairns")
	require.NoError(t, os.MkdirAll(store5, 0o700))
	require.NoError(t, os.Symlink(secretLog, filepath.Join(store5, "log.jsonl")))
	require.NoError(t, os.Symlink(outside, filepath.Join(store5, "sessions")))
	for _, args := range []map[string]any{
		{"action": "open"},
		{"action": "append", "entry": "e1", "text": "payload"},
		{"action": "index"},
		{"action": "search", "query": "payload"},
	} {
		_, err = ownCall(store5, "nexus-1", "", args)
		require.Error(t, err, args["action"])
	}
	gotLog, err := os.ReadFile(secretLog)
	require.NoError(t, err)
	require.Equal(t, "untouched\n", string(gotLog))

	// 6. Own store supplied-corpus inspection uses os.TempDir(), never writing under AI home.
	home6 := t.TempDir()
	store6 := filepath.Join(home6, "cairns")
	_, err = ownCall(store6, "nexus-1", "", map[string]any{"action": "append", "entry": "ok", "text": "ok"})
	require.NoError(t, err)
	if os.Geteuid() != 0 {
		require.NoError(t, os.Chmod(home6, 0o555))
		defer os.Chmod(home6, 0o755)
		out, err := ownCall(store6, "nexus-1", "", map[string]any{
			"action": "stats",
			"files":  map[string]string{"note.md": "# N\n\nBody with words.\n"},
		})
		require.NoError(t, err)
		require.Contains(t, out, "STATS OK")
	}
}
