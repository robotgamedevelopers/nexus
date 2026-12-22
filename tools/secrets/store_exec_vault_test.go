package main

// nexus_secrets exec's second source: a name the server login's store lacks comes from the calling AI's own vault
// (vault/<AI>/<account>, the one /secrets set writes), and from no other AI's. Every value here is a fake.

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

const (
	fakeVaultUser = "vault-user-fake-0001"
	fakeVaultPass = "vault-pass-fake-0002-longer"
)

// vaultOf is a fake vault source over values, recording each set of names it was asked for.
func vaultOf(values map[string]string, asked *[][]string) func([]string) (map[string]string, error) {
	return func(names []string) (map[string]string, error) {
		*asked = append(*asked, append([]string(nil), names...))
		got := map[string]string{}
		for _, n := range names {
			if v, ok := values[n]; ok {
				got[n] = v
			}
		}
		return got, nil
	}
}

// counted is how many entries of env set name.
func counted(env []string, name string) int {
	n := 0
	for _, kv := range env {
		if k, _, _ := strings.Cut(kv, "="); k == name {
			n++
		}
	}
	return n
}

func TestExecHandsAVaultValueTheStoreLacksAndRedactsIt(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	h.environ = append(h.environ, "ROBOT_USER=inherited-not-handed")
	var runs []ran
	var asked [][]string
	host := execHost(h, "u="+fakeVaultUser+" p="+fakeVaultPass+" k=sk-sealed-two\n", 0, &runs)
	vault := vaultOf(map[string]string{"ROBOT_USER": fakeVaultUser, "ROBOT_PASS": fakeVaultPass, "UNASKED": "never-handed"}, &asked)
	text, status := storeExec(host, storeExecRequest{Only: []string{"API_KEY", "ROBOT_USER", "ROBOT_PASS"}, Command: []string{"deploy"}, Vault: vault}, t.TempDir())
	require.Equal(t, 0, status, text)
	assert.Equal(t, "SECRETS EXEC STARTING as=ada keys=3 cmd=deploy\nu=<ROBOT_USER> p=<ROBOT_PASS> k=<API_KEY>\nSECRETS EXEC EXIT 0\n", text,
		"a vault value is redacted like a store value")
	for _, v := range []string{fakeVaultUser, fakeVaultPass, "sk-sealed-two", "never-handed"} {
		assert.NotContains(t, text, v)
	}
	assert.Equal(t, [][]string{{"ROBOT_USER", "ROBOT_PASS"}}, asked, "the vault is asked once, for only the names the store lacks")
	require.Len(t, runs, 1)
	env := runs[0].env
	assert.Contains(t, env, "ROBOT_USER="+fakeVaultUser)
	assert.Contains(t, env, "ROBOT_PASS="+fakeVaultPass)
	assert.Contains(t, env, "API_KEY=sk-sealed-two")
	assert.Equal(t, 1, counted(env, "ROBOT_USER"), "the inherited one is dropped: the vault's is the only one")
	assert.Zero(t, counted(env, "UNASKED"), "a vault name not asked for never reaches the command")
}

func TestExecPrefersTheStoreAndAsksTheVaultNothingWhenTheStoreHoldsEveryName(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	var runs []ran
	var asked [][]string
	vault := vaultOf(map[string]string{"API_KEY": "vault-shadow-fake"}, &asked)
	text, status := storeExec(execHost(h, "k=sk-sealed-two\n", 0, &runs), storeExecRequest{Only: []string{"API_KEY"}, Command: []string{"deploy"}, Vault: vault}, t.TempDir())
	require.Equal(t, 0, status, text)
	assert.Empty(t, asked, "the vault is not opened when the store has every name")
	require.Len(t, runs, 1)
	assert.Contains(t, runs[0].env, "API_KEY=sk-sealed-two")
	assert.NotContains(t, runs[0].env, "API_KEY=vault-shadow-fake")
}

func TestExecRefusesANameNeitherHoldsAndAVaultItCannotRead(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	var runs []ran
	var asked [][]string
	vault := vaultOf(map[string]string{"ROBOT_USER": fakeVaultUser}, &asked)
	text, status := storeExec(execHost(h, "", 0, &runs), storeExecRequest{Only: []string{"ROBOT_USER", "NOPE"}, Command: []string{"deploy"}, Vault: vault}, t.TempDir())
	assert.Equal(t, 125, status)
	assert.Contains(t, text, "SECRETS EXEC REFUSED reason=no-name: unknown secret name(s) NOPE: ")
	assert.Contains(t, text, "nor does the calling AI's own vault")
	assert.NotContains(t, text, fakeVaultUser)
	assert.Empty(t, runs, "nothing runs when one name is in neither")

	broken := func([]string) (map[string]string, error) {
		return nil, errors.New("the calling AI's own vault (vault/ada/work) could not be read")
	}
	text, status = storeExec(execHost(h, "", 0, &runs), storeExecRequest{Only: []string{"ROBOT_USER"}, Command: []string{"deploy"}, Vault: broken}, t.TempDir())
	assert.Equal(t, 125, status)
	assert.Contains(t, text, "SECRETS EXEC REFUSED reason=other: the calling AI's own vault (vault/ada/work) could not be read")
	assert.Empty(t, runs)

	// With no vault (the registry's exec, the command line), the refusal is the store's own, as before.
	text, _ = storeExec(execHost(h, "", 0, &runs), storeExecRequest{Only: []string{"ROBOT_USER"}, Command: []string{"deploy"}}, t.TempDir())
	assert.NotContains(t, text, "vault")
}

func TestExecReadsOnlyTheCallingAIsOwnVaultOnItsOwnAccount(t *testing.T) {
	s := newExecServer(t)
	s.vaults = map[string]map[string]string{
		"rowan/work":   {"ROBOT_USER": fakeVaultUser},
		"rowan/other":  {"OTHER_ACCOUNT_ONLY": "other-account-fake"},
		"stella/work":  {"ROBOT_USER": "stella-user-fake", "STELLA_ONLY": "stella-only-fake"},
		"payg/metered": {"ROBOT_USER": "payg-fake"},
	}
	robot := map[string]any{"action": "exec", "only": []string{"ROBOT_USER"}, "command": []string{"deploy"}}

	text, err := s.call(t, "rowan", "work", robot)
	require.NoError(t, err)
	assert.Equal(t, "SECRETS EXEC STARTING as=ada keys=1 cmd=deploy\ntoken=sk-sealed-two\nSECRETS EXEC EXIT 0\n", text)
	assert.Equal(t, []string{s.root + " rowan/work ROBOT_USER"}, s.asked, "the slot the session is bound to, under this server")
	require.Len(t, s.runs, 1)
	assert.Contains(t, s.runs[0].env, "ROBOT_USER="+fakeVaultUser)

	// Another AI's name, or this AI's on another account, is not found: only the bound slot is read.
	for _, only := range []string{"STELLA_ONLY", "OTHER_ACCOUNT_ONLY"} {
		s.asked, s.runs = nil, nil
		_, err = s.call(t, "rowan", "work", map[string]any{"action": "exec", "only": []string{only}, "command": []string{"deploy"}})
		require.Error(t, err)
		assert.Contains(t, err.Error(), "reason=no-name")
		assert.NotContains(t, err.Error(), "fake")
		assert.Equal(t, []string{s.root + " rowan/work " + only}, s.asked)
		assert.Empty(t, s.runs)
	}

	// A granted AI reads its own vault, never the admin's; an AI with no grant reads none.
	s.asked, s.runs = nil, nil
	s.grants(t, "stella secrets.exec\n")
	_, err = s.call(t, "stella", "work", robot)
	require.NoError(t, err)
	assert.Equal(t, []string{s.root + " stella/work ROBOT_USER"}, s.asked)
	require.Len(t, s.runs, 1)
	assert.Contains(t, s.runs[0].env, "ROBOT_USER=stella-user-fake")
	assert.NotContains(t, s.runs[0].env, "ROBOT_USER="+fakeVaultUser)

	s.asked, s.runs = nil, nil
	_, err = s.call(t, "payg", "metered", robot)
	require.Error(t, err, "no admin and no grant")
	assert.Empty(t, s.asked, "refused before any vault is opened")
	assert.Empty(t, s.runs)
}

// vaultValues opens a store with the tool it is given (lockedSlot's, in nexus) and hands back only the names asked.
func TestVaultValuesKeepsOnlyTheNamesAsked(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.seed("ada", map[string]string{"ROBOT_USER": fakeVaultUser, "ROBOT_PASS": fakeVaultPass, "OTHER": "other-fake"})
	env := append([]string{"NOVA_SECRETS_STORE=" + h.store, "NOVA_SECRETS_KEY=" + h.key, "NOVA_SECRETS_SEAT=ada"}, h.environ...)
	tl := tool{stdin: strings.NewReader(""), stdout: io.Discard, stderr: io.Discard, environ: env, run: h.run,
		lookPath: func(name string) (string, error) { return "/bin/" + name, nil }, rename: renameSynced}
	got, err := vaultValues(tl, []string{"ROBOT_USER", "MISSING"})
	require.NoError(t, err)
	assert.Equal(t, map[string]string{"ROBOT_USER": fakeVaultUser}, got)

	// A slot made with no store in it yet holds nothing.
	tl.environ = append([]string{"NOVA_SECRETS_STORE=" + filepath.Join(t.TempDir(), "none"), "NOVA_SECRETS_KEY=" + h.key, "NOVA_SECRETS_SEAT=ada"}, h.environ...)
	got, err = vaultValues(tl, []string{"ROBOT_USER"})
	require.NoError(t, err)
	assert.Empty(t, got)
}

// readVault: a vault never made holds nothing; one another login could reach is refused in words with no path but its
// own slot's name and no value.
func TestReadVaultOfAMissingOrUnsafeSlot(t *testing.T) {
	t.Parallel()
	root := t.TempDir()
	got, err := readVault(root, "rowan", "work", []string{"ROBOT_USER"})
	require.NoError(t, err)
	assert.Empty(t, got)

	slot := filepath.Join(root, "vault", "rowan", "work")
	require.NoError(t, os.MkdirAll(slot, 0o700))
	require.NoError(t, os.Chmod(filepath.Join(root, "vault"), 0o755))
	_, err = readVault(root, "rowan", "work", []string{"ROBOT_USER"})
	require.Error(t, err)
	assert.Equal(t, "the calling AI's own vault (vault/rowan/work) could not be read", err.Error())

	_, err = readVault(root, "../stella", "work", []string{"ROBOT_USER"})
	assert.Error(t, err, "a slot name is one path component")
}
