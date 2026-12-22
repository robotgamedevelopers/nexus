package main

import (
	"os"
	"path/filepath"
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
	assert.Equal(t, []string{"READ0=/r/one", "WRITE0=/w/job", "WRITE1=/w/data", "HELD0=/w/data", "HELD1=/w/job"}, params)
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

// TestDarwinNoSecurityServer: com.apple.SecurityServer (securityd / user Keychain IPC) must not
// be granted in the Darwin SBPL profile, while com.apple.trustd.agent stays for TLS trust.
func TestDarwinNoSecurityServer(t *testing.T) {
	t.Parallel()
	w, bad := build(spec{argv: []string{"/bin/sh"}}, "darwin")
	require.Empty(t, bad)
	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	assert.NotContains(t, text, "com.apple.SecurityServer", "SecurityServer Mach lookup must be removed")
	assert.Contains(t, text, "com.apple.trustd.agent", "trustd.agent stays for TLS trust evaluation")
}

// TestDarwinHoldsEachWriteRoot: after every grant, the profile denies removing or renaming each --write directory by
// its own name, so the name the wall grants stays the directory it granted; a wall that writes nothing holds nothing.
func TestDarwinHoldsEachWriteRoot(t *testing.T) {
	t.Parallel()
	text, params, err := darwinProfile(darwinWall())
	require.NoError(t, err)
	got := lines(text)
	lastAllow, firstHeld := -1, -1
	for i, l := range got {
		if strings.HasPrefix(l, "(allow ") {
			lastAllow = i
		}
		if strings.HasPrefix(l, "(deny file-write-unlink ") && firstHeld < 0 {
			firstHeld = i
		}
	}
	require.GreaterOrEqual(t, firstHeld, 0, "a --write is held")
	assert.Greater(t, firstHeld, lastAllow, "after every grant, so none takes it back")
	assert.Contains(t, got, `(deny file-write-unlink (literal (param "HELD0")))`)
	assert.Contains(t, got, `(deny file-write-unlink (literal (param "HELD1")))`)
	assert.Contains(t, params, "HELD0=/w/data")
	assert.Contains(t, params, "HELD1=/w/job")
	for _, l := range got {
		assert.NotContains(t, l, "file-write-unlink (subpath", "only the name itself: what is inside stays the command's to delete")
	}
	w := darwinWall()
	w.writes = nil
	text, params, err = darwinProfile(w)
	require.NoError(t, err)
	assert.NotContains(t, text, "file-write-unlink")
	for _, p := range params {
		assert.NotContains(t, p, "HELD")
	}
}

// TestHeldNames: each --write, and each directory between a --write and a path the wall names inside it (another
// --write, a --deny, a --deny-write, a --deny-sockets). Never the denied path itself (its own rule denies more), a
// --read, or anything outside every --write.
func TestHeldNames(t *testing.T) {
	t.Parallel()
	w := &wall{
		writes:      []string{"/w", "/w/a/b/c", "/tmp/t"},
		reads:       []string{"/w/r/deep", "/elsewhere"},
		denies:      []string{"/w/x/keep", "/other/keep"},
		denyWrites:  []string{"/w/.git/config", "/w/.git/hooks"},
		denySockets: []string{"/w/s/t"},
	}
	assert.Equal(t, []string{"/tmp/t", "/w", "/w/.git", "/w/a", "/w/a/b", "/w/a/b/c", "/w/s", "/w/x"}, heldNames(w))
	assert.Empty(t, heldNames(&wall{reads: []string{"/r"}, denies: []string{"/r/keep"}}), "no --write, nothing held")
	assert.Equal(t, []string{"/w"}, heldNames(&wall{writes: []string{"/w"}, denies: []string{"/wide/keep", "/w"}}),
		"a path that only shares the root's first letters is not inside it")
}
