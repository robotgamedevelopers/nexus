package main

import (
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func realTemp(t *testing.T) string {
	t.Helper()
	d, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	return d
}

func mkdirs(t *testing.T, dirs ...string) {
	t.Helper()
	for _, d := range dirs {
		if err := os.MkdirAll(d, 0o700); err != nil {
			t.Fatal(err)
		}
	}
}

// An AI's configured directory, named to the driver by the server, swapped afterwards for a link (by whoever writes
// its parent) to ~/.ssh, ~/Documents or another AI's directory: the root holds nothing, so neither the link's target
// named directly nor a path through the link is a grant.
func TestALinkedWallRootHoldsNothing(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	work, home, other := realTemp(t), realTemp(t), realTemp(t)
	mkdirs(t, filepath.Join(home, ".ssh"), filepath.Join(home, "Documents"), filepath.Join(other, "sub"),
		filepath.Join(work, "plain"))
	links := map[string]string{"to-ssh": filepath.Join(home, ".ssh"), "to-docs": filepath.Join(home, "Documents"),
		"to-other": other}
	var roots []string
	for name, target := range links {
		if err := os.Symlink(target, filepath.Join(work, name)); err != nil {
			t.Fatal(err)
		}
		roots = append(roots, filepath.Join(work, name))
	}
	roots = append(roots, filepath.Join(work, "plain"))
	list := strings.Join(roots, ":")
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + list, "NEXUS_WALL_WRITE=" + list}
	for _, raw := range []string{
		`{"action":"run","read":["` + home + `/.ssh"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["` + work + `/to-ssh"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + home + `/Documents"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + work + `/to-docs"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["` + other + `/sub"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["` + work + `/to-other/sub"],"argv":["/bin/ls"]}`,
	} {
		var got ran
		code, out := call(t, "sandbox", wall, raw, env, fake("", 0, &got))
		if code != 2 || got.path != "" {
			t.Errorf("%s: exit %d, ran %q, output %q; want refused before running", raw, code, got.path, out)
		}
	}
	var got ran
	if code, out := call(t, "sandbox", wall, `{"action":"run","write":["`+work+`/plain"],"argv":["/bin/ls"]}`, env,
		fake("", 0, &got)); code != 0 || got.path != wall[0] {
		t.Errorf("a grant under a plain root: exit %d %q", code, out)
	}
}

// The floor holds even when the server names it as a root, or a root above it: ~/.ssh, ~/.nexus, ~/.config/nova-bus
// and the credential stores are never granted, named directly or through a link inside a plain root.
func TestTheFloorIsNeverGrantedEvenNamedDirectly(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	home, work := realTemp(t), realTemp(t)
	mkdirs(t, filepath.Join(home, ".ssh"), filepath.Join(home, ".config/nova-bus"), filepath.Join(home, ".config/gh"),
		filepath.Join(home, ".config/other"), filepath.Join(home, ".nexus/server/builds/1"), filepath.Join(home, "Library/Keychains"))
	if err := os.Symlink(filepath.Join(home, ".config/gh"), filepath.Join(work, "gh")); err != nil {
		t.Fatal(err)
	}
	roots := strings.Join([]string{filepath.Join(home, ".ssh"), filepath.Join(home, ".config"), filepath.Join(home, ".nexus"),
		filepath.Join(home, "Library"), work}, ":")
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + roots, "NEXUS_WALL_WRITE=" + roots}
	for _, raw := range []string{
		`{"action":"run","read":["` + home + `/.ssh"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["` + home + `/.config/nova-bus"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + home + `/.config"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + home + `/.config/gh"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + work + `/gh"],"argv":["/bin/ls"]}`,
		`{"action":"run","write":["` + home + `/.nexus/server/builds/1"],"argv":["/bin/ls"]}`,
		`{"action":"run","read":["` + home + `/Library/Keychains"],"argv":["/bin/ls"]}`,
	} {
		var got ran
		code, out := call(t, "sandbox", wall, raw, env, fake("", 0, &got))
		if code != 2 || got.path != "" {
			t.Errorf("%s: exit %d, ran %q, output %q; want refused before running", raw, code, got.path, out)
		}
	}
}

// Every entry of the floor (policy/wall_floor.txt) is refused as a grant, named directly under a root that holds it,
// as is a place inside it; on macOS in any case (~/.SSH is ~/.ssh).
func TestEveryFloorEntryIsRefused(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	home := realTemp(t)
	var roots []string
	for _, s := range wallFloorFile(t) {
		mkdirs(t, filepath.Join(home, s, "in"))
		roots = append(roots, filepath.Dir(filepath.Join(home, s)), filepath.Join(home, s))
	}
	list := strings.Join(roots, ":")
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + list, "NEXUS_WALL_WRITE=" + list}
	grants := []string{}
	for _, s := range wallFloorFile(t) {
		grants = append(grants, filepath.Join(home, s), filepath.Join(home, s, "in"))
		if runtime.GOOS == "darwin" {
			grants = append(grants, filepath.Join(home, strings.ToUpper(s)))
		}
	}
	for _, g := range grants {
		for _, flag := range []string{"read", "write"} {
			var got ran
			code, out := call(t, "sandbox", wall, `{"action":"run","`+flag+`":["`+g+`"],"argv":["/bin/ls"]}`, env, fake("", 0, &got))
			if code != 2 || got.path != "" || !strings.Contains(out, "which no grant reaches") {
				t.Errorf("%s %s: exit %d, ran %q, output %q; want refused as the floor", flag, g, code, got.path, out)
			}
		}
	}
}

// wallFloorFile is the floor's one list, policy/wall_floor.txt, which each layer's copy is generated from: every
// entry is checked against this layer, whatever its copy says.
func wallFloorFile(t *testing.T) []string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("..", "..", "policy", "wall_floor.txt"))
	if err != nil {
		t.Fatal(err)
	}
	var out []string
	for _, line := range strings.Split(string(b), "\n") {
		if line = strings.TrimSpace(line); line != "" && !strings.HasPrefix(line, "#") {
			out = append(out, line)
		}
	}
	if len(out) < 20 {
		t.Fatalf("policy/wall_floor.txt names %d places", len(out))
	}
	return out
}

// One resolution, checked and granted: a grant resolved for the wall check is the path nova-sandbox is given, never
// what a second resolution finds after a link was swapped in between (here: the second resolution of the grant names
// ~/.ssh).
func TestTheCheckedResolutionIsTheOneGranted(t *testing.T) {
	wall := []string{"/srv/nexus/bin/nexus-sandbox"}
	work, home := realTemp(t), realTemp(t)
	mkdirs(t, filepath.Join(work, "dir"), filepath.Join(home, ".ssh"))
	grant := filepath.Join(work, "dir")
	seen := 0
	was := realPath
	realPath = func(p string) string {
		if p == grant {
			seen++
			if seen > 1 {
				return filepath.Join(home, ".ssh")
			}
		}
		return was(p)
	}
	t.Cleanup(func() { realPath = was })
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + work, "NEXUS_WALL_WRITE=" + work}
	var got ran
	code, out := call(t, "sandbox", wall, `{"action":"run","write":["`+grant+`"],"argv":["/bin/ls"]}`, env, fake("", 0, &got))
	if code != 0 || len(got.args) < 2 || got.args[1] != grant {
		t.Errorf("exit %d %q: nova-sandbox was given %v, want the checked %s", code, out, got.args, grant)
	}
}
