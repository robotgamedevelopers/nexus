package main

import (
	"os"
	"path/filepath"
	"regexp"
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
	// Last but for the privilege deny (TestDarwinNoRoot), which grants nothing: no allow follows them.
	at := slices.Index(got, `(deny file-read* file-write* process-exec* network-outbound (subpath (param "DENY1")))`)
	require.GreaterOrEqual(t, at, 0)
	for _, l := range got[at+1:] {
		assert.True(t, strings.HasPrefix(l, "(deny "), "the denies come last, so they win: %s follows", l)
	}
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
	at := slices.Index(got, `(deny network-outbound (subpath (param "NOSOCK0")))`)
	require.GreaterOrEqual(t, at, 0)
	for _, l := range got[at+1:] {
		assert.False(t, strings.HasPrefix(l, "(allow network-outbound"), "the last network rule, so it wins over the --write's: %s follows", l)
	}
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

// filled is the profile for w as its rule lines, comments and blanks left out.
func filled(t *testing.T, w *wall) []string {
	t.Helper()
	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	return lines(text)
}

// TestDarwinNoRoot: the exec of every program that changes privilege is denied by name, in the profile's last rule,
// so no grant before it (a --read of /usr/bin, a --write) reopens one, with the network open or closed and the GPU on.
func TestDarwinNoRoot(t *testing.T) {
	t.Parallel()
	for _, w := range []*wall{darwinWall(), {netDeny: true, netPorts: []uint16{1}}, {gpu: true, reads: []string{"/usr/bin"}}} {
		got := filled(t, w)
		at := slices.IndexFunc(got, func(l string) bool { return strings.HasPrefix(l, "(deny process-exec* (literal") })
		require.GreaterOrEqual(t, at, 0, "the privilege deny is in the profile")
		for _, p := range privilegedPrograms {
			assert.Contains(t, got[at], `(literal "`+p+`")`)
		}
		if !w.gpu {
			assert.Equal(t, len(got)-1, at, "the last rule of the profile")
		}
		for _, l := range got[at+1:] { // --gpu's Metal grants follow, and they open no exec
			assert.NotContains(t, l, "process-exec")
		}
		assert.Contains(t, got[at], `(literal "/usr/bin/sudo")`)
	}
}

// TestDarwinNoLocalAddresses: this machine's own addresses are closed after the IP allow, so the deny wins, with or
// without --net-deny, and each --net-allow port is reopened after the deny.
func TestDarwinNoLocalAddresses(t *testing.T) {
	t.Parallel()
	const local = `(deny network-outbound (remote ip "localhost:*"))`
	open := darwinWall()
	open.netPorts = []uint16{8080}
	got := filled(t, open)
	ip := slices.Index(got, `(allow network-outbound (remote ip) (literal "/private/var/run/mDNSResponder"))`)
	deny := slices.Index(got, local)
	allow := slices.Index(got, `(allow network-outbound (remote ip "localhost:8080"))`)
	require.True(t, ip >= 0 && deny > ip && allow > deny, "IP allow %d, then the local deny %d, then --net-allow %d", ip, deny, allow)
	for _, l := range got[deny+1:] {
		if strings.HasPrefix(l, "(allow network-outbound (remote") {
			assert.Regexp(t, `^\(allow network-outbound \(remote ip "localhost:[0-9]+"\)\)$`, l, "only a named port is reopened")
		}
	}
	closed := &wall{netDeny: true}
	assert.Contains(t, filled(t, closed), local, "under --net-deny too")
}

// modelSet reads `name == { "a", "b" }` from models/<module>.tla.
func modelSet(t *testing.T, module, name string) []string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("..", "..", "models", module+".tla"))
	require.NoError(t, err)
	m := regexp.MustCompile(`(?s)` + regexp.QuoteMeta(name) + ` == [{<]{1,2}(.*?)[}>]{1,2}`).FindStringSubmatch(string(b))
	require.NotNil(t, m, "%s.tla defines %s", module, name)
	return regexp.MustCompile(`"([^"]*)"`).FindAllString(m[1], -1)
}

func unquote(xs []string) []string {
	out := make([]string, len(xs))
	for i, x := range xs {
		out[i] = strings.Trim(x, `"`)
	}
	return out
}

// The programs denied are the model's (models/ProcessWallReach.tla, MCPrivileged), entry for entry.
func TestDarwinPrivilegedAreTheModels(t *testing.T) {
	t.Parallel()
	assert.ElementsMatch(t, unquote(modelSet(t, "MCProcessWallReach", "MCPrivileged")), privilegedPrograms)
}

// The profile's exec and IP rules, in the order sandbox-exec reads them, are the model's MCRules (the last rule that
// matches decides): the code's order is the one TLC checked, and a reordering that let the IP allow win over the
// local deny, or the exec allow over the privilege deny, fails here as its witness fails in TLC.
func TestDarwinExecAndNetRulesAreTheModels(t *testing.T) {
	t.Parallel()
	w := darwinWall()
	w.netPorts = []uint16{8080}
	w.denies = []string{"/d"} // a --deny only denies, so it matches no kind below
	var order []string
	for _, l := range filled(t, w) {
		switch {
		case l == "(allow process-exec* process-fork)":
			order = append(order, "exec")
		case strings.HasPrefix(l, "(deny process-exec* (literal"):
			order = append(order, "privileged")
		case strings.HasPrefix(l, "(allow network-outbound (remote ip)"):
			order = append(order, "ip")
		case l == `(deny network-outbound (remote ip "localhost:*"))`:
			order = append(order, "local")
		case strings.HasPrefix(l, `(allow network-outbound (remote ip "localhost:`):
			order = append(order, "netallow")
		case strings.Contains(l, "process-exec") || strings.Contains(l, "(remote "):
			assert.True(t, strings.HasPrefix(l, "(deny "), "an exec or IP rule the model does not know: %s", l)
		}
	}
	model := unquote(modelSet(t, "MCProcessWallReach", "MCRuleOrder"))
	assert.Equal(t, model, order)
}
