package main

import (
	"context"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"testing"
	"time"
)

// inProcess makes detached runs run at once through run, in the test's own process: start runs argv, writes its log
// and exit file, and wait finds it ended. No process is started and no time passes.
func inProcess(t *testing.T, run runner) {
	t.Helper()
	old := detach
	t.Cleanup(func() { detach = old })
	detach = inProcessDetacher(run)
}

func inProcessDetacher(run runner) detacher {
	return detacher{
		start: func(f runFiles, argv, env []string, dir string) (int, error) {
			r, err := run(context.Background(), argv, env, dir, nil)
			if err != nil {
				return 0, err
			}
			if err := os.WriteFile(f.pid(), []byte("1\n"), 0o600); err != nil {
				return 0, err
			}
			if err := os.WriteFile(f.log(), r.Output, 0o600); err != nil {
				return 0, err
			}
			return 1, os.WriteFile(f.exit(), []byte(strconv.Itoa(r.Code)+"\n"), 0o600)
		},
		alive: func(int) bool { return false },
		wait:  func(context.Context, runFiles, time.Duration) bool { return true },
	}
}

// running makes detached runs start and run on past the call: start records the argv and env it was given and a
// pid, alive says pid 77 runs, and wait comes back with nothing ended.
type running struct {
	argv, env []string
	starts    int
}

func (r *running) install(t *testing.T) {
	old := detach
	t.Cleanup(func() { detach = old })
	detach = detacher{
		start: func(f runFiles, argv, env []string, _ string) (int, error) {
			r.argv, r.env = argv, env
			r.starts++
			_ = os.WriteFile(f.log(), []byte("SECRETS EXEC STARTING as=studio\nstep 1 nova-tools: ok\nstep 2 runner-packages: checking\n"), 0o600)
			return 77, os.WriteFile(f.pid(), []byte("77\n"), 0o600)
		},
		alive: func(pid int) bool { return pid == 77 },
		wait:  func(context.Context, runFiles, time.Duration) bool { return false },
	}
}

func withRuns(t *testing.T, ai string) caller {
	dir := t.TempDir()
	return caller{Name: ai, Hooks: filepath.Join(dir, kHooksDir), Runs: filepath.Join(dir, kRunsDir)}
}

// nova-sprint refuses up with the database passwords in its environment and names env -u for both; the service's
// nova-secrets prefix injects NOVA_SPRINT_PG_PASSWORD. up and restore run with env -u before nova-sprint, inside the
// prefix, and without either password in the environment the helper gives.
func TestUpAndRestoreRunWithoutTheDatabasePasswords(t *testing.T) {
	for _, verb := range []string{"up", "restore"} {
		emma := withRuns(t, "emma")
		r := &running{}
		r.install(t)
		l := testLauncher(t)
		l.Env = append(l.Env, "NOVA_SPRINT_PG_PASSWORD=x", "NOVA_PG_ADMIN_PASSWORD=y")
		f := &fake{}
		if _, err := call(context.Background(), emma, strings.NewReader(`{"action":"`+verb+`"}`), l, f.run); err != nil {
			t.Fatal(err)
		}
		if len(f.calls) != 0 || r.starts != 1 {
			t.Fatalf("%s: %d runs in the call, %d started", verb, len(f.calls), r.starts)
		}
		want := append(append(slices.Clone(l.Prefix), kWithoutPasswords...), "/h/.local/bin/nova-sprint", verb, "--as", "emma")
		if !slices.Equal(r.argv, want) {
			t.Fatalf("%s:\n got %q\nwant %q", verb, r.argv, want)
		}
		for _, e := range r.env {
			if strings.HasPrefix(e, "NOVA_SPRINT_PG_PASSWORD=") || strings.HasPrefix(e, "NOVA_PG_ADMIN_PASSWORD=") {
				t.Fatalf("%s: env holds %s", verb, strings.SplitN(e, "=", 2)[0])
			}
		}
		if !slices.Contains(r.env, "NOVA_SPRINT_AS=emma") {
			t.Fatalf("%s: env %q", verb, r.env)
		}
	}
	// Every other verb runs as before, in the call, with the prefix and nothing put before nova-sprint.
	f := &fake{}
	if _, err := callWith(t, f, "emma", `{"action":"next"}`); err != nil || slices.Contains(f.calls[0].argv, "/usr/bin/env") {
		t.Fatalf("next: %v %q", err, f.calls[0].argv)
	}
}

// A run that ends within the call is returned as any verb's: its output (nova-secrets' line to the log) and exit
// status, and its files go.
func TestAnUpThatEndsInTheCallIsReturnedAsItEnded(t *testing.T) {
	emma := withRuns(t, "emma")
	inProcess(t, (&fake{answers: []result{{Output: []byte("SECRETS EXEC STARTING as=studio\nSPRINT REFUSED up: step 1: nova-fleet check red\n"), Code: 1}}}).run)
	r, err := call(context.Background(), emma, strings.NewReader(`{"action":"up"}`), testLauncher(t), (&fake{}).run)
	if err != nil || r.Code != 1 || string(r.Output) != "SPRINT REFUSED up: step 1: nova-fleet check red\n" {
		t.Fatalf("%v %+v %q", err, r, r.Output)
	}
	if entries, _ := os.ReadDir(emma.Runs); len(entries) != 0 {
		t.Fatalf("files left: %v", entries)
	}
	if got := recordedRole(emma.Hooks, "emma"); got != "" {
		t.Fatalf("a refused up recorded %q", got)
	}
	inProcess(t, (&fake{answers: []result{{Output: []byte("UP 10/10\n")}}}).run)
	if r, _ := call(context.Background(), emma, strings.NewReader(`{"action":"up"}`), testLauncher(t), (&fake{}).run); r.Code != 0 || recordedRole(emma.Hooks, "emma") != "coordinator" {
		t.Fatalf("%+v, record %q", r, recordedRole(emma.Hooks, "emma"))
	}
}

// A run past the call goes on: the call says so with its output so far; the next call starts nothing and says it
// still runs; once it has ended, the next call returns its output and exit status, once, and the one after starts a
// new run.
func TestAnUpThatOutlivesTheCallRunsOn(t *testing.T) {
	emma := withRuns(t, "emma")
	r := &running{}
	r.install(t)
	up := func() result {
		t.Helper()
		res, err := call(context.Background(), emma, strings.NewReader(`{"action":"up"}`), testLauncher(t), (&fake{}).run)
		if err != nil {
			t.Fatal(err)
		}
		return res
	}
	first := up()
	if first.Code != 0 || !strings.Contains(string(first.Output), "still running after 9m0s (process 77)") ||
		!strings.Contains(string(first.Output), "step 2 runner-packages: checking") || strings.Contains(string(first.Output), "SECRETS EXEC") {
		t.Fatalf("first: %+v\n%s", first, first.Output)
	}
	if again := up(); r.starts != 1 || !strings.Contains(string(again.Output), "is still running") {
		t.Fatalf("again: %d starts\n%s", r.starts, again.Output)
	}
	if got := recordedRole(emma.Hooks, "emma"); got != "" {
		t.Fatalf("a running up recorded %q", got)
	}
	base := filepath.Join(emma.Runs, "emma.up")
	if err := os.WriteFile(base+".log", []byte("step 10 first deal: ok\nUP 10/10\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(base+".exit", []byte("0\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	ended := up()
	if ended.Code != 0 || r.starts != 1 || !strings.Contains(string(ended.Output), "has ended") || !strings.Contains(string(ended.Output), "UP 10/10") {
		t.Fatalf("ended: %+v\n%s", ended, ended.Output)
	}
	if got := recordedRole(emma.Hooks, "emma"); got != "coordinator" {
		t.Fatalf("record %q after up ended", got)
	}
	if up(); r.starts != 2 {
		t.Fatalf("no new run after the ended one was reported: %d starts", r.starts)
	}
	// A run whose runner is gone with no exit file (a machine restart) is reported once, and its files go.
	if err := os.WriteFile(base+".pid", []byte("12\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	gone := up()
	if gone.Code != 1 || !strings.Contains(string(gone.Output), "ended with no exit status") {
		t.Fatalf("gone: %+v\n%s", gone, gone.Output)
	}
	if _, err := os.Stat(base + ".pid"); err == nil {
		t.Fatal("the gone run's files stayed")
	}
}

// The exit file: a status, then a note the runner adds when it ended nova-sprint itself.
func TestExitFile(t *testing.T) {
	for _, c := range []struct {
		text, note string
		code       int
	}{{"0\n", "", 0}, {"3\n", "", 3}, {"2 it did not end within 3h0m0s and was ended\n", "it did not end within 3h0m0s and was ended", 2}, {"x", "the run's exit file does not read", 2}} {
		if code, note := parseExit([]byte(c.text)); code != c.code || note != c.note {
			t.Fatalf("%q: %d %q", c.text, code, note)
		}
	}
}
