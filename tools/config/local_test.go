package main

// The local store's history journal (local.go, models/ConfigJournal.tla): a write appends one line to history.jsonl
// and leaves the bytes before it alone; state.json holds no history; a tail past the committed length is never read
// and is cut by the next write; a store from before the journal keeps every entry and id; History and friend watch's
// cursor answer as they did. Each test stays in t.TempDir(), with fixed times: no clock, sockets or network.

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
	"time"
)

var t0 = time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)

// clock returns a time one minute later at each call, from t0.
func clock() func() time.Time {
	n := 0
	return func() time.Time { n++; return t0.Add(time.Duration(n) * time.Minute) }
}

func reopen(t *testing.T, dir string, now func() time.Time) *localStore {
	t.Helper()
	st, err := openLocal(dir)
	if err != nil {
		t.Fatal(err)
	}
	st.now = now
	return &st
}

func write(t *testing.T, st *localStore, kindName, op, name string, f map[string]string) int64 {
	t.Helper()
	before, after := Row{}, Row{Name: name, F: f}
	if op != "add" {
		before = st.Rows[kindName][name]
	}
	if op == "remove" {
		after = Row{}
	}
	id, err := st.Write(context.Background(), kinds[kindName], op, before, after, "rowan", "", false)
	if err != nil {
		t.Fatalf("%s %s %s: %v", op, kindName, name, err)
	}
	return id
}

func readFile(t *testing.T, path string) []byte {
	t.Helper()
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func ids(hs []HistoryEntry) []int64 {
	out := []int64{}
	for _, h := range hs {
		out = append(out, h.ID)
	}
	return out
}

func TestAWriteAppendsOneJournalLineAndLeavesTheRest(t *testing.T) {
	dir := t.TempDir()
	now := clock()
	st := reopen(t, dir, now)
	write(t, st, "harness", "add", "claude", map[string]string{"display_name": "Claude"})
	write(t, st, "friend", "add", "ada", map[string]string{"harness": "claude"})
	journal := filepath.Join(dir, journalFile)
	first := readFile(t, journal)
	if n := bytes.Count(first, []byte{'\n'}); n != 2 {
		t.Fatalf("journal has %d lines after two writes, want 2", n)
	}
	st = reopen(t, dir, now)
	if id := write(t, st, "friend", "set", "ada", map[string]string{"harness": "claude", "model": "m"}); id != 3 {
		t.Fatalf("third write's id %d, want 3", id)
	}
	second := readFile(t, journal)
	if !bytes.HasPrefix(second, first) {
		t.Fatalf("a write changed the journal's earlier bytes:\n%s\nthen\n%s", first, second)
	}
	added := second[len(first):]
	if bytes.Count(added, []byte{'\n'}) != 1 || added[len(added)-1] != '\n' {
		t.Fatalf("a write added %q, want one line", added)
	}
	var h HistoryEntry
	if err := json.Unmarshal(added, &h); err != nil || h.ID != 3 || h.Op != "set" || h.Name != "ada" {
		t.Fatalf("the added line is %q (%v)", added, err)
	}
	info, err := os.Stat(journal)
	if err != nil || info.Mode().Perm() != 0o600 {
		t.Fatalf("journal mode %v (%v), want 0600", info.Mode().Perm(), err)
	}
	// state.json carries no history, only the committed length and the next id.
	var raw map[string]json.RawMessage
	if err := json.Unmarshal(readFile(t, filepath.Join(dir, stateFile)), &raw); err != nil {
		t.Fatal(err)
	}
	if _, ok := raw["Entries"]; ok {
		t.Fatalf("state.json still holds the history inline")
	}
	if string(raw["Journal"]) != itoa(len(second)) {
		t.Fatalf("state.json's committed length %s, want %d", raw["Journal"], len(second))
	}
	if string(raw["NextID"]) != "4" {
		t.Fatalf("state.json's next id %s, want 4", raw["NextID"])
	}
}

func itoa(n int) string { b, _ := json.Marshal(n); return string(b) }

func TestAnUncommittedTailIsNeverReadAndTheNextWriteCutsIt(t *testing.T) {
	dir := t.TempDir()
	now := clock()
	st := reopen(t, dir, now)
	write(t, st, "harness", "add", "claude", map[string]string{"display_name": "Claude"})
	journal := filepath.Join(dir, journalFile)
	committed := readFile(t, journal)
	// A crash after the append and before state.json's commit: a whole entry, then one torn mid-line.
	tail := `{"ID":2,"At":"2026-11-30T12:59:00Z","Actor":"ghost","Kind":"friend","Name":"ghost","Op":"add","Before":null,"After":{}}` +
		"\n" + `{"ID":3,"At":"2026-11-30T12:5`
	if err := os.WriteFile(journal, append(append([]byte{}, committed...), tail...), 0o600); err != nil {
		t.Fatal(err)
	}
	st = reopen(t, dir, now)
	hs, err := st.History(context.Background(), HistoryQuery{})
	if err != nil {
		t.Fatal(err)
	}
	if got := ids(hs); !reflect.DeepEqual(got, []int64{1}) {
		t.Fatalf("history ids %v with an uncommitted tail, want [1]", got)
	}
	if c, err := st.friendCursor(); err != nil || c != 1 {
		t.Fatalf("friend cursor %d (%v) with an uncommitted friend write in the tail, want 1", c, err)
	}
	if id := write(t, st, "friend", "add", "ada", map[string]string{"harness": "claude"}); id != 2 {
		t.Fatalf("the next write's id %d, want 2", id)
	}
	after := readFile(t, journal)
	if !bytes.HasPrefix(after, committed) || bytes.Contains(after, []byte("ghost")) || bytes.Count(after, []byte{'\n'}) != 2 {
		t.Fatalf("the next write did not cut the tail:\n%s", after)
	}
	hs, err = reopen(t, dir, now).History(context.Background(), HistoryQuery{})
	if err != nil {
		t.Fatal(err)
	}
	if got := ids(hs); !reflect.DeepEqual(got, []int64{2, 1}) || hs[0].Actor != "rowan" || hs[0].Name != "ada" {
		t.Fatalf("history after the cut: %+v", hs)
	}
}

func TestAShortJournalIsRefused(t *testing.T) {
	dir := t.TempDir()
	st := reopen(t, dir, clock())
	write(t, st, "harness", "add", "claude", map[string]string{"display_name": "Claude"})
	journal := filepath.Join(dir, journalFile)
	b := readFile(t, journal)
	if err := os.WriteFile(journal, b[:len(b)-5], 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := reopen(t, dir, nil).History(context.Background(), HistoryQuery{}); err == nil ||
		!strings.Contains(err.Error(), "shorter than its committed length") {
		t.Fatalf("a journal shorter than its committed length read as %v, want refused", err)
	}
}

func TestWriteRefusesMissingCommittedHistory(t *testing.T) {
	for _, damage := range []string{"missing", "short"} {
		t.Run(damage, func(t *testing.T) {
			dir := t.TempDir()
			now := clock()
			st := reopen(t, dir, now)
			write(t, st, "harness", "add", "claude", map[string]string{"display_name": "Claude"})
			journal := filepath.Join(dir, journalFile)
			state := filepath.Join(dir, stateFile)
			committed, snapshot := readFile(t, journal), readFile(t, state)
			prefix := committed[:len(committed)-1]
			if damage == "missing" {
				if err := os.Remove(journal); err != nil {
					t.Fatal(err)
				}
			} else if err := os.WriteFile(journal, prefix, 0o600); err != nil {
				t.Fatal(err)
			}

			st = reopen(t, dir, now)
			after := Row{Name: "ada", F: map[string]string{"harness": "claude"}}
			if id, err := st.Write(context.Background(), kinds["friend"], "add", Row{}, after, "rowan", "", false); err == nil || id != 0 {
				t.Fatalf("write with %s journal returned id %d, error %v", damage, id, err)
			}
			if !bytes.Equal(readFile(t, state), snapshot) {
				t.Fatal("refused write changed state.json")
			}
			if damage == "missing" {
				if _, err := os.Stat(journal); !os.IsNotExist(err) {
					t.Fatalf("refused write recreated the journal: %v", err)
				}
			} else if !bytes.Equal(readFile(t, journal), prefix) {
				t.Fatal("refused write changed the remaining history")
			}

			if err := os.WriteFile(journal, committed, 0o600); err != nil {
				t.Fatal(err)
			}
			if id := write(t, st, "friend", "add", after.Name, after.F); id != 2 {
				t.Fatalf("retry after restoring the journal got id %d, want 2", id)
			}
		})
	}
}

func TestAStoreFromBeforeTheJournalKeepsEveryEntry(t *testing.T) {
	dir := t.TempDir()
	legacy := []HistoryEntry{
		{1, "2026-11-01T00:00:00Z", "glenn", "harness", "claude", "add", nil, map[string]string{"display_name": "Claude"}},
		{2, "2026-11-02T00:00:00Z", "rowan", "friend", "ada", "add", nil, map[string]string{"harness": "claude"}},
		{3, "2026-11-03T00:00:00Z", "rowan", "friend", "ada", "remove", map[string]string{"harness": "claude"}, nil},
	}
	old := map[string]any{"Rows": map[string]map[string]Row{"harness": {"claude": {Name: "claude",
		F: map[string]string{"display_name": "Claude"}, Created: "2026-11-01T00:00:00Z", Updated: "2026-11-01T00:00:00Z"}}},
		"Entries": legacy}
	raw, err := json.Marshal(old)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, stateFile), raw, 0o600); err != nil {
		t.Fatal(err)
	}
	newest := func(hs []HistoryEntry) []HistoryEntry {
		out := []HistoryEntry{}
		for i := len(hs) - 1; i >= 0; i-- {
			out = append(out, hs[i])
		}
		return out
	}
	// Read as it is.
	st := reopen(t, dir, clock())
	hs, err := st.History(context.Background(), HistoryQuery{})
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(hs, newest(legacy)) {
		t.Fatalf("the old store's history read as %+v", hs)
	}
	if c, err := st.friendCursor(); err != nil || c != 3 {
		t.Fatalf("friend cursor %d (%v), want 3", c, err)
	}
	// The first write moves the entries into the journal, ids kept, and takes the next id.
	if id := write(t, st, "friend", "add", "bo", map[string]string{"harness": "claude"}); id != 4 {
		t.Fatalf("the first write's id %d, want 4", id)
	}
	var state map[string]json.RawMessage
	if err := json.Unmarshal(readFile(t, filepath.Join(dir, stateFile)), &state); err != nil {
		t.Fatal(err)
	}
	if _, ok := state["Entries"]; ok {
		t.Fatalf("state.json kept the inline entries after the move")
	}
	if n := bytes.Count(readFile(t, filepath.Join(dir, journalFile)), []byte{'\n'}); n != 4 {
		t.Fatalf("journal has %d lines, want the 3 moved and the new one", n)
	}
	hs, err = reopen(t, dir, nil).History(context.Background(), HistoryQuery{})
	if err != nil {
		t.Fatal(err)
	}
	if len(hs) != 4 || hs[0].ID != 4 || hs[0].Name != "bo" || !reflect.DeepEqual(hs[1:], newest(legacy)) {
		t.Fatalf("history after the move: %+v", hs)
	}
}

func TestHistoryFiltersAndLimitFromTheJournal(t *testing.T) {
	dir := t.TempDir()
	now := clock()
	st := reopen(t, dir, now)
	write(t, st, "harness", "add", "claude", map[string]string{"display_name": "Claude"}) // 1 at t0+1m
	write(t, st, "friend", "add", "ada", map[string]string{"harness": "claude"})          // 2 at t0+2m
	write(t, st, "friend", "add", "bo", map[string]string{"harness": "claude"})           // 3 at t0+3m
	st = reopen(t, dir, now)
	write(t, st, "friend", "set", "ada", map[string]string{"harness": "claude", "model": "x"}) // 4 at t0+4m
	write(t, st, "harness", "set", "claude", map[string]string{"display_name": "C"})           // 5 at t0+5m
	st = reopen(t, dir, nil)
	for _, c := range []struct {
		q    HistoryQuery
		want []int64
	}{
		{HistoryQuery{}, []int64{5, 4, 3, 2, 1}},
		{HistoryQuery{Kind: "friend"}, []int64{4, 3, 2}},
		{HistoryQuery{Kind: "friend", Name: "ada"}, []int64{4, 2}},
		{HistoryQuery{Since: t0.Add(3 * time.Minute)}, []int64{5, 4, 3}},
		{HistoryQuery{Limit: 2}, []int64{5, 4}},
		{HistoryQuery{Kind: "friend", Limit: 1}, []int64{4}},
		{HistoryQuery{Kind: "model"}, []int64{}},
	} {
		hs, err := st.History(context.Background(), c.q)
		if err != nil {
			t.Fatal(err)
		}
		if got := ids(hs); !reflect.DeepEqual(got, c.want) {
			t.Errorf("History(%+v) = %v, want %v", c.q, got, c.want)
		}
	}
	hs, _ := st.History(context.Background(), HistoryQuery{Limit: 1})
	want := HistoryEntry{5, t0.Add(5 * time.Minute).Format(time.RFC3339Nano), "rowan", "harness", "claude", "set",
		map[string]string{"display_name": "Claude"}, map[string]string{"display_name": "C"}}
	if !reflect.DeepEqual(hs[0], want) {
		t.Fatalf("newest entry %+v, want %+v", hs[0], want)
	}
	if info, err := os.Stat(filepath.Join(dir, stateFile)); err != nil || info.Size() > 1024 {
		t.Fatalf("state.json is %d bytes for two rows: it should not carry the history", info.Size())
	}
}

func TestFriendWatchCursorIsTheNewestFriendOrHarnessWrite(t *testing.T) {
	dir := t.TempDir()
	now := clock()
	st := reopen(t, dir, now)
	if c, err := st.friendCursor(); err != nil || c != 0 {
		t.Fatalf("empty store's cursor %d (%v), want 0", c, err)
	}
	write(t, st, "harness", "add", "claude", map[string]string{"display_name": "Claude"}) // 1
	write(t, st, "friend", "add", "ada", map[string]string{"harness": "claude"})          // 2
	write(t, st, "machine", "add", "box", map[string]string{"user": "ops"})               // 3
	st = reopen(t, dir, nil)
	if c, err := st.friendCursor(); err != nil || c != 2 {
		t.Fatalf("cursor %d (%v), want 2 (the machine write is not a friend's)", c, err)
	}
	if _, err := os.Stat(filepath.Join(dir, journalFile)); err != nil {
		t.Fatalf("no history journal: %v", err)
	}
}
