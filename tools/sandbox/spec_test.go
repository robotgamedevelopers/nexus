package main

import (
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func reasons(bad []refusal) []string {
	var out []string
	for _, r := range bad {
		out = append(out, r.reason)
	}
	return out
}

func TestParseArgs(t *testing.T) {
	t.Parallel()
	s, bad := parseArgs([]string{"--read", "/r", "--read", "/r2", "--write", "/w", "--net-deny",
		"--net-allow", "localhost:1", "--gpu", "--env", "TMPDIR", "--", "ls", "--read", "-l"})
	require.Empty(t, bad)
	assert.Equal(t, spec{reads: []string{"/r", "/r2"}, writes: []string{"/w"}, netAllow: []string{"localhost:1"},
		netDeny: true, gpu: true, passEnv: []string{"TMPDIR"},
		argv: []string{"ls", "--read", "-l"}}, s, "everything after -- is the command, verbatim")

	for _, c := range []struct {
		args []string
		want []string
	}{
		{[]string{"--write", "/w", "--bogus", "--", "ls"}, []string{"bad_flag"}},
		{[]string{"--cwd", "/w", "--", "ls"}, []string{"bad_flag", "bad_flag"}}, // a removed flag and its value
		{[]string{"--unix", "--", "ls"}, []string{"bad_flag"}},                  // no flag reopens unix sockets
		{[]string{"--write", "/w", "ls"}, []string{"bad_flag", "no_command"}},
		{[]string{"--write"}, []string{"bad_flag", "no_command"}},
		{[]string{"--write", "/w", "--"}, []string{"no_command"}},
		{nil, []string{"no_command"}},
	} {
		_, bad := parseArgs(c.args)
		assert.Equal(t, c.want, reasons(bad), c.args)
	}
}

// dirs is a resolved scratch directory with a and b inside it.
func dirs(t *testing.T) (a, b string) {
	t.Helper()
	root, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	a, b = filepath.Join(root, "a"), filepath.Join(root, "b")
	require.NoError(t, os.Mkdir(a, 0o700))
	require.NoError(t, os.Mkdir(b, 0o700))
	return a, b
}

func TestBuild(t *testing.T) {
	t.Parallel()
	a, b := dirs(t)
	w, bad := build(spec{reads: []string{a}, writes: []string{b}, netDeny: true, netAllow: []string{"127.0.0.1:8080", "localhost:9"},
		argv: []string{"/bin/sh", "-c", "true"}}, "linux")
	require.Empty(t, bad)
	assert.Equal(t, []string{a}, w.reads)
	assert.Equal(t, []string{b}, w.writes)
	assert.Equal(t, []uint16{8080, 9}, w.netPorts)
	assert.True(t, filepath.IsAbs(w.command))
	assert.Equal(t, []string{"/bin/sh", "-c", "true"}, w.argv, "argv is verbatim; only w.command is resolved")

	_, bad = build(spec{argv: []string{"/bin/sh"}}, "linux")
	assert.Empty(t, bad, "no --write is a read-only run, not a refusal")
}

func TestBuildRefusals(t *testing.T) {
	t.Parallel()
	a, _ := dirs(t)
	file := filepath.Join(a, "f")
	require.NoError(t, os.WriteFile(file, nil, 0o600))
	script := filepath.Join(a, "x.sh")
	require.NoError(t, os.WriteFile(script, []byte("#!/bin/sh\n"), 0o700))
	cases := []struct {
		name   string
		goos   string
		s      spec
		reason string
	}{
		{"relative read", "linux", spec{reads: []string{"rel"}}, "bad_read"},
		{"missing write", "linux", spec{writes: []string{filepath.Join(a, "none")}}, "bad_write"},
		{"write is a file", "linux", spec{writes: []string{file}}, "bad_write"},
		{"net-allow not loopback", "linux", spec{netDeny: true, netAllow: []string{"example.com:80"}}, "bad_net"},
		{"net-allow no port", "linux", spec{netDeny: true, netAllow: []string{"localhost"}}, "bad_net"},
		{"net-allow port 0", "linux", spec{netDeny: true, netAllow: []string{"localhost:0"}}, "bad_net"},
		{"net-allow without net-deny", "linux", spec{netAllow: []string{"localhost:1"}}, "bad_net"},
		{"gpu off macOS", "linux", spec{gpu: true}, "bad_gpu"},
		{"command not found", "linux", spec{argv: []string{"no-such-command-here"}}, "not_found"},
		{"command not executable", "linux", spec{argv: []string{file}}, "not_executable"},
		{"command outside every grant", "linux", spec{argv: []string{script}}, "bad_read"},
		{"profile metacharacter", "darwin", spec{reads: []string{mkdir(t, a, `q"uote`)}}, "bad_read"},
		{"read inside a deny", "darwin", spec{reads: []string{a}, denies: []string{filepath.Dir(a)}}, "bad_read"},
		{"write inside a deny", "linux", spec{writes: []string{a}, denies: []string{a}}, "bad_write"},
		{"write inside a deny-write", "darwin", spec{writes: []string{a}, denyWrites: []string{a}}, "bad_write"},
		{"relative deny", "darwin", spec{denies: []string{"rel"}}, "bad_deny"},
		{"relative deny-write", "darwin", spec{denyWrites: []string{"rel"}}, "bad_deny_write"},
		{"deny-write of the root", "darwin", spec{denyWrites: []string{"/"}}, "bad_deny_write"},
		{"deny-write metacharacter", "darwin", spec{denyWrites: []string{filepath.Join(a, `q"uote`)}}, "bad_deny_write"},
		{"relative deny-sockets", "darwin", spec{denySockets: []string{"rel"}}, "bad_deny_sockets"},
		{"deny-sockets of the root", "darwin", spec{denySockets: []string{"/"}}, "bad_deny_sockets"},
		{"deny of the root", "darwin", spec{denies: []string{"/"}}, "bad_deny"},
		{"deny inside a grant on Linux", "linux", spec{writes: []string{a}, denies: []string{filepath.Join(a, "keep")}}, "deny_inside"},
		{"deny-write inside a grant on Linux", "linux", spec{writes: []string{a}, denyWrites: []string{filepath.Join(a, "keep")}}, "deny_inside"},
		{"deny inside a system root on Linux", "linux", spec{denies: []string{"/usr/keep"}}, "deny_inside"},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			t.Parallel()
			if c.s.argv == nil {
				c.s.argv = []string{"/bin/sh"}
			}
			w, bad := build(c.s, c.goos)
			assert.Nil(t, w)
			assert.Contains(t, reasons(bad), c.reason)
		})
	}
	w, bad := build(spec{reads: []string{a}, argv: []string{script}}, "linux")
	require.Empty(t, bad, "naming the command's directory is the caller's grant")
	assert.Equal(t, script, w.command)
}

func mkdir(t *testing.T, parent, name string) string {
	t.Helper()
	d := filepath.Join(parent, name)
	require.NoError(t, os.Mkdir(d, 0o700))
	return d
}

func TestBadPath(t *testing.T) {
	t.Parallel()
	for _, p := range []string{`/a"b`, `/a(b)`, `/a\b`} {
		assert.NotEmpty(t, badPath("darwin", p), p)
	}
	assert.Empty(t, badPath("linux", `/a(b)\"`), "the metacharacters matter only where the path enters profile text")
	assert.NotEmpty(t, badPath("linux", "/a\nb"))
}

func TestExitCodes(t *testing.T) {
	t.Parallel()
	env := []string{"PATH=/usr/bin:/bin"}
	exit := func(args ...string) (int, string, string) {
		var out, errb strings.Builder
		code := run(args, &out, &errb, env)
		return code, out.String(), errb.String()
	}
	code, out, errs := exit("help")
	assert.Equal(t, 0, code)
	assert.Contains(t, out, "--net-allow")
	assert.Empty(t, errs)
	for _, v := range []string{"check", "probe"} {
		for _, form := range [][]string{{v, "-h"}, {v, "--help"}, {"help", v}} {
			code, out, errs := exit(form...)
			assert.Equal(t, 0, code, form)
			assert.Contains(t, out, "nova-sandbox "+v+":", form)
			assert.Empty(t, errs, form)
		}
	}
	code, out, _ = exit("--write", "/w", "--help", "--", "ls")
	assert.Equal(t, 0, code, "-h before -- is the run form's help")
	assert.Contains(t, out, "nova-sandbox check")

	// A malformed invocation: exit 2, one refusal line naming every problem.
	oneLine := func(prefix string, args ...string) string {
		t.Helper()
		code, out, errs := exit(args...)
		assert.Equal(t, 2, code, args)
		assert.Empty(t, out, args)
		require.Equal(t, 1, strings.Count(errs, "\n"), "one line: %q", errs)
		assert.True(t, strings.HasPrefix(errs, prefix+": "), errs)
		assert.True(t, strings.HasSuffix(errs, "; run: "+prefix+" -h\n"), errs)
		return errs
	}
	assert.Contains(t, oneLine("nova-sandbox check", "check", "--no-such-flag"), "--no-such-flag")
	assert.Contains(t, oneLine("nova-sandbox probe", "probe", "x"), "x")
	assert.Contains(t, oneLine("nova-sandbox help", "help", "nope"), "nope")
	errs = oneLine("nova-sandbox", "no-such-verb")
	assert.Contains(t, errs, "unknown verb no-such-verb")
	assert.Contains(t, errs, "check probe dial help (see nova-sandbox help)")
	code, out, errs = exit()
	assert.Equal(t, 0, code, "a bare nova-sandbox prints the help")
	assert.Contains(t, out, "nova-sandbox check")
	assert.Empty(t, errs)
	for _, c := range []struct {
		args []string
		want string
	}{
		{[]string{"--write", "/w", "--read", "--", "true"}, `nova-sandbox: bad_value: --read wants an absolute path, got "--"; run: nova-sandbox -h` + "\n"},
		{[]string{"--write", "--net-deny", "--", "true"}, `nova-sandbox: bad_value: --write wants an absolute path, got "--net-deny"; run: nova-sandbox -h` + "\n"},
		{[]string{"--net-deny", "--net-allow", "--", "true"}, `nova-sandbox: bad_value: --net-allow wants host:port, got "--"; run: nova-sandbox -h` + "\n"},
		{[]string{"--env", "--", "true"}, `nova-sandbox: bad_value: --env wants a name, got "--"; run: nova-sandbox -h` + "\n"},
	} {
		code, out, errs := exit(c.args...)
		assert.Equal(t, 2, code, c.args)
		assert.Empty(t, out, c.args)
		assert.Equal(t, c.want, errs, "the swallowed value is the only complaint: %v", c.args)
	}
	assert.Contains(t, oneLine("nova-sandbox", "--bogus", "--", "ls"), "bad_flag: unknown flag --bogus")
	errs = oneLine("nova-sandbox", "--env", "NO_SUCH", "--read", "rel", "--", "true")
	assert.Contains(t, errs, "bad_env", "an unset --env is named even when the wall also refuses")
	assert.Contains(t, errs, "NO_SUCH")
	assert.Contains(t, errs, "bad_read")
	errs = oneLine("nova-sandbox", "--write", "rel", "--", "no-such-command-here")
	assert.Contains(t, errs, "bad_write")
	assert.Contains(t, errs, "not_found", "every problem in the one line")
	errs = oneLine("nova-sandbox", "--read", filepath.Join(t.TempDir(), "missing"))
	assert.Contains(t, errs, "--read")
	assert.Contains(t, errs, "no_command")
	for _, form := range [][]string{{"help", "-h"}, {"help", "--help"}} {
		code, out, errs := exit(form...)
		assert.Equal(t, 0, code, form)
		assert.Contains(t, out, "--env <name>", form)
		assert.Empty(t, errs, form)
	}

	// The command alone: 127 and 126, SANDBOX REFUSED lines.
	code, _, errs = exit("--", "no-such-command-here")
	assert.Equal(t, 127, code)
	assert.Contains(t, errs, "SANDBOX REFUSED reason=not_found")
	code, _, _ = exit("--", "./no-such-file-here")
	assert.Equal(t, 127, code, "a path that does not exist is 127, not 126")
	nox := filepath.Join(t.TempDir(), "noexec")
	require.NoError(t, os.WriteFile(nox, []byte("x"), 0o600))
	code, _, _ = exit("--", nox)
	assert.Equal(t, 126, code, "a file that is not executable is 126")
}

func TestPassedEnv(t *testing.T) {
	t.Parallel()
	env := []string{"TOKEN=secret", "PATH=/bin", "TMPDIR=/tmp", "HOME=/h", "PATH=/later", "LANG=C", "TERM=xterm", "ODD"}
	got := passedEnv(env, []string{"TMPDIR", "TMPDIR"})
	assert.Equal(t, []string{"PATH=/bin", "TMPDIR=/tmp", "HOME=/h", "LANG=C", "TERM=xterm"}, got)
	assert.NotContains(t, got, "TOKEN=secret")
	assert.NotNil(t, passedEnv(nil, nil), "a nil env would make syscall.Exec inherit every name")
	assert.Empty(t, passedEnv(nil, []string{"NO_SUCH"}))

	// Positive-integer nova-reserve thread counts pass through automatically; non-positive or non-numeric values are stripped.
	gotCounts := passedEnv([]string{
		"PATH=/bin",
		"NOVA_RESERVE_CPUS=4",
		"GOMAXPROCS=16",
		"CARGO_BUILD_JOBS=2",
		"RAYON_NUM_THREADS=1",
		"CMAKE_BUILD_PARALLEL_LEVEL=8",
	}, nil)
	assert.Equal(t, []string{
		"PATH=/bin",
		"NOVA_RESERVE_CPUS=4",
		"GOMAXPROCS=16",
		"CARGO_BUILD_JOBS=2",
		"RAYON_NUM_THREADS=1",
		"CMAKE_BUILD_PARALLEL_LEVEL=8",
	}, gotCounts)
	assert.Equal(t, []string{"PATH=/bin"}, passedEnv([]string{
		"PATH=/bin",
		"NOVA_RESERVE_CPUS=0",
		"GOMAXPROCS=04",
		"CARGO_BUILD_JOBS=-2",
		"RAYON_NUM_THREADS=",
		"CMAKE_BUILD_PARALLEL_LEVEL=4;id",
	}, nil))
	assert.Equal(t, []string{"GOMAXPROCS=notanint"}, passedEnv([]string{"GOMAXPROCS=notanint"}, []string{"GOMAXPROCS"}),
		"explicit --env still passes a named variable verbatim")

	var out, errb strings.Builder
	code := run([]string{"--env", "NO_SUCH", "--", "true"}, &out, &errb, []string{"PATH=/usr/bin:/bin"})
	assert.Equal(t, 2, code)
	assert.Empty(t, out.String())
	assert.Contains(t, errb.String(), "bad_env")
	assert.Contains(t, errb.String(), "NO_SUCH")
	assert.Contains(t, errb.String(), "run: nova-sandbox -h")

	out.Reset()
	errb.Reset()
	code = run([]string{"--env", "NOT-A-NAME", "--", "true"}, &out, &errb, []string{"PATH=/usr/bin:/bin"})
	assert.Equal(t, 2, code)
	assert.Empty(t, out.String())
	assert.Contains(t, errb.String(), "bad_env")
	assert.Contains(t, errb.String(), "letters, digits and underscores")
}

func TestReport(t *testing.T) {
	t.Parallel()
	var b strings.Builder
	assert.Equal(t, 125, report(&b, "", []refusal{refuse("net_unenforceable", "x"), refuse("no_seccomp", "y")}))
	assert.Equal(t, "SANDBOX REFUSED reason=net_unenforceable: x\nSANDBOX REFUSED reason=no_seccomp: y\n", b.String(),
		"a wall refusal is runtime, not usage: every reason on its own line, exit 125")
}

func TestWallCwdMkdirAndSignalText(t *testing.T) {
	t.Parallel()
	assert.Equal(t, "WALL grants=none net=open", wallLine(&wall{}))
	assert.Equal(t, "WALL grants=none net=denied", wallLine(&wall{netDeny: true}))
	assert.Equal(t, "WALL read=/a,/b write=/c net=denied", wallLine(&wall{reads: []string{"/a", "/b"}, writes: []string{"/c"}, netDeny: true}))
	assert.Equal(t, "WALL write=/c net=open", wallLine(&wall{writes: []string{"/c"}}))

	r, ok := outsideCwd("/work", &wall{writes: []string{"/granted"}}, "linux")
	require.True(t, ok)
	assert.Equal(t, "cwd", r.reason)
	assert.Equal(t, "/work is outside the wall; cd /granted or add --read /work", r.text)
	_, ok = outsideCwd("/usr/bin", &wall{}, "linux")
	assert.False(t, ok, "a directory under a system root is inside the wall")
	_, ok = outsideCwd("/granted/sub", &wall{reads: []string{"/granted"}}, "linux")
	assert.False(t, ok)
	r, ok = outsideCwd("/work", &wall{}, "darwin")
	require.True(t, ok)
	assert.Contains(t, r.text, "cd a granted directory or add --read /work")
	assert.Equal(t, "nova-sandbox: command killed by signal 9 (exit 137)", signalText(9))

	root := t.TempDir()
	_, bad := build(spec{writes: []string{filepath.Join(root, "none")}, argv: []string{"/bin/sh"}}, "linux")
	require.NotEmpty(t, bad)
	assert.Contains(t, bad[0].text, "mkdir -p "+filepath.Join(root, "none"))
	file := filepath.Join(root, "f")
	require.NoError(t, os.WriteFile(file, nil, 0o600))
	_, bad = build(spec{writes: []string{file}, argv: []string{"/bin/sh"}}, "linux")
	require.NotEmpty(t, bad)
	assert.NotContains(t, bad[0].text, "mkdir")
	_, bad = build(spec{reads: []string{filepath.Join(root, "none")}, argv: []string{"/bin/sh"}}, "linux")
	require.NotEmpty(t, bad)
	assert.NotContains(t, bad[0].text, "mkdir")

	// The test process is not inside root, so this refuses before any exec.
	var out, errb strings.Builder
	code := run([]string{"--write", root, "--read", filepath.Dir(os.Args[0]), "--", os.Args[0]}, &out, &errb, []string{"PATH=/usr/bin:/bin"})
	assert.Equal(t, 125, code, errb.String())
	assert.Empty(t, out.String())
	assert.Contains(t, errb.String(), " write=")
	assert.Contains(t, errb.String(), "net=open")
	assert.Contains(t, errb.String(), "SANDBOX REFUSED reason=cwd")
	assert.Contains(t, errb.String(), "or add --read")
	assert.NotContains(t, errb.String(), "; run:")

	code, help, errs := func() (int, string, string) {
		var o, e strings.Builder
		c := run([]string{"check", "-h"}, &o, &e, nil)
		return c, o.String(), e.String()
	}()
	assert.Equal(t, 0, code)
	assert.Empty(t, errs)
	assert.Contains(t, help, "next: nova-sandbox probe")
}

// TestDenyBesideAGrant: a --deny that no grant or system root holds starts on Linux too, and a --deny inside a grant
// starts on macOS, where the profile takes it back out.
func TestDenyBesideAGrant(t *testing.T) {
	t.Parallel()
	a, b := dirs(t)
	_, bad := build(spec{writes: []string{a}, denies: []string{b}, argv: []string{"/bin/sh"}}, "linux")
	assert.Empty(t, bad)
	w, bad := build(spec{writes: []string{a}, denies: []string{filepath.Join(a, "keep")}, argv: []string{"/bin/sh"}}, "darwin")
	assert.Empty(t, bad)
	assert.Equal(t, []string{filepath.Join(a, "keep")}, w.denies, "a deny need not exist")
	dw, bad := build(spec{writes: []string{a}, denyWrites: []string{filepath.Join(a, ".git/config")}, argv: []string{"/bin/sh"}}, "darwin")
	assert.Empty(t, bad)
	assert.Equal(t, []string{filepath.Join(a, ".git/config")}, dw.denyWrites, "a deny-write need not exist on macOS")
	linkDir := filepath.Join(t.TempDir(), "link")
	require.NoError(t, os.Symlink(a, linkDir))
	dwLink, bad := build(spec{writes: []string{a}, denyWrites: []string{filepath.Join(linkDir, ".git/hooks")}, argv: []string{"/bin/sh"}}, "darwin")
	assert.Empty(t, bad)
	assert.Contains(t, dwLink.denyWrites, filepath.Join(a, ".git/hooks"))
	_, bad = build(spec{reads: []string{a}, denyWrites: []string{filepath.Join(a, "keep")}, argv: []string{"/bin/sh"}}, "linux")
	assert.Empty(t, bad, "deny-write outside --write does not trigger deny_inside")
	assert.Equal(t, 2, report(io.Discard, "", []refusal{refuse("bad_deny", "x")}), "a malformed --deny is a usage error")
	assert.Equal(t, 2, report(io.Discard, "", []refusal{refuse("bad_deny_write", "x")}), "a malformed --deny-write is a usage error")
	assert.Equal(t, 125, report(io.Discard, "", []refusal{refuse("deny_inside", "x")}), "a deny Linux cannot hold refuses the start")
}

// TestLinuxOnlyFlags: --exec, --net-tcp and --dial-fd parse, check and refuse as they say, and are refused on macOS.
func TestLinuxOnlyFlags(t *testing.T) {
	t.Parallel()
	a, _ := dirs(t)
	prog := filepath.Join(a, "prog")
	require.NoError(t, os.WriteFile(prog, []byte("#!/bin/sh\n"), 0o755))
	s, bad := parseArgs([]string{"--exec", prog, "--net-tcp", "443", "--net-tcp", "ephemeral", "--dial-fd", "5", "--", prog})
	require.Empty(t, bad)
	assert.Equal(t, []string{prog}, s.execs)
	assert.Equal(t, []string{"443", "ephemeral"}, s.netTCP)
	assert.Equal(t, "5", s.dialFd)
	w, bad := build(s, "linux")
	require.Empty(t, bad)
	assert.Equal(t, []string{prog}, w.execs, "a script names no ELF interpreter")
	assert.Equal(t, []uint16{443}, w.netTCP)
	assert.True(t, w.netEphemeral)
	assert.Equal(t, 5, w.dialFd)
	assert.Equal(t, "WALL grants=none net=tcp:443,ephemeral exec="+prog+" dial=3", wallLine(w))
	_, bad = build(s, "darwin")
	assert.Equal(t, []string{"bad_exec", "bad_net", "bad_dial", "bad_read"}, reasons(bad), "each is Linux only")

	for _, c := range []struct {
		args []string
		want []string
	}{
		{[]string{"--exec", "rel", "--", prog}, []string{"bad_exec", "bad_read"}},
		{[]string{"--exec", a, "--", prog}, []string{"bad_exec", "bad_read"}},
		{[]string{"--exec", prog, "--", "/bin/sh"}, []string{"bad_exec"}},
		{[]string{"--read", a, "--net-tcp", "0", "--", prog}, []string{"bad_net"}},
		{[]string{"--read", a, "--net-tcp", "70000", "--", prog}, []string{"bad_net"}},
		{[]string{"--read", a, "--net-tcp", "443", "--net-deny", "--", prog}, []string{"bad_net"}},
		{[]string{"--read", a, "--dial-fd", "2", "--", prog}, []string{"bad_dial"}},
		{[]string{"--read", a, "--dial-fd", "x", "--", prog}, []string{"bad_dial"}},
	} {
		s, bad := parseArgs(c.args)
		require.Empty(t, bad, c.args)
		_, bad = build(s, "linux")
		assert.Equal(t, c.want, reasons(bad), c.args)
	}
	_, bad = parseArgs([]string{"--dial-fd", "4", "--dial-fd", "5", "--", prog})
	assert.Equal(t, []string{"bad_dial"}, reasons(bad))
	assert.Equal(t, []string{"--read", "/r", "--dial-fd", "3", "--", "x", "--dial-fd", "9"},
		withDialFd([]string{"--read", "/r", "--dial-fd", "9", "--", "x", "--dial-fd", "9"}, 3), "the command's own words are kept")
}

// TestWriteRootIsItsOwnRealPath: a --write is granted only as the directory itself. A link at its name, a link in its
// path, and a name that is no directory are each refused, with the directory and the reason, and never followed to
// what they name; a --read through a link is granted as it resolves, as before.
func TestWriteRootIsItsOwnRealPath(t *testing.T) {
	t.Parallel()
	a, b := dirs(t)
	sub := mkdir(t, a, "sub")
	root := filepath.Dir(a)
	link := filepath.Join(root, "link")
	require.NoError(t, os.Symlink(b, link))
	above := filepath.Join(root, "above")
	require.NoError(t, os.Symlink(a, above))
	file := filepath.Join(root, "file")
	require.NoError(t, os.WriteFile(file, nil, 0o600))
	for _, goos := range []string{"linux", "darwin"} {
		w, bad := build(spec{writes: []string{a, sub}, argv: []string{"/bin/sh"}}, goos)
		require.Empty(t, bad, goos)
		assert.Equal(t, []string{a, sub}, w.writes, "a directory that is its own real path is granted")

		_, bad = build(spec{writes: []string{link}, argv: []string{"/bin/sh"}}, goos)
		require.Equal(t, []string{"bad_write"}, reasons(bad), goos)
		assert.Contains(t, bad[0].text, link+" is a symbolic link (to "+b+")")

		_, bad = build(spec{writes: []string{filepath.Join(above, "sub")}, argv: []string{"/bin/sh"}}, goos)
		require.Equal(t, []string{"bad_write"}, reasons(bad), goos)
		assert.Contains(t, bad[0].text, filepath.Join(above, "sub")+" is not its own real path (it is "+sub+";")

		_, bad = build(spec{writes: []string{file}, argv: []string{"/bin/sh"}}, goos)
		require.Equal(t, []string{"bad_write"}, reasons(bad), goos)
		assert.Contains(t, bad[0].text, "is not an existing directory")

		_, bad = build(spec{writes: []string{filepath.Join(root, "gone")}, argv: []string{"/bin/sh"}}, goos)
		require.Equal(t, []string{"bad_write"}, reasons(bad), goos)

		r, bad := build(spec{reads: []string{link, filepath.Join(above, "sub")}, argv: []string{"/bin/sh"}}, goos)
		require.Empty(t, bad, goos)
		assert.Equal(t, []string{b, sub}, r.reads, "a --read is granted as it resolves")
	}
	// A swapped root: the directory moved into another --write and a link left at its name.
	moved := filepath.Join(b, "moved")
	require.NoError(t, os.Rename(sub, moved))
	require.NoError(t, os.Symlink(root, sub))
	_, bad := build(spec{writes: []string{sub, b}, argv: []string{"/bin/sh"}}, runtime.GOOS)
	require.Equal(t, []string{"bad_write"}, reasons(bad))
	assert.Contains(t, bad[0].text, "is a symbolic link")
}

// TestDarwinAliases: macOS's own links at the root name the same directory as their real path under /private, so a
// --write spelled through one is its own real path there; on Linux no first component is waved through.
func TestDarwinAliases(t *testing.T) {
	t.Parallel()
	for _, c := range []struct{ named, real string }{
		{"/tmp/job", "/private/tmp/job"}, {"/var/folders/x/T/job", "/private/var/folders/x/T/job"}, {"/tmp", "/private/tmp"},
		{"/etc/x", "/private/etc/x"},
	} {
		assert.Equal(t, c.real, darwinAlias("darwin", c.named))
		assert.True(t, isOwnRealPath("darwin", c.named, c.real), c.named)
		assert.Equal(t, c.named, darwinAlias("linux", c.named))
		assert.False(t, isOwnRealPath("linux", c.named, c.real), c.named)
	}
	for _, p := range []string{"/tmpx/job", "/Users/u/tmp", "/private/tmp/job", "/variable"} {
		assert.Equal(t, p, darwinAlias("darwin", p), "only a whole first component")
		assert.True(t, isOwnRealPath("darwin", p, p))
	}
	assert.False(t, isOwnRealPath("darwin", "/tmp/job", "/private/tmp/elsewhere"))
	assert.False(t, isOwnRealPath("darwin", "/Users/u/job", "/private/Users/u/job"))
	assert.False(t, isOwnRealPath("darwin", "/Users/u/job", "/Users/u/Job"), "the path as resolved keeps the case it was given: another case is another name")
}
