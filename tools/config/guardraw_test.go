package main

// guardraw_test.go holds guardraw.go to its cases. Like guardraw.go it is kept byte for byte the same in
// robotgamedevelopers/nexus (tools/config) and mas-bandwidth/nova-tools (cmd/nova-fleet): change both together.

import (
	"errors"
	"fmt"
	"strings"
	"testing"
)

const rawCaseRules = "person glenn@example.com\nperson Alice@Example.ORG\nmarker co-authored-by: claude\n"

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

// rawCases are every case the guard rules on: pass, refuse (the rule refuses it, trailer saying the guarded address
// sits in a credit trailer alone) or malformed (its headers do not parse, refusing it).
var rawCases = []struct {
	name, raw, want string
}{
	{"seat's marked commit", rawCaseObject(rawBot, rawMarked), "pass"},
	{"guarded person's plain commit", rawCaseObject(rawGlenn, "docs: a typo\n"), "pass"},
	{"seat's marked commit, other co-author", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Bob <bob@example.com>\n"), "pass"},
	{"guarded co-author, no marker", rawCaseObject(rawBot, "change\n\nCo-authored-by: Glenn <glenn@example.com>\n"), "pass"},
	{"UTF-8 header and gpgsig continuation", rawCaseObject(rawBot+"encoding utf-8\ngpgsig -----BEGIN SSH SIGNATURE-----\n U1NIU0lH\n \n -----END SSH SIGNATURE-----\n", rawMarked), "pass"},
	{"empty message", rawCaseObject(rawBot, ""), "pass"},

	{"guarded author", rawCaseObject("author Glenn <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "refuse"},
	{"guarded committer, other case", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Glenn <GLENN@Example.COM> 1 +0000\n", rawMarked), "refuse"},
	{"guarded rule in other case", rawCaseObject("author Alice <alice@example.org> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "refuse"},
	{"guarded co-author", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <glenn@example.com>\n"), "trailer"},
	{"folded co-author", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn\n <glenn@example.com>\n"), "trailer"},
	{"co-author empty, its value tab-continued", rawCaseObject(rawBot, rawMarked+"Co-authored-by:\n\tGlenn <glenn@example.com>\n"), "trailer"},
	{"co-author folded inside the address", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <glenn@exa\n\tmple.com>\n"), "trailer"},
	{"co-author with two mails", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <a@b> <glenn@example.com>\n"), "trailer"},
	{"co-author in double brackets", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn <<glenn@example.com>>\n"), "trailer"},
	{"co-author padded in its brackets", rawCaseObject(rawBot, rawMarked+"Co-authored-by: Glenn < glenn@example.com >\n"), "trailer"},
	{"co-author with no brackets", rawCaseObject(rawBot, rawMarked+"Co-authored-by: glenn@example.com\n"), "trailer"},
	{"co-author key in capitals", rawCaseObject(rawBot, rawMarked+"CO-AUTHORED-BY: Glenn <Glenn@Example.com>\n"), "trailer"},
	{"co-author key spaced from its colon", rawCaseObject(rawBot, rawMarked+"Co-authored-by : Glenn <glenn@example.com>\n"), "trailer"},
	{"co-author outside the last paragraph", rawCaseObject(rawBot, "change\n\nCo-authored-by: Glenn <glenn@example.com>\n\n"+rawCaseMarker+"\n"), "trailer"},
	{"guarded Signed-off-by", rawCaseObject(rawBot, rawMarked+"Signed-off-by: Glenn <glenn@example.com>\n"), "trailer"},
	{"guarded on-behalf-of", rawCaseObject(rawBot, rawMarked+"on-behalf-of: @org <glenn@example.com>\n"), "trailer"},

	{"IBM037", rawCaseObject(rawGlenn+"encoding IBM037\n", rawMarked), "malformed"},
	{"duplicate author", rawCaseObject("author Glenn <glenn@example.com> 1 +0000\nauthor Bot <bot@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed"},
	{"duplicate committer", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Glenn <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed"},
	{"two mails", rawCaseObject("author Bot <bot@example.com> <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed"},
	{"duplicate encoding", rawCaseObject(rawGlenn+"encoding IBM037\nencoding UTF-8\n", rawMarked), "malformed"},
	{"no author", rawCaseObject("committer Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed"},
	{"continued author", rawCaseObject("author Bot <bot@example.com> 1 +0000\n glenn@example.com\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed"},
	{"NUL in a header", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Bot <bot@example.com\x00> 1 +0000\n", rawMarked), "malformed"},
	{"author mail padded before", rawCaseObject("author Glenn < glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed"},
	{"committer mail padded after", rawCaseObject("author Bot <bot@example.com> 1 +0000\ncommitter Glenn <glenn@example.com > 1 +0000\n", rawMarked), "malformed"},
	{"tab inside a mail", rawCaseObject("author Bot <bot@exa\tmple.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n", rawMarked), "malformed"},
}

func TestGuardRawCases(t *testing.T) {
	rules, err := parseRules(rawCaseRules)
	if err != nil {
		t.Fatal(err)
	}
	for _, c := range rawCases {
		commit, err := parseRawCommit("1111111111111111111111111111111111111111", []byte(c.raw))
		got := "pass"
		if err != nil {
			got = "malformed"
		} else if m, trailer := rules.judge(commit); m != "" && trailer {
			got = "trailer"
		} else if m != "" {
			got = "refuse"
		}
		if got != c.want {
			t.Errorf("%s: %s, want %s (parse error %v)", c.name, got, c.want, err)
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
