package config

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"
)

// A helper call holds the directory lock from validation through durable commit.
type localStore struct {
	Rows    map[string]map[string]Row
	Entries []HistoryEntry
	dir     string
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
	out := []HistoryEntry{}
	for i := len(s.Entries) - 1; i >= 0; i-- {
		h := s.Entries[i]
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
	when := time.Now().UTC().Format(time.RFC3339Nano)
	if op == "remove" {
		delete(s.Rows[k.name], name)
	} else {
		if s.Rows[k.name] == nil {
			s.Rows[k.name] = map[string]Row{}
		}
		after.Created = before.Created
		if after.Created == "" {
			after.Created = when
		}
		after.Updated = when
		s.Rows[k.name][name] = after
	}
	id := int64(len(s.Entries) + 1)
	b, a := withReason(before.F, after.F, reason)
	s.Entries = append(s.Entries, HistoryEntry{id, when, actor, k.name, name, op, b, a})
	tmp, err := os.CreateTemp(s.dir, ".config-")
	if err != nil {
		return 0, err
	}
	defer os.Remove(tmp.Name())
	if err = json.NewEncoder(tmp).Encode(s); err == nil {
		err = tmp.Sync()
	}
	closeErr := tmp.Close()
	if err != nil {
		return 0, err
	}
	if closeErr != nil {
		return 0, closeErr
	}
	if err = os.Rename(tmp.Name(), filepath.Join(s.dir, "state.json")); err != nil {
		return 0, err
	}
	dir, err := os.Open(s.dir)
	if err != nil {
		return 0, err
	}
	defer dir.Close()
	return id, dir.Sync()
}
