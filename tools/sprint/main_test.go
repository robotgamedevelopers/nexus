package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"unicode/utf8"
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

// ranVerb is whether any run of f was nova-sprint's verb v (its first words after nova-sprint's path).
func ranVerb(f *fake, v string) bool {
	for _, c := range f.calls {
		for i, a := range c.argv {
			if filepath.Base(a) == "nova-sprint" && i+1 < len(c.argv) && c.argv[i+1] == v {
				return true
			}
		}
	}
	return false
}

// Nexus never acts as an AI without the AI asking (the AIs living in Nexus, 2026-12-01: Rowan and Emma were each
// hooked in as coordinator by a read, mid-handover, after an explicit unhook). A "hook in first" refusal is returned
// with the call that fixes it, for the AI to make: no hook is run, the verb is not run again, and no role is chosen.
func TestHookInFirstIsTheAIsToMake(t *testing.T) {
	for _, c := range []struct {
		verb, args, role string
		help             *result
	}{
		{"take", `["c1@1"]`, "worker", &result{Output: []byte("who: worker or coordinator\n")}},
		{"hold", `["kim","--reason","y"]`, "coordinator", nil},
		{"judge", `["j1","retry","--reason","y"]`, "coordinator", nil},
		{"show", `[]`, "coordinator", nil},
		{"queue", `[]`, "coordinator", nil},
		{"check", `[]`, "coordinator", nil},
		{"next", `[]`, "coordinator", nil},
		{"show", `[]`, "worker", &result{Output: []byte("who: cold (no sprint hook needed)\n")}},
	} {
		refusal := "SPRINT REFUSED " + c.verb + ": hook in first: nova-sprint hook --as rowan --role " + c.role + "\n"
		answers := []result{{Output: []byte(refusal), Code: 1}}
		if c.help != nil {
			answers = append(answers, *c.help)
		}
		f := &fake{answers: answers}
		r, err := callWith(t, f, "rowan", `{"action":"`+c.verb+`","args":`+c.args+`}`)
		if err != nil || r.Code != 1 {
			t.Fatalf("%s as %s: %v %+v", c.verb, c.role, err, r)
		}
		if ranVerb(f, "hook") || len(f.calls) != len(answers) {
			t.Fatalf("%s as %s: a hook or a second run: %d runs %q", c.verb, c.role, len(f.calls), f.calls)
		}
		out := string(r.Output)
		fix := `nexus_sprint {"action":"hook","args":["--role","` + c.role + `"]}`
		for _, s := range []string{refusal, "nexus did not hook you in", fix} {
			if !strings.Contains(out, s) {
				t.Fatalf("%s as %s: output lacks %q:\n%s", c.verb, c.role, s, out)
			}
		}
	}

	// A refusal naming another row's hook, or another role word, is passed through untouched.
	for _, text := range []string{
		"SPRINT REFUSED take: hook in first: nova-sprint hook --as kim --role worker\n",
		"SPRINT REFUSED take: hook in first: nova-sprint hook --as stella --role boss\n",
	} {
		f := &fake{answers: []result{{Output: []byte(text), Code: 1}}}
		r, _ := callWith(t, f, "stella", `{"action":"take","args":["c1@1"]}`)
		if len(f.calls) != 1 || string(r.Output) != text {
			t.Fatalf("%q: %d runs, %q", text, len(f.calls), r.Output)
		}
	}
	// hook and unhook are the AI's own and run once, as asked, whatever they answer.
	for _, body := range []string{`{"action":"hook","args":["--role","worker"]}`, `{"action":"unhook"}`} {
		f := &fake{answers: []result{{Output: []byte("SPRINT REFUSED x: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}}}
		if _, _ = callWith(t, f, "stella", body); len(f.calls) != 1 {
			t.Fatalf("%s: %d runs", body, len(f.calls))
		}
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
	emma := caller{Name: "emma", Project: project}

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
		{`{"action":"policy check","args":["default"]}`, []string{"policy", "check", "default"}},
		{`{"action":"policy check","args":["--epoch","2","4"]}`, []string{"policy", "check", "--epoch", "2", "4"}},
		{`{"action":"policy check","args":["./p.star"]}`, []string{"policy", "check", real + "/p.star"}},
		{`{"action":"policy check","args":["p.star"]}`, []string{"policy", "check", real + "/p.star"}},
		{`{"action":"policy check","args":["ais.json"]}`, []string{"policy", "check", real + "/ais.json"}},
		{`{"action":"policy check","args":["v4"]}`, []string{"policy", "check", real + "/v4"}},
		{`{"action":"policy check","args":["--epoch","1","p.star"]}`, []string{"policy", "check", "--epoch", "1", real + "/p.star"}},
		{`{"action":"policy set","args":["-epoch","1","p.star","-reason","/etc is not a path"]}`, []string{"policy", "set", "-epoch", "1", real + "/p.star", "-reason", "/etc is not a path"}},
		{`{"action":"restore","args":["--epoch","1","new.dump"]}`, []string{"restore", "--epoch", "1", real + "/new.dump"}},
		{`{"action":"backup","args":["--out","` + project + `"]}`, []string{"backup", "--out", real}},
		{`{"action":"restore","args":["` + project + `/new.dump"]}`, []string{"restore", real + "/new.dump"}},
		{`{"action":"stream add","args":["s","--repo","o/r","--gate","/usr/bin/make test"]}`, []string{"stream", "add", "s", "--repo", "o/r", "--gate", "/usr/bin/make test"}},
		{`{"action":"stream add","args":["s","--repo","file://` + project + `/briefs"]}`, []string{"stream", "add", "s", "--repo", "file://" + real + "/briefs"}},
		{`{"action":"hold","args":["kim","--reason","x"]}`, []string{"hold", "kim", "--reason", "x"}},
	} {
		f := &fake{}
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
		`{"action":"add","args":["--stream","s","-brief-file=/etc/passwd"]}`,
		`{"action":"add","args":["--stream","s","-brief-file","/etc/passwd"]}`,
		`{"action":"add","args":["--stream","s","-brief-file","../outside/x"]}`,
		`{"action":"policy set","args":["/etc/hosts","--reason","x"]}`,
		`{"action":"policy set","args":["--epoch","1","../outside/x","--reason","x"]}`,
		`{"action":"policy set","args":["--unknown-flag","val","../outside/x","--reason","x"]}`,
		`{"action":"policy check","args":["../outside/x"]}`,
		`{"action":"policy check","args":["--epoch","1","../outside/x"]}`,
		`{"action":"policy check","args":["-epoch","1","link/x"]}`,
		`{"action":"policy check","args":["--unknown-flag","1","../outside/x"]}`,
		`{"action":"backup","args":["--out","/tmp"]}`,
		`{"action":"backup","args":["-out=/tmp/x"]}`,
		`{"action":"backup","args":["-out","/tmp/x"]}`,
		`{"action":"backup","args":["--out=` + outside + `"]}`,
		`{"action":"restore","args":["` + outside + `/x"]}`,
		`{"action":"restore","args":["--epoch","1","../outside/x"]}`,
		`{"action":"restore","args":["--unknown-flag","1","link/x"]}`,
		`{"action":"restore","args":["~/x.dump"]}`,
		`{"action":"stream add","args":["s","--repo","/etc"]}`,
		`{"action":"stream add","args":["s","-repo=/etc"]}`,
		`{"action":"stream add","args":["s","-repo","/etc"]}`,
		`{"action":"stream add","args":["s","--repo","file:///etc"]}`,
		`{"action":"bundle add","args":["--file","/etc/hosts"]}`,
		`{"action":"bundle add","args":["-file=../outside/x"]}`,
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
	asWorker := result{Output: []byte("SPRINT REFUSED hold: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}
	coordinatorHelp := result{Output: []byte("nova-sprint hold <row|stream|card>... --reason <why> [--dry-run]\nwho: coordinator\n")}
	for _, verb := range []string{"hold", "stream add", "land"} {
		f := &fake{answers: []result{asWorker, coordinatorHelp}}
		r, err := callWith(t, f, "stella", `{"action":"`+verb+`","args":["x","--reason","y"]}`)
		// Refused in words that never ask it to hook in as a worker, which would not let it run the verb.
		if err != nil || r.Code != 1 || !strings.Contains(string(r.Output), "is the coordinator's verb") ||
			strings.Contains(string(r.Output), "hook in first") || strings.Contains(string(r.Output), `"--role","worker"`) {
			t.Fatalf("%s: %v %q", verb, err, r.Output)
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

	// A help that does not say who the verb is for hooks no one in either: the refusal and the AI's own fix.
	f := &fake{answers: []result{asWorker, {Output: []byte("SPRINT REFUSED help: no verb hold\n"), Code: 1}}}
	if r, _ := callWith(t, f, "stella", `{"action":"hold","args":["x"]}`); len(f.calls) != 2 || ranVerb(f, "hook") ||
		!strings.HasPrefix(string(r.Output), string(asWorker.Output)) || !strings.Contains(string(r.Output), "nexus did not hook you in") {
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

// capOutput holds nova-sprint's output to what a driver keeps of one answer in its spill file (64 MiB, the notice
// included), cut between characters, with a notice that carries nova-sprint's own full size: anything up to it reaches
// the driver whole, which gives the AI its head and the whole in a file in its work dir (result-cap.ts, result_cap.py).
func TestOutputIsHeldToTheDriversSpillFile(t *testing.T) {
	if kMaxOutput != 64<<20 {
		t.Fatalf("kMaxOutput = %d, want the drivers' spill file's 67108864", kMaxOutput)
	}
	for _, n := range []int{0, 10, kMaxOutput} {
		in := bytes.Repeat([]byte("q"), n)
		if got := capOutput(in); !bytes.Equal(got, in) {
			t.Fatalf("output of %d bytes was changed", n)
		}
	}
	if got := capOutput(bytes.Repeat([]byte("b"), 1<<20)); len(got) != 1<<20 {
		t.Fatalf("a 1 MiB output, past the drivers' 64 KiB answer, was cut here to %d bytes", len(got))
	}
	got := capOutput(bytes.Repeat([]byte("a"), 65<<20))
	notice := "\n\n[Result truncated: the full result is 68157440 bytes; only its start is kept, 64 MiB with this note. " +
		`Name one record: action show with args [<name>]; for the queue, action queue with args ["--state", <state>] ` +
		`or ["--json"] (nova-sprint help show, help queue).]`
	if want := strings.Repeat("a", kMaxOutput-len(notice)) + notice; string(got) != want {
		t.Fatalf("got %d bytes ending %q, want the exact notice", len(got), got[max(0, len(got)-300):])
	}
	for _, ch := range []string{"é", "€", "😀"} {
		for shift := range 4 {
			in := []byte(strings.Repeat("x", shift) + strings.Repeat(ch, kMaxOutput/2+1))
			out := capOutput(in)
			if len(out) > kMaxOutput || !utf8.Valid(out) || !bytes.Contains(out, []byte(fmt.Sprintf("full result is %d bytes", len(in)))) {
				t.Fatalf("%s shift %d: %d bytes, valid %v", ch, shift, len(out), utf8.Valid(out))
			}
		}
	}
	// The drivers hold the same words (a change to one is a change to all three).
	for _, f := range []string{"../../drivers/claude/src/result-cap.ts", "../../drivers/rpc/nexus_rpc/result_cap.py"} {
		b, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		for _, w := range strings.Fields(kNarrowing) {
			if !strings.Contains(strings.ReplaceAll(string(b), `\"`, `"`), w) {
				t.Fatalf("%s lacks %q of the sprint hint", f, w)
			}
		}
	}
}

// up runs without database credentials, as nova-sprint 2.0.68 asks ("env -u NOVA_PG_ADMIN_PASSWORD -u
// NOVA_SPRINT_PG_PASSWORD nova-sprint up --as <ai>"), and with the seat's nova-secrets configuration, so each phase
// draws its own; every other verb runs as before.
func TestUpRunsWithoutDatabaseCredentials(t *testing.T) {
	const text = `{"services": [{"name": "sprint-run", "enabled": true,
  "argv": ["/h/.local/bin/nova-secrets", "exec", "--store", "/h/s", "--as", "studio", "--key", "/h/k", "--pins=/h/p", "--sops", "/b/sops",
           "--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD,NOVA_SPRINT_PG_PASSWORD", "--", "/h/.local/bin/nova-sprint", "run"],
  "env": {"HOME": "/h", "NOVA_BUS_USER": "bus", "NOVA_PG_ADMIN_PASSWORD": "admin", "NOVA_SPRINT_PG_PASSWORD": "sprint", "NOVA_SECRETS_KEY": "/env/k"},
  "cwd": "/h"}]}`
	l, err := sprintLauncher([]byte(text))
	if err != nil {
		t.Fatal(err)
	}
	var f fake
	for _, v := range []string{"up", "show"} {
		body := `{"action":"` + v + `","args":[]}`
		if _, err := call(context.Background(), caller{Name: "rowan"}, strings.NewReader(body), l, f.run); err != nil {
			t.Fatalf("%s: %v", v, err)
		}
	}
	up, show := f.calls[0], f.calls[1]
	wantUp := []string{"/h/.local/bin/nova-secrets", "exec", "--store", "/h/s", "--as", "studio", "--key", "/h/k", "--pins=/h/p", "--sops", "/b/sops",
		"--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD", "--", "/h/.local/bin/nova-sprint", "up", "--as", "rowan"}
	if !slices.Equal(up.argv, wantUp) {
		t.Fatalf("up argv %q", up.argv)
	}
	for _, kv := range up.env {
		if strings.HasPrefix(kv, "NOVA_PG_ADMIN_PASSWORD=") || strings.HasPrefix(kv, "NOVA_SPRINT_PG_PASSWORD=") {
			t.Fatalf("up's environment has %s: %q", kv, up.env)
		}
	}
	// The service's own NOVA_SECRETS_KEY stands; the rest come from the prefix's flags.
	for _, kv := range []string{"NOVA_SECRETS_STORE=/h/s", "NOVA_SECRETS_KEY=/env/k", "NOVA_SECRETS_SEAT=studio", "NOVA_SECRETS_PINS=/h/p",
		"HOME=/h", "NOVA_BUS_USER=bus", "NOVA_SPRINT_AS=rowan", "NOVA_SPRINT_BUS_OWNER=nexus-server"} {
		if !slices.Contains(up.env, kv) {
			t.Fatalf("up's environment lacks %s: %q", kv, up.env)
		}
	}
	// Another verb: the service's prefix and environment exactly, passwords and all.
	if want := append(slices.Clone(l.Prefix), l.Sprint, "show", "--as", "rowan"); !slices.Equal(show.argv, want) {
		t.Fatalf("show argv %q", show.argv)
	}
	if want := actingEnv(l, "rowan"); !slices.Equal(show.env, want) {
		t.Fatalf("show env %q, want %q", show.env, want)
	}
	if !slices.Contains(show.env, "NOVA_SPRINT_PG_PASSWORD=sprint") || !slices.Contains(show.env, "NOVA_PG_ADMIN_PASSWORD=admin") {
		t.Fatalf("show's environment changed: %q", show.env)
	}
}

// fixedHost makes the seat's and HOME's defaults the test's own, with no read of the real host.
func fixedHost(t *testing.T, host, home string) {
	t.Helper()
	h, u := hostname, userHome
	hostname = func() (string, error) { return host, nil }
	userHome = func() (string, error) { return home, nil }
	t.Cleanup(func() { hostname, userHome = h, u })
}

// The Studio's live sprint-run (2026-12-11): --store, --as, --key, --sops and --only, no --pins and no
// NOVA_SECRETS_PINS. nova-sprint refused up ("control-seat secrets configuration is incomplete") until the pins took
// nova-secrets' default, $HOME/.config/nova-secrets/pins with the service's HOME.
func TestUpWithTheLiveSprintRunPrefix(t *testing.T) {
	fixedHost(t, "elsewhere.local", "/nothome")
	const text = `{"services": [{"name": "sprint-run", "enabled": true,
  "argv": ["/Users/glenn/.local/bin/nova-secrets", "exec", "--store", "/Users/glenn/.local/share/nova/secrets", "--as", "studio",
           "--key", "/Users/glenn/.config/nova-secrets/studio.key", "--sops", "/opt/homebrew/bin/sops",
           "--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD,NOVA_SPRINT_PG_PASSWORD", "--", "/Users/glenn/.local/bin/nova-sprint", "run", "--listen", "100.76.29.55:8080"],
  "env": {"GIT_CONFIG_NOSYSTEM": "1", "GIT_TERMINAL_PROMPT": "0", "HOME": "/Users/glenn", "NOVA_BUS_REDIS": "r:6379", "NOVA_BUS_USER": "bus",
          "NOVA_PG_DSN": "postgres://sprint@db/sprint", "NOVA_PG_PASSWORD_ENV": "NOVA_SPRINT_PG_PASSWORD", "PATH": "/Users/glenn/.local/bin:/opt/homebrew/bin:/usr/bin:/bin"},
  "cwd": "/Users/glenn"}]}`
	l, err := sprintLauncher([]byte(text))
	if err != nil {
		t.Fatal(err)
	}
	var f fake
	if _, err := call(context.Background(), caller{Name: "emma"}, strings.NewReader(`{"action":"up"}`), l, f.run); err != nil {
		t.Fatal(err)
	}
	up := f.calls[0]
	want := []string{"/Users/glenn/.local/bin/nova-secrets", "exec", "--store", "/Users/glenn/.local/share/nova/secrets", "--as", "studio",
		"--key", "/Users/glenn/.config/nova-secrets/studio.key", "--sops", "/opt/homebrew/bin/sops",
		"--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD", "--", "/Users/glenn/.local/bin/nova-sprint", "up", "--as", "emma"}
	if !slices.Equal(up.argv, want) {
		t.Fatalf("argv %q", up.argv)
	}
	for _, kv := range []string{"NOVA_SECRETS_STORE=/Users/glenn/.local/share/nova/secrets", "NOVA_SECRETS_SEAT=studio",
		"NOVA_SECRETS_KEY=/Users/glenn/.config/nova-secrets/studio.key", "NOVA_SECRETS_PINS=/Users/glenn/.config/nova-secrets/pins"} {
		if !slices.Contains(up.env, kv) {
			t.Fatalf("up's environment lacks %s: %q", kv, up.env)
		}
	}
	for _, name := range dbCredentials {
		if hasVar(up.env, name) {
			t.Fatalf("up's environment has %s: %q", name, up.env)
		}
	}
}

// When --only names only database credentials, up runs nova-sprint without the nova-secrets prefix, which refuses an
// empty --only, and with the seat's whole configuration: the flags the prefix gave, nova-secrets' defaults for the rest
// (the seat the short hostname, the key and pins under HOME's .config/nova-secrets).
func TestUpWithOnlyDatabaseCredentialsDropsThePrefix(t *testing.T) {
	fixedHost(t, "mini-m5.tail.ts.net", "/nothome")
	l := launcher{Prefix: []string{"/b/nova-secrets", "exec", "--store=/s", "--only", "NOVA_SPRINT_PG_PASSWORD", "--"}, Sprint: "/b/nova-sprint", Env: []string{"HOME=/h"}}
	argv, env, err := l.withoutDBCredentials(l.argv("emma", "up", []string{"--dash", "tailnet"}), actingEnv(l, "emma"))
	if err != nil {
		t.Fatal(err)
	}
	if !slices.Equal(argv, []string{"/b/nova-sprint", "up", "--dash", "tailnet", "--as", "emma"}) {
		t.Fatalf("argv %q", argv)
	}
	want := []string{"HOME=/h", "NOVA_SPRINT_AS=emma", "NOVA_SPRINT_BUS_OWNER=nexus-server", "NOVA_SECRETS_STORE=/s",
		"NOVA_SECRETS_KEY=/h/.config/nova-secrets/mini-m5.key", "NOVA_SECRETS_PINS=/h/.config/nova-secrets/pins", "NOVA_SECRETS_SEAT=mini-m5"}
	if !slices.Equal(env, want) {
		t.Fatalf("env %q", env)
	}
	// With no HOME in the service, the login's home stands in.
	l.Env = nil
	if _, env, err = l.withoutDBCredentials(l.argv("emma", "up", nil), actingEnv(l, "emma")); err != nil || !slices.Contains(env, "NOVA_SECRETS_PINS=/nothome/.config/nova-secrets/pins") {
		t.Fatalf("env %q, %v", env, err)
	}
}

// A prefix with two --only is refused for up: which one nova-secrets takes is not this helper's to guess.
func TestUpRefusesTwoOnly(t *testing.T) {
	fixedHost(t, "h", "/h")
	l := launcher{Prefix: []string{"/b/nova-secrets", "exec", "--only", "A", "--only=NOVA_SPRINT_PG_PASSWORD", "--"}, Sprint: "/b/nova-sprint", Env: []string{"HOME=/h"}}
	var f fake
	if _, err := call(context.Background(), caller{Name: "emma"}, strings.NewReader(`{"action":"up"}`), l, f.run); err == nil || !strings.Contains(err.Error(), "more than one --only") {
		t.Fatalf("err %v", err)
	}
	if len(f.calls) != 0 {
		t.Fatalf("ran %q", f.calls)
	}
	// One --only=, the form with the value joined: the credential leaves it.
	l.Prefix = []string{"/b/nova-secrets", "exec", "--only=A,NOVA_SPRINT_PG_PASSWORD", "--"}
	argv, _, err := l.withoutDBCredentials(l.argv("emma", "up", nil), nil)
	if err != nil || !slices.Equal(argv, []string{"/b/nova-secrets", "exec", "--only=A", "--", "/b/nova-sprint", "up", "--as", "emma"}) {
		t.Fatalf("argv %q, %v", argv, err)
	}
}
