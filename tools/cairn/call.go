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

// legacySession is the one session of nexus's per-session store.
const legacySession = "notes"

// handleNote is a call on nexus's per-session store, as before the AI's own store (handleNoteIn with no session).
func handleNote(store string, in io.Reader, out io.Writer) error {
	return handleNoteIn(store, "", "", in, out)
}

// lockStore takes the store's write lock: in the AI's own store (own) a lock on the directory itself, so nothing is
// added to the AI's repository; in nexus's per-session store its .nexus.lock file, as before.
func lockStore(store string, own bool) (*os.File, error) {
	var f *os.File
	var err error
	if own {
		f, err = os.Open(store)
	} else {
		f, err = os.OpenFile(filepath.Join(store, ".nexus.lock"), os.O_CREATE|os.O_RDWR, 0600)
	}
	if err != nil {
		return nil, errors.New("cannot open session lock")
	}
	if err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX); err != nil {
		f.Close()
		return nil, errors.New("cannot lock session store")
	}
	return f, nil
}

// importNotes copies every note of the previous store's session into this session of the AI's own store, each under
// its own ID: one already there with the same text is counted as there, one with other text is left and named.
func importNotes(store, session, previous string, now time.Time, out io.Writer) error {
	if previous == "" {
		_, err := io.WriteString(out, "Nothing to import: this session's notes were never kept elsewhere.")
		return err
	}
	rows, _, err := index(previous, legacySession)
	if err != nil {
		_, err = io.WriteString(out, "Nothing to import: nexus's store for this session holds no notes.")
		return err
	}
	if _, _, err = open(store, session, "Nexus", now, "never"); err != nil {
		return errors.New("cannot open note record")
	}
	copied, there := 0, 0
	var clashes []string
	for _, r := range rows {
		_, text, err := receipt(previous, legacySession, r.id)
		if err != nil {
			return errors.New("cannot read note " + r.id + " in nexus's store")
		}
		_, dup, _, _, err := appendEntry(store, session, r.id, text, "Nexus", now, "never")
		switch {
		case err != nil:
			var refusal *refusal
			if errors.As(err, &refusal) && refusal.code == 1 {
				clashes = append(clashes, r.id)
				continue
			}
			return errors.New("cannot save note " + r.id)
		case dup:
			there++
		default:
			copied++
		}
	}
	_, err = fmt.Fprintf(out, "Copied %d notes into %s (session %s); %d already there", copied, store, session, there)
	if err == nil && len(clashes) > 0 {
		_, err = fmt.Fprintf(out, "; left in nexus's store, their IDs already hold other text here: %s",
			strings.Join(clashes, " "))
	}
	return err
}

// handleNoteIn answers one nexus_cairn call. With session empty, store is nexus's per-session store and the notes are
// its session "notes", as before. With session given, store is the AI's own Cairn store (ais.json "cairns"): this nexus
// session appends to and reads its own session there, search covers the whole store (every session the AI kept, in
// nexus or not), and previous, when given, is nexus's per-session store, still read (receipt, index, search) and
// copied in by "import", never written.
func handleNoteIn(store, session, previous string, in io.Reader, out io.Writer) error {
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
	case "open", "stats", "check", "verify", "document-search", "index", "import":
	default:
		return fmt.Errorf("unknown note action %q: the actions are append and receipt (with entry), index (recent IDs), search (with query), open, stats, check, verify, document-search, self-talk and version", req.Action)
	}
	if !filepath.IsAbs(store) {
		return errors.New("missing session store")
	}
	own := session != ""
	if own && !validID(session) {
		return errors.New("invalid session name")
	}
	if previous != "" && (!own || !filepath.IsAbs(previous)) {
		return errors.New("invalid previous session store")
	}
	if !own {
		session = legacySession
	} else if req.Action == "import" && previous == "" {
		return importNotes(store, session, "", time.Now().UTC(), out)
	}
	if req.Action == "import" && !own {
		_, err := io.WriteString(out, "Nothing to import: this AI keeps its notes in nexus's store (ais.json names no \"cairns\").")
		return err
	}
	if err := os.MkdirAll(store, 0700); err != nil {
		return errors.New("cannot open session store")
	}
	lock, err := lockStore(store, own)
	if err != nil {
		return err
	}
	defer lock.Close()
	now := time.Now().UTC()
	switch req.Action {
	case "import":
		return importNotes(store, session, previous, now, out)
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
		if err != nil && previous != "" {
			_, text, err = receipt(previous, legacySession, req.Entry)
		}
		if err != nil {
			return errors.New("cannot read this note ID")
		}
		_, err = io.WriteString(out, text)
		return err
	}
	// Index lists this session's notes (and those nexus's store still holds for it); search reads the whole store.
	listed := ""
	if own {
		listed = session
	}
	rows, _, err := index(store, listed)
	if err != nil && own {
		rows, err = nil, nil // this session has written nothing in the AI's store yet
	}
	if err != nil {
		return errors.New("cannot list notes")
	}
	if previous != "" {
		if old, _, oerr := index(previous, legacySession); oerr == nil {
			seen := map[string]bool{}
			for _, r := range rows {
				seen[r.id] = true
			}
			for _, r := range old {
				if !seen[r.id] {
					rows = append([]row{r}, rows...)
				}
			}
		}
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
	// The roots that hold notes: a corpus is built only over a store with something in it.
	var searchRoots multi
	if all, _, err := index(store, ""); err == nil && len(all) > 0 {
		searchRoots = append(searchRoots, store)
	}
	if previous != "" {
		if old, _, err := index(previous, legacySession); err == nil && len(old) > 0 {
			searchRoots = append(searchRoots, previous)
		}
	}
	if len(searchRoots) > 0 {
		roots := roots{root: searchRoots}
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
