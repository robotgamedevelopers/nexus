package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"github.com/stretchr/testify/require"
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
