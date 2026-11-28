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
