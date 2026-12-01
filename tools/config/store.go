package config

import (
	"context"
	"strings"
	"time"
)

// Store is the part of PostgreSQL nova-config uses: the rows of the schema
// config's tables (schema.sql) and the history every write appends to.
type Store interface {
	// List returns a kind's rows in name order.
	List(ctx context.Context, k *kind) ([]Row, error)
	// Write adds (before empty), sets or removes (after empty) one row and
	// appends its history row, in one transaction; it returns the history id.
	// With dry it runs the row's statement and rolls it back, returning 0.
	Write(ctx context.Context, k *kind, op string, before, after Row, actor, reason string, dry bool) (int64, error)
	// History returns history rows, newest first.
	History(ctx context.Context, q HistoryQuery) ([]HistoryEntry, error)
	// WatchFriends emits the friend directory now and after each committed friend or harness write (config.Store.WatchFriends).
	WatchFriends(ctx context.Context, emit func(any) error) error
	Close()
}

// HistoryQuery selects history rows: a kind and a name when not empty, those
// at or after Since when not zero.
type HistoryQuery struct {
	Kind, Name string
	Since      time.Time
	Limit      int // at most this many rows when above zero
}

// HistoryEntry is one history row; Before and After are the row's fields as
// the write recorded them, nil on the side that did not exist.
type HistoryEntry struct {
	ID                        int64
	At, Actor, Kind, Name, Op string
	Before, After             map[string]string
}

// oneLine is s on one line, runs of white space as one space.
func oneLine(s string) string { return strings.Join(strings.Fields(s), " ") }
