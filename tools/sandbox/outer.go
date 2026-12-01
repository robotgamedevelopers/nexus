package sandbox

import (
	"path/filepath"
	"strings"
)

// The outer wall: when the caller names one in the environment (NEXUS_WALL_READ and NEXUS_WALL_WRITE, colon-joined
// absolute directories, as Nexus's nexus-nova does for an AI's nexus_sandbox call), every --read must resolve inside
// the read list and every --write inside the write list. It is checked here, on the very resolution the wall is built
// from (and on Linux again on the descriptor the rule is added by), so a path that a link changes after a caller
// checked it is refused rather than granted. Without the variables nothing more is checked.
const (
	outerReadVariable  = "NEXUS_WALL_READ"
	outerWriteVariable = "NEXUS_WALL_WRITE"
)

type outerWall struct {
	reads, writes []string
	homes         []string // HOME as given and resolved: a root at or above it holds nothing
}

func envLookup(env []string, name string) (string, bool) {
	for i := len(env) - 1; i >= 0; i-- {
		if v, ok := strings.CutPrefix(env[i], name+"="); ok {
			return v, true
		}
	}
	return "", false
}

// outerWallOf is the outer wall env names, or nil when it names none. Naming only one of the two lists is a wall with
// the other empty: nothing granted there.
func outerWallOf(env []string) *outerWall {
	read, okR := envLookup(env, outerReadVariable)
	write, okW := envLookup(env, outerWriteVariable)
	if !okR && !okW {
		return nil
	}
	o := &outerWall{reads: outerRoots(read), writes: outerRoots(write)}
	if home, ok := envLookup(env, "HOME"); ok && filepath.IsAbs(home) {
		o.homes = []string{filepath.Clean(home)}
		if r, err := filepath.EvalSymlinks(home); err == nil {
			o.homes = append(o.homes, r)
		}
	}
	return o
}

// outerRoots is each absolute entry, as given and as it resolves.
func outerRoots(list string) []string {
	var out []string
	for _, p := range strings.Split(list, ":") {
		if !filepath.IsAbs(p) {
			continue
		}
		out = append(out, filepath.Clean(p))
		if r, err := filepath.EvalSymlinks(p); err == nil {
			out = append(out, r)
		}
	}
	return out
}

// holds says whether the resolved path is inside one of roots. A root that is /, the home directory or above it
// holds nothing.
func (o *outerWall) holds(resolved string, roots []string) bool {
	for _, r := range roots {
		if r == "/" || o.floor(r) {
			continue
		}
		if resolved == r || strings.HasPrefix(resolved, r+"/") {
			return true
		}
	}
	return false
}

func (o *outerWall) floor(root string) bool {
	for _, h := range o.homes {
		if h == root || strings.HasPrefix(h, root+"/") {
			return true
		}
	}
	return false
}

// outerEnv is the outer wall's variables from env, for the hidden child that builds the wall again.
func outerEnv(env []string) []string {
	var out []string
	for _, name := range []string{outerReadVariable, outerWriteVariable} {
		if v, ok := envLookup(env, name); ok {
			out = append(out, name+"="+v)
		}
	}
	return out
}
