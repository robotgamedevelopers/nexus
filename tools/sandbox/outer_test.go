package sandbox

import (
	"os"
	"path/filepath"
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
