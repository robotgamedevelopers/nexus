package main

import (
	"context"
	"errors"
	"slices"
	"strings"
	"testing"
)

// The record of the services the server runs, as services.json holds it: the sprint-run row is the one read.
const servicesText = `{"version": 1, "services": [
 {"name": "sprint-worker-studio", "owner": "nexus-server", "enabled": true,
  "argv": ["/h/.local/bin/nova-secrets", "exec", "--only", "X", "--", "/h/.local/bin/nova-sprint", "worker", "--as", "studio"],
  "env": {"HOME": "/h"}, "cwd": "/h"},
 {"name": "old-run", "owner": "nexus-server", "enabled": false,
  "argv": ["/old/nova-sprint", "run"], "env": {}, "cwd": "/old"},
 {"name": "sprint-run", "owner": "nexus-server", "enabled": true,
  "argv": ["/h/.local/bin/nova-secrets", "exec", "--store", "/h/s", "--only", "NOVA_BUS_PASSWORD,NOVA_SPRINT_PG_PASSWORD", "--", "/h/.local/bin/nova-sprint", "run", "--listen", "1.2.3.4:8080"],
  "env": {"NOVA_BUS_REDIS": "127.0.0.1:6379", "NOVA_BUS_USER": "bus", "HOME": "/h", "NOVA_SPRINT_AS": "studio"}, "cwd": "/h"}
]}`

func testLauncher(t *testing.T) launcher {
	t.Helper()
	l, err := sprintLauncher([]byte(servicesText))
	if err != nil {
		t.Fatal(err)
	}
	return l
}

// fake answers each run in turn and records what it was asked.
type fake struct {
	calls   []fakeCall
	answers []result
	err     error
}

type fakeCall struct {
	argv, env []string
	dir       string
	stdin     string
}

func (f *fake) run(_ context.Context, argv, env []string, dir string, stdin []byte) (result, error) {
	f.calls = append(f.calls, fakeCall{argv, env, dir, string(stdin)})
	if f.err != nil {
		return result{}, f.err
	}
	if len(f.answers) == 0 {
		return result{Output: []byte("ok\n")}, nil
	}
	r := f.answers[0]
	f.answers = f.answers[1:]
	return r, nil
}

func callWith(t *testing.T, f *fake, ai, body string) (result, error) {
	t.Helper()
	return call(context.Background(), ai, strings.NewReader(body), testLauncher(t), f.run)
}

func TestLauncherIsTheSprintRunService(t *testing.T) {
	l := testLauncher(t)
	if l.Sprint != "/h/.local/bin/nova-sprint" || l.Dir != "/h" {
		t.Fatalf("launcher %+v", l)
	}
	want := []string{"/h/.local/bin/nova-secrets", "exec", "--store", "/h/s", "--only", "NOVA_BUS_PASSWORD,NOVA_SPRINT_PG_PASSWORD", "--"}
	if !slices.Equal(l.Prefix, want) {
		t.Fatalf("prefix %q", l.Prefix)
	}
	// The service's own acting name is never the caller's.
	if !slices.Equal(l.Env, []string{"HOME=/h", "NOVA_BUS_REDIS=127.0.0.1:6379", "NOVA_BUS_USER=bus"}) {
		t.Fatalf("env %q", l.Env)
	}
}

func TestNoSprintServiceIsRefused(t *testing.T) {
	for _, text := range []string{`{"services": []}`, `{"services": [{"name":"x","enabled":false,"argv":["/a/nova-sprint","run"]}]}`, `not json`} {
		if _, err := sprintLauncher([]byte(text)); err == nil {
			t.Fatalf("%s: no refusal", text)
		}
	}
	if _, err := sprintLauncher([]byte(`{"services": [{"name":"r","argv":["nova-sprint","run"]}]}`)); err == nil || !strings.Contains(err.Error(), "relative") {
		t.Fatalf("relative path: %v", err)
	}
}

func TestVerbMapsToItsArgvAsTheCaller(t *testing.T) {
	cases := []struct {
		body string
		tail []string
	}{
		{`{"action":"take","args":["c1@2"]}`, []string{"take", "c1@2", "--as", "stella"}},
		{`{"action":"finish","args":["c1@2","--head","abc","--epoch","3"]}`, []string{"finish", "c1@2", "--head", "abc", "--epoch", "3", "--as", "stella"}},
		{`{"action":"stream add","args":["s","--repo","o/r"]}`, []string{"stream", "add", "s", "--repo", "o/r", "--as", "stella"}},
		{`{"action":"policy activate","args":["4"]}`, []string{"policy", "activate", "4", "--as", "stella"}},
		{`{"action":"next"}`, []string{"next", "--as", "stella"}},
		{`{"action":"help","args":["take"]}`, []string{"help", "take"}},
		{`{"action":"version"}`, []string{"version"}},
	}
	for _, c := range cases {
		f := &fake{}
		r, err := callWith(t, f, "stella", c.body)
		if err != nil || r.Code != 0 || string(r.Output) != "ok\n" {
			t.Fatalf("%s: %v %+v", c.body, err, r)
		}
		got := f.calls[0]
		want := append(append(slices.Clone(testLauncher(t).Prefix), "/h/.local/bin/nova-sprint"), c.tail...)
		if !slices.Equal(got.argv, want) {
			t.Fatalf("%s:\n got %q\nwant %q", c.body, got.argv, want)
		}
		if got.dir != "/h" {
			t.Fatalf("dir %q", got.dir)
		}
		as := slices.Contains(got.env, "NOVA_SPRINT_AS=stella")
		if as == (c.tail[0] == "help" || c.tail[0] == "version") {
			t.Fatalf("%s: NOVA_SPRINT_AS in env is %v: %q", c.body, as, got.env)
		}
	}
}

func TestStdinGoesToWake(t *testing.T) {
	f := &fake{}
	if _, err := callWith(t, f, "emma", `{"action":"wake","stdin":"DEAL c1@1\n"}`); err != nil {
		t.Fatal(err)
	}
	if f.calls[0].stdin != "DEAL c1@1\n" {
		t.Fatalf("stdin %q", f.calls[0].stdin)
	}
	if _, err := callWith(t, &fake{}, "emma", `{"action":"take","args":["c"],"stdin":"x"}`); err == nil {
		t.Fatal("stdin for take was not refused")
	}
}

func TestRefusalsBeforeAnyRun(t *testing.T) {
	for _, body := range []string{
		`{"action":"run"}`, `{"action":"worker"}`, `{"action":"dash"}`, `{"action":"rm"}`,
		`{"action":"take","args":["c1@1","--as","rowan"]}`,
		`{"action":"take","args":["--as=rowan"]}`,
		`{"action":"show","args":["--internal-store-setup"]}`,
		`{"action":"show","unknown":1}`,
		`{"action":"show","args":["a\u0000b"]}`,
		`nope`,
	} {
		f := &fake{}
		if _, err := callWith(t, f, "stella", body); err == nil || len(f.calls) != 0 {
			t.Fatalf("%s: err %v, %d runs", body, err, len(f.calls))
		}
	}
	if _, err := callWith(t, &fake{}, "-x", `{"action":"next"}`); err == nil {
		t.Fatal("a caller that is not a bus name was not refused")
	}
}

func TestExitAndTextPassThrough(t *testing.T) {
	for _, code := range []int{1, 2} {
		f := &fake{answers: []result{{Output: []byte("SPRINT REFUSED take: not dealt to this row\nnext: nova-sprint next --as stella\n"), Code: code}}}
		r, err := callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`)
		if err != nil || r.Code != code || !strings.HasPrefix(string(r.Output), "SPRINT REFUSED take: not dealt") || len(f.calls) != 1 {
			t.Fatalf("exit %d: %v %+v (%d runs)", code, err, r, len(f.calls))
		}
	}
	f := &fake{err: errors.New("nova-sprint could not be run: no such file")}
	if _, err := callWith(t, f, "stella", `{"action":"next"}`); err == nil || !strings.Contains(err.Error(), "could not be run") {
		t.Fatalf("a run that failed to start: %v", err)
	}
}

func TestHookInFirstHooksAndRetriesOnce(t *testing.T) {
	refused := result{Output: []byte("SPRINT REFUSED take: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}
	f := &fake{answers: []result{refused, {Output: []byte("HOOKED stella role=worker\n")}, {Output: []byte("TAKEN c1@1\n")}}}
	r, err := callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`)
	if err != nil || r.Code != 0 || len(f.calls) != 3 {
		t.Fatalf("%v %+v (%d runs)", err, r, len(f.calls))
	}
	if tail := f.calls[1].argv[len(f.calls[1].argv)-5:]; !slices.Equal(tail, []string{"hook", "--role", "worker", "--as", "stella"}) {
		t.Fatalf("hook argv %q", f.calls[1].argv)
	}
	if !slices.Equal(f.calls[2].argv, f.calls[0].argv) {
		t.Fatalf("retry %q", f.calls[2].argv)
	}
	for _, s := range []string{"bus hook had started again", "HOOKED stella role=worker", "TAKEN c1@1"} {
		if !strings.Contains(string(r.Output), s) {
			t.Fatalf("output lacks %q:\n%s", s, r.Output)
		}
	}

	// A refused hook is returned, with the first refusal, and the verb is not run again.
	f = &fake{answers: []result{refused, {Output: []byte("SPRINT REFUSED hook: stella is not on the bus\n"), Code: 1}}}
	r, err = callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`)
	if err != nil || r.Code != 1 || len(f.calls) != 2 || !strings.Contains(string(r.Output), "not on the bus") {
		t.Fatalf("refused hook: %v %+v (%d runs)", err, r, len(f.calls))
	}

	// A refusal naming another row's hook, or another role word, is passed through untouched.
	for _, text := range []string{
		"SPRINT REFUSED take: hook in first: nova-sprint hook --as kim --role worker\n",
		"SPRINT REFUSED take: hook in first: nova-sprint hook --as stella --role boss\n",
	} {
		f = &fake{answers: []result{{Output: []byte(text), Code: 1}}}
		r, _ = callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`)
		if len(f.calls) != 1 || string(r.Output) != text {
			t.Fatalf("%q: %d runs, %q", text, len(f.calls), r.Output)
		}
	}
	// hook itself is never retried.
	f = &fake{answers: []result{refused}}
	if _, _ = callWith(t, f, "stella", `{"action":"hook","args":["--role","worker"]}`); len(f.calls) != 1 {
		t.Fatalf("hook retried: %d runs", len(f.calls))
	}
}
