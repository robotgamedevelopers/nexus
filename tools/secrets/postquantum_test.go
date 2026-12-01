package main

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// pq is a fake post-quantum recipient: age1pq1 and 1952 bech32 characters, the last one tag.
func pq(tag string) string { return "age1pq1" + strings.Repeat("q", 1951) + tag }

var (
	pqA   = pq("a")
	pqB   = pq("b")
	pqRec = pq("r")
)

func TestAgePubIsClassicOrPostQuantum(t *testing.T) {
	t.Parallel()
	for _, k := range []string{pubA, pqA} {
		assert.True(t, agePub.MatchString(k), k[:12])
	}
	for _, k := range []string{pqA[:len(pqA)-1], pqA + "q", strings.ToUpper(pqA), "age1pq1", pubA + "q", "AGE-SECRET-KEY-PQ-1X"} {
		assert.False(t, agePub.MatchString(k), k[:min(len(k), 12)])
	}
	assert.True(t, isPQ(pqA))
	assert.False(t, isPQ(pubA))
	assert.Equal(t, "-pq", keygenFlag(pqRec))
	assert.Equal(t, "-pq=false", keygenFlag(pubRec), "a seat key for a classic store stays classic, under age 1.4's post-quantum default too")
}

// The keys a fresh node makes are post-quantum: the fake age-keygen makes a key only when asked with -pq.
func TestNewKeysArePostQuantum(t *testing.T) {
	t.Parallel()
	h, _ := fresh(t)
	require.Equal(t, 0, h.main("set", "TAILSCALE_API_KEY", "--sops", "sops"), h.stderr.String())
	var made [][]string
	for _, c := range h.calls {
		if c.name == "age-keygen" && c.args[0] != "-y" {
			made = append(made, c.args)
		}
	}
	require.Len(t, made, 2, "the recovery key and the seat key")
	for _, a := range made {
		assert.Equal(t, []string{"-pq", "-o"}, a[:2])
	}
	// init names the age-keygen of the recovery key's kind for the node's own seat key
	for rec, flag := range map[string]string{pqRec: "-pq", pubRec: "-pq=false"} {
		h := newHarness(t)
		h.notRepo = true
		h.environ = append(h.environ, "NOVA_SECRETS_SEAT=ada")
		h.keyPub = "" // no key for the seat yet
		store := filepath.Join(t.TempDir(), "new")
		require.Equal(t, 0, h.main("init", "--store", store, "--recovery", rec), h.stderr.String())
		assert.Contains(t, h.stdout.String(), "next: age-keygen "+flag+" -o ")
	}
}

// A file is never sealed to a classic key and a post-quantum one: set, grant and rekey seal through seal, which
// refuses before sops runs, and seat add never writes such a rule.
func TestMixedRecipientsAreRefused(t *testing.T) {
	t.Parallel()
	h := newHarness(t)
	h.keyPub = pqA
	cfg := "creation_rules:\n  - path_regex: ^ada\\.yaml$\n    age: " + pqA + "," + pubRec + "\n"
	require.NoError(t, os.WriteFile(filepath.Join(h.store, ".sops.yaml"), []byte(cfg), 0o644))
	h.stdin = "sk-mixed-one\n"
	assert.Equal(t, 2, h.main(h.set("API_KEY")...))
	assert.Contains(t, h.stderr.String(), "SECRETS SET REFUSED reason=mixed-recipients: ada.yaml would be sealed to classic and post-quantum age keys together")
	assert.NoFileExists(t, filepath.Join(h.store, "ada.yaml"))
	for _, c := range h.calls {
		assert.False(t, c.name == "sops" && slices.Contains(c.args, "-e"), "sops never ran to seal")
	}
	h.noLeak("sk-mixed-one")

	s := newHarness(t)
	before, err := os.ReadFile(filepath.Join(s.store, ".sops.yaml"))
	require.NoError(t, err)
	assert.Equal(t, 2, s.main("seat", "add", "bo", pqB, "--store", s.store))
	assert.Contains(t, s.stderr.String(), "reason=mixed-recipients: bo.yaml would be sealed")
	after, _ := os.ReadFile(filepath.Join(s.store, ".sops.yaml"))
	assert.Equal(t, string(before), string(after))

	// a post-quantum store takes a post-quantum seat
	p := newHarness(t)
	require.NoError(t, os.WriteFile(filepath.Join(p.store, "recovery.pub"), []byte(pqRec+"\n"), 0o644))
	require.Equal(t, 0, p.main("seat", "add", "bo", pqB, "--store", p.store), p.stderr.String())
	assert.Equal(t, []string{pqB, pqRec}, p.ruleKeys(p.store, "bo.yaml"))
}

// rekeyHarness is a classic store with seats ada and bo, bo granted a value, and the new post-quantum keys in a file.
type rekeyHarness struct {
	*harness
	oldKey, newKey, keys string
	values               map[string]map[string]string // file -> values
}

func newRekey(t *testing.T) *rekeyHarness {
	h := newHarness(t)
	dir := t.TempDir()
	r := &rekeyHarness{harness: h, oldKey: filepath.Join(dir, "recovery.key"), newKey: filepath.Join(dir, "recovery-pq.key"), keys: filepath.Join(dir, "keys")}
	for _, k := range []string{r.oldKey, r.newKey} {
		require.NoError(t, os.WriteFile(k, []byte("not a real key\n"), 0o600))
	}
	h.pubOf = map[string]string{r.oldKey: pubRec, r.newKey: pqRec}
	cfg := "creation_rules:\n  - path_regex: ^ada\\.yaml$\n    age: " + pubA + "," + pubRec + "\n  - path_regex: ^bo\\.yaml$\n    age: " + pubB + "," + pubRec + "\n"
	require.NoError(t, os.WriteFile(filepath.Join(h.store, ".sops.yaml"), []byte(cfg), 0o644))
	require.NoError(t, os.WriteFile(filepath.Join(h.pins, "bo.pub"), []byte(pubB+"\n"), 0o600))
	r.values = map[string]map[string]string{
		"ada.yaml":       {"GH_TOKEN": "ghp-rekey-one", "API_KEY": "sk-rekey-two"},
		"bo.yaml":        {"BO_OWN": "bo-rekey-three"},
		"bo.grants.yaml": {"GH_TOKEN": "ghp-rekey-one"},
	}
	for f, v := range r.values {
		seat := strings.TrimSuffix(strings.TrimSuffix(f, ".yaml"), ".grants")
		require.NoError(t, os.WriteFile(filepath.Join(h.store, f), sealed(v, map[string]string{"ada": pubA, "bo": pubB}[seat], pubRec), 0o600))
	}
	require.NoError(t, os.WriteFile(r.keys, []byte("ada "+pqA+"\nbo "+pqB+"\nrecovery "+pqRec+"\n"), 0o644))
	return r
}

func (r *rekeyHarness) run() int {
	return r.main("rekey", "--store", r.store, "--key", r.oldKey, "--keys", r.keys, "--verify-key", r.newKey, "--pins", r.pins, "--sops", "sops")
}

func (r *rekeyHarness) read(f string) string {
	b, err := os.ReadFile(filepath.Join(r.store, f))
	require.NoError(r.t, err)
	return string(b)
}

func (r *rekeyHarness) noLeak() {
	r.harness.noLeak("ghp-rekey-one", "sk-rekey-two", "bo-rekey-three")
}

// rekey moves a classic store to post-quantum keys: every file re-sealed to the new keys with its values, no file
// replaced before every new copy opened with the new recovery key, then rules, recovery.pub and pins.
func TestRekeyMovesAStoreToPostQuantumKeys(t *testing.T) {
	t.Parallel()
	r := newRekey(t)
	require.Equal(t, 0, r.run(), r.stderr.String())
	assert.Equal(t, "SECRETS REKEY OK seats=2 files=3 resealed=3 pins=2 committed; run: git -C "+r.store+" push\n", r.stdout.String())
	newOf := map[string]string{"ada.yaml": pqA, "bo.yaml": pqB, "bo.grants.yaml": pqB}
	for f, v := range r.values {
		data := []byte(r.read(f))
		require.NoError(t, sealedTo(data, f, []string{newOf[f], pqRec}), f)
		assert.Equal(t, v, r.openAs(f, r.newKey), f)
	}
	assert.Equal(t, []string{pqA, pqRec}, r.ruleKeys(r.store, "ada.yaml"))
	assert.Equal(t, []string{pqB, pqRec}, r.ruleKeys(r.store, "bo.yaml"))
	assert.Equal(t, pqRec+"\n", r.read("recovery.pub"))
	for p, want := range map[string]string{"recovery.pub": pqRec, "bo.pub": pqB} {
		b, err := os.ReadFile(filepath.Join(r.pins, p))
		require.NoError(t, err)
		assert.Equal(t, want+"\n", string(b), p)
	}
	leftovers, _ := filepath.Glob(filepath.Join(r.store, ".*.rekey.yaml"))
	assert.Empty(t, leftovers)
	// write-ahead: every copy was opened with the new recovery key before the first file was replaced
	lastVerify, firstRename := -1, -1
	for i, c := range r.calls {
		if c.name == "sops" && c.args[0] == "-d" && envMap(c.env)["SOPS_AGE_KEY_FILE"] == r.newKey {
			lastVerify = i
		}
		if c.name == "rename" && firstRename < 0 {
			firstRename = i
		}
	}
	require.GreaterOrEqual(t, firstRename, 0)
	assert.Less(t, lastVerify, firstRename, "a file is replaced only after every copy is verified")
	assert.Contains(t, r.gitCalls(), []string{"commit", "-q", "-m", "rekey 3 seat file(s)", "--", "ada.yaml", "bo.yaml", "bo.grants.yaml", ".sops.yaml", "recovery.pub"})
	r.noLeak()
	// run again: nothing to do, and nothing is committed
	r.calls = nil
	require.Equal(t, 0, r.run(), r.stderr.String())
	assert.Contains(t, r.stdout.String(), "resealed=0 pins=2 unchanged")
	assert.Empty(t, r.gitCalls())
}

func (r *rekeyHarness) openAs(f, key string) map[string]string {
	r.t.Helper()
	data := []byte(r.read(f))
	require.True(r.t, r.opens(data, key), "%s opens with %s", f, key)
	return r.open(strings.TrimSuffix(f, ".yaml"))
}

// A copy that does not verify, or a seal that fails part way, replaces nothing: every file, the rules, the store's
// recovery key and the pins are as they were, and no copy is left.
func TestRekeyFailingPartWayLeavesTheStoreAsItWas(t *testing.T) {
	t.Parallel()
	for name, fault := range map[string]func(r *rekeyHarness){
		"seal fails on the second file": func(r *rekeyHarness) { r.failEncFile = "bo.grants.yaml" },
		"a copy does not verify":        func(r *rekeyHarness) { r.failDecFile = ".bo.rekey" },
	} {
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			r := newRekey(t)
			before := map[string]string{}
			for _, f := range []string{"ada.yaml", "bo.yaml", "bo.grants.yaml", ".sops.yaml", "recovery.pub"} {
				before[f] = r.read(f)
			}
			fault(r)
			assert.Equal(t, 2, r.run())
			assert.Regexp(t, `^SECRETS REKEY REFUSED reason=(sops|not-verified): `, r.stderr.String())
			for f, b := range before {
				assert.Equal(t, b, r.read(f), f)
			}
			b, _ := os.ReadFile(filepath.Join(r.pins, "recovery.pub"))
			assert.Equal(t, pubRec+"\n", string(b))
			leftovers, _ := filepath.Glob(filepath.Join(r.store, ".*.rekey.yaml"))
			assert.Empty(t, leftovers)
			assert.Empty(t, r.gitCalls())
			assert.Zero(t, r.renames)
			r.noLeak()
		})
	}
}

// A rekey stopped while replacing leaves each file whole, sealed to its old keys or its new ones and never a mix;
// the same rekey run again finishes it.
func TestRekeyStoppedWhileReplacingIsRunAgain(t *testing.T) {
	t.Parallel()
	r := newRekey(t)
	r.failRename = 2
	assert.Equal(t, 2, r.run())
	assert.Contains(t, r.stderr.String(), "run the same rekey again")
	moved := 0
	for f := range r.values {
		rs, _ := recipientsOf([]byte(r.read(f)))
		pqs := slices.ContainsFunc(rs, isPQ)
		assert.NoError(t, notMixed(f, rs...), f)
		if pqs {
			moved++
			assert.True(t, r.opens([]byte(r.read(f)), r.newKey), f)
		} else {
			assert.True(t, r.opens([]byte(r.read(f)), r.oldKey), f)
		}
	}
	assert.Equal(t, 1, moved)
	assert.Equal(t, pubRec+"\n", r.read("recovery.pub"), "the rules follow the files")
	// git status shows the one file replaced: rekey's own change, which it may start from
	var dirty []string
	for f := range r.values {
		if rs, _ := recipientsOf([]byte(r.read(f))); slices.ContainsFunc(rs, isPQ) {
			dirty = append(dirty, " M "+f)
		}
	}
	r.status = strings.Join(dirty, "\x00") + "\x00"
	r.failRename = 0
	require.Equal(t, 0, r.run(), r.stderr.String())
	assert.Contains(t, r.stdout.String(), "resealed=2 ")
	for f, v := range r.values {
		assert.Equal(t, v, r.openAs(f, r.newKey), f)
	}
	r.noLeak()
}

func TestRekeyRefusals(t *testing.T) {
	t.Parallel()
	for name, c := range map[string]struct {
		keys, status, want string
		verify             string // the new recovery key's public half
		old                string // --key's public half
	}{
		"--key is a seat's key":     {old: pubA, want: "reason=key-changed: "},
		"a classic new key":         {keys: "ada " + pubC + "\nbo " + pqB + "\nrecovery " + pqRec + "\n", want: "nova-secrets rekey: --keys "},
		"a seat with no new key":    {keys: "ada " + pqA + "\nrecovery " + pqRec + "\n", want: "--keys has no line for the seat bo"},
		"a seat with no rule":       {keys: "ada " + pqA + "\nbo " + pqB + "\ncy " + pq("c") + "\nrecovery " + pqRec + "\n", want: "--keys names cy, which has no rule"},
		"no recovery line":          {keys: "ada " + pqA + "\nbo " + pqB + "\n", want: "has no \"recovery <age1pq1...>\" line"},
		"one key twice":             {keys: "ada " + pqA + "\nbo " + pqA + "\nrecovery " + pqRec + "\n", want: "each seat and key once"},
		"verify key is another key": {verify: pq("z"), want: "reason=key-changed: --verify-key is the private half of"},
		"an uncommitted change":     {status: " M notes.txt\x00", want: "reason=git: "},
		"a stray seat file change":  {status: " M ada.yaml\x00", want: "has a change git has not committed (ada.yaml)"},
	} {
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			r := newRekey(t)
			if c.keys != "" {
				require.NoError(t, os.WriteFile(r.keys, []byte(c.keys), 0o644))
			}
			if c.verify != "" {
				r.pubOf[r.newKey] = c.verify
			}
			if c.old != "" {
				r.pubOf[r.oldKey] = c.old
			}
			r.status = c.status
			before := r.read("ada.yaml")
			assert.Equal(t, 2, r.run())
			assert.Contains(t, r.stderr.String(), c.want)
			assert.Equal(t, before, r.read("ada.yaml"))
			for _, call := range r.calls {
				assert.NotEqual(t, "sops", call.name, "refused before sops runs")
			}
		})
	}
	r := newRekey(t)
	assert.Equal(t, 2, r.main("rekey", "--store", r.store, "--keys", r.keys, "--verify-key", r.newKey))
	assert.Contains(t, r.stderr.String(), "missing --key <the recovery key now>", "the key that opens every file is given by hand, never a default")
}

// A rekey whose commit failed is finished by the same rekey: it finds its own uncommitted change and commits it.
func TestRekeyWhoseCommitFailedCommitsOnTheNextRun(t *testing.T) {
	t.Parallel()
	r := newRekey(t)
	r.failCommit = true
	assert.Equal(t, 2, r.run())
	assert.Equal(t, pqRec+"\n", r.read("recovery.pub"))
	r.failCommit = false
	r.status = " M ada.yaml\x00 M bo.yaml\x00 M bo.grants.yaml\x00 M .sops.yaml\x00 M recovery.pub\x00"
	r.calls = nil
	require.Equal(t, 0, r.run(), r.stderr.String())
	assert.Contains(t, r.stdout.String(), "resealed=0 pins=2 committed")
	assert.Contains(t, r.gitCalls(), []string{"commit", "-q", "-m", "rekey 3 seat file(s)", "--", "ada.yaml", "bo.yaml", "bo.grants.yaml", ".sops.yaml", "recovery.pub"})
	r.noLeak()
}
