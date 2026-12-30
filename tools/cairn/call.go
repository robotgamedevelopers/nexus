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

// lockStore takes the store's write lock through a descriptor-pinned rootStore:
// in the AI's own store (own) a lock on the directory itself, so nothing is added to
// the AI's repository; in nexus's per-session store its .nexus.lock file, as before.
func lockStoreRoot(h *rootStore, own bool) (*os.File, error) {
	var f *os.File
	var err error
	if own {
		f, err = h.openFile(".", os.O_RDONLY, 0)
	} else {
		f, err = h.openFile(".nexus.lock", os.O_CREATE|os.O_RDWR, 0600)
	}
	if err != nil {
		return nil, errors.New("cannot open session lock" + osCause(err))
	}
	if err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX); err != nil {
		f.Close()
		return nil, errors.New("cannot lock session store" + osCause(err))
	}
	return f, nil
}

// osCause names the operating system's reason for a failure (": no such file or directory"), taken from the errno
// alone so that no path, which could lie outside the store, reaches the caller; "" when err carries no errno.
func osCause(err error) string {
	var errno syscall.Errno
	if errors.As(err, &errno) {
		return ": " + errno.Error()
	}
	return ""
}

// importNotes copies every note of the previous store's session into this session of the AI's own store, each under
// its own ID: one already there with the same text is counted as there, one with other text is left and named.
func importNotes(h *rootStore, session string, prevH *rootStore, now time.Time, out io.Writer) error {
	if prevH == nil {
		_, err := io.WriteString(out, "Nothing to import: this session's notes were never kept elsewhere.")
		return err
	}
	rows, _, err := indexIn(prevH, legacySession)
	if err != nil {
		if !errors.Is(err, errNoSuchSession) {
			return errors.New("cannot read nexus's store")
		}
		_, err = io.WriteString(out, "Nothing to import: nexus's store for this session holds no notes.")
		return err
	}
	if _, _, err = openIn(h, session, "Nexus", now, "never"); err != nil {
		return errors.New("cannot open note record")
	}
	copied, there := 0, 0
	var clashes []string
	for _, r := range rows {
		_, text, err := receiptIn(prevH, legacySession, r.id)
		if err != nil {
			return errors.New("cannot read note " + r.id + " in nexus's store")
		}
		_, dup, _, _, err := appendEntryIn(h, session, r.id, text, "Nexus", now, "never")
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
	_, err = fmt.Fprintf(out, "Copied %d notes into %s (session %s); %d already there", copied, h.path, session, there)
	if err == nil && len(clashes) > 0 {
		_, err = fmt.Fprintf(out, "; left in nexus's store, their IDs already hold other text here: %s",
			strings.Join(clashes, " "))
	}
	return err
}

// noSuchNote says that the store was read and holds no such note: the one answer that lets a receipt look in the previous
// store. A record that is there and cannot be read is an error, never the text another record holds under the same ID.
func noSuchNote(err error) bool {
	return errors.Is(err, errNoSuchSession) || errors.Is(err, errNoSuchEntry)
}

func openOptionalStore(path string) (*rootStore, error) {
	if path == "" {
		return nil, nil
	}
	info, err := os.Lstat(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, nil
		}
		return nil, err
	}
	if info.Mode()&os.ModeSymlink != 0 || !info.IsDir() {
		return nil, errSymlink
	}
	return openRootStore(path, false, false)
}

func checkTopLevelNoSymlinks(h *rootStore) error {
	for _, name := range []string{"log.jsonl", "sessions", "entries"} {
		if _, err := h.lstat(name); err != nil && !os.IsNotExist(err) {
			return err
		}
	}
	return nil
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
		return inspectNotes(store, session != "", req, limit, out)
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
		_, err := io.WriteString(out, "Nothing to import: this session's notes were never kept elsewhere.")
		return err
	}
	if req.Action == "import" && !own {
		_, err := io.WriteString(out, "Nothing to import: this AI keeps its notes in nexus's store (ais.json names no \"cairns\").")
		return err
	}
	h, err := openRootStore(store, true, false)
	if err != nil {
		return errors.New("cannot open session store")
	}
	defer h.close()
	if err := checkTopLevelNoSymlinks(h); err != nil {
		return errors.New("cannot open session store")
	}
	// The previous store is opened by a call that needs it, so that no trouble with it stops one that does not.
	var prevH *rootStore
	defer func() { prevH.close() }()
	openPrevious := func() error {
		var perr error
		if prevH, perr = openOptionalStore(previous); perr != nil {
			return errors.New("cannot read nexus's store")
		}
		return nil
	}
	lock, err := lockStoreRoot(h, own)
	if err != nil {
		return err
	}
	defer lock.Close()
	now := time.Now().UTC()
	switch req.Action {
	case "import":
		if err = openPrevious(); err != nil {
			return err
		}
		return importNotes(h, session, prevH, now, out)
	case "open":
		if _, _, err = openIn(h, session, "Nexus", now, "never"); err != nil {
			return errors.New("cannot open note record")
		}
		_, err = io.WriteString(out, "Session notes open")
		return err
	case "stats", "check", "verify", "document-search":
		return inspectNotes(store, own, req, limit, out)
	case "append":
		if _, _, err = openIn(h, session, "Nexus", now, "never"); err != nil {
			return errors.New("cannot open note record")
		}
		_, dup, _, _, err := appendEntryIn(h, session, req.Entry, req.Text, "Nexus", now, "never")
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
		_, text, err := receiptIn(h, session, req.Entry)
		if noSuchNote(err) {
			if perr := openPrevious(); perr != nil {
				return perr
			}
			if prevH != nil {
				_, text, err = receiptIn(prevH, legacySession, req.Entry)
			}
		}
		if noSuchNote(err) {
			return errors.New("cannot read this note ID")
		}
		if err != nil {
			return errors.New("this note ID has a record, but it cannot be read: it is damaged, or the store refused the read")
		}
		_, err = io.WriteString(out, text)
		return err
	}
	if err = openPrevious(); err != nil {
		return err
	}
	// Index lists this session's notes (and those nexus's store still holds for it); search reads the whole store.
	listed := ""
	if own {
		listed = session
	}
	rows, _, err := indexIn(h, listed)
	if err != nil && own && errors.Is(err, errNoSuchSession) {
		rows, err = nil, nil // this session has written nothing in the AI's store yet
	}
	if err != nil {
		return errors.New("cannot list notes")
	}
	if prevH != nil {
		old, _, oerr := indexIn(prevH, legacySession)
		if oerr == nil {
			seen := map[string]bool{}
			for _, r := range rows {
				seen[r.id] = true
			}
			for _, r := range old {
				if !seen[r.id] {
					rows = append([]row{r}, rows...)
				}
			}
		} else if !errors.Is(oerr, errNoSuchSession) {
			return errors.New("cannot list notes")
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
	all, _, err := indexIn(h, "")
	if err != nil {
		return errors.New("cannot search notes")
	}
	if len(all) > 0 {
		searchRoots = append(searchRoots, store)
	}
	if prevH != nil {
		old, _, oerr := indexIn(prevH, legacySession)
		if oerr != nil && !errors.Is(oerr, errNoSuchSession) {
			return errors.New("cannot search notes")
		}
		if oerr == nil && len(old) > 0 {
			searchRoots = append(searchRoots, previous)
		}
	}
	if len(searchRoots) > 0 {
		roots := roots{root: searchRoots, noSymlinks: true}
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
