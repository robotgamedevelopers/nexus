package main

import (
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func darwinWall() *wall {
	return &wall{reads: []string{"/r/one"}, writes: []string{"/w/job", "/w/data"}, optRoots: []string{"/Applications/Xcode.app/Contents"}}
}

func lines(s string) []string {
	var out []string
	for _, l := range strings.Split(s, "\n") {
		if l != "" && !strings.HasPrefix(l, ";;") {
			out = append(out, l)
		}
	}
	return out
}

func TestDarwinProfileGrants(t *testing.T) {
	t.Parallel()
	text, params, err := darwinProfile(darwinWall())
	require.NoError(t, err)
	got := lines(text)
	assert.Contains(t, got, `(allow file-read* (subpath (param "READ0")))`)
	assert.Contains(t, got, `(allow file-read* file-write* (subpath (param "WRITE1")))`)
	assert.Contains(t, got, `(allow network-outbound (subpath (param "WRITE0")))`, "a socket inside a --write is reachable")
	assert.Contains(t, got, `(allow file-read* (subpath "/Applications/Xcode.app/Contents"))`)
	assert.Contains(t, got, `(allow file-read-metadata (literal "/w"))`)
	assert.Contains(t, got, `(allow file-read-metadata (literal "/Applications"))`)
	assert.Contains(t, got, `(allow network-outbound (remote ip) (literal "/private/var/run/mDNSResponder"))`)
	assert.NotContains(t, got, "(allow network*)", "network* would grant every unix socket on the machine")
	assert.Equal(t, []string{"READ0=/r/one", "WRITE0=/w/job", "WRITE1=/w/data"}, params)
	for _, l := range got {
		assert.NotContains(t, l, "@@", "every marker is filled")
		assert.NotContains(t, l, "/w/job", "a caller path that is not an ancestor enters only as a param")
	}
	assert.NotContains(t, text, "AGXDeviceUserClient", "the GPU is closed by default")
}

func TestDarwinNetDeny(t *testing.T) {
	t.Parallel()
	w := darwinWall()
	w.netDeny = true
	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	assert.NotContains(t, text, "mDNSResponder", "the resolver goes with the network")
	assert.NotContains(t, text, "(remote ip)")
	w.netPorts = []uint16{11434}
	text, _, err = darwinProfile(w)
	require.NoError(t, err)
	assert.Contains(t, lines(text), `(allow network-outbound (remote ip "localhost:11434"))`)
}

func TestDarwinGPUAndLinks(t *testing.T) {
	t.Parallel()
	w := darwinWall()
	w.gpu = true
	w.linkSpellings = []string{"/w/alias"}
	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	assert.Contains(t, text, `(iokit-user-client-class "AGXDeviceUserClient" "IOSurfaceRootUserClient")`)
	assert.Contains(t, text, `"com.apple.MTLCompilerService"`)
	assert.Contains(t, lines(text), `(allow file-read* (literal "/w/alias"))`)
}

// A literal carries the path's own UTF-8: the profile language has no \u escape,
// so a no-break space must reach it as the character, as it does in a -D param.
func TestDarwinLiteralsCarryThePathAsWritten(t *testing.T) {
	t.Parallel()
	w := &wall{reads: []string{"/r/nb sp/a"}, optRoots: []string{"/o/x y"}, linkSpellings: []string{"/l/nb link"}}
	text, params, err := darwinProfile(w)
	require.NoError(t, err)
	got := lines(text)
	assert.Contains(t, got, "(allow file-read-metadata (literal \"/r/nb sp\"))")
	assert.Contains(t, got, "(allow file-read* (subpath \"/o/x y\"))")
	assert.Contains(t, got, "(allow file-read* (literal \"/l/nb link\"))")
	assert.NotContains(t, text, `\u`, "no Go escape reaches the profile")
	assert.Equal(t, []string{"READ0=/r/nb sp/a"}, params)
}

// A developer directory with parentheses in its name, as a versioned Xcode has, is
// granted: inside a quoted literal they are plain characters.
func TestDarwinDeveloperDirWithParenthesesIsGranted(t *testing.T) {
	t.Parallel()
	dir, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	app := filepath.Join(dir, "Xcode (16.2).app", "Contents")
	require.NoError(t, os.MkdirAll(filepath.Join(app, "Developer"), 0o755))
	link := filepath.Join(dir, "xcode_select_link")
	require.NoError(t, os.Symlink(filepath.Join(app, "Developer"), link))
	text, _, err := darwinProfile(&wall{optRoots: developerDir(link)})
	require.NoError(t, err)
	assert.Contains(t, lines(text), "(allow file-read* (subpath \""+app+"\"))")
}

func TestDarwinRootsMatchTheTemplate(t *testing.T) {
	t.Parallel()
	text, _, err := darwinProfile(&wall{})
	require.NoError(t, err)
	for _, r := range darwinRoots {
		assert.Contains(t, lines(text), `(allow file-read* (subpath "`+r+`"))`, "a command under a root needs no --read only if the profile grants it")
	}
	for _, m := range []string{"@@SYSTEMROOTS@@", "@@OPTROOTS@@", "@@ANCESTORS@@", "@@READS@@", "@@WRITES@@", "@@NET@@"} {
		assert.Contains(t, strings.Split(darwinTemplate, "\n"), m)
	}
	assert.Contains(t, darwinTemplate, "(deny default (with no-report))")
}

func TestAncestors(t *testing.T) {
	t.Parallel()
	assert.Equal(t, []string{"/a", "/a/b"}, ancestors("/a/b/c", "/a/b/"))
	assert.Empty(t, ancestors("/a"), `"/" is granted elsewhere`)
}

// A caller that names an outer wall (an AI's nexus_sandbox grants, through nexus-nova) gets no unix socket at all,
// even inside a --write, as on Linux: its grants may hold another session's sockets, the ssh agent's or tmux's. A
// caller that names none (project_shell, which reaches its own GitHub grant's sockets so) keeps the reach inside its
// --writes.
func TestDarwinNoUnixSocketUnderAnOuterWall(t *testing.T) {
	t.Parallel()
	job, _ := dirs(t)
	profile := func(env []string) string {
		w, _, bad := parseAndBuild([]string{"--write", job, "--", "/bin/sh"}, env)
		require.Empty(t, bad)
		text, _, err := darwinProfile(w)
		require.NoError(t, err)
		return text
	}
	walled := profile([]string{"HOME=/nowhere", "NEXUS_WALL_READ=" + job, "NEXUS_WALL_WRITE=" + job})
	assert.Contains(t, lines(walled), `(allow file-read* file-write* (subpath (param "WRITE0")))`)
	for _, l := range lines(walled) {
		assert.NotContains(t, l, "network-outbound (subpath", "no unix socket inside a --write under an outer wall")
		assert.NotContains(t, l, "unix-socket")
	}
	assert.Contains(t, lines(profile([]string{"HOME=/nowhere"})), `(allow network-outbound (subpath (param "WRITE0")))`,
		"without an outer wall a socket inside a --write is reachable")
}

// TestDarwinDenyWinsOverEveryGrant: a --deny inside a --write is denied last in the profile, so no grant above reaches
// it, as given and as it resolves; a directory beside it stays granted.
func TestDarwinDenyWinsOverEveryGrant(t *testing.T) {
	t.Parallel()
	job, other := dirs(t)
	keep := mkdir(t, job, "keep")
	link := filepath.Join(other, "keep-link")
	require.NoError(t, os.Symlink(keep, link))
	w, bad := build(spec{writes: []string{job}, denies: []string{keep, link}, denyWrites: []string{filepath.Join(job, ".git/config")}, argv: []string{"/bin/sh"}}, "darwin")
	require.Empty(t, bad)
	text, params, err := darwinProfile(w)
	require.NoError(t, err)
	got := lines(text)
	assert.Equal(t, `(deny file-read* file-write* process-exec* network-outbound (subpath (param "DENY1")))`, got[len(got)-1],
		"the denies come last, so they win")
	assert.Contains(t, got, `(deny file-write* (subpath (param "DENYWRITE0")))`)
	assert.Contains(t, got, `(deny file-read* file-write* process-exec* network-outbound (subpath (param "DENY0")))`)
	assert.Contains(t, params, "DENYWRITE0="+filepath.Join(job, ".git/config"))
	assert.Contains(t, params, "DENY0="+keep)
	assert.Contains(t, params, "DENY1="+link)
	assert.Contains(t, params, "WRITE0="+job)
	assert.Len(t, w.denies, 2, "the link and what it resolves to, once each")
}

// TestDenySocketsKeepsTheWriteAndClosesItsSockets: --deny-sockets takes back only the unix sockets of a --write, last,
// so a shared directory (project_shell's /tmp, where tmux's and the ssh agent's sockets are) is written but none of its
// sockets is reached; its files stay readable and writable.
func TestDenySocketsKeepsTheWriteAndClosesItsSockets(t *testing.T) {
	job := t.TempDir()
	job, _ = filepath.EvalSymlinks(job)
	w, bad := build(spec{writes: []string{job}, denySockets: []string{job}, argv: []string{"/bin/sh"}}, "darwin")
	require.Empty(t, bad)
	text, params, err := darwinProfile(w)
	require.NoError(t, err)
	got := strings.Split(strings.TrimSpace(text), "\n")
	assert.Equal(t, `(deny network-outbound (subpath (param "NOSOCK0")))`, got[len(got)-1], "last, so it wins over the --write's")
	assert.Contains(t, got, `(allow file-read* file-write* (subpath (param "WRITE0")))`)
	assert.Contains(t, params, "NOSOCK0="+job)
}

// modelSystemRoots reads MCSystemRoots, the allow-list's system roots, from models/MCProcessWall.tla.
func modelSystemRoots(t *testing.T) []string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("..", "..", "models", "MCProcessWall.tla"))
	require.NoError(t, err)
	text := string(b)
	at := strings.Index(text, "MCSystemRoots == {")
	require.GreaterOrEqual(t, at, 0, "MCProcessWall.tla defines MCSystemRoots")
	end := strings.Index(text[at:], "}")
	var out []string
	for _, f := range strings.Split(text[at+len("MCSystemRoots == {"):at+end], ",") {
		if s := strings.Trim(strings.TrimSpace(f), `"`); s != "" {
			out = append(out, s)
		}
	}
	return out
}

// The wall's system roots are the model's, entry for entry (models/ProcessWall.tla): the model checks the list the
// code grants, never another, and the list holds neither /System nor /Library whole (the 2026-11-30 wall, witness
// WProcessWallWholeSystem) nor anything under /Users or /Volumes.
func TestDarwinRootsAreTheModels(t *testing.T) {
	t.Parallel()
	assert.ElementsMatch(t, modelSystemRoots(t), darwinRoots)
	for _, r := range darwinRoots {
		assert.NotContains(t, []string{"/", "/System", "/Library", "/Users", "/Volumes", "/private", "/System/Volumes/Data", "/Applications"}, r)
		assert.False(t, underAny(r, []string{"/Users", "/Volumes", "/System/Volumes/Data"}), "%s is a person's data", r)
	}
}

// TestDarwinDenyIntermediateAncestorsBlockRename: a --deny or --deny-sockets nested >= 2 levels
// below a --write grant must emit (deny file-write-unlink (literal "...")) on every intermediate
// ancestor between the write root and the denied path so rename() cannot relocate the denied
// subtree out from under (subpath ...).
func TestDarwinDenyIntermediateAncestorsBlockRename(t *testing.T) {
	t.Parallel()
	root := t.TempDir()
	root, err := filepath.EvalSymlinks(root)
	require.NoError(t, err)

	deepDeny := filepath.Join(root, "a", "b", "secret")
	deepSock := filepath.Join(root, "x", "socks")
	directDeny := filepath.Join(root, "direct")

	w, bad := build(spec{
		writes:      []string{root},
		denies:      []string{deepDeny, directDeny},
		denySockets: []string{deepSock},
		argv:        []string{"/bin/sh"},
	}, "darwin")
	require.Empty(t, bad)

	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	got := lines(text)

	// Intermediate ancestors for deepDeny: root/a and root/a/b.
	assert.Contains(t, got, fmt.Sprintf(`(deny file-write-unlink file-write-create (literal "%s"))`, filepath.Join(root, "a")))
	assert.Contains(t, got, fmt.Sprintf(`(deny file-write-unlink file-write-create (literal "%s"))`, filepath.Join(root, "a", "b")))
	// Intermediate ancestor for deepSock: root/x.
	assert.Contains(t, got, fmt.Sprintf(`(deny file-write-unlink file-write-create (literal "%s"))`, filepath.Join(root, "x")))
	// The write root itself must NOT be unlinked-denied as an intermediate ancestor, nor directDeny's parent (which is root).
	assert.NotContains(t, got, fmt.Sprintf(`(deny file-write-unlink file-write-create (literal "%s"))`, root))

	// Unlink denies must appear after the --write allow so they win in SBPL evaluation.
	writeIdx := slices.Index(got, `(allow file-read* file-write* (subpath (param "WRITE0")))`)
	unlinkIdx := slices.Index(got, fmt.Sprintf(`(deny file-write-unlink file-write-create (literal "%s"))`, filepath.Join(root, "a")))
	require.GreaterOrEqual(t, writeIdx, 0)
	require.Greater(t, unlinkIdx, writeIdx, "intermediate unlink deny must come after the --write allow")
}

// TestDarwinDenySocketsBlocksSubpathUnlink: --deny-sockets must also deny file-write-unlink on
// (subpath (param "NOSOCKi")) so neither the denied directory nor a socket inside it can be
// renamed out into a writable directory.
func TestDarwinDenySocketsBlocksSubpathUnlink(t *testing.T) {
	t.Parallel()
	root := t.TempDir()
	root, err := filepath.EvalSymlinks(root)
	require.NoError(t, err)
	sockDir := mkdir(t, root, "S")

	w, bad := build(spec{
		writes:      []string{root},
		denySockets: []string{sockDir},
		argv:        []string{"/bin/sh"},
	}, "darwin")
	require.Empty(t, bad)

	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	got := lines(text)
	assert.Contains(t, got, `(deny file-write-unlink (subpath (param "NOSOCK0")))`)
	assert.Equal(t, `(deny network-outbound (subpath (param "NOSOCK0")))`, got[len(got)-1])
}

// TestDarwinDenyWorktreeFileAndMissingAncestor: when an intermediate ancestor of a denied path
// (such as .git for .git/hooks) is missing, file-write-create must be denied on the literal so
// a symlink cannot be planted there; when it is a regular file (a git worktree .git file),
// file-write* must be denied on the literal so gitdir: cannot be rewritten.
func TestDarwinDenyWorktreeFileAndMissingAncestor(t *testing.T) {
	t.Parallel()
	// Case A: absent .git directory -> block create + unlink on .git literal.
	rootMissing := t.TempDir()
	rootMissing, err := filepath.EvalSymlinks(rootMissing)
	require.NoError(t, err)
	dotGitMissing := filepath.Join(rootMissing, ".git")

	w, bad := build(spec{
		writes:     []string{rootMissing},
		denyWrites: []string{filepath.Join(dotGitMissing, "hooks")},
		argv:       []string{"/bin/sh"},
	}, "darwin")
	require.Empty(t, bad)
	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	assert.Contains(t, lines(text), fmt.Sprintf(`(deny file-write-unlink file-write-create (literal "%s"))`, dotGitMissing))

	// Case B: worktree .git regular file -> block file-write* on .git literal.
	rootWT := t.TempDir()
	rootWT, err = filepath.EvalSymlinks(rootWT)
	require.NoError(t, err)
	dotGitFile := filepath.Join(rootWT, ".git")
	require.NoError(t, os.WriteFile(dotGitFile, []byte("gitdir: /nonexistent/worktree\n"), 0o644))

	w2, bad := build(spec{
		writes:     []string{rootWT},
		denyWrites: []string{filepath.Join(dotGitFile, "hooks")},
		argv:       []string{"/bin/sh"},
	}, "darwin")
	require.Empty(t, bad)
	text2, _, err := darwinProfile(w2)
	require.NoError(t, err)
	assert.Contains(t, lines(text2), fmt.Sprintf(`(deny file-write* (literal "%s"))`, dotGitFile))
}
