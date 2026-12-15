package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"syscall"
	"time"

	"nexus.local/capabilities"
)

// The helper's store is two files in its directory, read and written under the directory's flock (call.go; exclusive
// for a write, so a call holds it from validation through durable commit):
//
//   - state.json, the rows, with Journal, the committed length of the history journal in bytes, and NextID, the next
//     history id. It is rewritten whole by each write (temp file, fsync, rename, directory fsync); the rows are the
//     fleet's records, bounded by the fleet.
//   - history.jsonl, the history: one HistoryEntry per line, in id order, only ever appended to.
//
// A write truncates the journal to the committed length (a tail a crash left there was never committed), appends its
// entry, fsyncs the journal, and only then commits state.json with the new length: state.json's rename is the commit.
// Readers read the journal up to the committed length and never past it. A state.json from before the journal holds
// the history inline (Entries, no Journal); it is read as it is, and its first write moves those entries into the
// journal, ids and order kept, and drops them from state.json in the same commit.
//
// The protocol, with a crash at any step, is models/ConfigJournal.tla (HistoryExact: the history a reader sees is
// exactly the committed writes, in order); its reversed witnesses (models/witnesses/WCJ*) are the old whole-file
// order's failure modes, and journalWalk (local_walk_test.go) binds this code to it by trace.
type localStore struct {
	Rows    map[string]map[string]Row
	Entries []HistoryEntry `json:",omitempty"` // the history inline, as a store before the journal held it
	Journal int64          `json:",omitempty"` // history.jsonl's committed length in bytes
	NextID  int64          `json:",omitempty"` // the next history id; 0 in a store before the journal
	dir     string
	now     func() time.Time // nil: time.Now
	history []HistoryEntry   // the committed history, once read (loadHistory)
	read    bool
}

const (
	stateFile   = "state.json"
	journalFile = "history.jsonl"
)

// crashAt, nil but in journalWalk, is called at each step of a write before its commit; an error from it stops the
// write there, as a crash would.
var crashAt func(step string) error

func (s *localStore) step(name string) error {
	if crashAt == nil {
		return nil
	}
	return crashAt(name)
}

// openLocal reads the store in dir (an empty store when there is none). The caller holds the directory's lock.
func openLocal(dir string) (localStore, error) {
	st := localStore{dir: dir, Rows: map[string]map[string]Row{}}
	raw, err := capabilities.ReadOwned(filepath.Join(dir, stateFile), 256<<20)
	if err == nil {
		err = json.NewDecoder(bytes.NewReader(raw)).Decode(&st)
		if err != nil || st.Rows == nil || st.Journal < 0 || st.NextID < 0 {
			return st, errors.New("invalid config store")
		}
	} else if !errors.Is(err, os.ErrNotExist) {
		return st, err
	}
	return st, nil
}

// openJournal opens history.jsonl with the checks capabilities.ReadOwned makes: no link, a regular file of this
// login's that no other can write.
func (s *localStore) openJournal(flag int) (*os.File, error) {
	path := filepath.Join(s.dir, journalFile)
	f, err := os.OpenFile(path, flag|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0o600)
	if err != nil {
		return nil, err
	}
	info, err := f.Stat()
	if err != nil {
		f.Close()
		return nil, err
	}
	st, ok := info.Sys().(*syscall.Stat_t)
	if !info.Mode().IsRegular() || info.Mode().Perm()&0o022 != 0 || !ok || st.Uid != uint32(os.Geteuid()) {
		f.Close()
		return nil, errors.New(path + " is not a file of this login's that only it can write")
	}
	// Truncate can extend a short file with zeros. Refuse a missing prefix before
	// either changing the journal or allocating a read buffer for that prefix.
	if info.Size() < s.Journal {
		f.Close()
		return nil, errors.New("invalid config store: the history journal is shorter than its committed length")
	}
	return f, nil
}

// entries is the committed history, oldest first: the inline entries of a store before the journal, then the journal
// up to its committed length. A journal shorter than that, or a committed part that is not whole lines of entries,
// is refused: history the store committed is never silently dropped.
func (s *localStore) entries() ([]HistoryEntry, error) {
	if s.read {
		return s.history, nil
	}
	out := append([]HistoryEntry{}, s.Entries...)
	if s.Journal > 0 {
		f, err := s.openJournal(os.O_RDONLY)
		if err != nil {
			return nil, err
		}
		defer f.Close()
		raw := make([]byte, s.Journal)
		if _, err := io.ReadFull(f, raw); err != nil {
			return nil, errors.New("invalid config store: the history journal is shorter than its committed length")
		}
		if raw[len(raw)-1] != '\n' {
			return nil, errors.New("invalid config store: the history journal's committed part ends inside an entry")
		}
		for _, line := range bytes.Split(raw[:len(raw)-1], []byte{'\n'}) {
			var h HistoryEntry
			if err := json.Unmarshal(line, &h); err != nil {
				return nil, errors.New("invalid config store: a history journal entry is not one")
			}
			out = append(out, h)
		}
	}
	s.history, s.read = out, true
	return out, nil
}

func (s *localStore) Close() {}

func (s *localStore) List(_ context.Context, k *kind) ([]Row, error) {
	rows := make([]Row, 0, len(s.Rows[k.name]))
	for _, row := range s.Rows[k.name] {
		rows = append(rows, row)
	}
	sort.Slice(rows, func(i, j int) bool { return rows[i].Name < rows[j].Name })
	return rows, nil
}

func (s *localStore) History(_ context.Context, q HistoryQuery) ([]HistoryEntry, error) {
	all, err := s.entries()
	if err != nil {
		return nil, err
	}
	out := []HistoryEntry{}
	for i := len(all) - 1; i >= 0; i-- {
		h := all[i]
		t, err := time.Parse(time.RFC3339Nano, h.At)
		if err != nil {
			return nil, err
		}
		if (q.Kind != "" && h.Kind != q.Kind) || (q.Name != "" && h.Name != q.Name) || t.Before(q.Since) {
			continue
		}
		out = append(out, h)
		if q.Limit > 0 && len(out) == q.Limit {
			break
		}
	}
	return out, nil
}

// friendCursor is the id of the newest friend or harness write, 0 when there is none: friend watch's cursor.
func (s *localStore) friendCursor() (int64, error) {
	all, err := s.entries()
	if err != nil {
		return 0, err
	}
	for i := len(all) - 1; i >= 0; i-- {
		if h := all[i]; h.Kind == "friend" || h.Kind == "harness" {
			return h.ID, nil
		}
	}
	return 0, nil
}

func (s *localStore) WatchFriends(_ context.Context, emit func(any) error) error {
	friends := map[string]any{}
	providers := map[string]string{}
	for n, r := range s.Rows["harness"] {
		providers[n] = r.F["display_name"]
	}
	for n, r := range s.Rows["friend"] {
		h := r.F["harness"]
		display, ok := providers[h]
		if !ok {
			display = h
			providers[h] = h
		}
		friends[n] = map[string]any{"harness": h, "display_name": display, "enabled": r.F["enabled"] == "true", "model": r.F["model"]}
	}
	return emit(map[string]any{"friends": friends, "providers": providers})
}

func (s *localStore) constraints(k, op, name string, after Row) error {
	if k == "machine" && op == "remove" {
		for _, kind := range []string{"service", "model"} {
			for _, r := range s.Rows[kind] {
				if r.F["machine"] == name {
					return refused("%s %s still references machine %s", kind, r.Name, name)
				}
			}
		}
	}
	if k == "service" && op != "remove" {
		if _, ok := s.Rows["machine"][after.F["machine"]]; !ok {
			return refused("unknown machine %s", after.F["machine"])
		}
	}
	if k == "rented" && op != "remove" {
		for other, r := range s.Rows[k] {
			if other == name {
				continue
			}
			if (r.F["provider_id"] != "" && r.F["provider"] == after.F["provider"] && r.F["provider_id"] == after.F["provider_id"]) ||
				(r.F["spot_request"] != "" && r.F["spot_request"] == after.F["spot_request"]) {
				return refused("rented provider handle already recorded on %s", other)
			}
		}
	}
	if k == "model" && op != "remove" {
		provider, _, _ := strings.Cut(name, "/")
		if _, ok := s.Rows["provider"][provider]; !ok {
			return refused("unknown provider %s", provider)
		}
	}
	return nil
}

func (s *localStore) Write(_ context.Context, k *kind, op string, before, after Row, actor, reason string, dry bool) (int64, error) {
	name := after.Name
	if name == "" {
		name = before.Name
	}
	if _, exists := s.Rows[k.name][name]; exists != (op != "add") {
		return 0, refused("row changed or already exists")
	}
	if err := s.constraints(k.name, op, name, after); err != nil {
		return 0, err
	}
	if dry {
		return 0, nil
	}
	now := time.Now
	if s.now != nil {
		now = s.now
	}
	when := now().UTC().Format(time.RFC3339Nano)
	id := s.NextID
	if id == 0 {
		id = int64(len(s.Entries)) + 1 // a store before the journal: ids ran 1 up, one per entry
	}
	b, a := withReason(before.F, after.F, reason)
	entry := HistoryEntry{id, when, actor, k.name, name, op, b, a}

	// The journal first: truncated to the committed length, the inline entries of a store before the journal (once),
	// then this write's entry, appended and synced before state.json says they are there.
	var add bytes.Buffer
	enc := json.NewEncoder(&add)
	for _, h := range append(append([]HistoryEntry{}, s.Entries...), entry) {
		if err := enc.Encode(h); err != nil {
			return 0, err
		}
	}
	// Only a store without committed journal bytes can start a new file.
	created := false
	f, err := s.openJournal(os.O_RDWR)
	if s.Journal == 0 && errors.Is(err, os.ErrNotExist) {
		f, err = s.openJournal(os.O_RDWR | os.O_CREATE | os.O_EXCL)
		created = err == nil
	}
	if err != nil {
		return 0, err
	}
	defer f.Close()
	if err = f.Truncate(s.Journal); err != nil {
		return 0, err
	}
	if err = s.step("truncated"); err != nil {
		return 0, err
	}
	if _, err = f.WriteAt(add.Bytes(), s.Journal); err != nil {
		return 0, err
	}
	if err = s.step("appended"); err != nil {
		return 0, err
	}
	if err = f.Sync(); err != nil {
		return 0, err
	}
	if created {
		// The journal's name is durable before state.json can name a length in it.
		if err = syncDir(s.dir); err != nil {
			return 0, err
		}
	}
	if err = s.step("synced"); err != nil {
		return 0, err
	}

	// The commit: state.json with the row, the new length and the next id, and no inline history.
	next := *s
	next.Rows = map[string]map[string]Row{}
	for kn, rows := range s.Rows {
		next.Rows[kn] = rows
	}
	kindRows := map[string]Row{}
	for n, r := range s.Rows[k.name] {
		kindRows[n] = r
	}
	if op == "remove" {
		delete(kindRows, name)
	} else {
		after.Created = before.Created
		if after.Created == "" {
			after.Created = when
		}
		after.Updated = when
		kindRows[name] = after
	}
	next.Rows[k.name] = kindRows
	next.Entries, next.Journal, next.NextID = nil, s.Journal+int64(add.Len()), id+1
	if err = writeState(s.dir, &next); err != nil {
		return 0, err
	}
	if s.read {
		next.history = append(s.history, entry)
	}
	*s = next
	return id, nil
}

// writeState commits state.json: a temp file, synced, renamed over it, the directory synced.
func writeState(dir string, st *localStore) error {
	tmp, err := os.CreateTemp(dir, ".config-")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if err = json.NewEncoder(tmp).Encode(st); err == nil {
		err = tmp.Sync()
	}
	closeErr := tmp.Close()
	if err != nil {
		return err
	}
	if closeErr != nil {
		return closeErr
	}
	if err = os.Rename(tmp.Name(), filepath.Join(dir, stateFile)); err != nil {
		return err
	}
	return syncDir(dir)
}

func syncDir(dir string) error {
	d, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer d.Close()
	return d.Sync()
}
