package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// guard_test.go holds the commit guard to the raw commit object on real local repositories: no network.

const testGuardRules = "person glenn@example.com\nmarker co-authored-by: claude\n"

const testMarked = "change\n\nCo-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n"

func testGit(t *testing.T, dir, stdin string, args ...string) string {
	t.Helper()
	cmd := exec.Command("/usr/bin/git", args...)
	cmd.Dir = dir
	cmd.Env = []string{"PATH=/usr/bin:/bin", "HOME=" + dir, "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null", "GIT_TERMINAL_PROMPT=0"}
	cmd.Stdin = strings.NewReader(stdin)
	out, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("git %v: %v\n%s", args, err, out)
	}
	return strings.TrimSpace(string(out))
}

// testRepo is a repository with one unmarked base commit, and the fleet-config directory holding the rules.
func testRepo(t *testing.T) (repo, config, base string) {
	t.Helper()
	repo, config = t.TempDir(), t.TempDir()
	if err := os.WriteFile(filepath.Join(config, "commit-guard"), []byte(testGuardRules), 0o600); err != nil {
		t.Fatal(err)
	}
	testGit(t, repo, "", "init", "-q", "-b", "main")
	return repo, config, testCommit(t, repo, "Bot", "bot@example.com", "base\n")
}

func testCommit(t *testing.T, repo, name, mail, msg string, config ...string) string {
	t.Helper()
	args := []string{"-c", "user.name=" + name, "-c", "user.email=" + mail}
	for _, c := range config {
		args = append(args, "-c", c)
	}
	testGit(t, repo, "", append(args, "commit", "-q", "--allow-empty", "-m", msg)...)
	return testGit(t, repo, "", "rev-parse", "HEAD")
}

// testObject writes a commit object as given, byte for byte (hash-object --literally skips git's own checks), and
// moves main to it.
func testObject(t *testing.T, repo, raw string) string {
	t.Helper()
	sha := testGit(t, repo, raw, "hash-object", "-t", "commit", "-w", "--literally", "--stdin")
	testGit(t, repo, "", "update-ref", "refs/heads/main", sha)
	return sha
}

type guardVerdict struct {
	OK      bool     `json:"ok"`
	Checked int      `json:"checked"`
	Refused []string `json:"refused"`
}

// guardRange is checkCommits on base..HEAD: its verdict, or the error that refused the range whole.
func guardRange(t *testing.T, repo, config, base string) (guardVerdict, error) {
	t.Helper()
	var out bytes.Buffer
	var v guardVerdict
	if err := checkCommits(config, repo, base+"..HEAD", &out); err != nil {
		return v, err
	}
	if err := json.Unmarshal(out.Bytes(), &v); err != nil {
		t.Fatalf("verdict %q: %v", out.String(), err)
	}
	return v, nil
}

// requireRefused fails t when the range passed whole.
func requireRefused(t *testing.T, v guardVerdict, err error, why string) {
	t.Helper()
	if err == nil && v.OK {
		t.Fatalf("%s: the guard passed it (checked %d)", why, v.Checked)
	}
}

// The controls: a marked commit under the guarded address is refused; the person's own plain commit and a marked
// commit under another address pass.
func TestGuardControls(t *testing.T) {
	repo, config, base := testRepo(t)
	testCommit(t, repo, "Glenn", "glenn@example.com", "docs: a typo\n")
	testCommit(t, repo, "Bot", "bot@example.com", testMarked)
	if v, err := guardRange(t, repo, config, base); err != nil || !v.OK || v.Checked != 2 {
		t.Fatalf("plain and seat commits: %+v %v", v, err)
	}
	marked := testCommit(t, repo, "Glenn", "Glenn@Example.com", testMarked)
	v, err := guardRange(t, repo, config, base)
	if err != nil || v.OK || v.Checked != 3 || len(v.Refused) != 1 || v.Refused[0] != marked {
		t.Fatalf("marked guarded commit: %+v %v", v, err)
	}
}

// Reversed witness: under i18n.commitEncoding=IBM037 git log re-encodes the commit from EBCDIC, %ae comes back
// empty and the old guard passed it; the raw object names the guarded address, and the guard refuses it.
func TestGuardRefusesIBM037Commit(t *testing.T) {
	repo, config, base := testRepo(t)
	sha := testCommit(t, repo, "Glenn", "glenn@example.com", testMarked, "i18n.commitEncoding=IBM037")
	if raw := testGit(t, repo, "", "cat-file", "commit", sha); !strings.Contains(raw, "\nencoding IBM037\n") {
		t.Fatalf("the witness has no IBM037 header:\n%s", raw)
	}
	if ae := testGit(t, repo, "", "log", "-1", "--format=%ae", sha); ae == "glenn@example.com" {
		t.Fatalf("this git does not re-encode %%ae (%q): the witness shows nothing", ae)
	}
	v, err := guardRange(t, repo, config, base)
	requireRefused(t, v, err, "IBM037 commit")
	if err == nil || !strings.Contains(err.Error(), "IBM037") {
		t.Fatalf("want the encoding named in the refusal, have %+v %v", v, err)
	}
}

// A commit whose encoding header says UTF-8 reads as its bytes, so it is judged, not refused for its header.
func TestGuardReadsUTF8EncodingHeader(t *testing.T) {
	repo, config, base := testRepo(t)
	tree := testGit(t, repo, "", "rev-parse", "HEAD^{tree}")
	raw := fmt.Sprintf("tree %s\nparent %s\nauthor Bot <bot@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\nencoding UTF-8\n\n%s", tree, base, testMarked)
	testObject(t, repo, raw)
	if v, err := guardRange(t, repo, config, base); err != nil || !v.OK || v.Checked != 1 {
		t.Fatalf("UTF-8 header: %+v %v", v, err)
	}
}

// Reversed witnesses on hand-written objects git log reads as another identity than the raw bytes hold: a second
// author or committer line (git log shows the last), an ident with two mails (git log shows the first), a second
// encoding line, a missing author and an author line continued onto the next. Each passed the old guard and is
// refused.
func TestGuardRefusesMalformedHeaders(t *testing.T) {
	cases := map[string]string{
		"duplicate author":    "author Glenn <glenn@example.com> 1 +0000\nauthor Bot <bot@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n",
		"duplicate committer": "author Bot <bot@example.com> 1 +0000\ncommitter Glenn <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n",
		"two mails":           "author Bot <bot@example.com> <glenn@example.com> 1 +0000\ncommitter Bot <bot@example.com> 1 +0000\n",
		"no author":           "committer Bot <bot@example.com> 1 +0000\n",
		"duplicate encoding":  "author Glenn <glenn@example.com> 1 +0000\ncommitter Glenn <glenn@example.com> 1 +0000\nencoding IBM037\nencoding UTF-8\n",
		"continued author":    "author Bot <bot@example.com> 1 +0000\n glenn@example.com\ncommitter Bot <bot@example.com> 1 +0000\n",
	}
	for name, idents := range cases {
		t.Run(name, func(t *testing.T) {
			repo, config, base := testRepo(t)
			tree := testGit(t, repo, "", "rev-parse", "HEAD^{tree}")
			testObject(t, repo, fmt.Sprintf("tree %s\nparent %s\n%s\n%s", tree, base, idents, testMarked))
			v, err := guardRange(t, repo, config, base)
			requireRefused(t, v, err, name)
		})
	}
}

// Reversed witness: a marked commit under the seat's own address whose Co-authored-by trailer names the guarded
// person puts that person's identity on an AI's commit; the old guard read only author and committer.
func TestGuardRefusesGuardedCoauthor(t *testing.T) {
	repo, config, base := testRepo(t)
	sha := testCommit(t, repo, "Bot", "bot@example.com", testMarked+"Co-authored-by: Glenn <GLENN@example.com>\n")
	v, err := guardRange(t, repo, config, base)
	if err != nil || v.OK || len(v.Refused) != 1 || v.Refused[0] != sha {
		t.Fatalf("guarded co-author: %+v %v", v, err)
	}
}

// A long field and a range of over a thousand commits are read whole: the marked commit at the bottom is still found.
func TestGuardReadsLongRanges(t *testing.T) {
	repo, config, base := testRepo(t)
	marked := testCommit(t, repo, "Glenn", "glenn@example.com", testMarked)
	testCommit(t, repo, strings.Repeat("x", 70000), "bot@example.com", "padded\n")
	var stream strings.Builder
	for i := range 1100 {
		from := "main^0"
		if i > 0 {
			from = fmt.Sprintf(":%d", i)
		}
		fmt.Fprintf(&stream, "commit refs/heads/main\nmark :%d\ncommitter Bot <bot@example.com> %d +0000\ndata 3\nc%d\nfrom %s\n\n", i+1, i+1, i%10, from)
	}
	testGit(t, repo, stream.String(), "fast-import", "--quiet", "--force")
	v, err := guardRange(t, repo, config, base)
	if err != nil || v.OK || v.Checked != 1102 || len(v.Refused) != 1 || v.Refused[0] != marked {
		t.Fatalf("long range: %+v %v", v, err)
	}
}

// parseBatch refuses cat-file output that is short, out of order, mis-sized or carries more than was asked for.
func TestParseBatchRefusesBadOutput(t *testing.T) {
	a, b := strings.Repeat("a", 40), strings.Repeat("b", 40)
	obj := "tree " + a + "\nauthor A <a@x> 1 +0000\ncommitter A <a@x> 1 +0000\n\nm\n"
	one := fmt.Sprintf("%s commit %d\n%s\n", a, len(obj), obj)
	if cs, err := parseBatch([]string{a}, []byte(one)); err != nil || len(cs) != 1 || cs[0].authorMail != "a@x" {
		t.Fatalf("good output: %+v %v", cs, err)
	}
	for name, c := range map[string]struct {
		shas []string
		out  string
	}{
		"short":       {[]string{a, b}, one},
		"other order": {[]string{b}, one},
		"missing":     {[]string{a}, a + " missing\n"},
		"bad size":    {[]string{a}, fmt.Sprintf("%s commit %d\n%s\n", a, len(obj)+5, obj)},
		"extra":       {[]string{a}, one + one},
		"not commit":  {[]string{a}, fmt.Sprintf("%s blob %d\n%s\n", a, len(obj), obj)},
	} {
		if _, err := parseBatch(c.shas, []byte(c.out)); err == nil {
			t.Errorf("%s: parseBatch passed it", name)
		}
	}
}
