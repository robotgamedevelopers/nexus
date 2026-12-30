package main

import (
	"cmp"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"maps"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unicode"
	"unicode/utf8"
)

// A store is a directory of plain files. open and append write the nested shape:
//
//	sessions/<session>.md        the readable record (header is convention only)
//	entries/<session>/<id>.json  one file per entry, the source of truth
//	log.jsonl                    append-only event log: the opens and the appends
//
// A flat record, <store>/<session>.md with a `## <rfc3339> — <entry>` section per
// entry (kept by hand), is read by index and receipt but never written. The
// nested record wins when both exist. The store's state machine is modelled in
// tla/CairnStore.tla.

var policies = []string{"never", "manual", "deferred", "immediate"}

const idRule = "an id names exactly one file or directory inside the store on every platform: nonempty, at most 128 bytes, " +
	"no whitespace or control characters, none of / \\ : * ? \" < > |, not only dots, no `..`, no trailing dot, " +
	"and not a Windows device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9)"

var devices = regexp.MustCompile(`(?i)^(con|prn|aux|nul|com[1-9]|lpt[1-9])$`)

func validID(s string) bool {
	if s == "" || len(s) > 128 || !utf8.ValidString(s) || strings.Contains(s, "..") || strings.Trim(s, ".") == "" ||
		strings.HasSuffix(s, ".") || strings.ContainsAny(s, `/\:*?"<>|`) {
		return false
	}
	for _, r := range s {
		if unicode.IsSpace(r) || unicode.IsControl(r) {
			return false
		}
	}
	base, _, _ := strings.Cut(s, ".")
	return !devices.MatchString(base)
}

// refusal is a failed run: code 1 for a conflict (it ran and said no), 2 for
// anything that could not run. remedy is the command to run next ("" is help).
type refusal struct {
	msg, remedy string
	code        int
	kind        error // errNoSuchEntry for an ID that names no entry; nil otherwise
}

func (e *refusal) Error() string { return e.msg }

func (e *refusal) Unwrap() error { return e.kind }

func noSuchEntry(store, session, id string) error {
	return &refusal{msg: fmt.Sprintf("no such entry %q in session %q", id, session), remedy: indexCmd(store, session),
		code: 2, kind: errNoSuchEntry}
}

func refuse(remedy, format string, a ...any) error {
	return &refusal{msg: fmt.Sprintf(format, a...), remedy: remedy, code: 2}
}

func conflict(remedy, format string, a ...any) error {
	return &refusal{msg: fmt.Sprintf(format, a...), remedy: remedy, code: 1}
}

var shellSafe = regexp.MustCompile(`^[A-Za-z0-9_./=:@%+,-]+$`)

// command is a remedy line to paste: nova-cairn <verb> followed by flags and
// values, each quoted for a POSIX shell when it needs it.
func command(verb string, words ...string) string {
	return shell(append([]string{"nova-cairn", verb}, words...)...)
}

// shell joins words into one command line, each quoted for a POSIX shell when it needs it.
func shell(words ...string) string {
	out := make([]string, len(words))
	for i, w := range words {
		if !shellSafe.MatchString(w) {
			w = "'" + strings.ReplaceAll(w, "'", `'\''`) + "'"
		}
		out[i] = w
	}
	return strings.Join(out, " ")
}

// lineCmd is the remedy that shows line n of a file.
func lineCmd(name string, n int) string { return shell("sed", "-n", fmt.Sprintf("%dp", n), name) }

type entryFile struct {
	Session string `json:"session"`
	ID      string `json:"id"`
	Stamp   string `json:"stamp"`
	Source  string `json:"source"`
	Publish string `json:"publish"`
	Text    string `json:"text"`
}

// row is one entry as index and receipt print it.
func (ef entryFile) row(t time.Time) row {
	return row{ef.Session, ef.ID, ef.Source, ef.Publish, t, len(ef.Text)}
}

type openRec struct {
	source, publish string
	opened          time.Time
	found           bool
}

type row struct {
	session, id, source, policy string
	stamp                       time.Time
	bytes                       int
}

func stamp(t time.Time) string { return t.Format(time.RFC3339Nano) }

func sessionFile(store, s string) string   { return filepath.Join(store, "sessions", s+".md") }
func flatFile(store, s string) string      { return filepath.Join(store, s+".md") }
func entryPath(store, s, id string) string { return filepath.Join(store, "entries", s, id+".json") }
func logFile(store string) string          { return filepath.Join(store, "log.jsonl") }

func sessionRel(s string) string   { return path.Join("sessions", s+".md") }
func flatRel(s string) string      { return s + ".md" }
func entryRelPath(s, id string) string { return path.Join("entries", s, id+".json") }

var (
	errSymlink       = errors.New("symlinks are not permitted inside cairn store")
	errNoSuchSession = errors.New("no such session")
	errNoSuchEntry   = errors.New("no such entry")
)

type rootStore struct {
	path       string
	root       *os.Root
	noSymlinks bool
}

func (h *rootStore) close() {
	if h != nil && h.root != nil {
		_ = h.root.Close()
	}
}

// openRootStore opens store pinned through *os.Root. When create is true, missing
// directories are created inside the deepest existing non-symlink ancestor using
// *os.Root.MkdirAll. When allowRootSymlink is false, the store directory itself is
// verified via os.Lstat (and parent OpenRoot) to reject symlinks.
func openRootStore(store string, create, allowRootSymlink bool) (*rootStore, error) {
	abs, err := filepath.Abs(store)
	if err != nil {
		return nil, err
	}
	clean := filepath.Clean(abs)
	if allowRootSymlink {
		if resolved, rerr := filepath.EvalSymlinks(clean); rerr == nil {
			clean = resolved
		}
	}
	info, err := os.Lstat(clean)
	if err == nil {
		if !allowRootSymlink && info.Mode()&os.ModeSymlink != 0 {
			return nil, fmt.Errorf("%w: %s", errSymlink, store)
		}
		if !info.IsDir() {
			return nil, fmt.Errorf("store %q is not a directory", store)
		}
		// Opened by its own path, for the directory above it may be one this process cannot read; and held to be the
		// one looked at, so that no link put there meanwhile is followed.
		r, err := os.OpenRoot(clean)
		if err != nil {
			return nil, err
		}
		if now, serr := r.Stat("."); serr != nil || !os.SameFile(info, now) {
			_ = r.Close()
			return nil, fmt.Errorf("%w: %s", errSymlink, store)
		}
		return &rootStore{path: store, root: r, noSymlinks: true}, nil
	}
	if !os.IsNotExist(err) || !create {
		return nil, err
	}
	// Walk up to the deepest existing ancestor so missing directories are created
	// strictly inside an *os.Root descriptor without following symlinks.
	anc := clean
	for {
		parent := filepath.Dir(anc)
		if parent == anc {
			break
		}
		if _, lerr := os.Lstat(anc); lerr == nil || !os.IsNotExist(lerr) {
			break
		}
		anc = parent
	}
	ancInfo, lerr := os.Lstat(anc)
	if lerr != nil {
		return nil, lerr
	}
	if ancInfo.Mode()&os.ModeSymlink != 0 {
		return nil, fmt.Errorf("%w: %s", errSymlink, anc)
	}
	if !ancInfo.IsDir() {
		return nil, fmt.Errorf("store ancestor %q is not a directory", anc)
	}
	rel, rerr := filepath.Rel(anc, clean)
	if rerr != nil {
		return nil, rerr
	}
	relSlash := filepath.ToSlash(rel)
	var ancRoot *os.Root
	if anc == "/" {
		ancRoot, err = os.OpenRoot(anc)
	} else {
		pRoot, perr := os.OpenRoot(filepath.Dir(anc))
		if perr != nil {
			return nil, perr
		}
		ancRoot, err = pRoot.OpenRoot(filepath.Base(anc))
		_ = pRoot.Close()
	}
	if err != nil {
		return nil, err
	}
	defer ancRoot.Close()
	if err := ancRoot.MkdirAll(relSlash, 0o700); err != nil {
		return nil, err
	}
	r, err := ancRoot.OpenRoot(relSlash)
	if err != nil {
		return nil, err
	}
	return &rootStore{path: store, root: r, noSymlinks: true}, nil
}

func cleanStoreRel(rel string) (string, error) {
	c := path.Clean(filepath.ToSlash(rel))
	if c == ".." || strings.HasPrefix(c, "../") || strings.HasPrefix(c, "/") {
		return "", fmt.Errorf("invalid store relative path %q", rel)
	}
	return c, nil
}

// checkNoSymlinkPath verifies every existing component along rel inside h.root is not a symlink.
func (h *rootStore) checkNoSymlinkPath(rel string) error {
	c, err := cleanStoreRel(rel)
	if err != nil {
		return err
	}
	if c == "." {
		return nil
	}
	parts := strings.Split(c, "/")
	cur := ""
	for i, part := range parts {
		if i == 0 {
			cur = part
		} else {
			cur += "/" + part
		}
		info, lerr := h.root.Lstat(cur)
		if lerr != nil {
			if os.IsNotExist(lerr) {
				return nil
			}
			return lerr
		}
		if info.Mode()&os.ModeSymlink != 0 {
			return fmt.Errorf("%w: %s", errSymlink, cur)
		}
		if i < len(parts)-1 && !info.IsDir() {
			return fmt.Errorf("%s is not a directory", cur)
		}
	}
	return nil
}

func (h *rootStore) lstat(rel string) (os.FileInfo, error) {
	c, err := cleanStoreRel(rel)
	if err != nil {
		return nil, err
	}
	if h.noSymlinks && c != "." {
		if dir := path.Dir(c); dir != "." {
			if err := h.checkNoSymlinkPath(dir); err != nil {
				return nil, err
			}
		}
	}
	info, err := h.root.Lstat(c)
	if err == nil && h.noSymlinks && info.Mode()&os.ModeSymlink != 0 {
		return info, fmt.Errorf("%w: %s", errSymlink, c)
	}
	return info, err
}

func (h *rootStore) openFile(rel string, flag int, perm os.FileMode) (*os.File, error) {
	c, err := cleanStoreRel(rel)
	if err != nil {
		return nil, err
	}
	if h.noSymlinks {
		if err := h.checkNoSymlinkPath(c); err != nil {
			return nil, err
		}
		flag |= syscall.O_NOFOLLOW
	}
	if flag&os.O_CREATE != 0 && flag&os.O_EXCL == 0 {
		return h.openOrCreate(c, flag, perm)
	}
	return h.root.OpenFile(c, flag, perm)
}

// openOrCreate is open(O_CREATE) without its macOS race. There, openat(2) on a directory descriptor with O_CREATE but
// not O_EXCL can fail with ENOENT when several callers create the same name at once (the file is made, yet the loser
// is told it is missing); a plain Go program reproduces it through os.Root, and O_EXCL never shows it. So: open what
// is there, else create with O_EXCL, and when another caller created it first (EEXIST) open theirs. Each pass either
// opens the file or means another caller just created it, so the loop ends; the bound only guards a name that
// is created and removed again in a loop by someone else.
func (h *rootStore) openOrCreate(c string, flag int, perm os.FileMode) (*os.File, error) {
	var err error
	for i := 0; i < 64; i++ {
		var f *os.File
		if f, err = h.root.OpenFile(c, flag&^os.O_CREATE, perm); err == nil || !errors.Is(err, fs.ErrNotExist) {
			return f, err
		}
		if f, err = h.root.OpenFile(c, flag|os.O_EXCL, perm); err == nil || !errors.Is(err, fs.ErrExist) {
			return f, err
		}
	}
	return nil, err
}

func (h *rootStore) readFile(rel string) ([]byte, error) {
	f, err := h.openFile(rel, os.O_RDONLY, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	return io.ReadAll(f)
}

func (h *rootStore) readDir(rel string) ([]fs.DirEntry, error) {
	f, err := h.openFile(rel, os.O_RDONLY, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	entries, err := f.ReadDir(-1)
	if err != nil {
		return nil, err
	}
	if h.noSymlinks {
		for _, d := range entries {
			if d.Type()&fs.ModeSymlink != 0 {
				return nil, fmt.Errorf("%w: %s", errSymlink, path.Join(rel, d.Name()))
			}
		}
	}
	return entries, nil
}

func (h *rootStore) syncDir(rel string) error {
	c, err := cleanStoreRel(rel)
	if err != nil {
		return err
	}
	d, err := h.openFile(c, os.O_RDONLY, 0)
	if err != nil {
		return err
	}
	err = d.Sync()
	if cerr := d.Close(); err == nil {
		err = cerr
	}
	return err
}

func (h *rootStore) mkdirAll(rel string) error {
	c, err := cleanStoreRel(rel)
	if err != nil {
		return err
	}
	if c == "." || c == "" {
		return nil
	}
	parts := strings.Split(c, "/")
	cur := ""
	parent := "."
	for _, part := range parts {
		if cur == "" {
			cur = part
		} else {
			cur += "/" + part
		}
		info, lerr := h.root.Lstat(cur)
		if lerr == nil {
			if info.Mode()&os.ModeSymlink != 0 {
				return fmt.Errorf("%w: %s", errSymlink, cur)
			}
			if !info.IsDir() {
				return fmt.Errorf("%s exists and is not a directory", cur)
			}
			parent = cur
			continue
		}
		if !os.IsNotExist(lerr) {
			return lerr
		}
		if err := h.root.Mkdir(cur, 0o755); err != nil && !errors.Is(err, os.ErrExist) {
			return err
		}
		info, lerr = h.root.Lstat(cur)
		if lerr != nil {
			return lerr
		}
		if info.Mode()&os.ModeSymlink != 0 || !info.IsDir() {
			return fmt.Errorf("%w: %s", errSymlink, cur)
		}
		if err := h.syncDir(parent); err != nil {
			return err
		}
		parent = cur
	}
	return nil
}

func (h *rootStore) writeNew(rel string, data []byte) error {
	c, err := cleanStoreRel(rel)
	if err != nil {
		return err
	}
	dir := path.Dir(c)
	if err := h.mkdirAll(dir); err != nil {
		return err
	}
	if _, lerr := h.lstat(c); lerr != nil && errors.Is(lerr, errSymlink) {
		return lerr
	}
	var rnd [8]byte
	if _, err := rand.Read(rnd[:]); err != nil {
		return err
	}
	tmpRel := c + "." + hex.EncodeToString(rnd[:]) + ".tmp"
	f, err := h.openFile(tmpRel, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o644)
	if err != nil {
		return err
	}
	defer h.root.Remove(tmpRel)
	_, err = f.Write(data)
	if err == nil {
		err = f.Sync()
	}
	if err == nil {
		err = f.Chmod(0o644)
	}
	if cerr := f.Close(); err == nil {
		err = cerr
	}
	if err != nil {
		return err
	}
	if err := h.root.Link(tmpRel, c); err != nil {
		return err
	}
	return h.syncDir(dir)
}

func (h *rootStore) appendLine(rel, ln string) error {
	c, err := cleanStoreRel(rel)
	if err != nil {
		return err
	}
	dir := path.Dir(c)
	if err := h.mkdirAll(dir); err != nil {
		return err
	}
	f, err := h.openFile(c, os.O_WRONLY|os.O_CREATE|os.O_APPEND, 0o644)
	if err != nil {
		return err
	}
	if _, err = f.WriteString(ln + "\n"); err == nil {
		err = f.Sync()
	}
	if cerr := f.Close(); err == nil {
		err = cerr
	}
	if err != nil {
		return err
	}
	return h.syncDir(dir)
}

func (h *rootStore) regular(rel string) (bool, error) {
	info, err := h.lstat(rel)
	if err != nil {
		if os.IsNotExist(err) {
			return false, nil
		}
		return false, err
	}
	return info.Mode().IsRegular(), nil
}

// badUTF8 is the offset of the first byte of s that is not valid UTF-8, or -1.
func badUTF8(s string) int {
	for i := 0; i < len(s); {
		r, n := utf8.DecodeRuneInString(s[i:])
		if r == utf8.RuneError && n == 1 {
			return i
		}
		i += n
	}
	return -1
}

// indexCmd is the remedy that lists what a store, or one session, holds.
func indexCmd(store, session string) string {
	if session == "" {
		return command("index", "--store", store)
	}
	return command("index", "--store", store, "--session", session)
}

func regular(name string) bool {
	info, err := os.Lstat(name)
	return err == nil && info.Mode().IsRegular()
}

// locateIn returns the session's record relative to h and whether it is a flat file.
func locateIn(h *rootStore, s string) (rel string, flat, ok bool, err error) {
	r := sessionRel(s)
	if reg, rerr := h.regular(r); rerr != nil {
		return "", false, false, rerr
	} else if reg {
		return r, false, true, nil
	}
	r = flatRel(s)
	if reg, rerr := h.regular(r); rerr != nil {
		return "", false, false, rerr
	} else if reg {
		return r, true, true, nil
	}
	return "", false, false, nil
}

func appendLogIn(h *rootStore, event, session, id, at, policy, source string) error {
	rec, _ := json.Marshal(map[string]string{"event": event, "session": session, "entry": id, "stamp": at, "publish": policy, "source": source})
	return h.appendLine("log.jsonl", string(rec))
}

// readOpenIn reads the session's open record from log.jsonl. An unreadable log, or
// a line that may be this session's open and does not decode, is an error:
// corrupt provenance never reads as none.
func readOpenIn(h *rootStore, session string) (openRec, error) {
	name := logFile(h.path)
	raw, err := h.readFile("log.jsonl")
	if os.IsNotExist(err) {
		return openRec{}, nil
	}
	if err != nil {
		return openRec{}, refuse(shell("ls", "-l", name), "cannot read the session's open record from %s: %v; make the log readable", name, err)
	}
	quoted, _ := json.Marshal(session)
	for i, line := range strings.Split(string(raw), "\n") {
		var rec map[string]string
		if strings.TrimSpace(line) == "" {
			continue
		} else if json.Unmarshal([]byte(line), &rec) != nil {
			if strings.Contains(line, string(quoted)) && strings.Contains(line, `"open"`) {
				return openRec{}, refuse(lineCmd(name, i+1), "%s:%d may be the open record of session %q and does not decode as one; repair that line", name, i+1, session)
			}
		} else if rec["event"] == "open" && rec["session"] == session {
			var opened time.Time
			if rec["stamp"] != "" {
				if opened, err = time.Parse(time.RFC3339Nano, rec["stamp"]); err != nil {
					return openRec{}, refuse(lineCmd(name, i+1), "%s:%d open record of session %q has an invalid stamp %q; repair that line", name, i+1, session, rec["stamp"])
				}
			}
			return openRec{rec["source"], rec["publish"], opened, true}, nil
		}
	}
	return openRec{}, nil
}

// openIn starts a session record, or re-opens it: a re-open naming the recorded
// policy (and source, when it names one) changes nothing; another is a conflict.
// It returns the session's open record and whether one was there before.
func openIn(h *rootStore, session, source string, now time.Time, publish string) (openRec, bool, error) {
	rec, err := readOpenIn(h, session)
	if err != nil {
		return rec, false, err
	}
	before := rec.found
	_, flat, ok, err := locateIn(h, session)
	if err != nil {
		return rec, false, err
	}
	switch {
	case flat:
		return rec, before, nil
	case !ok || !rec.found:
		logSource, logPublish, opened := source, cmp.Or(publish, "never"), now
		if rec.found { // only the header is gone: it is written back as the log has it, and nothing is logged
			logSource, logPublish, opened = rec.source, rec.publish, rec.opened
		}
		if !ok {
			header := fmt.Sprintf("# cairn %s\n\nOpened: %s\nSource: %s\nPublish: %s\n", session, stamp(opened), logSource, logPublish)
			if err := h.writeNew(sessionRel(session), []byte(header)); err != nil && !errors.Is(err, os.ErrExist) {
				return rec, false, err
			}
		} else if hs, hp := headerPolicyIn(h, session); slices.Contains(policies, hp) {
			// An open interrupted before its log line: log what its header recorded.
			logSource, logPublish = hs, hp
		}
		if !rec.found {
			if err := appendLogIn(h, "open", session, "", stamp(now), logPublish, logSource); err != nil {
				return rec, false, err
			}
			if rec, err = readOpenIn(h, session); err != nil {
				return rec, false, err
			}
		}
	}
	if (publish != "" && rec.publish != publish) || (source != "" && source != rec.source) {
		again := []string{"--store", h.path, "--session", session}
		if rec.source != "" {
			again = append(again, "--source", rec.source)
		}
		why := "a re-open names the same, and another policy or source is a new session id"
		if rec.publish != publish {
			why = fmt.Sprintf("--publish %s names another, and a re-open names the same", publish)
		}
		return rec, before, conflict(command("open", append(again, "--publish", rec.publish)...),
			"session %q is already open with publish=%s source=%s; %s", session, rec.publish, cmp.Or(rec.source, "-"), why)
	}
	return rec, before, nil
}

func open(store, session, source string, now time.Time, publish string) (openRec, bool, error) {
	h, err := openRootStore(store, true, true)
	if err != nil {
		return openRec{}, false, err
	}
	defer h.close()
	return openIn(h, session, source, now, publish)
}

// healPolicyIn is the policy an open heal would log: the header's, else manual.
func healPolicyIn(h *rootStore, session string) string {
	if _, p := headerPolicyIn(h, session); slices.Contains(policies, p) {
		return p
	}
	return "manual"
}

// headerPolicyIn reads the Source: and Publish: lines of a session's header. It is
// read only to heal an open interrupted before its log line.
func headerPolicyIn(h *rootStore, session string) (source, publish string) {
	raw, _ := h.readFile(sessionRel(session))
	for _, l := range strings.Split(string(raw), "\n") {
		if v, ok := strings.CutPrefix(l, "Source:"); ok && source == "" {
			source = strings.TrimSpace(v)
		} else if v, ok := strings.CutPrefix(l, "Publish:"); ok && publish == "" {
			publish = strings.TrimSpace(v)
		}
	}
	return source, publish
}

var flatHeading = regexp.MustCompile(`^## ([0-9]{4}-[0-9]{2}-[0-9]{2}T[^ ]+) — (\S+)$`)

// flatRowsIn reads a flat record: one row per dated section, plus the section bodies.
func flatRowsIn(h *rootStore, rel, session string) ([]row, []string, error) {
	full := filepath.Join(h.path, filepath.FromSlash(rel))
	raw, err := h.readFile(rel)
	if err != nil {
		return nil, nil, err
	}
	var rows []row
	var bodies []string
	seen := map[string]bool{}
	lines := strings.Split(string(raw), "\n")
	for i := 0; i < len(lines); i++ {
		m := flatHeading.FindStringSubmatch(lines[i])
		if m == nil {
			continue
		}
		end := i + 1
		for end < len(lines) && !flatHeading.MatchString(lines[end]) {
			end++
		}
		t, err := time.Parse(time.RFC3339Nano, m[1])
		if err != nil || !validID(m[2]) {
			return nil, nil, refuse(lineCmd(full, i+1), "invalid entry heading in session %q at line %d; a heading is `## <rfc3339> — <entry id>`", session, i+1)
		}
		if seen[m[2]] {
			return nil, nil, refuse(shell("grep", "-n", " — "+m[2]+"$", full), "duplicate entry %q in session %q; rename one of the two headings", m[2], session)
		}
		seen[m[2]] = true
		body := strings.TrimSpace(strings.Join(lines[i+1:end], "\n"))
		rows, bodies = append(rows, row{session: session, id: m[2], policy: "unknown", stamp: t, bytes: len(body)}), append(bodies, body)
		i = end - 1
	}
	return rows, bodies, nil
}

// appendEntryIn stores the exact words under a stable id: a retry of the same words
// is a duplicate, other words under the same id a conflict, never an overwrite.
func appendEntryIn(h *rootStore, session, id, text, source string, now time.Time, publish string) (r row, dup, created, first bool, err error) {
	if text == "" {
		return r, false, false, false, refuse("", "empty words store nothing; give the words to keep with --text or --file")
	}
	_, flat, ok, err := locateIn(h, session)
	if err != nil {
		return r, false, false, false, err
	}
	if !ok {
		sInfo, serr := h.lstat("sessions")
		if serr != nil && !os.IsNotExist(serr) {
			return r, false, false, false, serr
		}
		regLog, rerr := h.regular("log.jsonl")
		if rerr != nil {
			return r, false, false, false, rerr
		}
		if !regLog && (serr != nil || !sInfo.IsDir()) {
			return r, false, false, false, refuse(command("open", "--store", h.path, "--session", session, "--publish", cmp.Or(publish, "manual")), "directory %q holds no store; open it first, or fix --store", h.path)
		}
		if !slices.Contains(policies, publish) {
			publish = "manual"
		}
		if _, _, err := openIn(h, session, source, now, publish); err != nil {
			return r, false, false, false, err
		}
		created = true
	} else if flat {
		return r, false, false, false, refuse("", "session %q is a flat record, which this tool reads but does not append to; append to it by hand, or open another session id", session)
	}
	opened, err := readOpenIn(h, session)
	if err != nil {
		return r, false, created, false, err
	}
	named := source
	source = cmp.Or(source, opened.source)
	if publish == "" {
		if !opened.found {
			publish = healPolicyIn(h, session)
			if rec, _, err := openIn(h, session, source, now, publish); err != nil {
				return r, false, created, false, err
			} else {
				opened = rec
			}
			source = cmp.Or(named, opened.source)
		}
		if !slices.Contains(policies, opened.publish) {
			return r, false, created, false, refuse(command("open", "--store", h.path, "--session", session, "--publish", healPolicyIn(h, session)),
				"--publish is required: session %q has no open record naming a policy in %s; open it to log one", session, logFile(h.path))
		}
		publish = opened.publish
	} else if opened.found && slices.Contains(policies, opened.publish) && publish != opened.publish {
		return r, false, created, false, conflict(command("append", "--store", h.path, "--session", session, "--entry", id, "--publish", opened.publish),
			"session %q holds publish=%s; --publish %s names another", session, opened.publish, publish)
	}
	entries, rerr := h.readDir(path.Join("entries", session))
	if rerr != nil && !os.IsNotExist(rerr) {
		return r, false, created, false, rerr
	}
	first = len(entries) == 0
	finalRel := entryRelPath(session, id)
	kept := func(err error) error {
		if err == nil {
			return nil
		}
		return refuse(shell("ls", "-l", logFile(h.path)), "entry %q is kept, but its log line is not written: %v; make the log writable, then append the same words again to write it", id, err)
	}
	for try := 0; ; try++ {
		if _, err := h.lstat(finalRel); err == nil {
			prev, t, err := readEntryIn(h, session, id)
			if err != nil {
				return r, false, created, false, err
			}
			if prev.Text != text {
				return r, false, created, false, conflict(command("receipt", "--store", h.path, "--session", session, "--entry", id, "--text"),
					"entry %q already holds different words; append these under a new --entry id, or read what it holds", id)
			}
			if named != "" && named != prev.Source { // a retry's --source is never ignored
				return r, false, created, false, conflict(command("receipt", "--store", h.path, "--session", session, "--entry", id),
					"entry %q already holds these words with source=%s; --source %s names another", id, cmp.Or(prev.Source, "-"), named)
			}
			if err := ensurePointerIn(h, session, id, t); err != nil {
				return r, false, created, false, err
			}
			return prev.row(t), true, created, false, kept(ensureLoggedIn(h, session, id, prev))
		} else if !os.IsNotExist(err) {
			return r, false, created, false, err
		}
		rec, _ := json.Marshal(entryFile{session, id, stamp(now), source, publish, text})
		if err := h.writeNew(finalRel, rec); errors.Is(err, os.ErrExist) && try == 0 {
			continue // lost a race to another writer: read the winner
		} else if err != nil {
			return r, false, created, false, err
		}
		break
	}
	if err := ensurePointerIn(h, session, id, now); err != nil {
		return r, false, created, false, err
	}
	return row{session, id, source, publish, now, len(text)}, false, created, first, kept(appendLogIn(h, "append", session, id, stamp(now), publish, source))
}

func appendEntry(store, session, id, text, source string, now time.Time, publish string) (r row, dup, created, first bool, err error) {
	h, err := openRootStore(store, false, true)
	if err != nil {
		if os.IsNotExist(err) {
			return r, false, false, false, refuse(command("open", "--store", store, "--session", session, "--publish", cmp.Or(publish, "manual")), "store %q does not exist; open it first, or fix --store", store)
		}
		return r, false, false, false, err
	}
	defer h.close()
	return appendEntryIn(h, session, id, text, source, now, publish)
}

// ensureLoggedIn lands the entry's append line in the log, once (it heals an append whose log write failed).
func ensureLoggedIn(h *rootStore, session, id string, ef entryFile) error {
	raw, err := h.readFile("log.jsonl")
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	for _, line := range strings.Split(string(raw), "\n") {
		var rec map[string]string
		if json.Unmarshal([]byte(line), &rec) == nil && rec["event"] == "append" && rec["session"] == session && rec["entry"] == id {
			return nil
		}
	}
	return appendLogIn(h, "append", session, id, ef.Stamp, ef.Publish, ef.Source)
}

// ensurePointerIn lands the ENTRY line in the readable record, once (it heals an interrupted append).
func ensurePointerIn(h *rootStore, session, id string, t time.Time) error {
	rel := sessionRel(session)
	raw, err := h.readFile(rel)
	if err != nil {
		return err
	}
	for _, line := range strings.Split(string(raw), "\n") {
		if strings.HasPrefix(line, "ENTRY "+id+" ") {
			return nil
		}
	}
	return h.appendLine(rel, "ENTRY "+id+" "+stamp(t))
}

func readEntryIn(h *rootStore, session, id string) (entryFile, time.Time, error) {
	var ef entryFile
	rel := entryRelPath(session, id)
	name := entryPath(h.path, session, id)
	raw, err := h.readFile(rel)
	if os.IsNotExist(err) {
		return ef, time.Time{}, noSuchEntry(h.path, session, id)
	}
	if err != nil {
		if errors.Is(err, errSymlink) {
			return ef, time.Time{}, err
		}
		return ef, time.Time{}, refuse(shell("cat", name), "stored entry %q is corrupt: %v; repair or move %s", id, err, name)
	}
	err = json.Unmarshal(raw, &ef)
	var t time.Time
	if err == nil {
		t, err = time.Parse(time.RFC3339Nano, ef.Stamp)
	}
	if err != nil {
		return ef, t, refuse(shell("cat", name), "stored entry %q is corrupt: %v; repair or move %s", id, err, name)
	}
	return ef, t, nil
}

// readRecordIn finds the session for a read verb.
func readRecordIn(h *rootStore, session string) (string, bool, error) {
	if p, flat, ok, err := locateIn(h, session); err != nil {
		return "", false, err
	} else if ok {
		return p, flat, nil
	}
	return "", false, fmt.Errorf("%w: %w", errNoSuchSession, refuse(indexCmd(h.path, ""), "no such session %q under store %q", session, h.path))
}

// receiptIn reads one entry back: its row and its words.
func receiptIn(h *rootStore, session, id string) (row, string, error) {
	rel, flat, err := readRecordIn(h, session)
	if err != nil {
		return row{}, "", err
	}
	if !flat {
		ef, t, err := readEntryIn(h, session, id)
		r := ef.row(t)
		r.session, r.id = session, id // the file names, as index prints them
		return r, ef.Text, err
	}
	rows, bodies, err := flatRowsIn(h, rel, session)
	if err != nil {
		return row{}, "", err
	}
	for i, r := range rows {
		if r.id == id {
			return r, bodies[i], nil
		}
	}
	return row{}, "", noSuchEntry(h.path, session, id)
}

func receipt(store, session, id string) (row, string, error) {
	h, err := openRootStore(store, false, true)
	if err != nil {
		return row{}, "", err
	}
	defer h.close()
	return receiptIn(h, session, id)
}

// indexIn returns every entry row, oldest first, and every session id.
func indexIn(h *rootStore, session string) ([]row, []string, error) {
	if session != "" {
		if _, _, err := readRecordIn(h, session); err != nil {
			return nil, nil, err
		}
	}
	if _, err := h.lstat("log.jsonl"); err != nil && !os.IsNotExist(err) {
		return nil, nil, err
	}
	names, flat := map[string]bool{}, map[string]bool{}
	var rows []row
	for _, dir := range []string{"sessions", "."} {
		files, err := h.readDir(dir)
		if err != nil && !os.IsNotExist(err) {
			if errors.Is(err, errSymlink) {
				return nil, nil, err
			}
			fullDir := h.path
			if dir != "." {
				fullDir = filepath.Join(h.path, dir)
			}
			return nil, nil, refuse(shell("ls", "-ld", fullDir), "cannot read %s: %v; make it readable", fullDir, err)
		}
		for _, f := range files {
			id, ok := strings.CutSuffix(f.Name(), ".md")
			if !ok || f.IsDir() || !validID(id) || (session != "" && id != session) {
				continue
			}
			names[id] = true
			if dir == "." {
				hasSess, rerr := h.regular(sessionRel(id))
				if rerr != nil {
					return nil, nil, rerr
				}
				if !hasSess {
					fr, _, err := flatRowsIn(h, flatRel(id), id)
					if err != nil {
						return nil, nil, err
					}
					flat[id] = true
					rows = append(rows, fr...)
				}
			}
		}
	}
	dirs, err := h.readDir("entries")
	if err != nil && !os.IsNotExist(err) {
		return nil, nil, err
	}
	for _, d := range dirs {
		if !d.IsDir() || flat[d.Name()] || (session != "" && d.Name() != session) {
			continue
		}
		files, err := h.readDir(path.Join("entries", d.Name()))
		if err != nil {
			return nil, nil, err
		}
		for _, f := range files {
			if id, ok := strings.CutSuffix(f.Name(), ".json"); ok && !f.IsDir() { // a stale *.tmp is not a row
				ef, t, err := readEntryIn(h, d.Name(), id)
				if err != nil {
					return nil, nil, err
				}
				r := ef.row(t)
				r.session, r.id = d.Name(), id // the names receipt takes, also for ids an older build wrote that are not UTF-8
				rows = append(rows, r)
			}
		}
	}
	slices.SortFunc(rows, func(a, b row) int {
		return cmp.Or(a.stamp.Compare(b.stamp), strings.Compare(a.session, b.session), strings.Compare(a.id, b.id))
	})
	return rows, slices.Sorted(maps.Keys(names)), nil
}

func index(store, session string) ([]row, []string, error) {
	h, err := openRootStore(store, false, true)
	if err != nil {
		return nil, nil, err
	}
	defer h.close()
	return indexIn(h, session)
}

// runStore runs open, append, index and receipt: one line per fact group on
// stdout; a refusal (exit 2) or a conflict (exit 1) is one line on stderr.
func runStore(verb string, args []string, stdin io.Reader, stdout, stderr io.Writer) int {
	// Each verb takes only its own flags: any other is refused as unknown.
	fs := flags()
	store, session, entry, text, file, source, publish := new(string), new(string), new(string), new(string), new(string), new(string), new(string)
	wantText, maxN := new(bool), new(int)
	*maxN = 20
	fs.StringVar(store, "store", "", "the store directory")
	fs.StringVar(session, "session", "", "the stable session id")
	if verb == "append" || verb == "receipt" {
		fs.StringVar(entry, "entry", "", "the stable entry id")
	}
	if verb == "open" || verb == "append" {
		fs.StringVar(source, "source", "", "a pointer to where the words came from")
		fs.StringVar(publish, "publish", "", "the publication policy: "+strings.Join(policies, ", "))
	}
	switch verb {
	case "append":
		fs.StringVar(text, "text", "", "the exact words")
		fs.StringVar(file, "file", "", "a file holding the exact words; - reads stdin")
	case "receipt":
		fs.BoolVar(wantText, "text", false, "true or false")
	case "index":
		fs.IntVar(maxN, "max", 20, "a number of lines per kind: 0 lists all")
	}
	if code := parse(fs, verb, args, stdout, stderr); code >= 0 {
		return code
	}
	given := map[string]bool{}
	fs.Visit(func(f *flag.Flag) { given[f.Name] = true })

	// Every problem with the line is named at once.
	var problems []string
	for _, want := range []struct {
		name, v string
		ok      bool
	}{{"store", *store, true}, {"session", *session, verb != "index"}, {"entry", *entry, verb == "append" || verb == "receipt"}} {
		if want.ok && want.v == "" {
			problems = append(problems, "--"+want.name+" is required")
		}
	}
	for _, id := range []struct{ name, v string }{{"session", *session}, {"entry", *entry}} {
		if at := badUTF8(id.v); at >= 0 {
			problems = append(problems, fmt.Sprintf("--%s %s is not valid UTF-8 at byte %d: an id must be valid UTF-8", id.name, strconv.Quote(id.v), at))
		} else if id.v != "" && !validID(id.v) {
			problems = append(problems, fmt.Sprintf("--%s %s is not an id: %s", id.name, strconv.Quote(id.v), idRule))
		}
	}
	if at := badUTF8(*source); at >= 0 {
		problems = append(problems, fmt.Sprintf("--source is not valid UTF-8 at byte %d", at))
	}
	if (*publish != "" || given["publish"]) && !slices.Contains(policies, *publish) {
		problems = append(problems, fmt.Sprintf("--publish %s is not a policy; it is one of %s", strconv.Quote(*publish), strings.Join(policies, ", ")))
	}
	if verb == "append" && given["text"] == given["file"] {
		problems = append(problems, "the words come from exactly one of --text or --file")
	}
	if *maxN < 0 || fs.NArg() > 0 {
		problems = append(problems, "--max must be zero or more, and no argument stands outside a flag")
	}
	// fail prints a refusal (exit 2) or a conflict, a FAILED event (exit 1), as one line on stderr.
	fail := func(err error) int {
		rf := (*refusal)(nil)
		if !errors.As(err, &rf) { // the file system said no: look at the store, or its parent when there is none
			look := *store
			if _, serr := os.Stat(look); serr != nil {
				look = filepath.Dir(look)
			}
			rf = &refusal{msg: err.Error(), remedy: shell("ls", "-ld", look), code: 2}
		}
		if rf.code == 2 {
			return refused(stderr, verb, rf.msg, rf.remedy)
		}
		head := strings.ToUpper(verb) + " FAILED"
		if verb == "append" {
			head += fmt.Sprintf(" session=%s entry=%s", field(*session), field(*entry))
		}
		say(stderr, head, rf.msg, rf.remedy)
		return 1
	}
	if len(problems) > 0 {
		return fail(refuse("", "%s", strings.Join(problems, "; ")))
	}
	if info, err := os.Stat(*store); (verb == "index" || verb == "receipt") && (err != nil || !info.IsDir()) {
		return fail(refuse(command("open", "--store", *store, "--session", cmp.Or(*session, "first"), "--publish", "manual"), "--store %q is not a directory I can open; name the directory open wrote", *store))
	}

	now := time.Now().UTC()
	switch verb {
	case "open":
		rec, reopened, err := open(*store, *session, *source, now, *publish)
		if err != nil {
			return fail(err)
		}
		kv := []any{"session", *session, "store", *store, "source", rec.source, "publish", rec.publish}
		if reopened {
			kv = append(kv, "reopened", true)
			if !rec.opened.IsZero() {
				now = rec.opened
			}
		}
		line(stdout, "OPEN OK", append(kv, "stamp", stamp(now))...)
		fmt.Fprintln(stdout, "next: "+command("append", "--store", *store, "--session", *session, "--entry", "first", "--text", "the words to keep"))
	case "append":
		words := []byte(*text)
		if given["file"] {
			b, err := input(*file, stdin)
			if err != nil {
				next := shell("ls", "-l", *file)
				if *file == "-" {
					next = "nova-cairn append -h"
				}
				return fail(refuse(next, "cannot read --file %s: %v", *file, err))
			}
			words = b
		}
		// The entry file is JSON, which can hold only UTF-8: anything else would not
		// be kept byte for byte, so it is refused before anything is written.
		if at := badUTF8(string(words)); at >= 0 {
			next := shell("file", *file)
			if !given["file"] || *file == "-" {
				next = "nova-cairn append -h"
			}
			return fail(refuse(next, "text is not valid UTF-8 at byte %d; convert it first (iconv -f <its encoding> -t UTF-8)", at))
		}
		r, dup, created, first, err := appendEntry(*store, *session, *entry, string(words), *source, now, *publish)
		if err != nil {
			return fail(err)
		}
		kv := []any{"session", *session, "entry", *entry, "source", r.source, "persisted", true, "published", false, "publish", r.policy, "duplicate", dup, "stamp", stamp(r.stamp), "opened", created}
		line(stdout, "APPEND OK", kv...)
		if first {
			fmt.Fprintln(stdout, "next: "+command("index", "--store", *store))
		}
	case "receipt":
		r, words, err := receipt(*store, *session, *entry)
		if err != nil {
			return fail(err)
		}
		kv := []any{"session", r.session, "entry", r.id, "stamp", stamp(r.stamp), "bytes", r.bytes, "source", r.source,
			"persisted", true, "published", false, "publish", r.policy}
		if *wantText {
			kv = append(kv, "text", raw(strconv.Quote(words)))
		}
		line(stdout, "RECEIPT OK", kv...)
	case "index":
		h, err := openRootStore(*store, false, true)
		if err != nil {
			return fail(err)
		}
		defer h.close()
		rows, names, err := indexIn(h, *session)
		if err != nil {
			return fail(err)
		}
		per := map[string]int{}
		for _, r := range rows {
			per[r.session]++
		}
		opens := make([]openRec, len(names))
		for i, s := range names[:min(len(names), cmp.Or(*maxN, len(names)))] {
			if opens[i], err = readOpenIn(h, s); err != nil {
				return fail(err) // as append refuses it: corrupt provenance never reads as unknown
			}
		}
		line(stdout, "INDEX OK", "sessions", len(names), "entries", len(rows))
		for i, s := range names {
			if *maxN > 0 && i >= *maxN {
				more(stdout, "INDEX", "session", *maxN, len(names), "--max")
				break
			}
			o := opens[i]
			policy, opened := "unknown", "-"
			if o.found && slices.Contains(policies, o.publish) {
				policy = o.publish
				if !o.opened.IsZero() {
					opened = stamp(o.opened)
				}
			}
			line(stdout, "INDEX SESSION", "session", s, "publish", policy, "opened", opened, "entries", per[s])
		}
		for i, r := range rows {
			if *maxN > 0 && i >= *maxN {
				more(stdout, "INDEX", "entry", *maxN, len(rows), "--max")
				break
			}
			line(stdout, "INDEX ENTRY", "session", r.session, "entry", r.id, "stamp", stamp(r.stamp), "bytes", r.bytes, "source", r.source)
		}
	}
	return 0
}
