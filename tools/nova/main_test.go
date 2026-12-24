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
			// The refusal names who grants it, the line that grants it and how to ask: never a dead end.
			line := `"<your AI name> fleet.run"`
			if ctx != nil {
				line = `"bot fleet.run"`
			}
			for _, want := range []string{line, "tool-grants", "the AI marked admin", "nexus_bus_send"} {
				if !strings.Contains(out, want) {
					t.Errorf("%v %s: refusal %q lacks %q", ctx, raw, out, want)
				}
			}
		}
	}
}

func TestTheAdminAndAGrantedAIRunEveryPlayAsGiven(t *testing.T) {
	dir := bin(t, "nova-fleet")
	env := []string{"PATH=" + dir}
	store := grants(t, "# the operator's grants\nbot fleet.run\n")
	self := filepath.Join(bin(t, "nexus-secrets"), "nexus-nova")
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
			var out strings.Builder
			code := mcpCall(t.Context(), "fleet", ctx, []byte(c.raw), self, env, fake("PLAY RECAP\n", 0, &got), &out)
			args := got.args
			if len(ctx) > 1 && c.args[0] != "plays" {
				// A play reads the record (its inventory): through nova-secrets exec, nova-fleet's command line whole
				// after it (TestRecordVerbsReachTheRegistry).
				args = args[len(args)-len(c.args):]
			}
			if code != 0 || out.String() != "PLAY RECAP\n" || !reflect.DeepEqual(args, c.args) {
				t.Errorf("%v %s: ran %v, exit %d %q", ctx, c.raw, got.args, code, out.String())
			}
		}
	}
}

// Every nexus_fleet verb that reads the record (rented, up and every play) reaches the fleet's registry as
// nexus_registry does: its address from the server's nova-registry.json (or the control node's default), its password
// from the server login's store by the packaged nova-secrets exec, the AI as the actor. The 2026-12-01 dogfood:
// "nova-config rented list: no store: set NOVA_PG_DSN or --pg", from Muse and from Codex alike.
func TestRecordVerbsReachTheRegistry(t *testing.T) {
	dir := bin(t, "nova-fleet")
	env := []string{"PATH=" + dir, "HOME=/nonexistent"}
	store := grants(t, "")
	selfDir := bin(t, "nexus-secrets", "nexus-sops")
	self := filepath.Join(selfDir, "nexus-nova")
	for _, ctx := range [][]string{{store, "aurora"}, {"--admin", store, "rowan"}} {
		var got ran
		var out strings.Builder
		code := mcpCall(t.Context(), "fleet", ctx, []byte(`{"action":"rented","args":["--json"]}`), self, env,
			fake("SECRETS EXEC STARTING seat=studio keys=1 command=sh\nRENTED TOTAL machines=0\n", 0, &got), &out)
		if code != 0 || out.String() != "RENTED TOTAL machines=0\n" {
			t.Fatalf("%v: exit %d, %q", ctx, code, out.String())
		}
		want := []string{"exec", "--only", "NOVA_PG_CONFIG_PASSWORD", "--sops", filepath.Join(selfDir, "nexus-sops"), "--",
			"/bin/sh", "-c", `NOVA_PG_PASSWORD="$NOVA_PG_CONFIG_PASSWORD"; unset NOVA_PG_CONFIG_PASSWORD; export NOVA_PG_PASSWORD; exec "$@"`,
			"sh", filepath.Join(dir, "nova-fleet"), "rented", "--json"}
		if got.path != filepath.Join(selfDir, "nexus-secrets") || !reflect.DeepEqual(got.args, want) {
			t.Fatalf("%v: ran %s %q", ctx, got.path, got.args)
		}
		ai := ctx[len(ctx)-1]
		for _, e := range []string{"NOVA_PG_DSN=postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable", "NOVA_ACTOR=" + ai} {
			if !slices.Contains(got.env, e) {
				t.Fatalf("%v: env lacks %s: %q", ctx, e, got.env)
			}
		}
	}
	// The server's own nova-registry.json names another registry: the fleet verbs follow it, as nexus_registry does.
	server := filepath.Dir(store)
	if err := os.WriteFile(filepath.Join(server, "nova-registry.json"), []byte(`{"dsn":"postgres://r@10.0.0.2/nova","passwordSecret":"PG_PW"}`), 0o600); err != nil {
		t.Fatal(err)
	}
	var got ran
	code, _ := 0, ""
	var out strings.Builder
	code = mcpCall(t.Context(), "fleet", []string{store, "aurora"}, []byte(`{"action":"rented"}`), self, env, fake("", 0, &got), &out)
	if code != 0 || !slices.Contains(got.env, "NOVA_PG_DSN=postgres://r@10.0.0.2/nova") || got.args[2] != "PG_PW" {
		t.Fatalf("nova-registry.json: exit %d %q %q", code, got.args, got.env)
	}
	// plays, show, help, check and commit-guard read no record and run as they are.
	for _, raw := range []string{`{"action":"plays"}`, `{"action":"show"}`, `{"action":"help"}`, `{"action":"check"}`} {
		var got ran
		var out strings.Builder
		if code := mcpCall(t.Context(), "fleet", []string{store, "aurora"}, []byte(raw), self, env, fake("", 0, &got), &out); code != 0 || got.path != filepath.Join(dir, "nova-fleet") {
			t.Errorf("%s: exit %d, ran %s", raw, code, got.path)
		}
	}
	// No packaged nexus-secrets beside the helper: refused in one line, nothing run.
	var none strings.Builder
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran without nexus-secrets")
		return 0, nil
	}
	if code := mcpCall(t.Context(), "fleet", []string{store, "aurora"}, []byte(`{"action":"rented"}`), filepath.Join(t.TempDir(), "nexus-nova"), env, never, &none); code != 2 || !strings.Contains(none.String(), "nexus-secrets") {
		t.Fatalf("no nexus-secrets: exit %d %q", code, none.String())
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
		{`{"action":"run","argv":["/bin/echo","hi"]}`, []string{"--read", "/w", "--", "/bin/echo", "hi"}},
		{`{"action":"run","read":["/r1","/r2"],"write":["/w"],"netDeny":true,"netAllow":["localhost:5432"],"gpu":true,"env":["TMPDIR"],"argv":["/usr/bin/make","-j4"]}`,
			[]string{"--read", "/r1", "--read", "/r2", "--write", "/w", "--net-deny", "--net-allow", "localhost:5432", "--gpu", "--env", "TMPDIR", "--", "/usr/bin/make", "-j4"}},
	} {
		var got ran
		env := []string{"NEXUS_WALL_READ=/r1:/r2:/w", "NEXUS_WALL_WRITE=/w"}
		code, out := call(t, "sandbox", []string{wall[0], "/w"}, c.raw, env, fake("WALL grants=none net=open\n", 0, &got))
		if code != 0 || out != "WALL grants=none net=open\n" || got.path != wall[0] || !reflect.DeepEqual(got.args, c.args) {
			t.Errorf("%s: ran %v %v, exit %d", c.raw, got.path, got.args, code)
		}
	}
	// The wall refused to start, and the command's own status: both as nova-sandbox gave them.
	for _, code := range []int{125, 126, 127, 137, 3} {
		var got ran
		got2, out := call(t, "sandbox", wall, `{"action":"run","read":["/w"],"argv":["/bin/x"]}`,
			[]string{"NEXUS_WALL_READ=/w", "NEXUS_WALL_WRITE=/w"}, fake("SANDBOX REFUSED landlock\n", code, &got))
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
	// The server names each root by its real path (macOS: /tmp is /private/tmp, the temporary directory under /var is
	// under /private/var): a root that is a link, or has one in its path, holds nothing.
	work := realTemp(t)
	outside := realTemp(t)
	if err := os.Mkdir(filepath.Join(work, "sub"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(outside, filepath.Join(work, "link")); err != nil {
		t.Fatal(err)
	}
	env := []string{"NEXUS_WALL_READ=/usr:/opt/homebrew:" + work + ":/tmp:/private/tmp", "NEXUS_WALL_WRITE=" + work + ":/tmp:/private/tmp"}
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
		code, _ := call(t, "sandbox", []string{wall[0], work}, raw, env, fake("", 0, &got))
		if code != 0 || got.path != wall[0] {
			t.Errorf("%s: exit %d, ran %q; want it run", raw, code, got.path)
		}
	}
}

// A wall root the server named, replaced later by a link to the file system's root or to the home directory, holds
// nothing: it never makes every path, or every path under the home directory, a grant inside the wall.
func TestAWallRootLinkedToTheRootOrHomeHoldsNothing(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	work, home := realTemp(t), realTemp(t)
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
		if code != 2 || got.path != "" || !strings.HasPrefix(out, "nexus-nova: sandbox: ") {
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
	want := []string{"PATH=" + filepath.Dir(got.path), "DISK_CLEAN_CACHE=" + cache, "DISK_CLEAN_DRY=1", "DISK_CLEAN_AGE_MIN=60", "DISK_CLEAN_PRESSED_MIN=10", "DISK_WARN_PCT=90", "TZ=UTC"}
	if code != 0 || len(got.args) != 0 || !reflect.DeepEqual(got.env, want) {
		t.Errorf("exit %d %q: ran %v env %v", code, out, got.args, got.env)
	}
	code, out = call(t, "go-cache-clean", nil, `{"action":"clean","cache":"`+cache+`/"}`, env, fake("CLEAN-DONE\n", 0, &got))
	if code != 0 || strings.Contains(strings.Join(got.env, " "), "DISK_CLEAN_DRY") || !slices.Contains(got.env, "DISK_CLEAN_CACHE="+cache) {
		t.Errorf("exit %d %q: clean env %v", code, out, got.env)
	}

	// Process wall: NEXUS_WALL_WRITE / READ / DENY restrict go-cache-clean, including through symlinks.
	work, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	outsideCache := goCacheDir(t)
	linkCache := filepath.Join(work, "linked-cache")
	if err := os.Symlink(outsideCache, linkCache); err != nil {
		t.Fatal(err)
	}
	inWall := filepath.Join(work, "go-build")
	if err := os.MkdirAll(inWall, 0o755); err != nil {
		t.Fatal(err)
	}
	readmeData, _ := os.ReadFile(filepath.Join(outsideCache, "README"))
	if err := os.WriteFile(filepath.Join(inWall, "README"), readmeData, 0o644); err != nil {
		t.Fatal(err)
	}
	wallEnv := []string{"PATH=" + filepath.Dir(got.path), "HOME=/h", "NEXUS_WALL_READ=/usr:" + work, "NEXUS_WALL_WRITE=" + work}
	if c, o := call(t, "go-cache-clean", nil, `{"action":"clean","cache":"`+inWall+`"}`, wallEnv, fake("OK\n", 0, &got)); c != 0 {
		t.Fatalf("inside wall failed: %d %q", c, o)
	}
	for _, bad := range []string{outsideCache, linkCache} {
		for _, act := range []string{"clean", "dry-run"} {
			if c, o := call(t, "go-cache-clean", nil, `{"action":"`+act+`","cache":"`+bad+`"}`, wallEnv, fake("OK\n", 0, &got)); c != 2 || !strings.Contains(o, "outside the process wall") {
				t.Errorf("%s %s outside wall: exit %d %q", act, bad, c, o)
			}
		}
	}
	denyEnv := append(slices.Clone(wallEnv), "NEXUS_WALL_DENY="+inWall)
	if c, o := call(t, "go-cache-clean", nil, `{"action":"clean","cache":"`+inWall+`"}`, denyEnv, fake("OK\n", 0, &got)); c != 2 || !strings.Contains(o, "kept out of") {
		t.Errorf("denied cache accepted: exit %d %q", c, o)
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
	standIns, real, pinned := bin(t, "nova-fleet"), bin(t, "nova-fleet"), bin(t, "nova-fleet", "nova-go-cache-clean")
	env := []string{"PATH=" + standIns + ":" + real, "NEXUS_NOVA_STAND_INS=" + standIns, "HOME=/nonexistent"}
	if p, err := resolve("nova-fleet", "", env); err != nil || p != filepath.Join(real, "nova-fleet") {
		t.Errorf("resolved %q %v, not the real one past the stand-ins", p, err)
	}
	if p, err := resolve("nova-go-cache-clean", filepath.Join(pinned, "nexus-nova"), env); err != nil || p != filepath.Join(pinned, "nova-go-cache-clean") {
		t.Errorf("resolved %q %v, not the pinned build beside nexus-nova", p, err)
	}
	// nova-fleet is the fleet's installed one, never a copy beside nexus-nova: a pinned build there lagged main and
	// would have taken the runner sandbox off every runner (2026-12-04).
	if p, err := resolve("nova-fleet", filepath.Join(pinned, "nexus-nova"), env); err != nil || p != filepath.Join(real, "nova-fleet") {
		t.Errorf("resolved %q %v, not the installed nova-fleet past a copy beside nexus-nova", p, err)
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
		`{"action":"run","argv":["/usr/bin/true"]}`:                                  "/w/ai",
		`{"action":"check"}`: "",
	} {
		var got ran
		if code, out := call(t, "sandbox", []string{wall[0], "/w/ai"}, raw, env, fake("", 0, &got)); code != 0 || got.dir != want {
			t.Errorf("%s: exit %d %q, ran in %q, want %q", raw, code, out, got.dir, want)
		}
	}
}

// t-fa-sandbox-probe (Aurora): a run that names no directory runs cold, read only, in the AI's work directory, which
// the driver gives as the helper's context; the wall is as before (the default is checked as any grant), and with no
// work directory to default to the refusal is one line naming the fix.
func TestSandboxRunsColdInTheWorkDirectory(t *testing.T) {
	sandbox := "/srv/nexus/bin/nexus-sandbox"
	env := []string{"NEXUS_WALL_READ=/usr:/w", "NEXUS_WALL_WRITE=/w"}
	for _, argv := range []string{`["uname","-a"]`, `["ls"]`, `["python3","-c","print(1)"]`} {
		var got ran
		code, out := call(t, "sandbox", []string{sandbox, "/w/ai"}, `{"action":"run","argv":`+argv+`}`, env, fake("ok\n", 0, &got))
		if code != 0 || out != "ok\n" || got.path != sandbox || got.dir != "/w/ai" ||
			!reflect.DeepEqual(got.args[:3], []string{"--read", "/w/ai", "--"}) {
			t.Errorf("%s: exit %d %q, ran %v in %q", argv, code, out, got.args, got.dir)
		}
	}
	// A directory named is the run's own: no default beside it.
	var got ran
	if code, _ := call(t, "sandbox", []string{sandbox, "/w/ai"}, `{"action":"run","write":["/w/ai/out"],"argv":["ls"]}`, env, fake("", 0, &got)); code != 0 ||
		!reflect.DeepEqual(got.args, []string{"--write", "/w/ai/out", "--", "ls"}) {
		t.Errorf("a named write got a default beside it: %v", got.args)
	}
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran a refused sandbox call")
		return 0, nil
	}
	// No work directory from the driver: refused in one line that names the fix.
	code, out := call(t, "sandbox", []string{sandbox}, `{"action":"run","argv":["uname","-a"]}`, env, never)
	if code != 2 || out != "nexus-nova: sandbox: run needs a directory to run in: give \"read\": [\"<a directory inside your wall, such as your work directory>\"]\n" {
		t.Errorf("no work directory: exit %d %q", code, out)
	}
	// The default is a grant like any other: a work directory outside the wall is refused, the fix named.
	code, out = call(t, "sandbox", []string{sandbox, "/elsewhere"}, `{"action":"run","argv":["ls"]}`, env, never)
	if code != 2 || !strings.Contains(out, "read /elsewhere is outside the process wall") || !strings.Contains(out, "give a read inside one of /usr /w") ||
		strings.Count(out, "\n") != 1 {
		t.Errorf("work directory outside the wall: exit %d %q", code, out)
	}
	// A relative work directory is no context the driver gives.
	if code, _ := call(t, "sandbox", []string{sandbox, "w/ai"}, `{"action":"run","argv":["ls"]}`, env, never); code != 2 {
		t.Errorf("a relative work directory ran: exit %d", code)
	}
}

// nova-sandbox never gets the login's ssh agent or the fleet's NOVA_* settings: an AI's --env could otherwise pass
// them into its command. nova-fleet still gets both.
func TestSandboxEnvironmentHasNoAgentOrFleetSettings(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	env := []string{"HOME=/h", "PATH=/usr/bin", "TMPDIR=/t", "SSH_AUTH_SOCK=/private/tmp/agent", "NOVA_SECRETS_STORE=/s",
		"NOVA_BUS_REDIS=127.0.0.1:1", "NEXUS_WALL_READ=/w", "NEXUS_WALL_WRITE=/w"}
	var got ran
	if code, out := call(t, "sandbox", []string{wall[0], "/w"}, `{"action":"run","env":["SSH_AUTH_SOCK","NOVA_SECRETS_STORE"],"argv":["/bin/ls"]}`, env, fake("", 0, &got)); code != 0 {
		t.Fatalf("exit %d %q", code, out)
	}
	if want := []string{"HOME=/h", "PATH=/usr/bin", "TMPDIR=/t", "NEXUS_WALL_READ=/w", "NEXUS_WALL_WRITE=/w"}; !reflect.DeepEqual(got.env, want) {
		t.Errorf("nova-sandbox's env %v, want %v", got.env, want)
	}
	if fleet := commandEnv(env, nil); !reflect.DeepEqual(fleet[3:5], []string{"SSH_AUTH_SOCK=/private/tmp/agent", "NOVA_SECRETS_STORE=/s"}) {
		t.Errorf("nova-fleet's env lost the agent or the fleet's settings: %v", fleet)
	}
}

// A command's "next:" hint comes back as the nexus_* call that runs it, line by line, and its clock is UTC (Emma,
// 2026-12-02: "next: nova-sandbox probe" pointed at a stand-in that refuses; -0500 beside the bus's Z).
func TestHintsNameTheToolAndTimesAreUTC(t *testing.T) {
	env := []string{"PATH=" + bin(t, "nova-fleet", "nova-go-cache-clean"), "HOME=/nonexistent"}
	var got ran
	code, out := call(t, "fleet", nil, `{"action":"plays"}`, env, fake("audit  checks the benches\nnext: nova-fleet show audit\nlast line, no newline; run: nova-sandbox probe", 0, &got))
	want := "audit  checks the benches\nnext: nexus_fleet {\"action\":\"show\",\"args\":[\"audit\"]}\nlast line, no newline; run: nexus_sandbox {\"action\":\"probe\"}"
	if code != 0 || out != want {
		t.Errorf("exit %d:\n%s\nwant\n%s", code, out, want)
	}
	if !slices.Contains(got.env, "TZ=UTC") {
		t.Errorf("fleet env %v: no TZ=UTC", got.env)
	}
}

// A play that needs a secret (security-check's push key) runs from nexus_fleet: the names go to the packaged nova-secrets
// exec beside the registry's password, and the play runs under mask-run, which gives its output back with each value
// as <NAME> (re-eaa90967, 2026-12-18: neither nexus_fleet nor nexus_secrets exec could run such a play inside nexus).
func TestAPlayIsHandedTheSecretsItNames(t *testing.T) {
	dir := bin(t, "nova-fleet")
	env := []string{"PATH=" + dir, "HOME=/nonexistent"}
	store := grants(t, "bot fleet.run\nbot secrets.exec\n")
	selfDir := bin(t, "nexus-secrets")
	self := filepath.Join(selfDir, "nexus-nova")
	raw := `{"action":"security-check","args":["--","-l","uptime"],"secrets":["PUSH_KEY","PUSH_KEY"]}`
	// secrets.exec, or a secrets.exec-name line for the name it hands, is the grant (capabilities.SecretsRefusal).
	scoped := grants(t, "bot fleet.run\nbot secrets.exec-name.PUSH_KEY\n")
	for _, ctx := range [][]string{{"--admin", store, "rowan"}, {store, "bot"}, {scoped, "bot"}} {
		var got ran
		var out strings.Builder
		code := mcpCall(t.Context(), "fleet", ctx, []byte(raw), self, env, fake("SECRETS EXEC STARTING as=studio keys=2 cmd=nexus-nova\nok\n", 0, &got), &out)
		want := []string{"exec", "--only", "NOVA_PG_CONFIG_PASSWORD,PUSH_KEY", "--", self, "mask-run", "PUSH_KEY", "--",
			"/bin/sh", "-c", `NOVA_PG_PASSWORD="$NOVA_PG_CONFIG_PASSWORD"; unset NOVA_PG_CONFIG_PASSWORD; export NOVA_PG_PASSWORD; exec "$@"`,
			"sh", filepath.Join(dir, "nova-fleet"), "security-check", "--", "-l", "uptime"}
		if code != 0 || out.String() != "ok\n" || got.path != filepath.Join(selfDir, "nexus-secrets") || !reflect.DeepEqual(got.args, want) {
			t.Fatalf("%v: exit %d %q, ran %s %q", ctx, code, out.String(), got.path, got.args)
		}
	}
	// The admin with no fleet binding: the secrets alone, through nova-secrets exec and mask-run.
	var got ran
	var out strings.Builder
	if code := mcpCall(t.Context(), "fleet", admin, []byte(`{"action":"plays","secrets":["PUSH_KEY"]}`), self, env, fake("", 0, &got), &out); code != 0 ||
		!reflect.DeepEqual(got.args, []string{"exec", "--only", "PUSH_KEY", "--", self, "mask-run", "PUSH_KEY", "--", filepath.Join(dir, "nova-fleet"), "plays"}) {
		t.Fatalf("admin, unbound: exit %d %q %q", code, got.args, out.String())
	}
}

// Secrets make any call a change: an AI with fleet.run but not secrets.exec, or with neither, is refused in one line;
// a name nova-secrets would not take is refused before anything runs.
func TestSecretsNeedTheExecGrantAndPlainNames(t *testing.T) {
	env := []string{"PATH=" + bin(t, "nova-fleet")}
	self := filepath.Join(bin(t, "nexus-secrets"), "nexus-nova")
	never := func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
		t.Fatal("ran a refused call")
		return 0, nil
	}
	for _, c := range []struct {
		ctx  []string
		raw  string
		want string
	}{
		{[]string{grants(t, "bot fleet.run\n"), "bot"}, `{"action":"health","secrets":["K"]}`, `"bot secrets.exec"`},
		// Granted some names only: a name outside them is refused, naming the line that grants it.
		{[]string{grants(t, "bot fleet.run\nbot secrets.exec-name.K\n"), "bot"}, `{"action":"health","secrets":["K","J"]}`, `"bot secrets.exec-name.J"`},
		{[]string{grants(t, "bot fleet.run\nbot secrets.exec.K\n"), "bot"}, `{"action":"health","secrets":["K"]}`, `"bot secrets.exec"`},
		{[]string{grants(t, ""), "bot"}, `{"action":"plays","secrets":["K"]}`, "fleet.run"},
		{nil, `{"action":"plays","secrets":["K"]}`, "fleet.run"},
		{admin, `{"action":"plays","secrets":["K=1"]}`, "letters, digits and _"},
		{admin, `{"action":"plays","secrets":["1K"]}`, "letters, digits and _"},
	} {
		var out strings.Builder
		if code := mcpCall(t.Context(), "fleet", c.ctx, []byte(c.raw), self, env, never, &out); code != 2 ||
			!strings.Contains(out.String(), c.want) || strings.Count(out.String(), "\n") != 1 {
			t.Errorf("%v %s: exit %d %q", c.ctx, c.raw, code, out.String())
		}
	}
}

// mask-run gives the program's output back with each named value as <NAME>, the longest first, across writes that
// split a line, and passes its exit on.
func TestMaskRunHidesTheValuesItWasNamed(t *testing.T) {
	env := []string{"K=s3cret", "LONG=s3cret-and-more", "OTHER=plain"}
	var got ran
	run := func(_ context.Context, path, dir string, args, env []string, out io.Writer) (int, error) {
		got = ran{path, dir, args, env}
		io.WriteString(out, "push s3c")
		io.WriteString(out, "ret ok\nlong s3cret-and-more plain\ntail s3cret")
		return 3, nil
	}
	var out strings.Builder
	code := maskRun(t.Context(), []string{"K,LONG", "--", "/bin/sh", "-c", "x"}, env, run, &out)
	if code != 3 || out.String() != "push <K> ok\nlong <LONG> plain\ntail <K>" {
		t.Fatalf("exit %d %q", code, out.String())
	}
	if got.path != "/bin/sh" || !reflect.DeepEqual(got.args, []string{"-c", "x"}) || !reflect.DeepEqual(got.env, env) {
		t.Fatalf("ran %q %q %q", got.path, got.args, got.env)
	}
	if code := maskRun(t.Context(), []string{"K"}, env, run, &out); code != 2 {
		t.Fatalf("malformed mask-run: exit %d", code)
	}
}

// Each value goes out as its name wherever the output is cut: in a line longer than hintLine, and over its own lines.
func TestMaskFilterNeverCutsAValue(t *testing.T) {
	t.Parallel()
	values := map[string]string{"PW": "made-up one!", "KEY": "first line\nsecond line\nthird", "END": "one! two"}
	long := strings.Repeat("x", hintLine-6)
	for _, c := range []struct{ name, text, want string }{
		{"several lines", "is first line\nsecond line\nthird, no more\n", "is <KEY>, no more\n"},
		{"a long line", long + "made-up one!, no more", long + "<PW>, no more"},
		{"the start of a value and no more", "first line\nsecond thoughts\n", "first line\nsecond thoughts\n"},
		{"no line end", "first line\nsecond line\nthird", "<KEY>"},
		{"values that share bytes", "is made-up one! two.\n", "is <PW>.\n"},
	} {
		for size := 1; size <= len(c.text); size = size*2 + 1 {
			var out strings.Builder
			f := &maskFilter{to: &out, values: values}
			for at := 0; at < len(c.text); at += size {
				piece := c.text[at:min(at+size, len(c.text))]
				if n, err := f.Write([]byte(piece)); n != len(piece) || err != nil {
					t.Fatalf("%s: wrote %d of %d: %v", c.name, n, len(piece), err)
				}
			}
			f.flush()
			if got := out.String(); got != c.want {
				t.Errorf("%s, %d bytes at a time: %q", c.name, size, got[max(0, len(got)-60):])
			}
		}
	}
	// A program killed inside a value it was printing passes on none of that value.
	var killed strings.Builder
	run := func(_ context.Context, _, _ string, _, _ []string, out io.Writer) (int, error) {
		_, err := io.WriteString(out, "before first line\nsecond li")
		return 137, err
	}
	if code := maskRun(t.Context(), []string{"KEY", "--", "/bin/sh"}, []string{"KEY=" + values["KEY"]}, run, &killed); code != 137 || killed.String() != "before " {
		t.Errorf("killed inside a value: exit %d %q", code, killed.String())
	}
	// A line is passed on when it ends, not held to the end of the run.
	var out strings.Builder
	f := &maskFilter{to: &out, values: values}
	if _, err := f.Write([]byte("a line\nand")); err != nil || out.String() != "a line\n" {
		t.Errorf("a line that ended: %q %v", out.String(), err)
	}
}
