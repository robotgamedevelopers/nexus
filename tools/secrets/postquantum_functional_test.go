//go:build functional

package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// TestFunctionalRekeyToPostQuantum runs the built binary on real sops, age-keygen and git in the test's own
// directory: a classic store with two seats and a grant still opens; a post-quantum seat on it is refused as
// mixed; rekey moves it to post-quantum keys; the new seat keys open their values, the old keys open nothing, and
// no file names a classic key.
func TestFunctionalRekeyToPostQuantum(t *testing.T) {
	t.Parallel()
	sops, err := exec.LookPath("sops")
	if err != nil {
		t.Skip("sops not on PATH")
	}
	ageKeygen, err := exec.LookPath("age-keygen")
	if err != nil {
		t.Skip("age-keygen not on PATH")
	}
	dir := t.TempDir()
	bin := filepath.Join(dir, "nova-secrets")
	build := exec.Command("go", "build", "-o", bin, ".")
	build.Stderr = os.Stderr
	require.NoError(t, build.Run())
	keys, store, pins := filepath.Join(dir, "keys"), filepath.Join(dir, "store"), filepath.Join(dir, "pins")
	require.NoError(t, os.Mkdir(keys, 0o700))
	env := append(os.Environ(), "HOME="+dir, "GIT_CONFIG_GLOBAL=/dev/null", "GIT_CONFIG_NOSYSTEM=1",
		"GIT_AUTHOR_NAME=t", "GIT_AUTHOR_EMAIL=t@t", "GIT_COMMITTER_NAME=t", "GIT_COMMITTER_EMAIL=t@t")
	run := func(stdin string, want int, args ...string) string {
		t.Helper()
		cmd := exec.Command(bin, args...)
		cmd.Env, cmd.Stdin = env, strings.NewReader(stdin)
		out, err := cmd.CombinedOutput()
		code := 0
		if ee, ok := err.(*exec.ExitError); ok {
			code = ee.ExitCode()
		} else {
			require.NoError(t, err)
		}
		require.Equal(t, want, code, "%v: %s", args, out)
		for _, v := range []string{"ada-pq-xyz", "bo-pq-xyz", "fleet-pq-xyz"} {
			assert.NotContains(t, string(out), v)
		}
		return string(out)
	}
	keygen := func(name, flag string) (string, string) {
		key := filepath.Join(keys, name+".key")
		out, err := exec.Command(ageKeygen, flag, "-o", key).CombinedOutput()
		require.NoError(t, err, "age-keygen %s -o: %s", flag, out)
		pub, err := exec.Command(ageKeygen, "-y", key).Output()
		require.NoError(t, err)
		return key, strings.TrimSpace(string(pub))
	}
	recKey, recPub := keygen("recovery", "-pq=false")
	ada, adaPub := keygen("ada", "-pq=false")
	bo, boPub := keygen("bo", "-pq=false")
	run("", 0, "init", "--store", store, "--recovery", recPub, "--pins", pins)
	run("", 0, "seat", "add", "ada", adaPub, "--store", store)
	run("", 0, "seat", "add", "bo", boPub, "--store", store)
	adaSeat := []string{"--store", store, "--as", "ada", "--key", ada, "--sops", sops}
	boSeat := []string{"--store", store, "--as", "bo", "--key", bo, "--sops", sops}
	run("ada-pq-xyz\n", 0, append([]string{"set", "ADA_TOKEN", "--pins", pins}, adaSeat...)...)
	run("fleet-pq-xyz\n", 0, append([]string{"set", "FLEET", "--pins", pins}, adaSeat...)...)
	run("bo-pq-xyz\n", 0, append([]string{"set", "BO_TOKEN", "--pins", pins}, boSeat...)...)
	run("", 0, append([]string{"grant", "FLEET", "--to", "bo", "--pins", pins, "--pub", boPub}, adaSeat...)...)
	check := func(seat []string, name, want string) {
		t.Helper()
		got := run("", 0, append(append([]string{"exec"}, seat...), "--only", name, "--", "sh", "-c", `test "$`+name+`" = `+want+` && echo delivered`)...)
		assert.Contains(t, got, "delivered")
	}
	check(adaSeat, "ADA_TOKEN", "ada-pq-xyz") // a classic file opens as before
	check(boSeat, "FLEET", "fleet-pq-xyz")

	_, cyPub := keygen("cy", "-pq")
	assert.Contains(t, run("", 2, "seat", "add", "cy", cyPub, "--store", store), "reason=mixed-recipients")

	newRec, newRecPub := keygen("recovery-pq", "-pq")
	adaPQ, adaPQPub := keygen("ada-pq", "-pq")
	boPQ, boPQPub := keygen("bo-pq", "-pq")
	keyFile := filepath.Join(dir, "new-keys")
	require.NoError(t, os.WriteFile(keyFile, []byte("ada "+adaPQPub+"\nbo "+boPQPub+"\nrecovery "+newRecPub+"\n"), 0o644))
	rekey := []string{"rekey", "--store", store, "--key", recKey, "--keys", keyFile, "--verify-key", newRec, "--pins", pins, "--sops", sops}
	assert.Contains(t, run("", 0, rekey...), "SECRETS REKEY OK seats=2 files=3 resealed=3 pins=2 committed")
	assert.Contains(t, run("", 0, rekey...), "resealed=0 pins=2 unchanged")

	for _, f := range []string{"ada.yaml", "bo.yaml", "bo.grants.yaml", ".sops.yaml", "recovery.pub"} {
		b, err := os.ReadFile(filepath.Join(store, f))
		require.NoError(t, err)
		for _, old := range []string{recPub, adaPub, boPub} {
			assert.NotContains(t, string(b), old, "%s names a classic key", f)
		}
	}
	adaNew := []string{"--store", store, "--as", "ada", "--key", adaPQ, "--sops", sops}
	boNew := []string{"--store", store, "--as", "bo", "--key", boPQ, "--sops", sops}
	check(adaNew, "ADA_TOKEN", "ada-pq-xyz")
	check(boNew, "BO_TOKEN", "bo-pq-xyz")
	check(boNew, "FLEET", "fleet-pq-xyz")
	run("", 125, append(append([]string{"exec"}, adaSeat...), "--only", "ADA_TOKEN", "--", "true")...)
	// set and grant go on in the post-quantum store, through the rewritten pins
	run("ada-pq-two\n", 0, append([]string{"set", "ADA_TWO", "--pins", pins}, adaNew...)...)
	run("", 0, append([]string{"grant", "FLEET", "--to", "bo", "--pins", pins}, adaNew...)...)
	check(boNew, "FLEET", "fleet-pq-xyz")
	// the old recovery key opens nothing now
	cmd := exec.Command(sops, "-d", "--output", os.DevNull, "ada.yaml")
	cmd.Dir, cmd.Env = store, append(env, "SOPS_AGE_KEY_FILE="+recKey)
	assert.Error(t, cmd.Run())
}
