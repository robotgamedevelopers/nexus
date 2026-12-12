package main

import (
	"os"
	"path/filepath"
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
