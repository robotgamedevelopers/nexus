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

// An empty history says where the registry's is (Emma, 2026-12-02: history answered rows 0 with no word of the
// registry); a history with writes is as before.
func TestAnEmptyHistoryPointsAtTheRegistry(t *testing.T) {
	empty := &localStore{Rows: map[string]map[string]Row{}}
	text := listOn(t, empty, "history")
	if !strings.Contains(text, "CONFIG HISTORY rows=0\n") || !strings.Contains(text, "nexus_registry history") {
		t.Fatalf("text: %q", text)
	}
	js := listOn(t, empty, "history", "--json")
	if !strings.Contains(js, `"facts":{"rows":0,"more":false,"registry":"nexus_registry history"}`) {
		t.Fatalf("json: %q", js)
	}
	held := &localStore{Rows: map[string]map[string]Row{}, Entries: []HistoryEntry{{ID: 1, At: "1970-01-01T00:00:00Z", Actor: "a", Kind: "harness", Name: "claude", Op: "add"}}}
	if text = listOn(t, held, "history"); !strings.Contains(text, "rows=1") || strings.Contains(text, "nexus_registry") {
		t.Fatalf("held: %q", text)
	}
}

// nexus_config's inventory of records with no machine is refused with where the fleet's is, never an empty inventory
// that reads as "the fleet has no hosts"; and a call it does not take names every action it does.
func TestTheConfigCallSaysWhereTheFleetIs(t *testing.T) {
	dir := t.TempDir() + "/fleet-config"
	ask := func(body string) (string, error) {
		var out bytes.Buffer
		err := call([]string{"mcp-call", dir, "emma"}, strings.NewReader(body), &out)
		return out.String(), err
	}
	out, err := ask(`{"action":"inventory"}`)
	if err == nil || !strings.Contains(err.Error(), `nexus_registry ["inventory"]`) {
		t.Fatalf("inventory: %q, %v", out, err)
	}
	if _, err = ask(`{"action":"machine nonesuch"}`); err == nil || !strings.Contains(err.Error(), "<kind> list|show|add|set|remove") {
		t.Fatalf("unknown action: %v", err)
	}
	if _, err = ask(`{"args":["machine","list"]}`); err == nil || !strings.Contains(err.Error(), `"args"`) || !strings.Contains(err.Error(), "nexus_registry") {
		t.Fatalf("unknown field: %v", err)
	}
}
