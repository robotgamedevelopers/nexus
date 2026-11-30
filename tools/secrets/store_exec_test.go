package main

import (
	"context"
	"fmt"
	"io"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// ran is what the fake command runner saw.
type ran struct {
	argv, env []string
	dir       string
	deadline  bool
}

// execHost is a store_exec host over the harness's fake sops, with a command runner that prints print and exits code.
func execHost(h *harness, print string, code int, runs *[]ran) storeExecHost {
	environ := append([]string{"NOVA_SECRETS_STORE=" + h.store, "NOVA_SECRETS_KEY=" + h.key, "NOVA_SECRETS_SEAT=ada"}, h.environ...)
	return storeExecHost{"/home/ada", "/bin", environ,
		func(ctx context.Context, argv, env []string, dir string, out io.Writer) (int, error) {
			_, has := ctx.Deadline()
			*runs = append(*runs, ran{argv, env, dir, has})
			_, err := io.WriteString(out, print)
			return code, err
		},
		func(name string) (string, error) {
			if name == "no-such-program-here" {
				return "", fmt.Errorf("not found")
			}
			return "/bin/" + name, nil
		},
		h.run}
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
	assert.Equal(t, "<B> <A>", redact("abc ab", map[string]string{"A": "ab", "B": "abc", "E": ""}))
}
