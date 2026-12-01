package main

// An empty list from Nexus's own records says where the fleet's registry rows are, so "rows=0" never reads as "the
// fleet has none" (the 2026-12-01 dogfood: nexus_config friend list answered rows 0 while the registry held every
// friend). Runs on an in-memory store: no file, clock, process or network.

import (
	"bytes"
	"context"
	"strings"
	"testing"
	"time"
)

func listOn(t *testing.T, st *localStore, args ...string) string {
	t.Helper()
	var out, diag bytes.Buffer
	d := deps{getenv: func(string) string { return "" }, hostname: func() (string, error) { return "h", nil },
		now: func() time.Time { return time.Unix(0, 0) }, store: st}
	if rc := run(context.Background(), args, d, &out, &diag); rc != 0 {
		t.Fatalf("%v: exit %d: %s", args, rc, diag.String())
	}
	return out.String()
}

func TestAnEmptyListPointsAtTheRegistry(t *testing.T) {
	empty := &localStore{Rows: map[string]map[string]Row{}}
	text := listOn(t, empty, "friend", "list")
	if !strings.Contains(text, "CONFIG LIST kind=friend rows=0\n") || !strings.Contains(text, "nexus_registry friend list") {
		t.Fatalf("text: %q", text)
	}
	js := listOn(t, empty, "friend", "list", "--json")
	if !strings.Contains(js, `"facts":{"kind":"friend","rows":0,"registry":"nexus_registry friend list"}`) {
		t.Fatalf("json: %q", js)
	}
	// Rows held: the list as before, no pointer.
	held := &localStore{Rows: map[string]map[string]Row{"harness": {"claude": {Name: "claude", F: map[string]string{"display_name": "Claude"}}}}}
	text = listOn(t, held, "harness", "list")
	if !strings.Contains(text, "rows=1") || strings.Contains(text, "nexus_registry") {
		t.Fatalf("held: %q", text)
	}
}
