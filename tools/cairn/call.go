package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unicode/utf8"
)

type noteRequest struct {
	Files                                  map[string]string
	Links                                  string
	Coverage, Frontmatter, Exclude, Exempt []string
	Action                                 string
	Entry                                  string
	Text                                   string
	Query                                  string
	Limit                                  *int
}

func handleNote(store string, in io.Reader, out io.Writer) error {
	const maxRequest = 1 << 20
	raw, err := io.ReadAll(io.LimitReader(in, maxRequest+1))
	if err != nil || len(raw) > maxRequest || !utf8.Valid(raw) || !json.Valid(raw) {
		return errors.New("invalid note request")
	}
	var req noteRequest
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&req); err != nil {
		return fmt.Errorf("invalid note arguments (%v): nexus_cairn takes action, entry, text, query, limit, files, links, coverage, frontmatter, exclude and exempt", err)
	}
	limit := 20
	if req.Limit != nil {
		limit = *req.Limit
	}
	if limit < 1 || limit > 100 {
		return errors.New("limit must be between 1 and 100")
	}
	switch req.Action {
	case "append", "receipt":
		if !validID(req.Entry) {
			return errors.New("provide a valid note ID")
		}
		if req.Action == "append" && (req.Text == "" || len(req.Text) > 64*1024) {
			return errors.New("note text must be between 1 and 65536 bytes")
		}
	case "search":
		if strings.TrimSpace(req.Query) == "" {
			return errors.New("provide search terms")
		}
	case "self-talk", "version":
		return inspectNotes(store, req, limit, out)
	case "open", "stats", "check", "verify", "document-search", "index":
	default:
		return fmt.Errorf("unknown note action %q: the actions are append and receipt (with entry), index (recent IDs), search (with query), open, stats, check, verify, document-search, self-talk and version", req.Action)
	}
	if !filepath.IsAbs(store) {
		return errors.New("missing session store")
	}
	if err := os.MkdirAll(store, 0700); err != nil {
		return errors.New("cannot open session store")
	}
	lock, err := os.OpenFile(filepath.Join(store, ".nexus.lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return errors.New("cannot open session lock")
	}
	defer lock.Close()
	if err = syscall.Flock(int(lock.Fd()), syscall.LOCK_EX); err != nil {
		return errors.New("cannot lock session store")
	}
	const session = "notes"
	now := time.Now().UTC()
	switch req.Action {
	case "open":
		if _, _, err = open(store, session, "Nexus", now, "never"); err != nil {
			return errors.New("cannot open note record")
		}
		_, err = io.WriteString(out, "Session notes open")
		return err
	case "stats", "check", "verify", "document-search":
		return inspectNotes(store, req, limit, out)
	case "append":
		if _, _, err = open(store, session, "Nexus", now, "never"); err != nil {
			return errors.New("cannot open note record")
		}
		_, dup, _, _, err := appendEntry(store, session, req.Entry, req.Text, "Nexus", now, "never")
		if err != nil {
			var refusal *refusal
			if errors.As(err, &refusal) && refusal.code == 1 {
				return errors.New("note ID already has a different record")
			}
			return errors.New("cannot save note")
		}
		label := "Saved"
		if dup {
			label = "Already saved"
		}
		_, err = fmt.Fprintf(out, "%s %s", label, req.Entry)
		return err
	case "receipt":
		_, text, err := receipt(store, session, req.Entry)
		if err != nil {
			return errors.New("cannot read this note ID")
		}
		_, err = io.WriteString(out, text)
		return err
	}
	rows, _, err := index(store, "")
	if err != nil {
		return errors.New("cannot list notes")
	}
	if req.Action == "index" {
		if len(rows) == 0 {
			_, err = io.WriteString(out, "No notes yet.")
			return err
		}
		for _, r := range rows[max(0, len(rows)-limit):] {
			if _, err = fmt.Fprintln(out, r.id); err != nil {
				return err
			}
		}
		return nil
	}
	if len(rows) > 0 {
		roots := roots{root: multi{store}}
		c, err := roots.build()
		if err != nil {
			return errors.New("cannot search notes")
		}
		hits := c.retrieve(req.Query, limit)
		for _, h := range hits {
			chunk := c.chunks[h.chunk]
			if chunk.entry == nil {
				continue
			}
			words := []rune(strings.Join(strings.Fields(chunk.text), " "))
			snippet := string(words[:min(len(words), 240)])
			if len(words) > 240 {
				snippet += "…"
			}
			if _, err = fmt.Fprintf(out, "%s\t%s\n", chunk.entry.ID, snippet); err != nil {
				return err
			}
		}
		if len(hits) > 0 {
			return nil
		}
	}
	_, err = io.WriteString(out, "No matching notes.")
	return err
}
