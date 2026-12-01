package main

// Unit tests: a fake runner stands in for every nova-* command, so no process starts, no clock is read and nothing
// touches the network. Each case would fail if the mapping it names were planted wrong (an argument dropped, a flag
// misspelt, an exit code or message swallowed).

import (
	"context"
	"io"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"testing"
)

type ran struct {
	path string
	dir  string
	args []string
	env  []string
}

// fake answers each run with the given output and exit, and records what it was asked to run.
func fake(output string, code int, got *ran) runner {
	return func(_ context.Context, path, dir string, args, env []string, out io.Writer) (int, error) {
		*got = ran{path, dir, args, env}
		io.WriteString(out, output)
		return code, nil
	}
}

// A directory holding an executable nova-<name> for resolve to find (a file only: nothing runs it).
func bin(t *testing.T, names ...string) string {
	dir := t.TempDir()
	for _, n := range names {
		if err := os.WriteFile(filepath.Join(dir, n), []byte("#!/bin/sh\n"), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	return dir
}

func call(t *testing.T, tool string, context []string, raw string, env []string, run runner) (int, string) {
	var out strings.Builder
	code := mcpCall(t.Context(), tool, context, []byte(raw), "", env, run, &out)
	return code, out.String()
}

func TestFleetArgumentMapping(t *testing.T) {
	dir := bin(t, "nova-fleet")
	env := []string{"PATH=" + dir, "HOME=/nonexistent"}
	for _, c := range []struct {
		raw  string
		args []string
	}{
		{`{"action":"plays"}`, []string{"plays"}},
		{`{"action":"show","args":["tailscale-acl"]}`, []string{"show", "tailscale-acl"}},
		{`{"action":"check","args":["--runners","https://github.com/o"]}`, []string{"check", "--runners", "https://github.com/o"}},
		{`{"action":"rented","args":["--json"]}`, []string{"rented", "--json"}},
		{`{"action":"help","args":["up"]}`, []string{"help", "up"}},
	} {
		var got ran
		code, out := call(t, "fleet", nil, c.raw, env, fake("PLAY RECAP\n", 0, &got))
		if code != 0 || out != "PLAY RECAP\n" || got.path != filepath.Join(dir, "nova-fleet") || !reflect.DeepEqual(got.args, c.args) {
			t.Errorf("%s: ran %v %v, exit %d, output %q", c.raw, got.path, got.args, code, out)
		}
	}
}

// The driver's context for ais.json's admin (started with --no-sandbox).
var admin = []string{"--admin"}

// A server directory whose tool-grants (owner-only, as tools/capabilities requires) holds rows; its fleet-config
// directory is what the driver passes beside the AI's name.
func grants(t *testing.T, rows string) string {
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "tool-grants"), []byte(rows), 0o600); err != nil {
		t.Fatal(err)
	}
	return filepath.Join(dir, "fleet-config")
}

// Every play, up, commit-guard and anything beyond the read-only shapes: what an AI with neither the admin mark nor
// the fleet.run capability may no longer run.
var fleetChanges = []string{
	`{"action":"health"}`,
	`{"action":"health","args":["--check"]}`,
	`{"action":"join","args":["newbox"]}`,
	`{"action":"up","args":["--check","--tools","v1","box=10.0.0.1"]}`,
	`{"action":"commit-guard","args":["HEAD"]}`,
	`{"action":"plays","args":["--inventory","/tmp/inv"]}`,
	`{"action":"show","args":["--","-e","x=1"]}`,
	`{"action":"show","args":["a","b"]}`,
	`{"action":"check","args":["--runners","http://127.0.0.1/"]}`,
	`{"action":"check","args":["--","-i","/tmp/x"]}`,
	`{"action":"rented","args":["--inventory","/tmp/x"]}`,
	`{"action":"help","args":["-e"]}`,
}

func TestFleetChangesNeedTheAdminOrACapability(t *testing.T) {
	env := []string{"PATH=" + bin(t, "nova-fleet")}
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran a refused fleet call")
		return 0, nil
	}
	store := grants(t, "other fleet.run\nbot secrets.exec.x\n")
	for _, ctx := range [][]string{nil, {store, "bot"}} {
		for _, raw := range fleetChanges {
			code, out := call(t, "fleet", ctx, raw, env, never)
			if code != 2 || !strings.Contains(out, "fleet.run capability") || strings.Count(out, "\n") != 1 {
				t.Errorf("%v %s: exit %d %q", ctx, raw, code, out)
			}
		}
	}
}

func TestTheAdminAndAGrantedAIRunEveryPlayAsGiven(t *testing.T) {
	dir := bin(t, "nova-fleet")
	env := []string{"PATH=" + dir}
	store := grants(t, "# the operator's grants\nbot fleet.run\n")
	for _, ctx := range [][]string{admin, {"--admin", store, "rowan"}, {store, "bot"}} {
		for _, c := range []struct {
			raw  string
			args []string
		}{
			{`{"action":"health","args":["--check","--diff","--","-l","hetzner2","-e","name=value"]}`, []string{"health", "--check", "--diff", "--", "-l", "hetzner2", "-e", "name=value"}},
			{`{"action":"join","args":["newbox"]}`, []string{"join", "newbox"}},
			{`{"action":"up","args":["--check","--tools","v1","box=10.0.0.1"]}`, []string{"up", "--check", "--tools", "v1", "box=10.0.0.1"}},
			{`{"action":"plays"}`, []string{"plays"}},
		} {
			var got ran
			code, out := call(t, "fleet", ctx, c.raw, env, fake("PLAY RECAP\n", 0, &got))
			if code != 0 || out != "PLAY RECAP\n" || !reflect.DeepEqual(got.args, c.args) {
				t.Errorf("%v %s: ran %v, exit %d %q", ctx, c.raw, got.args, code, out)
			}
		}
	}
}

func TestFleetGrantIsTheOperatorsFileOnly(t *testing.T) {
	env := []string{"PATH=" + bin(t, "nova-fleet")}
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran a fleet call the grants file does not allow")
		return 0, nil
	}
	loose := grants(t, "bot fleet.run\n")
	if err := os.Chmod(filepath.Join(filepath.Dir(loose), "tool-grants"), 0o644); err != nil {
		t.Fatal(err)
	}
	for _, ctx := range [][]string{
		{loose, "bot"},                      // a grants file others can read is no grant
		{grants(t, "bot fleet.run\n"), "x"}, // another AI's grant
		{"/srv/nexus/vault", "bot"},         // not the fleet-config directory
		{"relative/fleet-config", "bot"},    // not absolute
		{"--admin", "/srv/fleet-config"},    // a half context
		{"/srv/fleet-config", "bot", "--admin"},
	} {
		code, out := call(t, "fleet", ctx, `{"action":"health"}`, env, never)
		if code != 2 || strings.Count(out, "\n") != 1 {
			t.Errorf("%v: exit %d %q", ctx, code, out)
		}
	}
}

func TestFleetErrorsPassThrough(t *testing.T) {
	env := []string{"PATH=" + bin(t, "nova-fleet")}
	// The play failed: nova-fleet's own exit and its message, untouched.
	var got ran
	code, out := call(t, "fleet", admin, `{"action":"health"}`, env, fake("FAILED ansible-playbook exit 2\n", 1, &got))
	if code != 1 || out != "FAILED ansible-playbook exit 2\n" {
		t.Errorf("play failure became exit %d %q", code, out)
	}
	code, out = call(t, "fleet", admin, `{"action":"nonesuch"}`, env, fake("nova-fleet: unknown play nonesuch\n", 2, &got))
	if code != 2 || out != "nova-fleet: unknown play nonesuch\n" {
		t.Errorf("unknown play became exit %d %q", code, out)
	}
}

func TestSandboxArgumentMapping(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	for _, c := range []struct {
		raw  string
		args []string
	}{
		{`{"action":"check"}`, []string{"check"}},
		{`{"action":"probe"}`, []string{"probe"}},
		{`{"action":"help","topic":"check"}`, []string{"help", "check"}},
		{`{"action":"run","argv":["/bin/echo","hi"]}`, []string{"--", "/bin/echo", "hi"}},
		{`{"action":"run","read":["/r1","/r2"],"write":["/w"],"netDeny":true,"netAllow":["localhost:5432"],"gpu":true,"env":["TMPDIR"],"argv":["/usr/bin/make","-j4"]}`,
			[]string{"--read", "/r1", "--read", "/r2", "--write", "/w", "--net-deny", "--net-allow", "localhost:5432", "--gpu", "--env", "TMPDIR", "--", "/usr/bin/make", "-j4"}},
	} {
		var got ran
		env := []string{"NEXUS_WALL_READ=/r1:/r2:/w", "NEXUS_WALL_WRITE=/w"}
		code, out := call(t, "sandbox", wall, c.raw, env, fake("WALL grants=none net=open\n", 0, &got))
		if code != 0 || out != "WALL grants=none net=open\n" || got.path != wall[0] || !reflect.DeepEqual(got.args, c.args) {
			t.Errorf("%s: ran %v %v, exit %d", c.raw, got.path, got.args, code)
		}
	}
	// The wall refused to start, and the command's own status: both as nova-sandbox gave them.
	for _, code := range []int{125, 126, 127, 137, 3} {
		var got ran
		got2, out := call(t, "sandbox", wall, `{"action":"run","argv":["/bin/x"]}`, nil, fake("SANDBOX REFUSED landlock\n", code, &got))
		if got2 != code || out != "SANDBOX REFUSED landlock\n" {
			t.Errorf("exit %d became %d %q", code, got2, out)
		}
	}
}

// The incident of 2026-11-30: an AI's nexus_sandbox call granted --read /Users/glenn, and its find walked Music,
// Photos and Desktop, each a macOS prompt on Glenn's screen. Every grant outside the process wall is refused before
// nova-sandbox runs; inside it, the call runs as asked.
func TestSandboxGrantsStayInsideTheWall(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	work := t.TempDir()
	outside := t.TempDir()
	if err := os.Mkdir(filepath.Join(work, "sub"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(outside, filepath.Join(work, "link")); err != nil {
		t.Fatal(err)
	}
	env := []string{"NEXUS_WALL_READ=/usr:/opt/homebrew:" + work + ":/tmp", "NEXUS_WALL_WRITE=" + work + ":/tmp"}
	refused := func(raw string, env []string) {
		t.Helper()
		var got ran
		code, out := call(t, "sandbox", wall, raw, env, fake("", 0, &got))
		if code != 2 || got.path != "" || !strings.HasPrefix(out, "nexus-nova: sandbox: ") || strings.Count(out, "\n") != 1 {
			t.Errorf("%s: exit %d, ran %q, output %q; want refused before running", raw, code, got.path, out)
		}
	}
	for _, raw := range []string{
		`{"action":"run","read":["/Users/glenn","/opt"],"write":["/private/tmp"],"netDeny":true,"argv":["/bin/bash","-lc","find /Users/glenn -maxdepth 4"]}`,
		`{"action":"run","read":["/Users/glenn/Music"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["/Volumes/nova"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["/"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + work + `/../.."],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + work + `/link"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["/usr/local"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["relative"],"argv":["/bin/ls"]}`,
	} {
		refused(raw, env)
	}
	// No wall named: no grant at all.
	refused(`{"action":"run","read":["`+work+`"],"argv":["/bin/ls"]}`, nil)
	refused(`{"action":"run","read":["`+work+`"],"argv":["/bin/ls"]}`, []string{"NEXUS_WALL_READ=" + work})
	for _, raw := range []string{
		`{"action":"run","argv":["/bin/ls"]}`,
		`{"action":"run","read":["/usr/share","` + work + `/sub"],"write":["` + work + `","/tmp"],"argv":["/bin/ls"]}`,
	} {
		var got ran
		code, _ := call(t, "sandbox", wall, raw, env, fake("", 0, &got))
		if code != 0 || got.path != wall[0] {
			t.Errorf("%s: exit %d, ran %q; want it run", raw, code, got.path)
		}
	}
}

// A wall root the server named, replaced later by a link to the file system's root or to the home directory, holds
// nothing: it never makes every path, or every path under the home directory, a grant inside the wall.
func TestAWallRootLinkedToTheRootOrHomeHoldsNothing(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	work, home := t.TempDir(), t.TempDir()
	for _, d := range []string{filepath.Join(home, ".ssh"), filepath.Join(work, "real")} {
		if err := os.Mkdir(d, 0o700); err != nil {
			t.Fatal(err)
		}
	}
	toRoot, toHome := filepath.Join(work, "ai-root"), filepath.Join(work, "ai-home")
	if err := os.Symlink("/", toRoot); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(home, toHome); err != nil {
		t.Fatal(err)
	}
	roots := toRoot + ":" + toHome + ":" + filepath.Join(work, "real")
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + roots, "NEXUS_WALL_WRITE=" + roots}
	for _, raw := range []string{
		`{"action":"run","read":["/usr/bin"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["` + home + `/.ssh"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + home + `"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + toRoot + `/usr"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["` + toHome + `/.ssh"],"argv":["/bin/ls"]}`,
	} {
		var got ran
		code, out := call(t, "sandbox", wall, raw, env, fake("", 0, &got))
		if code != 2 || got.path != "" || !strings.Contains(out, "outside the process wall") {
			t.Errorf("%s: exit %d, ran %q, output %q; want refused before running", raw, code, got.path, out)
		}
	}
	// A root that is what it was still holds what is under it.
	var got ran
	if code, out := call(t, "sandbox", wall, `{"action":"run","write":["`+work+`/real"],"argv":["/bin/ls"]}`, env, fake("", 0, &got)); code != 0 || got.path != wall[0] {
		t.Errorf("a grant under a plain root: exit %d %q", code, out)
	}
}

// nova-sandbox is given each grant as it was checked, resolved, and the wall itself, so that it checks the grants
// again on its own final resolution: a link swapped in after this check is refused there.
func TestSandboxGetsTheCheckedGrantsAndTheWall(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	work := filepath.Join(root, "work")
	if err := os.MkdirAll(filepath.Join(work, "real"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(filepath.Join(work, "real"), filepath.Join(work, "link")); err != nil {
		t.Fatal(err)
	}
	read, write := "NEXUS_WALL_READ=/usr:"+work, "NEXUS_WALL_WRITE="+work
	var got ran
	code, out := call(t, "sandbox", wall, `{"action":"run","read":["`+work+`/link"],"write":["`+work+`/./real/"],"argv":["/bin/ls","--read","x"]}`,
		[]string{"HOME=/h", "PATH=/usr/bin", read, write}, fake("", 0, &got))
	want := []string{"--read", work + "/real", "--write", work + "/real", "--", "/bin/ls", "--read", "x"}
	if code != 0 || !reflect.DeepEqual(got.args, want) {
		t.Errorf("exit %d %q: args %v, want %v", code, out, got.args, want)
	}
	if !reflect.DeepEqual(got.env, []string{"HOME=/h", "PATH=/usr/bin", read, write}) {
		t.Errorf("env %v: want the wall passed on", got.env)
	}
}

// TestSandboxIsNeverGrantedAKeepOut: a limited AI's keep-outs (NEXUS_WALL_DENY) are refused as grants, given or as they
// resolve, and nova-sandbox is told to deny each even inside the AI's own directory, which it may still grant.
func TestSandboxIsNeverGrantedAKeepOut(t *testing.T) {
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran a refused sandbox call")
		return 0, nil
	}
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	work := filepath.Join(root, "work")
	keep := filepath.Join(work, "keep")
	if err := os.MkdirAll(filepath.Join(keep, "in"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(keep, filepath.Join(work, "alias")); err != nil {
		t.Fatal(err)
	}
	env := []string{"HOME=/h", "PATH=/usr/bin", "NEXUS_WALL_READ=/usr:" + work, "NEXUS_WALL_WRITE=" + work, "NEXUS_WALL_DENY=" + keep}
	for _, grant := range []string{keep, keep + "/in", work + "/alias", work + "/alias/in"} {
		code, out := call(t, "sandbox", wall, `{"action":"run","read":["`+grant+`"],"argv":["/bin/ls"]}`, env, never)
		if code != 2 || !strings.Contains(out, "kept out") {
			t.Errorf("read %s: exit %d %q, want refused as kept out", grant, code, out)
		}
	}
	var got ran
	code, out := call(t, "sandbox", wall, `{"action":"run","write":["`+work+`"],"argv":["/bin/ls"]}`, env, fake("", 0, &got))
	want := []string{"--deny", keep, "--write", work, "--", "/bin/ls"}
	if code != 0 || !reflect.DeepEqual(got.args, want) || got.dir != work {
		t.Errorf("exit %d %q: args %v in %s, want %v in %s", code, out, got.args, got.dir, want, work)
	}
}

// A Go build cache as the go command leaves one: the README it writes into every cache it opens.
func goCacheDir(t *testing.T) string {
	dir := filepath.Join(t.TempDir(), "go-build")
	if err := os.Mkdir(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	readme := "This directory holds cached build artifacts from the Go build system.\n" +
		"Run \"go clean -cache\" if the directory is getting too large.\n"
	if err := os.WriteFile(filepath.Join(dir, "README"), []byte(readme), 0o644); err != nil {
		t.Fatal(err)
	}
	return dir
}

func TestGoCacheCleanMapping(t *testing.T) {
	env := []string{"PATH=" + bin(t, "nova-go-cache-clean"), "SECRET_TOKEN=x"}
	cache := goCacheDir(t)
	var got ran
	code, out := call(t, "go-cache-clean", nil, `{"action":"dry-run","cache":"`+cache+`","ageMinutes":60,"pressedMinutes":10,"warnPercent":90}`, env, fake("WOULD-DONE\n", 0, &got))
	want := []string{"PATH=" + filepath.Dir(got.path), "DISK_CLEAN_CACHE=" + cache, "DISK_CLEAN_DRY=1", "DISK_CLEAN_AGE_MIN=60", "DISK_CLEAN_PRESSED_MIN=10", "DISK_WARN_PCT=90"}
	if code != 0 || len(got.args) != 0 || !reflect.DeepEqual(got.env, want) {
		t.Errorf("exit %d %q: ran %v env %v", code, out, got.args, got.env)
	}
	code, out = call(t, "go-cache-clean", nil, `{"action":"clean","cache":"`+cache+`/"}`, env, fake("CLEAN-DONE\n", 0, &got))
	if code != 0 || strings.Contains(strings.Join(got.env, " "), "DISK_CLEAN_DRY") || !slices.Contains(got.env, "DISK_CLEAN_CACHE="+cache) {
		t.Errorf("exit %d %q: clean env %v", code, out, got.env)
	}
}

// The cleaner removes old files from the directory it is given, as the server's login: only a Go build cache (the
// README the go command writes into each) is taken, never another directory that login can write.
func TestGoCacheCleanTakesOnlyAGoBuildCache(t *testing.T) {
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran a refused call")
		return 0, nil
	}
	env := []string{"PATH=" + bin(t, "nova-go-cache-clean")}
	plain := t.TempDir()
	other := t.TempDir()
	if err := os.WriteFile(filepath.Join(other, "README"), []byte("Notes for this project.\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	for _, cache := range []string{plain, other, filepath.Join(plain, "missing"), "go-build", "", "/"} {
		for _, action := range []string{"clean", "dry-run"} {
			code, out := call(t, "go-cache-clean", nil, `{"action":"`+action+`","cache":"`+cache+`"}`, env, never)
			if code != 2 || !strings.HasPrefix(out, "nexus-nova: go-cache-clean: cache: ") {
				t.Errorf("%s %q: exit %d %q", action, cache, code, out)
			}
		}
	}
}

func TestEnvironmentIsTheCommandsOwnOnly(t *testing.T) {
	env := commandEnv([]string{"HOME=/h", "PATH=/p", "NOVA_SECRETS_STORE=/s", "ANTHROPIC_API_KEY=k", "SSH_AUTH_SOCK=/a", "AWS_SECRET_ACCESS_KEY=z"}, []string{"X=1"})
	if !reflect.DeepEqual(env, []string{"HOME=/h", "PATH=/p", "NOVA_SECRETS_STORE=/s", "SSH_AUTH_SOCK=/a", "X=1"}) {
		t.Errorf("env %v", env)
	}
}

func TestTheCommandsPathHasNoStandIns(t *testing.T) {
	env := commandEnv([]string{"PATH=/stand-ins:/usr/bin:/stand-ins-not", "NEXUS_NOVA_STAND_INS=/stand-ins"}, nil)
	if !reflect.DeepEqual(env, []string{"PATH=/usr/bin:/stand-ins-not"}) {
		t.Errorf("env %v", env)
	}
}

func TestResolveSkipsTheStandInsAndPrefersThePinnedBuild(t *testing.T) {
	standIns, real, pinned := bin(t, "nova-fleet"), bin(t, "nova-fleet"), bin(t, "nova-fleet")
	env := []string{"PATH=" + standIns + ":" + real, "NEXUS_NOVA_STAND_INS=" + standIns, "HOME=/nonexistent"}
	if p, err := resolve("nova-fleet", "", env); err != nil || p != filepath.Join(real, "nova-fleet") {
		t.Errorf("resolved %q %v, not the real one past the stand-ins", p, err)
	}
	if p, err := resolve("nova-fleet", filepath.Join(pinned, "nexus-nova"), env); err != nil || p != filepath.Join(pinned, "nova-fleet") {
		t.Errorf("resolved %q %v, not the pinned build beside nexus-nova", p, err)
	}
	home := t.TempDir()
	os.MkdirAll(filepath.Join(home, ".local/bin"), 0o755)
	os.WriteFile(filepath.Join(home, ".local/bin/nova-fleet"), nil, 0o755)
	if p, err := resolve("nova-fleet", "", []string{"HOME=" + home, "PATH=" + real}); err != nil || p != filepath.Join(home, ".local/bin/nova-fleet") {
		t.Errorf("resolved %q %v, not the login's installed nova-tools", p, err)
	}
	if _, err := resolve("nova-fleet", "", []string{"PATH=" + standIns, "NEXUS_NOVA_STAND_INS=" + standIns}); err == nil {
		t.Error("resolved the stand-in itself")
	}
}

func TestRefusalsAreOneLineAndExitTwo(t *testing.T) {
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran a refused call")
		return 0, nil
	}
	env := []string{"PATH=" + bin(t, "nova-fleet", "nova-go-cache-clean")}
	for _, c := range []struct {
		tool, raw string
		context   []string
	}{
		{"fleet", `{"action":"../../bin/sh"}`, nil},
		{"fleet", `{"action":"--inventory"}`, nil},
		{"fleet", `{"action":"plays","extra":1}`, nil},
		{"fleet", `not json`, nil},
		{"fleet", `{"action":"plays"}`, []string{"/x"}},
		{"sandbox", `{"action":"run"}`, []string{"/w"}},
		{"sandbox", `{"action":"check","argv":["/bin/sh"]}`, []string{"/w"}},
		{"sandbox", `{"action":"probe","read":["/"]}`, []string{"/w"}},
		{"sandbox", `{"action":"run","argv":["/bin/sh"]}`, nil},
		{"sandbox", `{"action":"delete"}`, []string{"/w"}},
		{"go-cache-clean", `{"action":"clean"}`, nil},
		{"go-cache-clean", `{"action":"wipe","cache":"/c/go-build"}`, nil},
		{"go-cache-clean", `{"action":"clean","cache":"/c/go-build","ageMinutes":-1}`, nil},
		{"nope", `{}`, nil},
	} {
		code, out := call(t, c.tool, c.context, c.raw, env, never)
		if code != 2 || !strings.HasPrefix(out, "nexus-nova: "+c.tool+": ") || strings.Count(out, "\n") != 1 {
			t.Errorf("%s %s: exit %d %q", c.tool, c.raw, code, out)
		}
	}
	if code, out := call(t, "fleet", nil, `{"action":"plays"}`, []string{"PATH=/nonexistent"}, never); code != 2 || !strings.Contains(out, "no nova-fleet on this host") {
		t.Errorf("missing nova-fleet: exit %d %q", code, out)
	}
}

// A run starts in the first directory it is granted (a write before a read), never in the driver's own working
// directory, which is the server's (~/.nexus/server for a service) and which no grant may name: nova-sandbox refuses
// a run whose working directory is outside its grants, so before this every run there was refused.
func TestSandboxRunsInItsFirstGrantedDirectory(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	env := []string{"NEXUS_WALL_READ=/usr:/w:/r", "NEXUS_WALL_WRITE=/w"}
	for raw, want := range map[string]string{
		`{"action":"run","read":["/r"],"write":["/w/sub"],"argv":["/usr/bin/make"]}`: "/w/sub",
		`{"action":"run","read":["/r","/usr"],"argv":["/usr/bin/make"]}`:             "/r",
		`{"action":"run","argv":["/usr/bin/true"]}`:                                  "",
		`{"action":"check"}`: "",
	} {
		var got ran
		if code, out := call(t, "sandbox", wall, raw, env, fake("", 0, &got)); code != 0 || got.dir != want {
			t.Errorf("%s: exit %d %q, ran in %q, want %q", raw, code, out, got.dir, want)
		}
	}
}

// nova-sandbox never gets the login's ssh agent or the fleet's NOVA_* settings: an AI's --env could otherwise pass
// them into its command. nova-fleet still gets both.
func TestSandboxEnvironmentHasNoAgentOrFleetSettings(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	env := []string{"HOME=/h", "PATH=/usr/bin", "TMPDIR=/t", "SSH_AUTH_SOCK=/private/tmp/agent", "NOVA_SECRETS_STORE=/s",
		"NOVA_BUS_REDIS=127.0.0.1:1", "NEXUS_WALL_READ=/w", "NEXUS_WALL_WRITE=/w"}
	var got ran
	if code, out := call(t, "sandbox", wall, `{"action":"run","env":["SSH_AUTH_SOCK","NOVA_SECRETS_STORE"],"argv":["/bin/ls"]}`, env, fake("", 0, &got)); code != 0 {
		t.Fatalf("exit %d %q", code, out)
	}
	if want := []string{"HOME=/h", "PATH=/usr/bin", "TMPDIR=/t", "NEXUS_WALL_READ=/w", "NEXUS_WALL_WRITE=/w"}; !reflect.DeepEqual(got.env, want) {
		t.Errorf("nova-sandbox's env %v, want %v", got.env, want)
	}
	if fleet := commandEnv(env, nil); !reflect.DeepEqual(fleet[3:5], []string{"SSH_AUTH_SOCK=/private/tmp/agent", "NOVA_SECRETS_STORE=/s"}) {
		t.Errorf("nova-fleet's env lost the agent or the fleet's settings: %v", fleet)
	}
}

// fakeSeat stands in for the machine's seat behind nova-secrets exec: what it would decrypt. It holds the password
// only; the DSN is configuration, in the server's services.json.
var fakeSeat = map[string]string{"NOVA_PG_PASSWORD": "pg-password-value"}

const serverDSNValue = "postgres://nova_config@db.example:5432/nova"

// fakeSecrets is a runner for nova-secrets exec over fakeSeat: it hands the --only values to the command it becomes,
// as nova-secrets does, and records that command's line and environment in inner. Any other program runs as fake.
func fakeSecrets(t *testing.T, got, inner *ran) runner {
	return func(_ context.Context, path, dir string, args, env []string, out io.Writer) (int, error) {
		*got = ran{path, dir, args, env}
		if filepath.Base(path) != "nova-secrets" {
			*inner = ran{path, dir, args, env}
			io.WriteString(out, "PLAY RECAP\n")
			return 0, nil
		}
		sep := slices.Index(args, "--")
		if sep < 3 || args[0] != "exec" || args[1] != "--only" {
			t.Fatalf("nova-secrets %v", args)
		}
		child := slices.Clone(env)
		for _, name := range strings.Split(args[2], ",") {
			value, ok := fakeSeat[name]
			if !ok {
				io.WriteString(out, "SECRETS EXEC REFUSED: "+name+" is not in the seat\n")
				return 125, nil
			}
			child = append(child, name+"="+value)
		}
		io.WriteString(out, "SECRETS EXEC STARTING as=studio keys=1 cmd=nova-fleet\n")
		*inner = ran{args[sep+1], dir, args[sep+2:], child}
		io.WriteString(out, "PLAY RECAP\n")
		return 0, nil
	}
}

// services writes the server's services.json beside the fleet-config directory, owner-only as the server keeps it.
func services(t *testing.T, fleetConfig, body string, mode os.FileMode) {
	if err := os.WriteFile(filepath.Join(filepath.Dir(fleetConfig), "services.json"), []byte(body), mode); err != nil {
		t.Fatal(err)
	}
}

const sprintServices = `{"version":1,"services":[
 {"name":"friend-directory","argv":["nova-config"]},
 {"name":"sprint-run","argv":["nova-sprint","run"],"env":{"NOVA_PG_DSN":"` + serverDSNValue + `"}},
 {"name":"sprint-landwatch","argv":["nova-sprint","landwatch"],"env":{"NOVA_PG_DSN":"` + serverDSNValue + `"}},
 {"name":"retired","enabled":false,"argv":["x"],"env":{"NOVA_PG_DSN":"postgres://old@gone/x"}}]}`

// nexus_fleet install failed "no store: set NOVA_PG_DSN". nova-fleet now gets the DSN as configuration from the
// server's services.json, and only the password from the seat through nova-secrets exec --only NOVA_PG_PASSWORD, for
// the admin and an AI granted secrets.exec, as check reads TAILSCALE_API_KEY. The password is in no argument, the
// helper's environment or what the AI is shown.
func TestFleetGetsTheDSNFromTheServerAndThePasswordFromTheSeat(t *testing.T) {
	dir := bin(t, "nova-fleet", "nova-secrets")
	env := []string{"PATH=" + dir, "HOME=/nonexistent"}
	trusted := grants(t, "bot fleet.run\nbot secrets.exec\n")
	services(t, trusted, sprintServices, 0o600)
	for _, ctx := range [][]string{{"--admin", trusted, "rowan"}, {trusted, "bot"}} {
		for _, c := range []struct{ raw, verb string }{
			{`{"action":"install","args":["--tag","v1.2.3","hetzner2"]}`, "install"},
			{`{"action":"check"}`, "check"},
		} {
			var got, inner ran
			code, out := call(t, "fleet", ctx, c.raw, env, fakeSecrets(t, &got, &inner))
			if code != 0 || filepath.Base(got.path) != "nova-secrets" || got.args[2] != "NOVA_PG_PASSWORD" {
				t.Fatalf("%v %s: ran %s %v, exit %d %q", ctx, c.raw, got.path, got.args, code, out)
			}
			if inner.path != filepath.Join(dir, "nova-fleet") || inner.args[0] != c.verb {
				t.Errorf("%v %s: became %s %v", ctx, c.raw, inner.path, inner.args)
			}
			for _, want := range []string{"NOVA_PG_DSN=" + serverDSNValue, "NOVA_PG_PASSWORD=pg-password-value"} {
				if !slices.Contains(inner.env, want) {
					t.Errorf("%v %s: nova-fleet has no %s", ctx, c.raw, want[:strings.Index(want, "=")])
				}
			}
			if shown := out + strings.Join(got.args, " ") + strings.Join(got.env, " "); strings.Contains(shown, "pg-password-value") {
				t.Errorf("%v %s: the password is in the helper's line, environment or output", ctx, c.raw)
			}
		}
	}
}

// A DSN the environment names already is kept; one carrying a password, or services that disagree, refuse the call
// in one line, with nothing run; with no services.json the seat is still asked for the password only.
func TestFleetStoreDSNIsConfigurationNeverASecret(t *testing.T) {
	dir := bin(t, "nova-fleet", "nova-secrets")
	for _, c := range []struct {
		name, body string
		mode       os.FileMode
		env        []string
		dsn, said  string
	}{
		{"environment wins", sprintServices, 0o600, []string{"NOVA_PG_DSN=postgres://mine@here/db"}, "postgres://mine@here/db", ""},
		{"no services.json", "", 0, nil, "", ""},
		{"password in the DSN", `{"services":[{"name":"s","env":{"NOVA_PG_DSN":"postgres://u:pw@h/db"}}]}`, 0o600, nil, "", "carries a password"},
		{"services disagree", `{"services":[{"name":"a","env":{"NOVA_PG_DSN":"postgres://u@h/one"}},{"name":"b","env":{"NOVA_PG_DSN":"postgres://u@h/two"}}]}`, 0o600, nil, "", "name different"},
		{"writable by others", sprintServices, 0o622, nil, "", "only it can write"},
	} {
		t.Run(c.name, func(t *testing.T) {
			fc := grants(t, "")
			if c.body != "" {
				services(t, fc, c.body, c.mode)
				os.Chmod(filepath.Join(filepath.Dir(fc), "services.json"), c.mode)
			}
			var got, inner ran
			code, out := call(t, "fleet", []string{"--admin", fc, "rowan"}, `{"action":"install"}`,
				append([]string{"PATH=" + dir}, c.env...), fakeSecrets(t, &got, &inner))
			if c.said != "" {
				if code != 2 || !strings.Contains(out, c.said) || got.path != "" {
					t.Fatalf("exit %d %q, ran %s", code, out, got.path)
				}
				return
			}
			if code != 0 || got.args[2] != "NOVA_PG_PASSWORD" {
				t.Fatalf("exit %d %q, ran %s %v", code, out, got.path, got.args)
			}
			hasDSN := slices.ContainsFunc(inner.env, func(kv string) bool { return strings.HasPrefix(kv, "NOVA_PG_DSN=") })
			if (c.dsn == "") == hasDSN || (c.dsn != "" && !slices.Contains(inner.env, "NOVA_PG_DSN="+c.dsn)) {
				t.Errorf("nova-fleet's DSN: %v, want %q", inner.env, c.dsn)
			}
		})
	}
}

// Nothing is handed where it is not needed or not allowed: fleet.run alone (a play's arguments reach ansible-playbook),
// the read-only verbs but check, an environment that names the store already, and a host with no nova-secrets.
func TestFleetStoreIsHandedOnlyWhereItBelongs(t *testing.T) {
	both := bin(t, "nova-fleet", "nova-secrets")
	runOnly := grants(t, "bot fleet.run\n")
	services(t, runOnly, sprintServices, 0o600)
	for _, c := range []struct {
		ctx []string
		raw string
		env []string
	}{
		{[]string{runOnly, "bot"}, `{"action":"install","args":["hetzner2"]}`, []string{"PATH=" + both}},
		{admin, `{"action":"plays"}`, []string{"PATH=" + both}},
		{admin, `{"action":"help","args":["install"]}`, []string{"PATH=" + both}},
		{nil, `{"action":"check"}`, []string{"PATH=" + both}},
		{admin, `{"action":"install"}`, []string{"PATH=" + both, "NOVA_PG_DSN=from-the-environment", "NOVA_PG_PASSWORD=set"}},
		{admin, `{"action":"install"}`, []string{"PATH=" + bin(t, "nova-fleet")}},
	} {
		var got ran
		code, out := call(t, "fleet", c.ctx, c.raw, c.env, fake("PLAY RECAP\n", 0, &got))
		if code != 0 || filepath.Base(got.path) != "nova-fleet" {
			t.Errorf("%v %s %v: ran %s %v, exit %d %q", c.ctx, c.raw, c.env, got.path, got.args, code, out)
		}
		if c.ctx != nil && c.ctx[0] != "--admin" && slices.ContainsFunc(got.env, func(kv string) bool { return strings.HasPrefix(kv, "NOVA_PG_") }) {
			t.Errorf("%v: fleet.run alone was handed the store: %v", c.ctx, got.env)
		}
	}
}
