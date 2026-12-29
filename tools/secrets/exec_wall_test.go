package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"slices"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// callIn is one nexus_secrets call by ai on account from a session working in project, on a machine with the given
// packaged wall ("" for none).
func (s *execServer) callIn(t *testing.T, ai, account, project, sandbox string, request map[string]any) (string, error) {
	raw, err := json.Marshal(request)
	require.NoError(t, err)
	var out bytes.Buffer
	machine := func() (storeExecHost, error) {
		h := execHost(s.h, "ok\n", 0, &s.runs)
		h.sandboxPath = sandbox
		return h, nil
	}
	err = mcpVaultOn(machine, []string{filepath.Join(s.root, "vault", ai, account), project}, bytes.NewReader(raw), &out)
	return out.String(), err
}

// A granted AI that is not the admin runs its command inside the packaged wall: the server's directory and ~/.nexus
// denied, writes only in its own directory, and a cwd only there; the admin's exec is as before.
func TestExecForAGrantedAIRunsInsideTheWall(t *testing.T) {
	s := newExecServer(t)
	s.grants(t, "stella secrets.exec\n")
	project, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	elsewhere := t.TempDir()
	const sandbox = "/build/bin/nexus-sandbox"

	_, err = s.callIn(t, "stella", "work", project, sandbox, freeForm)
	require.NoError(t, err)
	require.Len(t, s.runs, 1)
	argv := s.runs[0].argv
	assert.Equal(t, sandbox, argv[0], "the command runs inside nova-sandbox")
	sep := slices.Index(argv, "--")
	require.Positive(t, sep)
	assert.Equal(t, []string{"/usr/bin/env", "HOME=" + project, "deploy"}, argv[sep+1:],
		"the command's HOME is set inside the wall, its own directory when it has no temporary one")
	flags := argv[:sep]
	has := func(flag, value string) bool {
		for i := 0; i+1 < len(flags); i++ {
			if flags[i] == flag && flags[i+1] == value {
				return true
			}
		}
		return false
	}
	for _, own := range []string{".nexus", ".nexus-v2", ".nexus-vault-wrap", ".nexus-v2-vault-wrap"} {
		assert.True(t, has("--deny", filepath.Join(s.h.home, own)), "%s: %v", own, flags)
	}
	assert.True(t, has("--deny", s.root+"-vault-wrap"), "the folder beside the server's directory: %v", flags)
	server, err := filepath.EvalSymlinks(s.root)
	require.NoError(t, err)
	assert.True(t, has("--deny", server), "the server's directory is denied: %v", flags)
	assert.True(t, has("--write", project), "%v", flags)
	assert.True(t, has("--env", "API_KEY"), "the secret passes by name, never as an argument: %v", flags)
	assert.NotContains(t, flags, "sk-sealed-two")
	assert.NotContains(t, flags, "--net-deny", "the network is left as it was")
	assert.Equal(t, project, s.runs[0].dir)
	env := envMap(s.runs[0].env)
	assert.Equal(t, s.h.home, env["HOME"], "nova-sandbox runs with the login's HOME, where its floor is (re-23b95788)")
	assert.Equal(t, project, env["TMPDIR"], "TMPDIR points inside a grant")
	assert.True(t, has("--env", "TMPDIR"), "%v", flags)

	// A cwd outside the AI's own directory is refused before anything runs.
	_, err = s.callIn(t, "stella", "work", project, sandbox, map[string]any{"action": "exec", "only": []string{"API_KEY"},
		"command": []string{"deploy"}, "cwd": elsewhere})
	require.Error(t, err)
	assert.Contains(t, err.Error(), "reason=wall")
	assert.Len(t, s.runs, 1)

	// No packaged wall: the walled exec refuses, never runs unwalled.
	_, err = s.callIn(t, "stella", "work", project, "", freeForm)
	require.Error(t, err)
	assert.Contains(t, err.Error(), "no nexus-sandbox")
	assert.Len(t, s.runs, 1)

	// The admin's exec runs as before: unwrapped, in any directory it names.
	_, err = s.callIn(t, "rowan", "work", project, "", map[string]any{"action": "exec", "only": []string{"API_KEY"},
		"command": []string{"gh", "pr", "merge"}, "cwd": elsewhere})
	require.NoError(t, err)
	require.Len(t, s.runs, 2)
	assert.Equal(t, []string{"gh", "pr", "merge"}, s.runs[1].argv)
	assert.Equal(t, elsewhere, s.runs[1].dir)
}

// The AI's own temporary directory is the server's name for it (src/policy/host.cpp aiTemp), and only one the server
// made private counts.
func TestExecWallFindsTheAIsOwnTemporaryDirectory(t *testing.T) {
	assert.Equal(t, "/tmp/nexus-ai-work-ada-"+fnvHex("/srv/work-ada"), aiTempDir("/tmp/", "/srv/work-ada"))
	assert.Equal(t, "/t/nexus-ai-a_b-"+fnvHex("/x/a b"), aiTempDir("/t", "/x/a b"))
	root, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	project := "/srv/work-ada"
	assert.Empty(t, ownTempOf([]string{root}, project), "none made")
	dir := aiTempDir(root, project)
	require.NoError(t, os.Mkdir(dir, 0o700))
	require.NoError(t, os.Chmod(dir, 0o755))
	assert.Empty(t, ownTempOf([]string{root}, project), "one others can enter is not the AI's own")
	require.NoError(t, os.Chmod(dir, 0o700))
	assert.Equal(t, dir, ownTempOf([]string{"/no/such/root", root}, project))
}

func TestExecWallEnforcesWallEnvAndProtectsGitPaths(t *testing.T) {
	s := newExecServer(t)
	s.grants(t, "stella secrets.exec\n")
	project, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	other, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	keep := filepath.Join(project, "keep")
	require.NoError(t, os.MkdirAll(keep, 0o700))

	callWall := func(goos string, wallEnv []string, cwd string) (string, error) {
		raw, err := json.Marshal(map[string]any{"action": "exec", "only": []string{"API_KEY"}, "command": []string{"deploy"}, "cwd": cwd})
		require.NoError(t, err)
		var out bytes.Buffer
		machine := func() (storeExecHost, error) {
			h := execHost(s.h, "ok\n", 0, &s.runs)
			h.sandboxPath = "/build/bin/nexus-sandbox"
			h.wallEnv = wallEnv
			h.goos = goos
			return h, nil
		}
		err = mcpVaultOn(machine, []string{filepath.Join(s.root, "vault", "stella", "work"), project}, bytes.NewReader(raw), &out)
		return out.String(), err
	}

	// Project outside NEXUS_WALL_WRITE is refused.
	_, err = callWall("linux", []string{"NEXUS_WALL_READ=" + project, "NEXUS_WALL_WRITE=" + other}, project)
	require.Error(t, err)
	assert.Contains(t, err.Error(), "NEXUS_WALL_WRITE")

	// Cwd inside NEXUS_WALL_DENY is refused, and NEXUS_WALL_DENY enters --deny args.
	_, err = callWall("linux", []string{"NEXUS_WALL_READ=" + project, "NEXUS_WALL_WRITE=" + project, "NEXUS_WALL_DENY=" + keep}, keep)
	require.Error(t, err)
	assert.Contains(t, err.Error(), "reason=wall")

	// Darwin emits --deny-write for .git/hooks, .git/config, .git/commondir, .mcp.json, and .claude.
	_, err = callWall("darwin", []string{"NEXUS_WALL_READ=" + project, "NEXUS_WALL_WRITE=" + project, "NEXUS_WALL_DENY=" + keep}, project)
	require.NoError(t, err)
	last := s.runs[len(s.runs)-1]
	for _, rel := range protectedProjectPaths {
		want := filepath.Join(project, rel)
		idx := slices.Index(last.argv, want)
		require.Positive(t, idx, "missing %s in %v", want, last.argv)
		assert.Equal(t, "--deny-write", last.argv[idx-1])
	}
	assert.Contains(t, last.env, "NEXUS_WALL_WRITE="+project)
	assert.NotContains(t, last.argv[:slices.Index(last.argv, "--")], "NEXUS_WALL_WRITE")
}

func fnvHex(s string) string {
	h := uint32(2166136261)
	for i := 0; i < len(s); i++ {
		h = (h ^ uint32(s[i])) * 16777619
	}
	const digits = "0123456789abcdef"
	out := make([]byte, 8)
	for i := 7; i >= 0; i-- {
		out[i] = digits[h&0xf]
		h >>= 4
	}
	return string(out)
}

// A walled command starts through /usr/bin/env, which would read a first word holding "=" as a variable: refused before
// anything is decrypted or run. The admin's exec, unwalled, is as before.
func TestAWalledCommandsFirstWordHoldsNoEquals(t *testing.T) {
	t.Parallel()
	s := newExecServer(t)
	s.grants(t, "stella secrets.exec\n")
	project, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	_, err = s.callIn(t, "stella", "work", project, "/build/bin/nexus-sandbox",
		map[string]any{"action": "exec", "only": []string{"API_KEY"}, "command": []string{"HOME=/elsewhere", "deploy"}})
	require.Error(t, err)
	assert.Contains(t, err.Error(), "reason=no-command")
	assert.Empty(t, s.runs)
}
