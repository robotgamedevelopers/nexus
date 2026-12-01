package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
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
	return call(context.Background(), caller{Name: ai}, strings.NewReader(body), testLauncher(t), f.run)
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

// The services file names the program this helper starts: only a file of this login's that no one else can write is
// read, never a group- or world-writable one or a link.
func TestServicesFileIsTheLoginsOwn(t *testing.T) {
	dir := t.TempDir()
	file := filepath.Join(dir, "services.json")
	if err := os.WriteFile(file, []byte(servicesText), 0o600); err != nil {
		t.Fatal(err)
	}
	if data, err := readServices(file); err != nil || string(data) != servicesText {
		t.Fatalf("an owner-only services file is read: %v", err)
	}
	for _, mode := range []os.FileMode{0o620, 0o602, 0o666} {
		if err := os.Chmod(file, mode); err != nil {
			t.Fatal(err)
		}
		if _, err := readServices(file); err == nil || !strings.Contains(err.Error(), "only it can write") {
			t.Fatalf("a services file with mode %v is refused, got %v", mode, err)
		}
	}
	if err := os.Chmod(file, 0o600); err != nil {
		t.Fatal(err)
	}
	link := filepath.Join(dir, "link.json")
	if err := os.Symlink(file, link); err != nil {
		t.Fatal(err)
	}
	if _, err := readServices(link); err == nil {
		t.Fatal("a link to the services file is refused")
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
		`{"action":"run"}`, `{"action":"worker"}`, `{"action":"dash"}`, `{"action":"rm -rf"}`,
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
	stella := with(t, "stella")
	if err := recordRole(stella.Hooks, "stella", "worker"); err != nil {
		t.Fatal(err)
	}
	callWith := func(t *testing.T, f *fake, _ string, body string) (result, error) {
		return call(context.Background(), stella, strings.NewReader(body), testLauncher(t), f.run)
	}
	refused := result{Output: []byte("SPRINT REFUSED take: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}
	takeHelp := result{Output: []byte("who: worker or coordinator\n")}
	f := &fake{answers: []result{refused, takeHelp, {Output: []byte("HOOKED stella role=worker\n")}, {Output: []byte("TAKEN c1@1\n")}}}
	r, err := callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`)
	if err != nil || r.Code != 0 || len(f.calls) != 4 {
		t.Fatalf("%v %+v (%d runs)", err, r, len(f.calls))
	}
	if tail := f.calls[2].argv[len(f.calls[2].argv)-5:]; !slices.Equal(tail, []string{"hook", "--role", "worker", "--as", "stella"}) {
		t.Fatalf("hook argv %q", f.calls[2].argv)
	}
	if !slices.Equal(f.calls[3].argv, f.calls[0].argv) {
		t.Fatalf("retry %q", f.calls[3].argv)
	}
	for _, s := range []string{"bus hook had started again", "HOOKED stella role=worker", "TAKEN c1@1"} {
		if !strings.Contains(string(r.Output), s) {
			t.Fatalf("output lacks %q:\n%s", s, r.Output)
		}
	}

	// A refused hook is returned, with the first refusal, and the verb is not run again.
	f = &fake{answers: []result{refused, takeHelp, {Output: []byte("SPRINT REFUSED hook: stella is not on the bus\n"), Code: 1}}}
	r, err = callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`)
	if err != nil || r.Code != 1 || len(f.calls) != 3 || !strings.Contains(string(r.Output), "not on the bus") {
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

// callAs is one call by c, whose directory and admin mark are the driver's.
func callAs(t *testing.T, f *fake, c caller, body string) (result, error) {
	t.Helper()
	return call(context.Background(), c, strings.NewReader(body), testLauncher(t), f.run)
}

// No spelling of the acting-name flag, and no `--` that would turn the helper's own trailing --as into a positional
// argument, reaches nova-sprint.
func TestEveryActingNameSpellingIsRefused(t *testing.T) {
	for _, args := range []string{
		`["c1@1","-as","rowan"]`, `["c1@1","-as=rowan"]`, `["c1@1","--AS","rowan"]`, `["c1@1","---as","rowan"]`,
		`["c1@1","-As=rowan"]`, `["c1@1","--"]`, `["--","--as","rowan"]`,
	} {
		f := &fake{}
		if _, err := callWith(t, f, "stella", `{"action":"take","args":`+args+`}`); err == nil || len(f.calls) != 0 {
			t.Fatalf("%s: err %v, %d runs", args, err, len(f.calls))
		}
	}
	// A word that only starts with "as" is an argument like any other.
	f := &fake{}
	if _, err := callWith(t, f, "stella", `{"action":"hold","args":["r1","--reason","as asked"]}`); err != nil || len(f.calls) != 1 {
		t.Fatalf("a reason starting with as: %v", err)
	}
}

// A verb is any one to three lowercase words nova-sprint documents (it refuses one it does not know); the services
// and nova-sprint's internal modes are refused here.
func TestNewVerbsPassWithoutAChangeHere(t *testing.T) {
	for _, c := range []struct {
		body string
		tail []string
	}{
		{`{"action":"work add","args":["--title","x"]}`, []string{"work", "add", "--title", "x", "--as", "stella"}},
		{`{"action":"work done","args":["w1"]}`, []string{"work", "done", "w1", "--as", "stella"}},
		{`{"action":"friend set","args":["kim","--width","2"]}`, []string{"friend", "set", "kim", "--width", "2", "--as", "stella"}},
	} {
		f := &fake{}
		if _, err := callWith(t, f, "stella", c.body); err != nil || len(f.calls) != 1 {
			t.Fatalf("%s: %v", c.body, err)
		}
		if got := f.calls[0].argv[len(f.calls[0].argv)-len(c.tail):]; !slices.Equal(got, c.tail) {
			t.Fatalf("%s: argv %q", c.body, f.calls[0].argv)
		}
	}
	for _, body := range []string{
		`{"action":"run"}`, `{"action":"worker","args":["--as","x"]}`, `{"action":"dash"}`, `{"action":"Take"}`,
		`{"action":"take --as"}`, `{"action":"a b c d"}`, `{"action":""}`, `{"action":"work  add"}`, `{"action":"--internal-x"}`,
	} {
		f := &fake{}
		if _, err := callWith(t, f, "stella", body); err == nil || len(f.calls) != 0 {
			t.Fatalf("%s: err %v, %d runs", body, err, len(f.calls))
		}
	}
}

// A host path an argument names is the caller's own: inside its directory, a link resolved first, a relative path
// taken from its directory. The admin, whose driver runs with no sandbox, names any path, as before.
func TestPathArgumentsStayInTheCallersDirectory(t *testing.T) {
	home := t.TempDir()
	project := filepath.Join(home, "emma")
	outside := filepath.Join(home, "outside")
	for _, d := range []string{project, outside, filepath.Join(project, "briefs")} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	for _, f := range []string{filepath.Join(project, "briefs", "c1.md"), filepath.Join(project, "p.star"), filepath.Join(outside, "x")} {
		if err := os.WriteFile(f, []byte("x"), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.Symlink(outside, filepath.Join(project, "link")); err != nil {
		t.Fatal(err)
	}
	real, _ := filepath.EvalSymlinks(project)
	emma := caller{Name: "emma", Project: project, Runs: filepath.Join(home, kRunsDir)}

	// What the coordinator does today, from its own directory: briefs, a policy file, a backup, a local stream.
	for _, c := range []struct {
		body string
		want []string
	}{
		{`{"action":"add","args":["--stream","s","--brief-file","` + project + `/briefs/c1.md"]}`, []string{"add", "--stream", "s", "--brief-file", real + "/briefs/c1.md"}},
		{`{"action":"add","args":["--stream","s","--brief-file","briefs/c1.md","p.star"]}`, []string{"add", "--stream", "s", "--brief-file", real + "/briefs/c1.md", real + "/p.star"}},
		{`{"action":"add","args":["--stream","s","--brief-file=briefs/c1.md"]}`, []string{"add", "--stream", "s", "--brief-file=" + real + "/briefs/c1.md"}},
		{`{"action":"policy set","args":["p.star","--reason","/etc is not a path here"]}`, []string{"policy", "set", real + "/p.star", "--reason", "/etc is not a path here"}},
		{`{"action":"policy check","args":["4"]}`, []string{"policy", "check", "4"}},
		{`{"action":"policy check","args":["./p.star"]}`, []string{"policy", "check", real + "/p.star"}},
		{`{"action":"backup","args":["--out","` + project + `"]}`, []string{"backup", "--out", real}},
		{`{"action":"restore","args":["` + project + `/new.dump"]}`, []string{"restore", real + "/new.dump"}},
		{`{"action":"stream add","args":["s","--repo","o/r","--gate","/usr/bin/make test"]}`, []string{"stream", "add", "s", "--repo", "o/r", "--gate", "/usr/bin/make test"}},
		{`{"action":"stream add","args":["s","--repo","file://` + project + `/briefs"]}`, []string{"stream", "add", "s", "--repo", "file://" + real + "/briefs"}},
		{`{"action":"hold","args":["kim","--reason","x"]}`, []string{"hold", "kim", "--reason", "x"}},
	} {
		f := &fake{}
		inProcess(t, f.run) // restore runs detached (detach.go)
		if _, err := callAs(t, f, emma, c.body); err != nil || len(f.calls) != 1 {
			t.Fatalf("%s: %v", c.body, err)
		}
		want := append(c.want, "--as", "emma")
		if got := f.calls[0].argv[len(f.calls[0].argv)-len(want):]; !slices.Equal(got, want) {
			t.Fatalf("%s:\n got %q\nwant %q", c.body, got, want)
		}
	}

	// Anywhere else on the host is refused before anything runs.
	for _, body := range []string{
		`{"action":"add","args":["--stream","s","--brief-file","` + outside + `/x"]}`,
		`{"action":"add","args":["--stream","s","--brief-file","../outside/x"]}`,
		`{"action":"add","args":["--stream","s","--brief-file","link/x"]}`,
		`{"action":"add","args":["--stream","s","--brief-file","briefs/c1.md","/etc/hosts"]}`,
		`{"action":"add","args":["--stream","s","--brief-file=/etc/hosts"]}`,
		`{"action":"policy set","args":["/etc/hosts","--reason","x"]}`,
		`{"action":"policy check","args":["../outside/x"]}`,
		`{"action":"backup","args":["--out","/tmp"]}`,
		`{"action":"backup","args":["--out=` + outside + `"]}`,
		`{"action":"restore","args":["` + outside + `/x"]}`,
		`{"action":"restore","args":["~/x.dump"]}`,
		`{"action":"stream add","args":["s","--repo","/etc"]}`,
		`{"action":"stream add","args":["s","--repo","file:///etc"]}`,
		`{"action":"bundle add","args":["--file","/etc/hosts"]}`,
	} {
		f := &fake{}
		if _, err := callAs(t, f, emma, body); err == nil || len(f.calls) != 0 {
			t.Fatalf("%s: err %v, %d runs", body, err, len(f.calls))
		}
	}
	// A caller whose directory the driver did not give names no path at all.
	if _, err := callAs(t, &fake{}, caller{Name: "emma"}, `{"action":"policy set","args":["/x/p.star","--reason","x"]}`); err == nil {
		t.Fatal("a path with no directory known was not refused")
	}
	// The admin's paths go as given.
	f := &fake{}
	admin := caller{Name: "rowan", Project: project, Admin: true}
	if _, err := callAs(t, f, admin, `{"action":"backup","args":["--out","/tmp"]}`); err != nil || !slices.Contains(f.calls[0].argv, "/tmp") {
		t.Fatalf("admin: %v %q", err, f.calls)
	}
}

func TestContextArguments(t *testing.T) {
	for _, c := range []struct {
		args []string
		want caller
		ok   bool
	}{
		{[]string{"stella", "/s.json"}, caller{Name: "stella"}, true},
		{[]string{"stella", "/s.json", "/w/stella"}, caller{Name: "stella", Project: "/w/stella"}, true},
		{[]string{"--admin", "rowan", "/s.json", "/w/rowan"}, caller{Name: "rowan", Project: "/w/rowan", Admin: true}, true},
		{[]string{"stella", "s.json"}, caller{}, false},
		{[]string{"stella", "/s.json", "w"}, caller{}, false},
		{[]string{"stella"}, caller{}, false},
		{[]string{"--admin"}, caller{}, false},
	} {
		got, services, err := parseContext(c.args)
		if (err == nil) != c.ok || c.ok && (got != c.want || services != "/s.json") {
			t.Fatalf("%q: %+v %q %v", c.args, got, services, err)
		}
	}
}

// A coordinator's verb never enrols its caller as a worker. nova-sprint names the row's recorded role in "hook in
// first", so an AI whose row was once a worker's is told --role worker when it runs hold; the helper asks nova-sprint's
// own help who the verb is for, and hooks a worker in only for a verb a worker runs.
func TestACoordinatorsVerbNeverHooksTheCallerInAsAWorker(t *testing.T) {
	hooked := map[string]caller{"stella": with(t, "stella"), "emma": with(t, "emma")}
	if recordRole(hooked["stella"].Hooks, "stella", "worker") != nil || recordRole(hooked["emma"].Hooks, "emma", "coordinator") != nil {
		t.Fatal("record")
	}
	callWith := func(t *testing.T, f *fake, ai string, body string) (result, error) {
		return call(context.Background(), hooked[ai], strings.NewReader(body), testLauncher(t), f.run)
	}
	asWorker := result{Output: []byte("SPRINT REFUSED hold: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}
	coordinatorHelp := result{Output: []byte("nova-sprint hold <row|stream|card>... --reason <why> [--dry-run]\nwho: coordinator\n")}
	for _, verb := range []string{"hold", "stream add", "land"} {
		f := &fake{answers: []result{asWorker, coordinatorHelp}}
		r, err := callWith(t, f, "stella", `{"action":"`+verb+`","args":["x","--reason","y"]}`)
		if err != nil || r.Code != 1 || string(r.Output) != string(asWorker.Output) {
			t.Fatalf("%s: %v %+v", verb, err, r)
		}
		for _, c := range f.calls {
			if slices.Contains(c.argv, "hook") {
				t.Fatalf("%s: a hook was run: %q", verb, c.argv)
			}
		}
		help := f.calls[len(f.calls)-1].argv
		if want := append([]string{"/h/.local/bin/nova-sprint", "help"}, strings.Fields(verb)...); !slices.Equal(help, want) {
			t.Fatalf("%s: help argv %q", verb, help)
		}
	}

	// A coordinator whose own bus hook started again is hooked in again as the coordinator, as before.
	asCoordinator := result{Output: []byte("SPRINT REFUSED hold: hook in first: nova-sprint hook --as emma --role coordinator\n"), Code: 1}
	f := &fake{answers: []result{asCoordinator, {Output: []byte("HOOKED emma role=coordinator\n")}, {Output: []byte("HELD kim\n")}}}
	r, err := callWith(t, f, "emma", `{"action":"hold","args":["kim","--reason","y"]}`)
	if err != nil || r.Code != 0 || !strings.Contains(string(r.Output), "HELD kim") || len(f.calls) != 3 {
		t.Fatalf("coordinator: %v %+v (%d runs)", err, r, len(f.calls))
	}

	// A worker's verb still hooks the worker in, once nova-sprint's help says a worker runs it.
	workerHelp := result{Output: []byte("nova-sprint take <card>@<gen> --as <row>\nwho: worker or coordinator\n")}
	asTaker := result{Output: []byte("SPRINT REFUSED take: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}
	f = &fake{answers: []result{asTaker, workerHelp, {Output: []byte("HOOKED stella role=worker\n")}, {Output: []byte("TAKEN c1@1\n")}}}
	if r, err := callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`); err != nil || r.Code != 0 || !strings.Contains(string(r.Output), "TAKEN c1@1") {
		t.Fatalf("worker: %v %+v", err, r)
	}

	// A help that does not say who the verb is for hooks no one in.
	f = &fake{answers: []result{asWorker, {Output: []byte("SPRINT REFUSED help: no verb hold\n"), Code: 1}}}
	if r, _ := callWith(t, f, "stella", `{"action":"hold","args":["x"]}`); len(f.calls) != 2 || string(r.Output) != string(asWorker.Output) {
		t.Fatalf("no who: %d runs, %q", len(f.calls), r.Output)
	}
}

// The work board's verbs, exactly as nova-sprint gives them, pass as written, take no file, and never hook anyone in:
// they need no sprint hook.
func TestWorkBoardVerbsPassAndNeverHook(t *testing.T) {
	project := t.TempDir()
	stella := caller{Name: "stella", Project: project}
	for _, c := range []struct {
		verb string
		args []string
	}{
		{"work add", []string{"/tmp/x is flaky: find out why", "--note", "/var/log says so", "--for", "kim"}},
		{"work next", nil},
		{"work done", []string{"w1", "--result", "/etc/hosts was the cause; fixed"}},
		{"work block", []string{"w1", "--on", "a key from glenn"}},
		{"work unblock", []string{"w1"}},
		{"work list", []string{"--blocked", "--all"}},
		{"work drop", []string{"w1", "--reason", "done elsewhere"}},
		{"work renew", []string{"w1"}},
	} {
		body, _ := json.Marshal(map[string]any{"action": c.verb, "args": c.args})
		want := append(append(strings.Fields(c.verb), c.args...), "--as", "stella")
		f := &fake{}
		if _, err := callAs(t, f, stella, string(body)); err != nil || len(f.calls) != 1 {
			t.Fatalf("%s: %v", c.verb, err)
		}
		if got := f.calls[0].argv[len(f.calls[0].argv)-len(want):]; !slices.Equal(got, want) {
			t.Fatalf("%s:\n got %q\nwant %q", c.verb, got, want)
		}
		for _, e := range []string{"NOVA_SPRINT_AS=stella", "NOVA_SPRINT_BUS_OWNER=nexus-server"} {
			if !slices.Contains(f.calls[0].env, e) {
				t.Fatalf("%s: env lacks %s: %q", c.verb, e, f.calls[0].env)
			}
		}
		// Even a "hook in first" refusal hooks no one in for the work board.
		f = &fake{answers: []result{{Output: []byte("SPRINT REFUSED x: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}}}
		if _, err := callAs(t, f, stella, string(body)); err != nil || len(f.calls) != 1 {
			t.Fatalf("%s: %v, %d runs", c.verb, err, len(f.calls))
		}
	}
}

// help and version, which take no acting name, get no bus owner either; every verb that acts as the AI does.
func TestBusOwnerBesideTheActingName(t *testing.T) {
	for _, c := range []struct {
		body  string
		owner bool
	}{{`{"action":"take","args":["c1@1"]}`, true}, {`{"action":"next"}`, true}, {`{"action":"help"}`, false}, {`{"action":"version"}`, false}} {
		f := &fake{}
		if _, err := callWith(t, f, "stella", c.body); err != nil {
			t.Fatal(err)
		}
		if got := slices.Contains(f.calls[0].env, "NOVA_SPRINT_BUS_OWNER=nexus-server"); got != c.owner {
			t.Fatalf("%s: bus owner %v", c.body, got)
		}
	}
}

// nova-secrets exec's own first line never reaches the AI: it goes to the helper's standard error, the server's log.
func TestTheSecretsExecLineGoesToTheLogNotTheAI(t *testing.T) {
	rest, line := withoutStarted([]byte("SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint\nTAKEN c1@1\n"))
	if string(rest) != "TAKEN c1@1\n" || string(line) != "SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint\n" {
		t.Fatalf("%q %q", rest, line)
	}
	if rest, line := withoutStarted([]byte("TAKEN c1@1\nSECRETS EXEC STARTING as=x\n")); line != nil || string(rest) != "TAKEN c1@1\nSECRETS EXEC STARTING as=x\n" {
		t.Fatalf("only a first line is nova-secrets': %q %q", rest, line)
	}
	var log bytes.Buffer
	startedLog = &log
	defer func() { startedLog = os.Stderr }()
	script := `echo "SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint" >&2; echo "SPRINT REFUSED take: no"; exit 1`
	r, err := execRun(context.Background(), []string{"/bin/sh", "-c", script}, nil, t.TempDir(), nil)
	if err != nil || r.Code != 1 || string(r.Output) != "SPRINT REFUSED take: no\n" {
		t.Fatalf("%v %+v", err, r)
	}
	if log.String() != "SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint\n" {
		t.Fatalf("log %q", log.String())
	}
}

// A next: line is nova-sprint's command line, --as <you> and all; an AI that passes it on as given means itself, so
// its own name is taken out and the helper adds the one --as. Any other name is still refused before anything runs.
func TestTheCallersOwnActingNameIsDropped(t *testing.T) {
	for _, args := range []string{
		`["c1@1","--as","stella"]`, `["--as","stella","c1@1"]`, `["c1@1","--as=stella"]`, `["c1@1","-as","stella"]`,
		`["c1@1","--AS=stella","--epoch","3"]`,
	} {
		f := &fake{}
		if _, err := callWith(t, f, "stella", `{"action":"take","args":`+args+`}`); err != nil || len(f.calls) != 1 {
			t.Fatalf("%s: %v", args, err)
		}
		argv := f.calls[0].argv
		if n := slices.IndexFunc(argv, func(a string) bool { return actingName.MatchString(a) }); n != len(argv)-2 || argv[n+1] != "stella" || !slices.Contains(argv, "c1@1") {
			t.Fatalf("%s: argv %q", args, argv)
		}
	}
	for _, args := range []string{`["c1@1","--as","rowan"]`, `["c1@1","--as=rowan"]`, `["c1@1","--as"]`, `["c1@1","--as","stella","--as","rowan"]`} {
		f := &fake{}
		if _, err := callWith(t, f, "stella", `{"action":"take","args":`+args+`}`); err == nil || len(f.calls) != 0 || !strings.Contains(err.Error(), "names another AI") {
			t.Fatalf("%s: err %v, %d runs", args, err, len(f.calls))
		}
	}
}
