package main

// guardraw.go is the commit guard's rule and its reading of raw commit objects. It is kept byte for byte the same in
// robotgamedevelopers/nexus (tools/config/guardraw.go) and mas-bandwidth/nova-tools (cmd/nova-fleet/guardraw.go), with
// its cases in guardraw_test.go likewise: change both repositories together, so the two guards cannot drift.

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"io"
	"regexp"
	"strconv"
	"strings"
	"unicode"
)

// guardRules are a rules file's rules, each value normalAddress'd: the guarded addresses (people), the AI markers
// (markers: text a message line holds) and marker keys (keys: a trailer key a message line begins with), and the
// two stronger modes for logins only AIs use. aiOnly refuses a guarded address with no marker needed; seats, when
// any, are the only addresses an author or committer may have, and imply aiOnly.
type guardRules struct {
	people  map[string]bool
	markers []string
	keys    []string
	aiOnly  bool
	seats   map[string]bool
}

// parseRules reads a rules file's text, one rule a line, # a comment:
//
//	person <address>   a guarded person's commit address
//	marker <text>      a message line holding <text> marks the commit as an AI's
//	trailer <key>      a message line beginning "<key>:" marks the commit as an AI's (By, Model, Harness)
//	ai-only            every commit is an AI's: a guarded address is refused with no marker needed
//	seat <address>     the seat's own address: an author or committer under any other is refused (implies ai-only)
//
// It wants a person line, and a marker or trailer line unless ai-only or a seat line is given; a seat line naming a
// guarded person is refused.
func parseRules(text string) (guardRules, error) {
	r := guardRules{people: map[string]bool{}, seats: map[string]bool{}}
	for i, line := range strings.Split(text, "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		kind, value, _ := strings.Cut(line, " ")
		value = normalAddress(value)
		switch {
		case kind == "ai-only" && value == "":
			r.aiOnly = true
		case kind == "ai-only":
			return r, fmt.Errorf("line %d: ai-only takes no value", i+1)
		case value == "":
			return r, fmt.Errorf("line %d: %s has no value", i+1, kind)
		case kind == "person":
			r.people[value] = true
		case kind == "marker":
			r.markers = append(r.markers, value)
		case kind == "trailer":
			r.keys = append(r.keys, strings.TrimSuffix(value, ":"))
		case kind == "seat":
			r.seats[value] = true
		default:
			return r, fmt.Errorf("line %d: %q is not person, marker, trailer, ai-only or seat", i+1, kind)
		}
	}
	for s := range r.seats {
		if r.people[s] {
			return r, fmt.Errorf("seat %s is a guarded person's address", s)
		}
	}
	if len(r.seats) > 0 {
		r.aiOnly = true
	}
	if len(r.people) == 0 || (!r.aiOnly && len(r.markers)+len(r.keys) == 0) {
		return r, fmt.Errorf("want at least one person line, and a marker or trailer line unless ai-only or seat; have %d people, %d markers, %d trailers", len(r.people), len(r.markers), len(r.keys))
	}
	return r, nil
}

// normalAddress is an address, a marker or a message line as the guard compares it: lower case, with no whitespace
// anywhere (SP, HT, LF, VT, FF, CR and every other Unicode space).
func normalAddress(s string) string {
	return strings.Map(func(r rune) rune {
		if unicode.IsSpace(r) {
			return -1
		}
		return unicode.ToLower(r)
	}, s)
}

// guardCommit is one commit as its raw object names it: the identities' bytes as stored, never re-encoded.
type guardCommit struct {
	sha, tree, parents, authorName, authorMail, committerName, committerMail, body string
	// credits are the values of the trailers that credit a person (creditKeys), unfolded and normalAddress'd.
	credits []string
	// mailmap says the commit adds, changes or removes a .mailmap path against any parent (mailmapPathspec). The
	// object does not say it; the reader asks git and sets it.
	mailmap bool
	// mailmapKind says the commit's tree holds a .mailmap path (any depth, any case) that is not a regular file: a
	// symlink, whose target's changes the mailmap rule would not see, a submodule or a directory. The reader asks git
	// (mailmapTreesArgs, oddMailmapTrees) for the commits needsTree names and sets it.
	mailmapKind bool
}

// needsTree says judge needs c.mailmapKind: c is marked, or every commit is an AI's.
func (r guardRules) needsTree(c guardCommit) bool {
	return r.aiOnly || r.aiMarked(c.body) != ""
}

// emptyTree is git's empty tree for object names as long as tree's: SHA-1 or SHA-256.
func emptyTree(tree string) string {
	if len(tree) == 64 {
		return "6ef19b41225c5369f1c104d45d8d85efa9b057b53b14b4b9b939dd74decc5321"
	}
	return "4b825dc642cb6eb9a060e54bf8d69288fbee4904"
}

// mailmapTreesArgs are git's arguments and stdin that list each tree's .mailmap paths and their parent directories
// with their modes: diff-tree from the empty tree to each, over mailmapPathspec (ls-tree takes no glob or icase).
func mailmapTreesArgs(trees []string) (args []string, stdin string) {
	var b strings.Builder
	for _, t := range trees {
		b.WriteString(emptyTree(t) + " " + t + "\n")
	}
	return []string{"diff-tree", "--stdin", "-r", "-t", "-z", "--no-renames", "--", mailmapPathspec}, b.String()
}

// oddMailmapTrees reads git diff-tree's output for mailmapTreesArgs(trees): for each tree in order, the line
// "<empty> <tree>" then each entry as ":<mode> <mode> <oid> <oid> A" NUL <path> NUL. It returns the trees with a path
// whose last part is .mailmap, in any case, and whose mode is not a regular file's (100644 or 100755). Output that is
// not exactly that, for exactly those trees, is an error.
func oddMailmapTrees(out string, trees []string) (map[string]bool, error) {
	odd := map[string]bool{}
	for _, tree := range trees {
		head := emptyTree(tree) + " " + tree + "\n"
		if !strings.HasPrefix(out, head) {
			return nil, fmt.Errorf("git diff-tree did not print tree %s", tree)
		}
		out = out[len(head):]
		for strings.HasPrefix(out, ":") {
			meta, rest, ok1 := strings.Cut(out, "\x00")
			path, rest, ok2 := strings.Cut(rest, "\x00")
			f := strings.Fields(meta)
			if !ok1 || !ok2 || len(f) != 5 || f[4] != "A" {
				return nil, fmt.Errorf("git diff-tree printed an entry the guard does not read for tree %s", tree)
			}
			out = rest
			if strings.EqualFold(path[strings.LastIndexByte(path, '/')+1:], ".mailmap") && f[1] != "100644" && f[1] != "100755" {
				odd[tree] = true
			}
		}
	}
	if out != "" {
		return nil, errors.New("git diff-tree printed more than the trees asked for")
	}
	return odd, nil
}

// mailmapPathspec is every .mailmap path, at any depth and in any case, as git rev-list --full-history <range> --
// <pathspec> takes it: the commits it lists differ from a parent there, a merge from any one parent. A .mailmap maps
// one address to another, so a commit that changes it can show an AI's commits as a guarded person's in git log.
const mailmapPathspec = ":(glob,icase)**/.mailmap"

// creditKeys are the trailers that put a person's identity on a commit: GitHub credits a co-author
// (Co-authored-by) and an organization (on-behalf-of); Signed-off-by certifies the commit as that person's.
var creditKeys = []string{"co-authored-by", "on-behalf-of", "signed-off-by"}

// guardRuling is the rule that refuses a commit, or none: rule is "" (it passes), "marker" (a marker line, marker,
// under a guarded address), "ai-only" (a guarded address, no marker needed), "seat" (mail, an author or committer
// address not the seat's own) or "mailmap" (a .mailmap changed by a marked commit, marker its line, or by any commit
// under ai-only), "mailmap-kind" (a .mailmap in its tree that is not a regular file, under the same conditions).
// trailer says the guarded address is in a credit trailer alone.
type guardRuling struct {
	rule, marker, mail string
	trailer            bool
}

// refused says the ruling refuses the commit.
func (g guardRuling) refused() bool { return g.rule != "" }

// judge rules on c under r. The author and committer mails match a guarded address whole; a credit trailer matches
// when a guarded address appears anywhere in its value, so a malformed or folded value still fails closed. Under
// seat lines, an author or committer address not among them is refused first; then a commit that changes a .mailmap,
// or whose tree holds one that is not a regular file,
// under ai-only (or seat lines) or when a message line is marked (aiMarked), whoever made it; then, under ai-only, a
// guarded address with no marker; otherwise a guarded address when a message line is marked.
func (r guardRules) judge(c guardCommit) guardRuling {
	if len(r.seats) > 0 {
		for _, mail := range []string{c.authorMail, c.committerMail} {
			if !r.seats[normalAddress(mail)] {
				return guardRuling{rule: "seat", mail: mail}
			}
		}
	}
	if c.mailmap || c.mailmapKind {
		rule := "mailmap"
		if c.mailmapKind {
			rule = "mailmap-kind"
		}
		if r.aiOnly {
			return guardRuling{rule: rule}
		}
		if line := r.aiMarked(c.body); line != "" {
			return guardRuling{rule: rule, marker: line}
		}
	}
	byIdent := r.people[normalAddress(c.authorMail)] || r.people[normalAddress(c.committerMail)]
	byTrailer := false
	for _, v := range c.credits {
		for p := range r.people {
			byTrailer = byTrailer || strings.Contains(v, p)
		}
	}
	switch {
	case !byIdent && !byTrailer:
		return guardRuling{}
	case r.aiOnly:
		return guardRuling{rule: "ai-only", trailer: !byIdent}
	}
	if line := r.aiMarked(c.body); line != "" {
		return guardRuling{rule: "marker", marker: line, trailer: !byIdent}
	}
	return guardRuling{}
}

// aiMarked is the message line that marks body as an AI's, or "". Each line is read as it is and joined with the
// lines after it that fold onto it (foldsOnto, a folded trailer as git unfolds it); each, normalAddress'd, is
// marked when it holds a marker, or begins with a marker key and a colon.
func (r guardRules) aiMarked(body string) string {
	lines := strings.Split(body, "\n")
	for i, line := range lines {
		joined := line
		for _, next := range lines[i+1:] {
			if !foldsOnto(next) {
				break
			}
			joined += " " + next
		}
		for _, l := range []string{line, joined} {
			low := normalAddress(l)
			for _, m := range r.markers {
				if strings.Contains(low, m) {
					return strings.Join(strings.Fields(l), " ")
				}
			}
			for _, k := range r.keys {
				if strings.HasPrefix(low, k+":") {
					return strings.Join(strings.Fields(l), " ")
				}
			}
		}
	}
	return ""
}

// parseRawCommit reads a commit object's bytes as git cat-file prints them. git log's %ae and %B re-encode a commit
// from its encoding header to UTF-8 first, so a commit made under i18n.commitEncoding=IBM037 shows an empty %ae
// while its raw author line names the guarded address; read raw, the guard sees what GitHub and every ASCII reader
// see. A commit is refused, never passed, when its headers do not parse: no or more than one author, committer or
// encoding line, an ident not of the form "name <mail> seconds +zone" (whitespace in the mail is refused: only
// hash-object --literally writes it), a NUL in the headers, or an encoding the guard cannot read as bytes (anything
// but UTF-8).
func parseRawCommit(sha string, raw []byte) (guardCommit, error) {
	c := guardCommit{sha: sha}
	head, body, _ := bytes.Cut(raw, []byte("\n\n")) // ignored: a commit without a message has no blank line
	c.body = string(body)
	if bytes.IndexByte(head, 0) >= 0 {
		return c, fmt.Errorf("commit %s has a NUL in its headers", sha)
	}
	var parents []string
	seen := map[string]int{}
	last := ""
	for line := range strings.SplitSeq(strings.TrimSuffix(string(head), "\n"), "\n") {
		if strings.HasPrefix(line, " ") {
			// A continuation (gpgsig, mergetag): only of a header the guard does not read.
			switch last {
			case "", "tree", "parent", "author", "committer", "encoding":
				return c, fmt.Errorf("commit %s has a continuation line after %q", sha, last)
			}
			continue
		}
		key, value, ok := strings.Cut(line, " ")
		if !ok || key == "" {
			return c, fmt.Errorf("commit %s has a header line without a value", sha)
		}
		last = key
		seen[key]++
		var err error
		switch key {
		case "tree":
			if len(value) != 40 && len(value) != 64 || strings.Trim(value, "0123456789abcdef") != "" {
				err = fmt.Errorf("tree %q is not an object name", value)
			}
			c.tree = value
		case "parent":
			parents = append(parents, value)
		case "author":
			c.authorName, c.authorMail, err = parseIdent(value)
		case "committer":
			c.committerName, c.committerMail, err = parseIdent(value)
		case "encoding":
			if v := strings.ToLower(value); v != "utf-8" && v != "utf8" {
				err = fmt.Errorf("encoding %q, which the guard does not read", value)
			}
		}
		if err != nil {
			return c, fmt.Errorf("commit %s: %w", sha, err)
		}
	}
	for _, key := range []string{"tree", "author", "committer"} {
		if seen[key] != 1 {
			return c, fmt.Errorf("commit %s has %d %s lines, want 1", sha, seen[key], key)
		}
	}
	if seen["encoding"] > 1 {
		return c, fmt.Errorf("commit %s has %d encoding lines", sha, seen["encoding"])
	}
	c.parents = strings.Join(parents, " ")
	c.credits = creditTrailers(c.body)
	return c, nil
}

// creditTrailers are the values of every creditKeys line of a message, wherever it sits (not only in the last
// paragraph, as git's trailer parser would take it), its key without case and with any space before the colon, each
// joined with the lines after it that fold onto it (foldsOnto, as git's unfold joins them), then normalAddress'd.
func creditTrailers(body string) []string {
	lines := strings.Split(body, "\n")
	var credits []string
	for i, line := range lines {
		key, value, ok := strings.Cut(strings.TrimSpace(line), ":")
		if !ok {
			continue
		}
		key = strings.ToLower(strings.TrimSpace(key))
		credited := false
		for _, k := range creditKeys {
			credited = credited || key == k
		}
		if !credited {
			continue
		}
		for _, next := range lines[i+1:] {
			if !foldsOnto(next) {
				break
			}
			value += " " + next
		}
		credits = append(credits, normalAddress(value))
	}
	return credits
}

// foldsOnto says a message line continues the line before it, as git's trailer parser folds one: a line beginning
// with a byte git's isspace takes as a space other than the line break, SP, HT or CR (git v2.53.0 trailer.c:1010,
// "if (last && isspace((*ptr)->buf[0]))", with ctype.c's sane_ctype: HT, LF, CR and SP are its only spaces).
func foldsOnto(line string) bool {
	return line != "" && (line[0] == ' ' || line[0] == '\t' || line[0] == '\r')
}

// identRest is what follows the mail in an author or committer line: seconds since the epoch and the zone.
var identRest = regexp.MustCompile(`^> [0-9]+ [+-][0-9]{4}$`)

// parseIdent splits "name <mail> seconds +zone", with exactly one < and one > and no whitespace in the mail.
func parseIdent(v string) (name, mail string, err error) {
	lt, gt := strings.IndexByte(v, '<'), strings.IndexByte(v, '>')
	if lt < 0 || gt < lt || strings.Count(v, "<") != 1 || strings.Count(v, ">") != 1 || !identRest.MatchString(v[gt:]) {
		return "", "", errors.New("an ident that is not \"name <mail> seconds +zone\"")
	}
	mail = v[lt+1 : gt]
	if strings.IndexFunc(mail, unicode.IsSpace) >= 0 {
		return "", "", fmt.Errorf("whitespace inside the mail <%s>", mail)
	}
	return strings.TrimSpace(v[:lt]), mail, nil
}

// maxGuardObject is the largest commit object the guard reads; a larger one is refused, not skipped.
const maxGuardObject = 4 << 20

// readBatch reads git cat-file --batch output for shas as it streams, in order: "<sha> commit <size>\n<bytes>\n"
// each, no object over maxGuardObject. Each commit goes to each with its parse error, if any; an error each returns
// stops the read. Output that is not exactly the commits asked for is an error. It returns the commits read.
func readBatch(r io.Reader, shas []string, each func(guardCommit, error) error) (int, error) {
	br := bufio.NewReader(r)
	n := 0
	for _, sha := range shas {
		line, err := br.ReadSlice('\n')
		f := strings.Fields(string(line))
		if err != nil || len(f) != 3 || f[0] != sha || f[1] != "commit" {
			return n, fmt.Errorf("git cat-file did not print commit %s", sha)
		}
		size, err := strconv.Atoi(f[2])
		if err != nil || size < 0 || size > maxGuardObject {
			return n, fmt.Errorf("git cat-file printed a size the guard does not read for commit %s (at most %d bytes)", sha, maxGuardObject)
		}
		raw := make([]byte, size+1)
		if _, err := io.ReadFull(br, raw); err != nil || raw[size] != '\n' {
			return n, fmt.Errorf("git cat-file printed a bad size for commit %s", sha)
		}
		n++
		c, perr := parseRawCommit(sha, raw[:size])
		if err := each(c, perr); err != nil {
			return n, err
		}
	}
	if _, err := br.ReadByte(); err != io.EOF {
		return n, errors.New("git cat-file printed more than the commits asked for")
	}
	return n, nil
}
