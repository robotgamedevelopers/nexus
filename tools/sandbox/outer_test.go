package main

import (
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// A caller that checked its grants against a wall (Nexus's nexus-nova) names that wall, and the grants are checked
// again here on the resolution the wall is built from: a granted directory a link replaced after the caller's check
// is refused, never granted.
func TestTheOuterWallHoldsOnTheFinalResolution(t *testing.T) {
	t.Parallel()
	work, outside := dirs(t)
	home := filepath.Dir(work)
	inside := filepath.Join(work, "build")
	require.NoError(t, os.Mkdir(inside, 0o700))
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=/usr:" + work, "NEXUS_WALL_WRITE=" + work}
	build := func(flag, dir string) []string {
		_, _, bad := parseAndBuild([]string{flag, dir, "--", "/bin/sh"}, env)
		return reasons(bad)
	}
	assert.Empty(t, build("--write", inside), "a directory inside the wall")
	assert.Empty(t, build("--read", inside))

	// The caller checked work/build; a link to a place outside the wall now stands there.
	require.NoError(t, os.Remove(inside))
	require.NoError(t, os.Symlink(outside, inside))
	assert.Equal(t, []string{"bad_write"}, build("--write", inside))
	assert.Equal(t, []string{"bad_read"}, build("--read", inside))
	assert.Equal(t, []string{"bad_write"}, build("--write", outside))

	// Without a wall named, nothing more is checked: project_shell's grants are the driver's own.
	_, _, bad := parseAndBuild([]string{"--write", outside, "--", "/bin/sh"}, []string{"HOME=" + home})
	assert.Empty(t, reasons(bad))

	// A wall root at or above HOME, or the root, holds nothing.
	for _, root := range []string{"/", home, filepath.Dir(home)} {
		_, _, bad := parseAndBuild([]string{"--write", work, "--", "/bin/sh"},
			[]string{"HOME=" + work, "NEXUS_WALL_READ=" + root, "NEXUS_WALL_WRITE=" + root})
		assert.Equal(t, []string{"bad_write"}, reasons(bad), root)
	}
}

// The hidden child builds the wall again from the outer wall's variables, which the command itself never gets.
func TestTheChildGetsTheOuterWallAndTheCommandDoesNot(t *testing.T) {
	t.Parallel()
	env := []string{"PATH=/usr/bin", "NEXUS_WALL_READ=/r", "NEXUS_WALL_WRITE=/w", "SECRET=x"}
	assert.Equal(t, []string{"NEXUS_WALL_READ=/r", "NEXUS_WALL_WRITE=/w"}, outerEnv(env))
	assert.Equal(t, []string{"PATH=/usr/bin"}, passedEnv(env, nil))
}

// A root the caller named, swapped afterwards for a link (by whoever writes its parent) to ~/.ssh, ~/Documents or
// another AI's directory, holds nothing: neither the link's target named directly nor a path through the link is
// granted. A plain root beside it still holds what is under it.
func TestALinkedOuterRootHoldsNothing(t *testing.T) {
	t.Parallel()
	work, home := dirs(t)
	other := filepath.Join(filepath.Dir(work), "other")
	for _, d := range []string{filepath.Join(home, ".ssh"), filepath.Join(home, "Documents"), filepath.Join(other, "sub"),
		filepath.Join(work, "plain")} {
		require.NoError(t, os.MkdirAll(d, 0o700))
	}
	links := map[string]string{"to-ssh": filepath.Join(home, ".ssh"), "to-docs": filepath.Join(home, "Documents"),
		"to-other": other}
	roots := filepath.Join(work, "plain")
	for name, target := range links {
		require.NoError(t, os.Symlink(target, filepath.Join(work, name)))
		roots += ":" + filepath.Join(work, name)
	}
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + roots, "NEXUS_WALL_WRITE=" + roots}
	build := func(flag, dir string) []string {
		_, _, bad := parseAndBuild([]string{flag, dir, "--", "/bin/sh"}, env)
		return reasons(bad)
	}
	for _, dir := range []string{filepath.Join(home, ".ssh"), filepath.Join(work, "to-ssh"), filepath.Join(home, "Documents"),
		filepath.Join(work, "to-docs"), filepath.Join(other, "sub"), filepath.Join(work, "to-other", "sub")} {
		assert.Equal(t, []string{"bad_read"}, build("--read", dir), dir)
		assert.Equal(t, []string{"bad_write"}, build("--write", dir), dir)
	}
	assert.Empty(t, build("--write", filepath.Join(work, "plain")))
}

// The floor holds even when the caller names it as a root, or a root above it: ~/.ssh, ~/.nexus, ~/.config/nova-bus
// and the credential stores are never granted. A read of the Nexus server's builds still is.
func TestTheOuterFloorIsNeverGrantedEvenNamedDirectly(t *testing.T) {
	t.Parallel()
	home, work := dirs(t)
	for _, d := range []string{".ssh", ".config/nova-bus", ".config/gh", ".nexus/server/builds/1", "Library/Keychains"} {
		require.NoError(t, os.MkdirAll(filepath.Join(home, d), 0o700))
	}
	require.NoError(t, os.Symlink(filepath.Join(home, ".config/gh"), filepath.Join(work, "gh")))
	roots := filepath.Join(home, ".ssh") + ":" + filepath.Join(home, ".config") + ":" + filepath.Join(home, ".nexus/server/builds") +
		":" + filepath.Join(home, "Library") + ":" + work
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + roots, "NEXUS_WALL_WRITE=" + roots}
	build := func(flag, dir string) []string {
		_, _, bad := parseAndBuild([]string{flag, dir, "--", "/bin/sh"}, env)
		return reasons(bad)
	}
	for _, d := range []string{".ssh", ".config/nova-bus", ".config", ".config/gh", "Library/Keychains"} {
		assert.Equal(t, []string{"bad_read"}, build("--read", filepath.Join(home, d)), d)
	}
	assert.Equal(t, []string{"bad_read"}, build("--read", filepath.Join(work, "gh")))
	assert.Equal(t, []string{"bad_write"}, build("--write", filepath.Join(home, ".nexus/server/builds/1")))
	assert.Empty(t, build("--read", filepath.Join(home, ".nexus/server/builds/1")))
}

// Every entry of the floor (Nexus's policy/wall_floor.txt) is refused, named directly under a root that holds it, as is
// a place inside it; on macOS in any case (~/.SSH is ~/.ssh).
func TestEveryOuterFloorEntryIsRefused(t *testing.T) {
	t.Parallel()
	home, _ := dirs(t)
	var roots []string
	for _, s := range wallFloorFile(t) {
		require.NoError(t, os.MkdirAll(filepath.Join(home, s, "in"), 0o700))
		roots = append(roots, filepath.Dir(filepath.Join(home, s)), filepath.Join(home, s))
	}
	list := strings.Join(roots, ":")
	env := []string{"HOME=" + home, "NEXUS_WALL_READ=" + list, "NEXUS_WALL_WRITE=" + list}
	for _, s := range wallFloorFile(t) {
		grants := []string{filepath.Join(home, s), filepath.Join(home, s, "in")}
		if runtime.GOOS == "darwin" {
			grants = append(grants, filepath.Join(home, strings.ToUpper(s)))
		}
		for _, g := range grants {
			for _, flag := range []string{"--read", "--write"} {
				_, _, bad := parseAndBuild([]string{flag, g, "--", "/bin/sh"}, env)
				assert.Equal(t, []string{"bad_" + strings.TrimPrefix(flag, "--")}, reasons(bad), flag+" "+g)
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
