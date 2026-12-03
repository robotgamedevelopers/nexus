package main

// journalWalk: the store's code (local.go: Write, openLocal, entries) walked at random through writes and crashes,
// each step recorded as models/ConfigJournal.tla sees it, so TLC can check the trace is a behaviour of the spec
// (models/ConfigJournalTrace.tla; tests/model/tlc.cmake, CONFIGWALK). The walk plays the crash: crashAt stops a write
// after its truncate, its append or its sync, and the walk then keeps any length of the journal from what was synced
// to all of it, the last entry maybe torn, as a machine that stops would. Each step reads state.json and the journal
// back from disk, and the history a fresh reader (openLocal, entries) sees.
//
// TestJournalWalk runs it on every `go test`, in t.TempDir() with a fixed clock, and checks its own mirror of the
// committed history against the reader's. With NEXUS_CONFIG_TRACE set to a path it writes ConfigJournalTraceData.tla
// there, with NEXUS_CONFIG_TRACE_SEED and NEXUS_CONFIG_TRACE_STEPS (tlc.cmake sets all three).

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"testing"
)

var errCrash = errors.New("crash")

type walkEntry [2]int64 // <<id, attempt>>; <<0, 0>> is a torn line

type walkStep struct {
	op, pc                string
	inline, journal, view []walkEntry
	committed, nextID     int64
}

func tla(es []walkEntry) string {
	parts := make([]string, len(es))
	for i, e := range es {
		parts[i] = fmt.Sprintf("<<%d, %d>>", e[0], e[1])
	}
	return "<<" + strings.Join(parts, ", ") + ">>"
}

func entryOf(h HistoryEntry) (walkEntry, error) {
	if h.Actor == "legacy" {
		return walkEntry{h.ID, 0}, nil
	}
	a, err := strconv.ParseInt(strings.TrimPrefix(h.Actor, "a"), 10, 64)
	if err != nil || !strings.HasPrefix(h.Actor, "a") {
		return walkEntry{}, fmt.Errorf("entry %d: actor %q is not the walk's", h.ID, h.Actor)
	}
	return walkEntry{h.ID, a}, nil
}

// observe reads the store back from disk as the model sees it.
func observe(dir, op, pc string) (walkStep, error) {
	r := walkStep{op: op, pc: pc}
	st, err := openLocal(dir)
	if err != nil {
		return r, err
	}
	for _, h := range st.Entries {
		e, err := entryOf(h)
		if err != nil {
			return r, err
		}
		r.inline = append(r.inline, e)
	}
	r.nextID = st.NextID
	if r.nextID == 0 {
		r.nextID = int64(len(st.Entries)) + 1
	}
	raw, err := os.ReadFile(filepath.Join(dir, journalFile))
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		return r, err
	}
	if int64(len(raw)) < st.Journal {
		return r, fmt.Errorf("journal %d bytes, committed %d", len(raw), st.Journal)
	}
	if st.Journal > 0 && raw[st.Journal-1] != '\n' {
		return r, fmt.Errorf("committed length %d is not at a line's end", st.Journal)
	}
	r.committed = int64(bytes.Count(raw[:st.Journal], []byte{'\n'}))
	for len(raw) > 0 {
		line, rest, whole := bytes.Cut(raw, []byte{'\n'})
		raw = rest
		var h HistoryEntry
		if !whole || json.Unmarshal(line, &h) != nil {
			if whole || len(rest) > 0 {
				return r, fmt.Errorf("a broken line inside the journal: %q", line)
			}
			r.journal = append(r.journal, walkEntry{0, 0})
			break
		}
		e, err := entryOf(h)
		if err != nil {
			return r, err
		}
		r.journal = append(r.journal, e)
	}
	hs, err := st.entries()
	if err != nil {
		return r, err
	}
	r.view = []walkEntry{}
	for _, h := range hs {
		e, err := entryOf(h)
		if err != nil {
			return r, err
		}
		r.view = append(r.view, e)
	}
	return r, nil
}

// journalWalk runs steps writes and crashes from seed in dir and returns the trace and the largest legacy count.
func journalWalk(dir string, seed int64, steps int) ([]walkStep, int, error) {
	rng := rand.New(rand.NewSource(seed))
	legacy := rng.Intn(3)
	if legacy > 0 {
		hs := []HistoryEntry{}
		for i := 1; i <= legacy; i++ {
			hs = append(hs, HistoryEntry{int64(i), "2026-11-01T00:00:00Z", "legacy", "machine", "old", "add", nil, map[string]string{}})
		}
		raw, err := json.Marshal(map[string]any{"Rows": map[string]map[string]Row{}, "Entries": hs})
		if err != nil {
			return nil, 0, err
		}
		if err := os.WriteFile(filepath.Join(dir, stateFile), raw, 0o600); err != nil {
			return nil, 0, err
		}
	}
	trace := []walkStep{}
	record := func(op, pc string) error {
		r, err := observe(dir, op, pc)
		if err != nil {
			return fmt.Errorf("step %d (%s): %w", len(trace), op, err)
		}
		trace = append(trace, r)
		return nil
	}
	if err := record("init", "idle"); err != nil {
		return nil, 0, err
	}
	defer func() { crashAt = nil }()
	clockAt := clock()
	durable := 0 // the journal's lines a crash keeps for sure
	for attempt := 1; len(trace) < steps; attempt++ {
		// Where this write crashes, if it does: after its truncate, its append or its sync.
		crashStep := []string{"", "", "", "truncated", "appended", "synced"}[rng.Intn(6)]
		crashAt = func(step string) error {
			pc, op := step, map[string]string{"truncated": "Truncate", "appended": "Append", "synced": "Sync"}[step]
			if err := record(op, pc); err != nil {
				return err
			}
			if step == "truncated" {
				durable = min(durable, int(trace[len(trace)-1].committed))
			}
			if step == "synced" {
				durable = len(trace[len(trace)-1].journal)
			}
			if step == crashStep {
				return errCrash
			}
			return nil
		}
		st, err := openLocal(dir)
		if err != nil {
			return nil, 0, err
		}
		st.now = clockAt
		name := fmt.Sprintf("m%d", attempt)
		_, err = st.Write(context.Background(), kinds["machine"], "add", Row{}, Row{Name: name, F: map[string]string{}},
			"a"+strconv.Itoa(attempt), "", false)
		switch {
		case err == nil:
			if err := record("Commit", "idle"); err != nil {
				return nil, 0, err
			}
		case errors.Is(err, errCrash):
			// The machine stops: the journal keeps from what was synced to all of what was written, maybe torn.
			path := filepath.Join(dir, journalFile)
			raw, err := os.ReadFile(path)
			if err != nil {
				return nil, 0, err
			}
			lines := bytes.SplitAfter(raw, []byte{'\n'})
			if len(lines) > 0 && len(lines[len(lines)-1]) == 0 {
				lines = lines[:len(lines)-1]
			}
			keep := durable + rng.Intn(len(lines)-durable+1)
			kept := bytes.Join(lines[:keep], nil)
			if keep < len(lines) && rng.Intn(2) == 0 {
				kept = append(kept, lines[keep][:len(lines[keep])/2]...)
			}
			if err := os.WriteFile(path, kept, 0o600); err != nil {
				return nil, 0, err
			}
			if err := record("Crash", "idle"); err != nil {
				return nil, 0, err
			}
			durable = len(trace[len(trace)-1].journal)
		default:
			return nil, 0, err
		}
	}
	return trace, legacy, nil
}

func writeTraceData(path string, trace []walkStep, attempts int) error {
	var b strings.Builder
	b.WriteString("---- MODULE ConfigJournalTraceData ----\n")
	b.WriteString("\\* Written by tools/config/local_walk_test.go (journalWalk): one record per step of the store's code.\n")
	b.WriteString("EXTENDS Sequences\n")
	fmt.Fprintf(&b, "TraceMaxAttempts == %d\n", attempts)
	b.WriteString("Trace == <<\n")
	for i, r := range trace {
		sep := ","
		if i == len(trace)-1 {
			sep = ""
		}
		fmt.Fprintf(&b, "  [op |-> %q, pc |-> %q, inline |-> %s, committed |-> %d, nextId |-> %d, journal |-> %s, view |-> %s]%s\n",
			r.op, r.pc, tla(r.inline), r.committed, r.nextID, tla(r.journal), tla(r.view), sep)
	}
	b.WriteString(">>\n====\n")
	return os.WriteFile(path, []byte(b.String()), 0o644)
}

func TestJournalWalk(t *testing.T) {
	seed, steps, out := int64(1), 300, filepath.Join(t.TempDir(), "ConfigJournalTraceData.tla")
	if p := os.Getenv("NEXUS_CONFIG_TRACE"); p != "" {
		out = p
		var err error
		if seed, err = strconv.ParseInt(os.Getenv("NEXUS_CONFIG_TRACE_SEED"), 10, 64); err != nil {
			t.Fatalf("NEXUS_CONFIG_TRACE_SEED: %v", err)
		}
		if steps, err = strconv.Atoi(os.Getenv("NEXUS_CONFIG_TRACE_STEPS")); err != nil {
			t.Fatalf("NEXUS_CONFIG_TRACE_STEPS: %v", err)
		}
	}
	trace, _, err := journalWalk(t.TempDir(), seed, steps)
	if err != nil {
		t.Fatal(err)
	}
	// The walk's own check, without TLC: after every step a reader sees exactly the committed writes.
	committed := append([]walkEntry{}, trace[0].inline...)
	crashes, commits := 0, 0
	for i, r := range trace {
		if r.op == "Commit" {
			commits++
			committed = append(committed, r.journal[r.committed-1])
		}
		if r.op == "Crash" {
			crashes++
		}
		if !reflect.DeepEqual(r.view, append([]walkEntry{}, committed...)) {
			t.Fatalf("step %d (%s): a reader sees %s, the committed writes are %s", i, r.op, tla(r.view), tla(committed))
		}
	}
	if commits == 0 || crashes == 0 {
		t.Fatalf("the walk took %d commits and %d crashes: it must take both", commits, crashes)
	}
	attempts := 0
	for _, r := range trace {
		if r.op == "Truncate" {
			attempts++
		}
	}
	if err := writeTraceData(out, trace, attempts); err != nil {
		t.Fatal(err)
	}
}
