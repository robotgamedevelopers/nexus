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

// Every shared case (guardraw_test.go) on a real repository, written byte for byte, through the whole guard: a pass
// passes, and a refusal, by the rule or a header that does not parse, refuses the range.
func TestGuardRawCasesOnARepository(t *testing.T) {
	for _, c := range rawCases {
		t.Run(c.name, func(t *testing.T) {
			repo, config, base := testRepo(t)
			if err := os.WriteFile(filepath.Join(config, "commit-guard"), []byte(rawCaseRulesOf(c.rules)), 0o600); err != nil {
				t.Fatal(err)
			}
			sha := testObject(t, repo, strings.Replace(c.raw, "parent "+strings.Repeat("9", 40), "parent "+base, 1))
			v, err := guardRange(t, repo, config, base)
			switch c.want {
			case "pass":
				if err != nil || !v.OK || v.Checked != 1 {
					t.Fatalf("want a pass, have %+v %v", v, err)
				}
			case "malformed":
				if err == nil || !strings.Contains(err.Error(), sha) {
					t.Fatalf("want the range refused naming %s, have %+v %v", sha, v, err)
				}
			default:
				if err != nil || v.OK || len(v.Refused) != 1 || v.Refused[0] != sha {
					t.Fatalf("want %s refused, have %+v %v", sha, v, err)
				}
			}
		})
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

// The pre-push hook under the stronger modes: under seat rules the seat's own commit passes, and a commit under any
// other address, even the guarded person's plain one, is refused naming the rule; under ai-only the guarded person's
// plain commit is refused, another address passes.
func TestGuardPrePushModes(t *testing.T) {
	repo, config, _ := testRepo(t)
	rules := filepath.Join(config, "commit-guard")
	t.Chdir(repo)
	push := func(text, sha string) error {
		t.Helper()
		if err := os.WriteFile(rules, []byte(text), 0o600); err != nil {
			t.Fatal(err)
		}
		return checkPush(rules, strings.NewReader("refs/heads/main "+sha+" refs/heads/main "+strings.Repeat("0", len(sha))+"\n"))
	}
	seat, aiOnly := "person glenn@example.com\nseat bot@example.com\n", "person glenn@example.com\nai-only\n"
	own := testCommit(t, repo, "Bot", "bot@example.com", "change\n")
	if err := push(seat, own); err != nil {
		t.Fatalf("the seat's own commit: %v", err)
	}
	if err := push(aiOnly, own); err != nil {
		t.Fatalf("another address under ai-only: %v", err)
	}
	other := testCommit(t, repo, "Bob", "bob@example.com", "change\n")
	if err := push(seat, other); err == nil || !strings.Contains(err.Error(), "seat rule") || !strings.Contains(err.Error(), other) {
		t.Fatalf("another address under seat rules: %v", err)
	}
	plain := testCommit(t, repo, "Glenn", "glenn@example.com", "docs: a typo\n")
	if err := push(aiOnly, plain); err == nil || !strings.Contains(err.Error(), "ai-only rule") || !strings.Contains(err.Error(), plain) {
		t.Fatalf("the guarded person's plain commit under ai-only: %v", err)
	}
	if err := push("person glenn@example.com\nmarker co-authored-by: claude\n", plain); err != nil {
		t.Fatalf("the guarded person's plain commit under marker rules: %v", err)
	}
}

// The guard reads every trailer git reads (trailerDifferential), against /usr/bin/git interpret-trailers, run with no
// configuration; skipped where there is no git.
func TestGuardTrailersMatchGit(t *testing.T) {
	if _, err := os.Stat("/usr/bin/git"); err != nil {
		t.Skip("no /usr/bin/git")
	}
	dir := t.TempDir()
	trailerDifferential(t, func(msg string) (string, error) {
		cmd := exec.Command("/usr/bin/git", "interpret-trailers", "--parse")
		cmd.Dir = dir
		cmd.Env = []string{"PATH=/usr/bin:/bin", "HOME=" + dir, "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null"}
		cmd.Stdin = strings.NewReader(msg)
		out, err := cmd.Output()
		return string(out), err
	})
}

// A commit that adds, changes or removes a .mailmap, at any depth and in any case, or merges one in, is refused when
// it is marked; the same commits unmarked pass.
func TestGuardRefusesMailmapChanges(t *testing.T) {
	for _, marked := range []bool{true, false} {
		repo, config, base := testRepo(t)
		msg := "people\n"
		if marked {
			msg = testMarked
		}
		write := func(path, text string) string {
			t.Helper()
			if err := os.MkdirAll(filepath.Dir(filepath.Join(repo, path)), 0o755); err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(filepath.Join(repo, path), []byte(text), 0o644); err != nil {
				t.Fatal(err)
			}
			testGit(t, repo, "", "add", "-A")
			return testCommit(t, repo, "Bot", "bot@example.com", msg)
		}
		added := write(".mailmap", "Glenn <glenn@example.com> <bot@example.com>\n")
		changed := write(".mailmap", "Glenn <glenn@example.com> <other@example.com>\n")
		nested := write("docs/.MailMap", "x\n")
		if err := os.Remove(filepath.Join(repo, ".mailmap")); err != nil {
			t.Fatal(err)
		}
		removed := write("unrelated", "y\n")
		testGit(t, repo, "", "checkout", "-q", "-b", "side", base)
		write(".mailmap", "z\n")
		testGit(t, repo, "", "checkout", "-q", "main")
		testGit(t, repo, "", "-c", "user.name=Bot", "-c", "user.email=bot@example.com", "merge", "-q", "--no-ff", "-m", msg, "side")
		merge := testGit(t, repo, "", "rev-parse", "HEAD")
		v, err := guardRange(t, repo, config, base)
		if err != nil {
			t.Fatalf("marked %v: %v", marked, err)
		}
		if !marked {
			if !v.OK || v.Checked != 6 {
				t.Fatalf("unmarked: %+v", v)
			}
			continue
		}
		side := testGit(t, repo, "", "rev-parse", "side")
		want := map[string]bool{added: true, changed: true, nested: true, removed: true, side: true, merge: true}
		if v.OK || v.Checked != 6 || len(v.Refused) != len(want) {
			t.Fatalf("marked: %+v, want %d refused", v, len(want))
		}
		for _, sha := range v.Refused {
			if !want[sha] {
				t.Errorf("refused %s, which is not a .mailmap change", sha)
			}
		}
	}
}

// A marked commit that changes only what a .mailmap symlink points at is refused, as is one on a tree whose
// .mailmap is a submodule or a directory, each naming the mailmap-kind rule; with a regular .mailmap it passes, and
// unmarked each passes. The .mailmap is put there by an unmarked commit outside the range.
func TestGuardRefusesMailmapKinds(t *testing.T) {
	for _, kind := range []string{"symlink", "submodule", "directory", "regular"} {
		for _, marked := range []bool{true, false} {
			repo, config, _ := testRepo(t)
			if err := os.WriteFile(filepath.Join(repo, "people"), []byte("Glenn <glenn@example.com> <bot@example.com>\n"), 0o644); err != nil {
				t.Fatal(err)
			}
			switch kind {
			case "symlink":
				if err := os.Symlink("people", filepath.Join(repo, ".mailmap")); err != nil {
					t.Fatal(err)
				}
			case "submodule": // a gitlink has no worktree path, so it goes in after add -A
			case "directory":
				if err := os.MkdirAll(filepath.Join(repo, "e", ".MailMap"), 0o755); err != nil {
					t.Fatal(err)
				}
				if err := os.WriteFile(filepath.Join(repo, "e", ".MailMap", "x"), []byte("x\n"), 0o644); err != nil {
					t.Fatal(err)
				}
			default:
				if err := os.WriteFile(filepath.Join(repo, ".mailmap"), []byte("x\n"), 0o644); err != nil {
					t.Fatal(err)
				}
			}
			testGit(t, repo, "", "add", "-A")
			if kind == "submodule" {
				testGit(t, repo, "", "update-index", "--add", "--cacheinfo", "160000,"+testGit(t, repo, "", "rev-parse", "HEAD")+",d/.MAILMAP")
			}
			setup := testCommit(t, repo, "Bot", "bot@example.com", "people\n")
			if err := os.WriteFile(filepath.Join(repo, "people"), []byte("Glenn <glenn@example.com> <other@example.com>\n"), 0o644); err != nil {
				t.Fatal(err)
			}
			testGit(t, repo, "", "add", "people")
			msg := "people\n"
			if marked {
				msg = testMarked
			}
			sha := testCommit(t, repo, "Bot", "bot@example.com", msg)
			v, err := guardRange(t, repo, config, setup)
			if err != nil {
				t.Fatalf("%s, marked %v: %v", kind, marked, err)
			}
			if refuse := marked && kind != "regular"; refuse != !v.OK || (refuse && (len(v.Refused) != 1 || v.Refused[0] != sha)) {
				t.Errorf("%s, marked %v: %+v", kind, marked, v)
			}
			if marked && kind != "regular" {
				t.Chdir(repo)
				err := checkPush(filepath.Join(config, "commit-guard"), strings.NewReader("refs/heads/main "+sha+" refs/heads/main "+setup+"\n"))
				if err == nil || !strings.Contains(err.Error(), sha+": its tree holds a .mailmap that is not a regular file (mailmap-kind rule)") {
					t.Errorf("%s at the push: %v", kind, err)
				}
			}
		}
	}
}
