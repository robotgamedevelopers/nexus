package main

import (
	"context"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

func hookFirst(ai, verb, role string) result {
	return result{Output: []byte("SPRINT REFUSED " + verb + ": hook in first: nova-sprint hook --as " + ai + " --role " + role + "\n"), Code: 1}
}

var workerHelp = result{Output: []byte("who: worker or coordinator\n")}

func ranHook(f *fake) bool {
	for _, c := range f.calls {
		if i := slices.Index(c.argv, "/h/.local/bin/nova-sprint"); i >= 0 && i+1 < len(c.argv) && c.argv[i+1] == "hook" {
			return true
		}
	}
	return false
}

// The dogfood of 2026-11-30: an AI that never hooked in called policy show (a worker's verb, by nova-sprint's help)
// and was told "hook in first"; the helper hooked it in as a worker, and the sprint could deal to it. An AI with no hook
// recorded through this server is never hooked in, whatever the verb and whatever role nova-sprint names.
func TestAnAIThatNeverHookedInHereIsNeverHookedIn(t *testing.T) {
	for _, c := range []struct{ verb, role, args string }{
		{"policy show", "worker", `[]`},
		{"identity", "coordinator", `[]`},
		{"take", "worker", `["c1@1"]`},
		{"hold", "coordinator", `["kim","--reason","y"]`},
	} {
		f := &fake{answers: []result{hookFirst("rowan", c.verb, c.role), workerHelp, {Output: []byte("HOOKED rowan\n")}, {Output: []byte("ok\n")}}}
		r, err := callWith(t, f, "rowan", `{"action":"`+c.verb+`","args":`+c.args+`}`)
		if err != nil || r.Code != 1 || ranHook(f) {
			t.Fatalf("%s: %v %+v, hooked %v (%d runs)", c.verb, err, r, ranHook(f), len(f.calls))
		}
		if !strings.Contains(string(r.Output), `call nexus_sprint with action hook and args ["--role", "`+c.role+`"]`) {
			t.Fatalf("%s: output does not say how to hook in:\n%s", c.verb, r.Output)
		}
	}
}

// with is a caller whose server keeps its record in a test directory of its own.
func with(t *testing.T, ai string) caller {
	return withRuns(t, ai)
}

func callC(t *testing.T, c caller, f *fake, body string) result {
	t.Helper()
	r, err := call(context.Background(), c, strings.NewReader(body), testLauncher(t), f.run)
	if err != nil {
		t.Fatalf("%s: %v", body, err)
	}
	return r
}

// The record: a hook through this server records the role, and only then does "hook in first" hook the AI in again,
// in that role, for a verb that acts; never for a read; never after its own unhook.
func TestOnlyARowHookedHereIsHookedInAgain(t *testing.T) {
	stella := with(t, "stella")
	// Before any hook: a write is refused and nothing hooks.
	f := &fake{answers: []result{hookFirst("stella", "take", "worker")}}
	if r := callC(t, stella, f, `{"action":"take","args":["c1@1"]}`); r.Code != 1 || ranHook(f) {
		t.Fatalf("no record: %+v", r)
	}
	// A refused hook records nothing.
	f = &fake{answers: []result{{Output: []byte("SPRINT REFUSED hook: stella is not on the bus\n"), Code: 1}}}
	callC(t, stella, f, `{"action":"hook","args":["--role","worker"]}`)
	if got := recordedRole(stella.Hooks, "stella"); got != "" {
		t.Fatalf("a refused hook recorded %q", got)
	}
	// The AI's own hook records its role.
	f = &fake{answers: []result{{Output: []byte("HOOKED stella role=worker\n")}}}
	callC(t, stella, f, `{"action":"hook","args":["--role","worker"]}`)
	if got := recordedRole(stella.Hooks, "stella"); got != "worker" {
		t.Fatalf("record %q after hook", got)
	}
	// A read is never hooked in for, even with the record.
	for _, read := range []string{`{"action":"policy show"}`, `{"action":"policy check","args":["3"]}`, `{"action":"show","args":["c1"]}`,
		`{"action":"queue"}`, `{"action":"check"}`, `{"action":"next"}`, `{"action":"identity"}`, `{"action":"judge"}`, `{"action":"help"}`} {
		f = &fake{answers: []result{hookFirst("stella", "x", "worker"), workerHelp}}
		if r := callC(t, stella, f, read); r.Code != 1 || ranHook(f) || !strings.Contains(string(r.Output), "only reads") {
			t.Fatalf("%s: %+v hooked %v", read, r, ranHook(f))
		}
	}
	// A verb that acts is hooked in for, once, in the recorded role.
	f = &fake{answers: []result{hookFirst("stella", "take", "worker"), workerHelp, {Output: []byte("HOOKED stella role=worker\n")}, {Output: []byte("TAKEN c1@1\n")}}}
	if r := callC(t, stella, f, `{"action":"take","args":["c1@1"]}`); r.Code != 0 || !ranHook(f) || !strings.Contains(string(r.Output), "TAKEN c1@1") {
		t.Fatalf("take with the record: %+v (%d runs)", r, len(f.calls))
	}
	// A role other than the one recorded is never hooked in.
	f = &fake{answers: []result{hookFirst("stella", "hold", "coordinator")}}
	if r := callC(t, stella, f, `{"action":"hold","args":["kim","--reason","y"]}`); r.Code != 1 || ranHook(f) || !strings.Contains(string(r.Output), "you hooked in here as worker") {
		t.Fatalf("another role: %+v", r)
	}
	// Unhooking another row (as the coordinator) keeps the record; the AI's own unhook removes it.
	callC(t, stella, &fake{}, `{"action":"unhook","args":["kim"]}`)
	if got := recordedRole(stella.Hooks, "stella"); got != "worker" {
		t.Fatalf("record %q after unhooking kim", got)
	}
	callC(t, stella, &fake{}, `{"action":"unhook"}`)
	if got := recordedRole(stella.Hooks, "stella"); got != "" {
		t.Fatalf("record %q after unhook", got)
	}
	f = &fake{answers: []result{hookFirst("stella", "take", "worker"), workerHelp}}
	if r := callC(t, stella, f, `{"action":"take","args":["c1@1"]}`); r.Code != 1 || ranHook(f) {
		t.Fatalf("after unhook: %+v", r)
	}
	// nova-sprint's word that the AI is already hooked in records the role it names; up and restore, which hook their
	// caller in as coordinator, record that.
	emma := with(t, "emma")
	callC(t, emma, &fake{answers: []result{{Output: []byte("SPRINT REFUSED hook: emma is already hooked in as coordinator: nova-sprint next --as emma\n"), Code: 1}}},
		`{"action":"hook","args":["--role=coordinator"]}`)
	if got := recordedRole(emma.Hooks, "emma"); got != "coordinator" {
		t.Fatalf("already hooked: %q", got)
	}
	for _, verb := range []string{"up", "restore"} {
		c := with(t, "emma")
		inProcess(t, (&fake{}).run)
		callC(t, c, &fake{}, `{"action":"`+verb+`"}`)
		if got := recordedRole(c.Hooks, "emma"); got != "coordinator" {
			t.Fatalf("%s: %q", verb, got)
		}
		c = with(t, "emma")
		inProcess(t, (&fake{answers: []result{{Output: []byte("SPRINT REFUSED up: no\n"), Code: 1}}}).run)
		callC(t, c, &fake{}, `{"action":"`+verb+`"}`)
		if got := recordedRole(c.Hooks, "emma"); got != "" {
			t.Fatalf("refused %s recorded %q", verb, got)
		}
	}
}

// After nova-sprint #865 a row with no hook is refused with "<you> is not hooked in to the sprint", never "hook in
// first": the helper hooks no one in for it and says how to join.
func TestNotHookedInIsPassedThroughWithHowToJoin(t *testing.T) {
	stella := with(t, "stella")
	if err := recordRole(stella.Hooks, "stella", "worker"); err != nil {
		t.Fatal(err)
	}
	text := "SPRINT REFUSED take: stella is not hooked in to the sprint: nova-sprint hook --as stella --role worker\n"
	f := &fake{answers: []result{{Output: []byte(text), Code: 1}}}
	r := callC(t, stella, f, `{"action":"take","args":["c1@1"]}`)
	if r.Code != 1 || len(f.calls) != 1 || !strings.HasPrefix(string(r.Output), text) || !strings.Contains(string(r.Output), "never hooks you in") {
		t.Fatalf("%+v (%d runs)", r, len(f.calls))
	}
	// Another row's refusal is passed through untouched.
	other := "SPRINT REFUSED take: kim is not hooked in to the sprint: nova-sprint hook --as kim --role worker\n"
	f = &fake{answers: []result{{Output: []byte(other), Code: 1}}}
	if r := callC(t, stella, f, `{"action":"take","args":["c1@1"]}`); string(r.Output) != other {
		t.Fatalf("%q", r.Output)
	}
}

// The record is the server's: a link, a file another login could write, or a role word it does not know reads as none.
func TestTheRecordReadsOnlyAFileOfThisLogins(t *testing.T) {
	dir := filepath.Join(t.TempDir(), kHooksDir)
	if err := recordRole(dir, "stella", "worker"); err != nil {
		t.Fatal(err)
	}
	if info, err := os.Stat(dir); err != nil || info.Mode().Perm() != 0o700 {
		t.Fatalf("dir %v %v", info, err)
	}
	if err := os.Chmod(filepath.Join(dir, "stella"), 0o666); err != nil {
		t.Fatal(err)
	}
	if got := recordedRole(dir, "stella"); got != "" {
		t.Fatalf("a file others can write read as %q", got)
	}
	if err := os.WriteFile(filepath.Join(dir, "kim"), []byte("boss\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	if got := recordedRole(dir, "kim"); got != "" {
		t.Fatalf("an unknown role read as %q", got)
	}
	if err := recordRole(dir, "emma", "coordinator"); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(filepath.Join(dir, "emma"), filepath.Join(dir, "lee")); err != nil {
		t.Fatal(err)
	}
	if got := recordedRole(dir, "lee"); got != "" {
		t.Fatalf("a link read as %q", got)
	}
	if hooksDir("/h/.nexus/server/services.json") != "/h/.nexus/server/sprint-hooks" {
		t.Fatal(hooksDir("/h/.nexus/server/services.json"))
	}
}

// The AI's own unhook removes the record even when nova-sprint refuses it (its row already unhooked by the
// coordinator): the AI has left, and a later "hook in first" must not hook it back in (WSprintRehookKept).
func TestARefusedOwnUnhookStillRemovesTheRecord(t *testing.T) {
	stella := with(t, "stella")
	if err := recordRole(stella.Hooks, "stella", "worker"); err != nil {
		t.Fatal(err)
	}
	callC(t, stella, &fake{answers: []result{{Output: []byte("SPRINT REFUSED unhook: stella has no hook\n"), Code: 1}}}, `{"action":"unhook"}`)
	if got := recordedRole(stella.Hooks, "stella"); got != "" {
		t.Fatalf("record %q after a refused unhook", got)
	}
}
