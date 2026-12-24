package main

import (
	"context"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// ran is what the fake command runner saw.
type ran struct {
	argv, env []string
	dir       string
	deadline  bool
	left      time.Duration // how far off the deadline was when the command started
}

// execHost is a store_exec host over the harness's fake sops, with a command runner that prints print and exits code.
func execHost(h *harness, print string, code int, runs *[]ran) storeExecHost {
	environ := append([]string{"NOVA_SECRETS_STORE=" + h.store, "NOVA_SECRETS_KEY=" + h.key, "NOVA_SECRETS_SEAT=ada"}, h.environ...)
	return storeExecHost{h.home, "/bin", environ,
		func(ctx context.Context, argv, env []string, dir string, out io.Writer) (int, error) {
			at, has := ctx.Deadline()
			*runs = append(*runs, ran{argv, env, dir, has, time.Until(at)})
			_, err := io.WriteString(out, print)
			return code, err
		},
		func(name string) (string, error) {
			if name == "no-such-program-here" {
				return "", fmt.Errorf("not found")
			}
			return "/bin/" + name, nil
		},
		h.run, "", "/build/bin/nexus-sandbox", nil, nil, "",
		func(string, string, string, []string) (map[string]string, error) { return map[string]string{}, nil }}
}

func TestStoreExecRunsTheCommandWithOnlyTheNamedValuesAndNeverReturnsOne(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two", "API_KEY_LONG": "sk-sealed-two-and-more", "OTHER": "sealed-three"})
	project := t.TempDir()
	var runs []ran
	host := execHost(h, "token=sk-sealed-two long=sk-sealed-two-and-more\n", 0, &runs)
	text, status := storeExec(host, storeExecRequest{Only: []string{"API_KEY", "API_KEY_LONG"}, Command: []string{"deploy", "--x"}}, project)
	require.Equal(t, 0, status, text)
	require.Len(t, runs, 1)
	assert.Equal(t, []string{"deploy", "--x"}, runs[0].argv)
	assert.Equal(t, project, runs[0].dir, "the session's directory unless cwd names another")
	assert.True(t, runs[0].deadline, "every command runs under a deadline")
	env := envMap(runs[0].env)
	assert.Equal(t, "sk-sealed-two", env["API_KEY"])
	assert.NotContains(t, env, "OTHER", "a value not named never reaches the command")
	assert.Equal(t, "SECRETS EXEC STARTING as=ada keys=2 cmd=deploy\ntoken=<API_KEY> long=<API_KEY_LONG>\nSECRETS EXEC EXIT 0\n", text)
	for _, v := range []string{"sk-sealed-two", "sealed-three"} {
		assert.NotContains(t, text, v)
	}

	other := t.TempDir()
	_, status = storeExec(host, storeExecRequest{Only: []string{"OTHER"}, Command: []string{"true"}, Cwd: other}, project)
	require.Equal(t, 0, status)
	assert.Equal(t, other, runs[1].dir)
}

func TestStoreExecPassesTheCommandsFailureAndNovaSecretsRefusals(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	project := t.TempDir()
	var runs []ran
	text, status := storeExec(execHost(h, "fatal: auth sk-sealed-two\n", 3, &runs), storeExecRequest{Only: []string{"API_KEY"}, Command: []string{"git", "push"}}, project)
	assert.Equal(t, 3, status)
	assert.Equal(t, "SECRETS EXEC STARTING as=ada keys=1 cmd=git\nfatal: auth <API_KEY>\nSECRETS EXEC EXIT 3\n", text)

	runs = nil
	for name, q := range map[string]storeExecRequest{
		"SECRETS EXEC REFUSED reason=no-name: unknown secret name(s) NOPE":      {Only: []string{"NOPE"}, Command: []string{"true"}},
		"SECRETS EXEC REFUSED reason=no-command: command not found":             {Only: []string{"API_KEY"}, Command: []string{"no-such-program-here"}},
		"SECRETS EXEC REFUSED reason=no-command: give the command":              {Only: []string{"API_KEY"}},
		"SECRETS EXEC REFUSED reason=other: name 1 to 64 secrets":               {Command: []string{"true"}},
		"SECRETS EXEC REFUSED reason=other: a secret name is letters":           {Only: []string{"A=B"}, Command: []string{"true"}},
		"SECRETS EXEC REFUSED reason=other: the working directory \"relative\"": {Only: []string{"API_KEY"}, Command: []string{"true"}, Cwd: "relative"},
	} {
		text, status := storeExec(execHost(h, "", 0, &runs), q, project)
		assert.Equal(t, 125, status, name)
		assert.True(t, strings.HasPrefix(text, name), "%s\ngot: %s", name, text)
	}
	assert.Empty(t, runs, "a refusal never runs the command")
}

func TestStoreExecCapsTheOutputAndRedactsTheLongestValueFirst(t *testing.T) {
	t.Parallel()
	var b limitedBuffer
	_, _ = b.Write([]byte(strings.Repeat("x", storeExecOutput-1)))
	_, _ = b.Write([]byte("yz"))
	assert.Equal(t, storeExecOutput, b.Len())
	assert.Equal(t, 1, b.dropped)
	var c limitedBuffer // as exec.Cmd fills it: io.Copy from the command's pipe
	_, _ = io.Copy(&c, struct{ io.Reader }{strings.NewReader(strings.Repeat("x", storeExecOutput+7))})
	assert.Equal(t, storeExecOutput, c.Len())
	assert.Equal(t, 7, c.dropped)
	_, _ = io.WriteString(&c, "more")
	assert.Equal(t, storeExecOutput, c.Len())
	assert.Equal(t, 11, c.dropped)
	assert.Equal(t, "<B> <A>", redact("abc ab", map[string]string{"A": "ab", "B": "abc", "E": ""}))
}

func TestRegistryRunsNovaConfigWithTheRegistryPasswordAndTheAIAsActor(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"NOVA_PG_CONFIG_PASSWORD": "pg-sealed", "OTHER": "sealed-three"})
	var runs []ran
	text, status := registry(execHost(h, "studio 100.64.0.1 pg-sealed\n", 0, &runs), defaultRegistry, "stella",
		[]string{"machine", "list", "--json"}, "", 0)
	require.Equal(t, 0, status, text)
	assert.Equal(t, "studio 100.64.0.1 <NOVA_PG_CONFIG_PASSWORD>\n", text, "nova-config's own words, no value")
	require.Len(t, runs, 1)
	argv := runs[0].argv
	assert.Equal(t, []string{"sh", "nova-config", "machine", "list", "--json"}, argv[3:])
	assert.Equal(t, []string{"/bin/sh", "-c"}, argv[:2])
	assert.Contains(t, argv[2], `NOVA_PG_PASSWORD="$NOVA_PG_CONFIG_PASSWORD"`)
	assert.Equal(t, "/", runs[0].dir)
	env := envMap(runs[0].env)
	assert.Equal(t, defaultRegistry.DSN, env["NOVA_PG_DSN"])
	assert.Equal(t, "stella", env["NOVA_ACTOR"], "a write is recorded under the AI")
	assert.Equal(t, "pg-sealed", env["NOVA_PG_CONFIG_PASSWORD"])
	assert.NotContains(t, env, "OTHER")
	for _, a := range argv {
		assert.NotContains(t, a, "pg-sealed", "the password is never an argument")
	}

	text, status = registry(execHost(h, "CONFIG REFUSED machine x: no such machine\n", 1, &runs), defaultRegistry, "stella",
		[]string{"machine", "show", "x"}, "/", 0)
	assert.Equal(t, 1, status)
	assert.Equal(t, "CONFIG REFUSED machine x: no such machine\n", text)
	_, status = registry(execHost(h, "", 0, &runs), defaultRegistry, "stella", nil, "/", 0)
	assert.Equal(t, 2, status)
	text, status = registry(execHost(h, "", 0, &runs), registryConfig{DSN: "postgres://x", PasswordSecret: "MISSING"}, "stella", []string{"help"}, "/", 0)
	assert.Equal(t, 125, status)
	assert.Contains(t, text, "reason=no-name")
}

func TestRegistryConfigFile(t *testing.T) {
	t.Parallel()
	dir := t.TempDir()
	c, err := readRegistry(dir)
	require.NoError(t, err)
	assert.Equal(t, defaultRegistry, c)
	require.NoError(t, os.WriteFile(filepath.Join(dir, "nova-registry.json"), []byte(`{"dsn":"postgres://nova_config@10.0.0.2:5432/nova","passwordSecret":"PG_PW"}`), 0o600))
	c, err = readRegistry(dir)
	require.NoError(t, err)
	assert.Equal(t, registryConfig{DSN: "postgres://nova_config@10.0.0.2:5432/nova", PasswordSecret: "PG_PW"}, c)
	require.NoError(t, os.WriteFile(filepath.Join(dir, "nova-registry.json"), []byte(`{"dsn":"x","passwordSecret":"a b"}`), 0o600))
	_, err = readRegistry(dir)
	assert.Error(t, err)
	// Only a file of this login's that no one else can write names where the registry is: never a group- or
	// world-writable one, nor a link to one.
	good := filepath.Join(dir, "good.json")
	require.NoError(t, os.WriteFile(good, []byte(`{"dsn":"postgres://nova_config@10.0.0.2:5432/nova","passwordSecret":"PG_PW"}`), 0o600))
	require.NoError(t, os.Rename(good, filepath.Join(dir, "nova-registry.json")))
	for _, mode := range []os.FileMode{0o620, 0o602, 0o666} {
		require.NoError(t, os.Chmod(filepath.Join(dir, "nova-registry.json"), mode))
		_, err = readRegistry(dir)
		assert.ErrorContains(t, err, "writable by no one else", mode.String())
	}
	require.NoError(t, os.Chmod(filepath.Join(dir, "nova-registry.json"), 0o600))
	require.NoError(t, os.Rename(filepath.Join(dir, "nova-registry.json"), good))
	require.NoError(t, os.Symlink(good, filepath.Join(dir, "nova-registry.json")))
	_, err = readRegistry(dir)
	assert.ErrorContains(t, err, "writable by no one else")
}

func TestStoreExecDecryptsWithTheServerBuildsOwnSops(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	var runs []ran
	host := execHost(h, "ok\n", 0, &runs)
	host.sopsPath = "/srv/nexus/bin/nexus-sops"
	var used []string
	host.sops = func(stdin io.Reader, env []string, dir, name string, args ...string) ([]byte, error) {
		used = append(used, name)
		return h.run(stdin, env, dir, "sops", args...) // the fake answers for any sops
	}
	host.lookPath = func(name string) (string, error) { return name, nil }
	_, status := storeExec(host, storeExecRequest{Only: []string{"API_KEY"}, Command: []string{"true"}}, t.TempDir())
	require.Equal(t, 0, status)
	require.NotEmpty(t, used)
	for _, name := range used {
		assert.Equal(t, "/srv/nexus/bin/nexus-sops", name, "no sops from the host's PATH")
	}
}

func TestStoreExecNeverReturnsTheStartOfAValueTheOutputCapCut(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	var runs []ran
	fill := strings.Repeat("x", storeExecOutput-5)
	text, status := storeExec(execHost(h, fill+"sk-sealed-two\n", 0, &runs), storeExecRequest{Only: []string{"API_KEY"}, Command: []string{"deploy"}}, t.TempDir())
	require.Equal(t, 0, status)
	head, rest, _ := strings.Cut(text, fill)
	assert.Equal(t, "SECRETS EXEC STARTING as=ada keys=1 cmd=deploy\n", head)
	assert.Equal(t, "\n[14 bytes of output not shown]\nSECRETS EXEC EXIT 0\n", rest, "the cap fell after sk-se: those 5 bytes go with the 9 it dropped")
	assert.Equal(t, 0, partialValueAtEnd("ab sk", map[string]string{"A": "sk"}), "a whole value is redacted, not cut")
	assert.Equal(t, 2, partialValueAtEnd("ab sk", map[string]string{"A": "skx", "B": "kz"}), "the longest start of any value")
}

func TestRunCommandStopsWhatTheCommandLeftRunningWhenItExits(t *testing.T) {
	t.Parallel()
	dir := t.TempDir()
	held, ctl := filepath.Join(dir, "held"), filepath.Join(dir, "ctl")
	require.NoError(t, syscall.Mkfifo(held, 0o600))
	require.NoError(t, syscall.Mkfifo(ctl, 0o600))
	// The command holds held open for writing, leaves a child in its group that keeps it (waiting on ctl, which
	// nothing ever writes), and exits 0. held reads to its end only once every holder is gone: the child too.
	ended := make(chan error, 1)
	go func() {
		f, err := os.Open(held)
		if err == nil {
			_, err = io.ReadAll(f)
			f.Close()
		}
		ended <- err
	}()
	var out strings.Builder
	code, err := runCommand(context.Background(), []string{"/bin/sh", "-c", `exec >/dev/null 2>&1 3>"$1"; (read x <"$2") &`, "sh", held, ctl},
		os.Environ(), dir, &out)
	require.NoError(t, err)
	assert.Equal(t, 0, code)
	assert.NoError(t, <-ended, "the child left behind was stopped with its command")
}

// A command handed a secret is found on the server login's PATH with the system's directories first: a program the
// login's own folders hold (~/.local/bin, ~/go/bin) never stands in for one of the same name the system has.
func TestServerHostPutsTheSystemDirectoriesBeforeTheLoginsOwn(t *testing.T) {
	t.Setenv("PATH", os.Getenv("PATH")) // serverHost sets this process's PATH; restored after the test
	host, err := serverHost()
	require.NoError(t, err)
	dirs := strings.Split(host.path, ":")
	last := -1
	for i, d := range dirs {
		if !strings.HasPrefix(d, host.home+"/") {
			last = i
		}
	}
	for i, d := range dirs {
		if strings.HasPrefix(d, host.home+"/") {
			assert.Greater(t, i, last, "%s comes before a system directory in %s", d, host.path)
		}
	}
	assert.Contains(t, dirs, host.home+"/.local/bin")
	assert.Contains(t, dirs, "/usr/bin")
	assert.Contains(t, host.environ, "PATH="+host.path)
	assert.Equal(t, host.path, os.Getenv("PATH"))
}

// nova-config's "next:" hint names the nexus_* call, never the nova-fleet stand-in that refuses (Emma, 2026-12-02).
func TestRegistryHintsNameTheNexusTool(t *testing.T) {
	h := newHarness(t)
	h.seed("ada", map[string]string{"NOVA_PG_CONFIG_PASSWORD": "pg-sealed"})
	var runs []ran
	text, status := registry(execHost(h, "CONFIG ADDED machine box\nnext: nova-fleet join box\n", 0, &runs), defaultRegistry,
		"stella", []string{"machine", "add", "box"}, "/", 0)
	assert.Equal(t, 0, status)
	assert.Equal(t, "CONFIG ADDED machine box\nnext: nexus_fleet {\"action\":\"join\",\"args\":[\"box\"]}\n", text)
}

func TestStoreExecCapNeverCutsAWholeValue(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "made-up-!made", "OTHER": "up-!made-x"})
	// The cap falls right behind a value that ends as it, or another, begins.
	var runs []ran
	value := "made-up-!made"
	fill := strings.Repeat("x", storeExecOutput-len(value))
	text, status := storeExec(execHost(h, fill+value+"-more", 0, &runs), storeExecRequest{Only: []string{"API_KEY", "OTHER"}, Command: []string{"deploy"}}, t.TempDir())
	require.Equal(t, 0, status)
	_, rest, _ := strings.Cut(text, fill)
	assert.NotContains(t, rest, "made")
}

// Values that share bytes are one stretch, whichever way they overlap, and the name is the same at every run.
func TestRedactTakesValuesThatShareBytesWhole(t *testing.T) {
	t.Parallel()
	values := map[string]string{"PW": "made-up one!", "END": "one! two", "K": "made-up-!made", "A": "abcd", "B": "cdef"}
	for text, want := range map[string]string{
		"is made-up one! two.":     "is <PW>.",
		"made-up-!made-up-!made.":  "<K>.",
		"abcdef":                   "<A>",
		"abcdabcd cdef":            "<A><A> <B>",
		"nothing of theirs: made ": "nothing of theirs: made ",
	} {
		for range 20 {
			require.Equal(t, want, redact(text, values))
		}
	}
}

// A command killed inside a value it was printing, by the time limit or a signal, shows none of that value.
func TestStoreExecKilledInsideAValueShowsNoneOfIt(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "made-up-value"})
	for status, script := range map[int]string{137: "printf 'before made-up-va'; exec sleep 30", 143: "printf 'before made-up-va'; kill -TERM $$"} {
		var runs []ran
		host := execHost(h, "", 0, &runs)
		host.run = func(ctx context.Context, _, env []string, dir string, out io.Writer) (int, error) {
			return runCommand(ctx, []string{"/bin/sh", "-c", script}, env, dir, out)
		}
		text, code := storeExec(host, storeExecRequest{Only: []string{"API_KEY"}, Command: []string{"deploy"}, TimeoutSeconds: 2}, t.TempDir())
		assert.Equal(t, status, code)
		assert.Contains(t, text, "before ")
		assert.NotContains(t, text, "made")
		assert.Contains(t, text, "[10 bytes of output not shown]")
	}
	// With the cap reached too, the time limit is still said, whole.
	var runs []ran
	host := execHost(h, "", 0, &runs)
	host.run = func(ctx context.Context, _, _ []string, _ string, out io.Writer) (int, error) {
		_, err := io.WriteString(out, strings.Repeat("x", storeExecOutput-10)+"made-up-value")
		<-ctx.Done()
		return 137, err
	}
	text, _ := storeExec(host, storeExecRequest{Only: []string{"API_KEY"}, Command: []string{"deploy"}, TimeoutSeconds: 1}, t.TempDir())
	assert.False(t, strings.Contains(text, "made"))
	assert.True(t, strings.Contains(text, "xxx\nnexus_secrets exec: timed out after 1 s (the limit, timeoutSeconds), killed\n\n[13 bytes of output not shown]\n"))
}
