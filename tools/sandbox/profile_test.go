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
	for _, r := range darwinRoots {
		assert.Contains(t, darwinTemplate, `(allow file-read* (subpath "`+r+`"))`, "a command under a root needs no --read only if the template grants it")
	}
	for _, m := range []string{"@@OPTROOTS@@", "@@ANCESTORS@@", "@@READS@@", "@@WRITES@@", "@@NET@@"} {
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
	w, bad := build(spec{writes: []string{job}, denies: []string{keep, link}, argv: []string{"/bin/sh"}}, "darwin")
	require.Empty(t, bad)
	text, params, err := darwinProfile(w)
	require.NoError(t, err)
	got := lines(text)
	assert.Equal(t, `(deny file-read* file-write* process-exec* network-outbound (subpath (param "DENY1")))`, got[len(got)-1],
		"the denies come last, so they win")
	assert.Contains(t, got, `(deny file-read* file-write* process-exec* network-outbound (subpath (param "DENY0")))`)
	assert.Contains(t, params, "DENY0="+keep)
	assert.Contains(t, params, "DENY1="+link)
	assert.Contains(t, params, "WRITE0="+job)
	assert.Len(t, w.denies, 2, "the link and what it resolves to, once each")
}

// TestDarwinWriteFilesReachesNoUnixSocket: a --write-files (project_shell's /tmp) is written as a --write is, but no
// unix socket in it is reachable: /tmp holds the ssh agent's, tmux's and other sessions' sockets. It comes after every
// --write, so a run still starts in the first --write, and a directory named both ways keeps no socket reach.
func TestDarwinWriteFilesReachesNoUnixSocket(t *testing.T) {
	t.Parallel()
	job, shared := dirs(t)
	w, _, bad := parseAndBuild([]string{"--write-files", shared, "--write", job, "--", "/bin/sh"}, []string{"HOME=/nowhere"})
	require.Empty(t, bad)
	assert.Equal(t, []string{job, shared}, w.writes)
	assert.Equal(t, []string{shared}, w.fileOnly)
	text, params, err := darwinProfile(w)
	require.NoError(t, err)
	got := lines(text)
	assert.Equal(t, []string{"WRITE0=" + job, "WRITE1=" + shared}, params)
	assert.Contains(t, got, `(allow file-read* file-write* (subpath (param "WRITE1")))`, "the shared directory is written")
	assert.Contains(t, got, `(allow network-outbound (subpath (param "WRITE0")))`, "a --write keeps its socket reach")
	assert.NotContains(t, got, `(allow network-outbound (subpath (param "WRITE1")))`, "no socket in a --write-files")

	w, _, bad = parseAndBuild([]string{"--write", shared, "--write-files", shared, "--", "/bin/sh"}, []string{"HOME=/nowhere"})
	require.Empty(t, bad)
	assert.Equal(t, []string{shared}, w.writes)
	text, _, err = darwinProfile(w)
	require.NoError(t, err)
	assert.NotContains(t, text, "network-outbound (subpath", "named both ways, it reaches no socket")

	// Under an outer wall a --write-files must resolve inside its write list, as a --write must.
	_, _, bad = parseAndBuild([]string{"--write-files", shared, "--", "/bin/sh"},
		[]string{"HOME=/nowhere", "NEXUS_WALL_READ=" + job, "NEXUS_WALL_WRITE=" + job})
	assert.Equal(t, []string{"bad_write-files"}, reasons(bad))
	_, bad = parseArgs([]string{"--write-files", "--", "ls"})
	assert.Equal(t, []string{"bad_value"}, reasons(bad))
}
