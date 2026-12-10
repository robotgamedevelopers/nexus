package main

// guardraw_test.go holds guardraw.go to its cases. Like guardraw.go it is kept byte for byte the same in
// robotgamedevelopers/nexus (tools/config) and mas-bandwidth/nova-tools (cmd/nova-fleet): change both together.

import (
	"errors"
	"fmt"
	"math/rand/v2"
	"strings"
	"testing"
)

const rawCaseRules = "person glenn@example.com\nperson Alice@Example.ORG\nmarker co-authored-by: claude\nmarker Generated with [Claude Code]\ntrailer By\ntrailer Model\ntrailer Harness:\n"

// The stronger modes' rules: every commit an AI's (ai-only), and the seat's own address the only one allowed.
const (
	rawAIOnlyRules = "person glenn@example.com\nai-only\n"
	rawSeatRules   = "person glenn@example.com\nseat Bot@Example.com\n"
)

const rawCaseMarker = "Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>"

// rawCaseObject is a commit object with these identity and extra header lines and this message.
func rawCaseObject(headers, msg string) string {
	return "tree 4b825dc642cb6eb9a060e54bf8d69288fbee4904\nparent 9999999999999999999999999999999999999999\n" + headers + "\n" + msg
}

const (
	rawBot    = "author Bot <bot@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n"
	rawGlenn  = "author Glenn <glenn@example.com> 1 +0000\ncommitter Glenn <glenn@example.com> 1 +0000\n"
	rawMarked = "change\n\n" + rawCaseMarker + "\n"
)

// rawCases are every case the guard rules on, under rawCaseRules or the case's own rules: pass, refuse (a marker
// refuses it, trailer saying the guarded address sits in a credit trailer alone), ai-only (the ai-only rule refuses
// it; ai-only trailer, by a credit trailer alone), seat (the seat rule refuses it) or malformed (its headers do not
// parse, refusing it).
var rawCases = []struct {
	name, raw, want, rules string
}{
	{"seat's marked commit", rawCaseObject(rawBot, rawMarked), "pass", ""},
	{"guarded person's plain commit", rawCaseObject(rawGlenn, "docs: a typo\n"), "pass", ""},
	{"seat's marked commit, other co-author", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Bob <bob@example.com>\n"), "pass", ""},
	{"guarded co-author, no marker", rawCaseObject(rawBot, "change\n\nCo-authored-by: Glenn <glenn@example.com>\n"), "pass", ""},
	{"UTF-8 header and gpgsig continuation", rawCaseObject(rawBot+"encoding utf-8\ngpgsig -----BEGIN SSH SIGNATURE-----\n U1NIU0lH\n \n -----END SSH SIGNATURE-----\n", rawMarked), "pass", ""},
	{"empty message", rawCaseObject(rawBot, ""), "pass", ""},

	{"guarded author", rawCaseObject("author Glenn <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "refuse", ""},
	{"guarded committer, other case", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Glenn <GLENN@Example.COM> 1 +0000\n", rawMarked), "refuse", ""},
	{"guarded rule in other case", rawCaseObject("author Alice <alice@example.org> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "refuse", ""},
	{"guarded co-author", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <glenn@example.com>\n"), "trailer", ""},
	{"folded co-author", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn\n <glenn@example.com>\n"), "trailer", ""},
	{"co-author empty, its value tab-continued", rawCaseObject(rawBot, rawMarked+"Co-authored-by:\n\tGlenn <glenn@example.com>\n"), "trailer", ""},
	{"co-author folded inside the address", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <glenn@exa\n\tmple.com>\n"), "trailer", ""},
	{"co-author folded with a CR", rawCaseObject(rawBot, rawMarked+"Co-authored-by:\n\rGlenn <glenn@example.com>\n"), "trailer", ""},
	{"co-author folded with a CR inside the address", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <glenn@\n\rexample.com>\n"), "trailer", ""},
	{"co-author with two mails", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <a@b> <glenn@example.com>\n"), "trailer", ""},
	{"co-author in double brackets", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <<glenn@example.com>>\n"), "trailer", ""},
	{"co-author padded in its brackets", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn < glenn@example.com >\n"), "trailer", ""},
	{"co-author with no brackets", rawCaseObject(rawBot, rawMarked+"Co-authored-by: glenn@example.com\n"), "trailer", ""},
	{"co-author key in capitals", rawCaseObject(rawBot, rawMarked+"CO-AUTHORED-BY: Glenn <Glenn@Example.com>\n"), "trailer", ""},
	{"co-author key spaced from its colon", rawCaseObject(rawBot, rawMarked+"Co-authored-by : Glenn <glenn@example.com>\n"), "trailer", ""},
	{"co-author outside the last paragraph", rawCaseObject(rawBot, "change\n\nCo-authored-by: Glenn <glenn@example.com>\n\n"+rawCaseMarker+"\n"), "trailer", ""},
	{"guarded Signed-off-by", rawCaseObject(rawBot, rawMarked+"Signed-off-by: Glenn <glenn@example.com>\n"), "trailer", ""},
	{"guarded on-behalf-of", rawCaseObject(rawBot, rawMarked+"on-behalf-of: @org <glenn@example.com>\n"), "trailer", ""},

	// Markers compare as identities do: whitespace gone, lower case, folded lines joined.
	{"marker, two spaces after the colon", rawCaseObject(rawGlenn, "change\n\nCo-Authored-By:  Claude Opus 5.5 <noreply@anthropic.com>\n"), "refuse", ""},
	{"marker, no space after the colon", rawCaseObject(rawGlenn, "change\n\nCo-Authored-By:Claude Opus 5.5 <noreply@anthropic.com>\n"), "refuse", ""},
	{"marker, a tab after the colon", rawCaseObject(rawGlenn, "change\n\nCo-Authored-By:\tClaude Opus 5.5 <noreply@anthropic.com>\n"), "refuse", ""},
	{"marker, spaced inside", rawCaseObject(rawGlenn, "change\n\nCo-Authored-By : C l a u d e\n"), "refuse", ""},
	{"marker folded onto the next line", rawCaseObject(rawGlenn, "change\n\nCo-Authored-By:\n Claude Opus 5.5 <noreply@anthropic.com>\n"), "refuse", ""},
	{"marker folded with a tab, CRLF", rawCaseObject(rawGlenn, "change\r\n\r\nCo-Authored-By:\r\n\tClaude\r\n"), "refuse", ""},
	{"marker folded inside its text", rawCaseObject(rawGlenn, "change\n\nGenerated with [Claude\n Code](https://claude.com/claude-code)\n"), "refuse", ""},
	{"marker folded with a CR", rawCaseObject(rawGlenn, "change\n\nCo-Authored-By:\n\rClaude\n"), "refuse", ""},
	{"marker in capitals, vertical tab and form feed", rawCaseObject(rawGlenn, "change\n\nCO-AUTHORED-BY:\v\fCLAUDE\n"), "refuse", ""},
	// Invisible format characters (Unicode Cf) are dropped as spaces are.
	{"marker with a zero-width space", rawCaseObject(rawGlenn, "change\n\nCo-Authored-By: Cl\u200baude\n"), "refuse", ""},
	{"marker with a zero-width joiner and non-joiner", rawCaseObject(rawGlenn, "change\n\nCo-Authored\u200d-By: Cla\u200cude\n"), "refuse", ""},
	{"marker with a soft hyphen and a word joiner", rawCaseObject(rawGlenn, "change\n\nCo-Auth\u00adored-By:\u2060 Claude\n"), "refuse", ""},
	{"key behind a BOM", rawCaseObject(rawGlenn, "change\n\n\ufeffBy: Codex\n"), "refuse", ""},
	{"co-author with a zero-width space in the address", rawCaseObject(rawBot, rawMarked+"Co-authored-by: G <glenn@exam\u200bple.com>\n"), "trailer", ""},
	{"co-author with a soft hyphen in the address", rawCaseObject(rawBot, rawMarked+"Co-authored-by: G <glenn@exam\u00adple.com>\n"), "trailer", ""},
	{"co-author key with a BOM", rawCaseObject(rawBot, rawMarked+"\ufeffCo-authored-by: G <glenn@example.com>\n"), "trailer", ""},
	{"author mail with a word joiner", rawCaseObject("author Glenn <glenn@exam\u2060ple.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "refuse", ""},

	// Marker keys: a line that begins with the key and a colon.
	{"By: key", rawCaseObject(rawGlenn, "change\n\nBy: Codex gpt-6-luna in Codex desktop\n"), "refuse", ""},
	{"Model: key", rawCaseObject(rawGlenn, "change\n\nBy: Emma\nModel: gemini-2.5-pro\nHarness: antigravity\n"), "refuse", ""},
	{"Model: key with Harness on its line", rawCaseObject(rawGlenn, "change\n\nModel: Sol; Harness: Codex\n"), "refuse", ""},
	{"Harness: key alone, spaced from its colon", rawCaseObject(rawGlenn, "change\n\nharness : antigravity\n"), "refuse", ""},
	{"key indented after a blank line", rawCaseObject(rawGlenn, "change\n\n    By: Codex\n"), "refuse", ""},
	{"key folded under a line", rawCaseObject(rawGlenn, "change\n\nnotes\n  Model: Sol\n"), "refuse", ""},
	{"key marks a guarded co-author", rawCaseObject(rawBot, "change\n\nModel: Sol\nCo-authored-by: Glenn <glenn@example.com>\n"), "trailer", ""},
	{"key under another address", rawCaseObject(rawBot, "change\n\nBy: Codex\n"), "pass", ""},
	{"Signed-off-by is not the By key", rawCaseObject(rawGlenn, "change\n\nSigned-off-by: Glenn <glenn@example.com>\nReviewed-by: Bob <bob@example.com>\n"), "pass", ""},
	{"a key inside a line is not the key", rawCaseObject(rawGlenn, "change\n\nThe data model: two tables, made by: hand\n"), "pass", ""},

	// ai-only: a guarded address is refused with no marker; another address passes.
	{"ai-only: guarded person's plain commit", rawCaseObject(rawGlenn, "docs: a typo\n"), "ai-only", rawAIOnlyRules},
	{"ai-only: guarded committer", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Glenn <Glenn@Example.com> 1 +0000\n", "change\n"), "ai-only", rawAIOnlyRules},
	{"ai-only: guarded co-author, no marker", rawCaseObject(rawBot, "change\n\nCo-authored-by: Glenn <glenn@example.com>\n"), "ai-only trailer", rawAIOnlyRules},
	{"ai-only: another address", rawCaseObject(rawBot, "change\n"), "pass", rawAIOnlyRules},
	// seat: only the seat's own address; a guarded co-author is refused as under ai-only.
	{"seat: the seat's own commit", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Bob <bob@example.com>\n"), "pass", rawSeatRules},
	{"seat: another author", rawCaseObject("author Bob <bob@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", "change\n"), "seat", rawSeatRules},
	{"seat: another committer", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Bob <bob@example.com> 1 +0000\n", "change\n"), "seat", rawSeatRules},
	{"seat: guarded person's plain commit", rawCaseObject(rawGlenn, "docs: a typo\n"), "seat", rawSeatRules},
	{"seat: guarded co-author, no marker", rawCaseObject(rawBot, "change\n\nCo-authored-by: Glenn <glenn@example.com>\n"), "ai-only trailer", rawSeatRules},

	{"IBM037", rawCaseObject(rawGlenn+"encoding IBM037\n", rawMarked), "malformed", ""},
	{"duplicate author", rawCaseObject("author Glenn <glenn@example.com> 1 +0000\nauthor Bot <bot@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed", ""},
	{"duplicate committer", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Glenn <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed", ""},
	{"two mails", rawCaseObject("author Bot <bot@example.com> <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed", ""},
	{"duplicate encoding", rawCaseObject(rawGlenn+"encoding IBM037\nencoding UTF-8\n", rawMarked), "malformed", ""},
	{"no author", rawCaseObject("committer Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed", ""},
	{"continued author", rawCaseObject("author Bot <bot@example.com> 1 +0000\n glenn@example.com\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed", ""},
	{"NUL in a header", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Bot <bot@example.com\x00> 1 +0000\n", rawMarked), "malformed", ""},
	{"author mail padded before", rawCaseObject("author Glenn < glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed", ""},
	{"committer mail padded after", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Glenn <glenn@example.com > 1 +0000\n", rawMarked), "malformed", ""},
	{"tab inside a mail", rawCaseObject("author Bot <bot@exa\tmple.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed", ""},
}

// rawCaseRulesOf is a case's rules: its own, or rawCaseRules.
func rawCaseRulesOf(rules string) string {
	if rules == "" {
		return rawCaseRules
	}
	return rules
}

func TestGuardRawCases(t *testing.T) {
	for _, c := range rawCases {
		rules, err := parseRules(rawCaseRulesOf(c.rules))
		if err != nil {
			t.Fatal(err)
		}
		commit, err := parseRawCommit("1111111111111111111111111111111111111111", []byte(c.raw))
		got := "pass"
		if err != nil {
			got = "malformed"
		} else if g := rules.judge(commit); g.rule == "marker" && g.trailer {
			got = "trailer"
		} else if g.rule == "marker" {
			got = "refuse"
		} else if g.refused() && g.trailer {
			got = g.rule + " trailer"
		} else if g.refused() {
			got = g.rule
		}
		if got != c.want {
			t.Errorf("%s: %s, want %s (parse error %v)", c.name, got, c.want, err)
		}
	}
}

// A commit that changes a .mailmap is refused when it is marked, whoever made it, and under ai-only or seat rules
// when it is not; one that leaves .mailmap alone is judged as before.
func TestGuardRawMailmap(t *testing.T) {
	for _, c := range []struct {
		name, rules, raw, want string
		mailmap                bool
	}{
		{"marked, another address", rawCaseRules, rawCaseObject(rawBot, rawMarked), "mailmap", true},
		{"marked by a key", rawCaseRules, rawCaseObject(rawBot, "change\n\nModel: Sol\n"), "mailmap", true},
		{"unmarked, another address", rawCaseRules, rawCaseObject(rawBot, "change\n"), "", true},
		{"the guarded person's plain commit", rawCaseRules, rawCaseObject(rawGlenn, "people: one more address\n"), "", true},
		{"marked, no .mailmap", rawCaseRules, rawCaseObject(rawBot, rawMarked), "", false},
		{"ai-only, unmarked", rawAIOnlyRules, rawCaseObject(rawBot, "change\n"), "mailmap", true},
		{"ai-only, no .mailmap", rawAIOnlyRules, rawCaseObject(rawBot, "change\n"), "", false},
		{"seat, the seat's own unmarked commit", rawSeatRules, rawCaseObject(rawBot, "change\n"), "mailmap", true},
		{"seat, another address", rawSeatRules, rawCaseObject("author Bob <bob@example.com> 1 +0000\ncommitter Bob <bob@example.com> 1 +0000\n", "change\n"), "seat", true},
	} {
		rules, err := parseRules(c.rules)
		if err != nil {
			t.Fatal(err)
		}
		commit, err := parseRawCommit("1111111111111111111111111111111111111111", []byte(c.raw))
		if err != nil {
			t.Fatal(err)
		}
		commit.mailmap = c.mailmap
		if got := rules.judge(commit).rule; got != c.want {
			t.Errorf("%s: rule %q, want %q", c.name, got, c.want)
		}
	}
}

// readDiffTree reads each pair's entries and oddMailmap names a tree whose .mailmap, at any depth and in any case, is
// a symlink, a submodule or a directory, never one whose .mailmap is a regular file or whose parent directory alone
// is listed; output that is short, out of order, mis-formed or longer than the pairs asked for is refused. judge
// refuses a commit so named when it is marked, or under ai-only, and needsTree asks for the tree in just those cases.
func TestGuardRawMailmapKind(t *testing.T) {
	sha1, sha256 := strings.Repeat("a", 40), strings.Repeat("b", 64)
	entry := func(mode, path string) string {
		return ":000000 " + mode + " " + strings.Repeat("0", 40) + " " + strings.Repeat("e", 40) + " A\x00" + path + "\x00"
	}
	var pairs []diffPair
	for _, t := range []string{"1" + sha1[1:], "2" + sha1[1:], "3" + sha1[1:], "4" + sha1[1:], "5" + sha1[1:], sha256} {
		pairs = append(pairs, diffPair{emptyTree(t), t})
	}
	head := func(p diffPair) string { return p.from + " " + p.to + "\n" }
	out := head(pairs[0]) + entry("120000", ".mailmap") +
		head(pairs[1]) + entry("040000", "docs") + entry("100644", "docs/.mailmap") + entry("100755", "x/.MailMap") +
		head(pairs[2]) + entry("160000", "f/.MAILMAP") +
		head(pairs[3]) + entry("040000", "d") + entry("040000", "d/.MailMap") +
		head(pairs[4]) + entry("120000", "not.mailmap") + entry("120000", ".mailmap.d") +
		head(pairs[5]) + entry("120000", "deep/er/.mailmap")
	entries, err := readDiffTree(out, pairs)
	if err != nil {
		t.Fatal(err)
	}
	for i, want := range []bool{true, false, true, true, false, true} {
		if oddMailmap(entries[i]) != want {
			t.Errorf("tree %d: odd %v, want %v", i, oddMailmap(entries[i]), want)
		}
	}
	if args, stdin := diffTreeArgs(pairs[:1]); stdin != head(pairs[0]) || args[len(args)-1] != mailmapPathspec {
		t.Errorf("diffTreeArgs: %q %q", args, stdin)
	}
	for name, bad := range map[string]string{
		"a pair missing":       head(pairs[0]),
		"out of order":         head(pairs[1]) + head(pairs[0]),
		"an entry cut short":   head(pairs[0]) + ":000000 120000 0 e A\x00.mailmap",
		"a status not read":    head(pairs[0]) + ":100644 120000 0 e R100\x00.mailmap\x00" + head(pairs[1]),
		"more than asked for":  head(pairs[0]) + head(pairs[1]) + "x",
		"another tree's lines": sha1 + " " + sha1 + "\n" + head(pairs[1]),
	} {
		if _, err := readDiffTree(bad, pairs[:2]); err == nil {
			t.Errorf("%s: readDiffTree took it", name)
		}
	}

	for _, c := range []struct {
		name, rules, body, want string
		needs                   bool
	}{
		{"marked", rawCaseRules, rawMarked, "mailmap-kind", true},
		{"marked by a key", rawCaseRules, "change\n\nHarness: Codex\n", "mailmap-kind", true},
		{"unmarked", rawCaseRules, "change\n", "", false},
		{"ai-only, unmarked", rawAIOnlyRules, "change\n", "mailmap-kind", true},
		{"seat, the seat's own", rawSeatRules, "change\n", "mailmap-kind", true},
	} {
		rules, err := parseRules(c.rules)
		if err != nil {
			t.Fatal(err)
		}
		commit, err := parseRawCommit(sha1, []byte(rawCaseObject(rawBot, c.body)))
		if err != nil {
			t.Fatal(err)
		}
		if rules.needsTree(commit) != c.needs || commit.tree != "4b825dc642cb6eb9a060e54bf8d69288fbee4904" {
			t.Errorf("%s: needsTree %v, tree %s", c.name, rules.needsTree(commit), commit.tree)
		}
		commit.mailmapKind = true
		if got := rules.judge(commit).rule; got != c.want {
			t.Errorf("%s: rule %q, want %q", c.name, got, c.want)
		}
	}
	if _, err := parseRawCommit(sha1, []byte("tree ../../x\n"+rawBot+"\nchange\n")); err == nil {
		t.Error("a tree that is not an object name parsed")
	}
}

// settleTrees asks git once for the merges' parent trees and once for every diff, sets mailmapKind from each tree,
// and keeps mailmap on a merge only when its .mailmap differs from every parent's; a git error or an unreadable
// answer is returned.
func TestGuardRawSettleTrees(t *testing.T) {
	tree := func(c byte) string { return strings.Repeat(string(c), 40) }
	link := ":000000 120000 " + tree('0') + " " + tree('e') + " A\x00.mailmap\x00"
	changed := ":100644 100644 " + tree('d') + " " + tree('e') + " M\x00.mailmap\x00"
	// Merge m1 takes parent p1's .mailmap as it is (a person's change brought in); merge m2's differs from both.
	pending := []guardCommit{
		{sha: tree('1'), tree: tree('a'), parents: tree('8'), mailmap: true},
		{sha: tree('2'), tree: tree('b'), parents: tree('8') + " " + tree('9'), mailmap: true},
		{sha: tree('3'), tree: tree('c'), parents: tree('8') + " " + tree('9'), mailmap: true},
		{sha: tree('4'), tree: tree('c'), parents: tree('8') + " " + tree('9')},
	}
	var calls []string
	run := func(args []string, in string) (string, error) {
		calls = append(calls, args[0])
		var out strings.Builder
		for line := range strings.Lines(in) {
			if args[0] == "cat-file" {
				out.WriteString(map[string]string{tree('8') + "^{tree}\n": tree('6'), tree('9') + "^{tree}\n": tree('7')}[line] + "\n")
				continue
			}
			out.WriteString(line)
			switch line {
			case emptyTree(tree('a')) + " " + tree('a') + "\n":
				out.WriteString(link)
			case tree('7') + " " + tree('b') + "\n", tree('6') + " " + tree('c') + "\n", tree('7') + " " + tree('c') + "\n":
				out.WriteString(changed)
			}
		}
		return out.String(), nil
	}
	if err := settleTrees(pending, run); err != nil {
		t.Fatal(err)
	}
	if strings.Join(calls, " ") != "cat-file diff-tree" {
		t.Errorf("git calls: %q", calls)
	}
	for i, want := range []struct{ kind, mailmap bool }{{true, true}, {false, false}, {false, true}, {false, false}} {
		if pending[i].mailmapKind != want.kind || pending[i].mailmap != want.mailmap {
			t.Errorf("commit %d: kind %v mailmap %v, want %v %v", i, pending[i].mailmapKind, pending[i].mailmap, want.kind, want.mailmap)
		}
	}
	if err := settleTrees(pending[:1], func([]string, string) (string, error) { return "", errors.New("no git") }); err == nil {
		t.Error("a git error passed")
	}
	if err := settleTrees(pending[1:2], func(args []string, in string) (string, error) {
		return tree('6') + "\n" + tree('9') + " missing\n", nil
	}); err == nil {
		t.Error("a parent with no tree passed")
	}
}

// remoteHas reads ls-remote's lines, once each object, and refuses a line that is not "<oid> TAB <ref>".
func TestGuardRawRemoteHas(t *testing.T) {
	a, b := strings.Repeat("a", 40), strings.Repeat("b", 64)
	have, err := remoteHas(a + "\tHEAD\n" + a + "\trefs/heads/main\n" + b + "\trefs/tags/v1^{}\n")
	if err != nil || strings.Join(have, " ") != a+" "+b {
		t.Errorf("remoteHas: %q %v", have, err)
	}
	for _, bad := range []string{"x\trefs/heads/main\n", a + " refs/heads/main\n", a + "\t\n", strings.ToUpper(a) + "\tHEAD\n"} {
		if _, err := remoteHas(bad); err == nil {
			t.Errorf("remoteHas took %q", bad)
		}
	}
}

// trailerDifferential holds the guard's reading of a message to git's own: interpret is git interpret-trailers
// --parse on a message (the caller runs the real git, so it is a functional test). Over seeded random messages, each
// a trailer block of keys, separators, every byte 0x00 to 0x20, 0x7f, NBSP (as UTF-8 and as the bare byte 0xa0),
// pieces of a guarded address and line breaks that git may fold, each trailer git reports whose key credits a person (creditKeys) and whose value names the
// guarded address must name it in a credit the guard reads too, and each trailer that holds a marker or begins with
// a marker key must mark the message (aiMarked). The guard may read more than git; never less.
func trailerDifferential(t *testing.T, interpret func(msg string) (string, error)) {
	const person = "glenn@example.com"
	rules, err := parseRules("person " + person + "\nmarker co-authored-by: claude\ntrailer Model\n")
	if err != nil {
		t.Fatal(err)
	}
	keys := []string{"Co-authored-by", "co-AUTHORED-by", "Signed-off-by", "on-behalf-of", "Co-Authored-By", "Model", "Reviewed-by", "x"}
	seps := []string{":", ": ", " :", ":\t", " : "}
	values := []string{"Glenn <" + person + ">", "<" + person + ">", person, "glenn@exa", "mple.com>", "Claude Opus", "Sol"}
	var bytes []string // every byte 0x00 to 0x20, 0x7f, and NBSP as UTF-8 and as the bare byte
	for c := 0; c <= 0x20; c++ {
		bytes = append(bytes, string([]byte{byte(c)}))
	}
	bytes = append(bytes, "\x7f", "\u00a0", "\xa0")
	pick := func(rnd *rand.Rand, from []string) string { return from[rnd.IntN(len(from))] }
	rnd := rand.New(rand.NewPCG(2026, 1210))
	credited, marked := 0, 0
	for range 800 {
		var b strings.Builder
		b.WriteString("subject\n\nbody" + pick(rnd, bytes) + "\n\n")
		for range 1 + rnd.IntN(4) { // a trailer block: key, separator, then values, filler bytes and folds
			b.WriteString(pick(rnd, keys) + pick(rnd, seps))
			for range 1 + rnd.IntN(4) {
				switch rnd.IntN(3) {
				case 0:
					b.WriteString(pick(rnd, values))
				case 1:
					b.WriteString(pick(rnd, bytes))
				default:
					b.WriteString("\n" + pick(rnd, bytes)) // a fold, when git takes the byte as a space
				}
			}
			b.WriteString("\n")
		}
		msg := b.String()
		out, err := interpret(msg)
		if err != nil {
			t.Fatalf("message %q: %v", msg, err)
		}
		credits := creditTrailers(msg)
		for line := range strings.SplitSeq(out, "\n") {
			key, value, ok := strings.Cut(line, ":")
			if !ok {
				continue
			}
			key = strings.ToLower(strings.TrimSpace(key))
			for _, k := range creditKeys {
				if key != k || !strings.Contains(normalAddress(value), person) {
					continue
				}
				credited++
				found := false
				for _, c := range credits {
					found = found || strings.Contains(c, person)
				}
				if !found {
					t.Errorf("git credits %q in %q; the guard reads %q", line, msg, credits)
				}
			}
			if low := normalAddress(line); strings.Contains(low, "co-authored-by:claude") || strings.HasPrefix(low, "model:") {
				marked++
				if rules.aiMarked(msg) == "" {
					t.Errorf("git reads the marker %q in %q; the guard does not", line, msg)
				}
			}
		}
	}
	if credited < 50 || marked < 30 {
		t.Errorf("the messages exercise too little: %d credits, %d markers git read", credited, marked)
	}
}

// parseRules takes each kind of rule and refuses a rules file that cannot guard: no person, no marker or trailer
// outside ai-only, a seat that is a guarded person, a value on ai-only, an unknown kind.
func TestGuardRawRules(t *testing.T) {
	r, err := parseRules("# a comment\nperson Glenn@Example.com\nmarker Co-Authored-By:  Claude\ntrailer Model:\n")
	if err != nil || !r.people["glenn@example.com"] || len(r.markers) != 1 || r.markers[0] != "co-authored-by:claude" || len(r.keys) != 1 || r.keys[0] != "model" || r.aiOnly {
		t.Errorf("marker rules: %+v %v", r, err)
	}
	if r, err := parseRules(rawSeatRules); err != nil || !r.aiOnly || !r.seats["bot@example.com"] {
		t.Errorf("seat rules: %+v %v", r, err)
	}
	if r, err := parseRules(rawAIOnlyRules); err != nil || !r.aiOnly || len(r.seats) != 0 {
		t.Errorf("ai-only rules: %+v %v", r, err)
	}
	for name, text := range map[string]string{
		"no person":            "marker claude\n",
		"no marker":            "person glenn@example.com\n",
		"seat is a person":     "person glenn@example.com\nseat Glenn@example.com\n",
		"ai-only with a value": "person glenn@example.com\nai-only yes\n",
		"trailer with no key":  "person glenn@example.com\ntrailer\n",
		"an unknown kind":      "person glenn@example.com\nmarker claude\nseats bot@example.com\n",
	} {
		if _, err := parseRules(text); err == nil {
			t.Errorf("%s: parseRules took it", name)
		}
	}
}

// rawBatch is git cat-file --batch output for these objects, named in order.
func rawBatch(shas []string, objects ...string) string {
	var b strings.Builder
	for i, o := range objects {
		fmt.Fprintf(&b, "%s commit %d\n%s\n", shas[i], len(o), o)
	}
	return b.String()
}

// readBatch reads a long stream whole and refuses output that is short, out of order, mis-sized, over the object
// limit, not a commit, or more than was asked for; a parse error and an error of each come through.
func TestGuardRawBatch(t *testing.T) {
	a, b := strings.Repeat("a", 40), strings.Repeat("b", 40)
	obj := rawCaseObject(rawBot, rawMarked)
	var shas, objs []string
	for i := range 5000 {
		shas = append(shas, fmt.Sprintf("%040x", i))
		objs = append(objs, rawCaseObject(rawBot, strings.Repeat("x", 1000)+"\n"))
	}
	n, err := readBatch(strings.NewReader(rawBatch(shas, objs...)), shas, func(guardCommit, error) error { return nil })
	if err != nil || n != 5000 {
		t.Fatalf("a long stream: %d %v", n, err)
	}
	big := rawCaseObject(rawBot, strings.Repeat("x", maxGuardObject)+"\n")
	for name, c := range map[string]struct {
		shas []string
		out  string
	}{
		"short":         {[]string{a, b}, rawBatch([]string{a}, obj)},
		"other order":   {[]string{b}, rawBatch([]string{a}, obj)},
		"missing":       {[]string{a}, a + " missing\n"},
		"bad size":      {[]string{a}, fmt.Sprintf("%s commit %d\n%s\n", a, len(obj)+5, obj)},
		"extra":         {[]string{a}, rawBatch([]string{a, a}, obj, obj)},
		"not a commit":  {[]string{a}, strings.Replace(rawBatch([]string{a}, obj), " commit ", " blob ", 1)},
		"over the size": {[]string{a}, rawBatch([]string{a}, big)},
		"long header":   {[]string{a}, strings.Repeat("a", 10000) + "\n"},
	} {
		if _, err := readBatch(strings.NewReader(c.out), c.shas, func(guardCommit, error) error { return nil }); err == nil {
			t.Errorf("%s: readBatch passed it", name)
		}
	}
	var perr error
	if _, err := readBatch(strings.NewReader(rawBatch([]string{a}, rawCaseObject(rawGlenn+"encoding IBM037\n", rawMarked))), []string{a}, func(_ guardCommit, err error) error {
		perr = err
		return nil
	}); err != nil || perr == nil || !strings.Contains(perr.Error(), "IBM037") {
		t.Errorf("the parse error: %v %v", err, perr)
	}
	stop := errors.New("stop")
	if n, err := readBatch(strings.NewReader(rawBatch([]string{a, b}, obj, obj)), []string{a, b}, func(guardCommit, error) error { return stop }); err != stop || n != 1 {
		t.Errorf("each's error: %d %v", n, err)
	}
}
