package main

import (
	"path/filepath"
	"runtime"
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

// outerRoots is each absolute entry that is its own real path: no component of it a link. A root the caller named
// that a link replaced since (whoever writes its parent can rename it) holds nothing, never the place the link names
// (~/.ssh, the person's own files, another AI's directory); the caller names the resolved form of a root that is a
// link by design (macOS's /tmp, /private/tmp) beside it.
func outerRoots(list string) []string {
	var out []string
	for _, p := range strings.Split(list, ":") {
		if !filepath.IsAbs(p) || filepath.Clean(p) != p {
			continue
		}
		if r, err := filepath.EvalSymlinks(p); err == nil && r == p {
			out = append(out, p)
		}
	}
	return out
}

// outerFloor (floor_gen.go, from Nexus's policy/wall_floor.txt) is the places under HOME the outer wall never grants
// and no root of it holds, whatever the caller named: the ssh keys, Nexus's own state, nova-bus's settings, the
// keychains and the person's other logins and credential files.

// outerFloorRead is the one part of the floor a read may still reach: the Nexus server's builds.
const outerFloorRead = ".nexus/server/builds"

func pathUnder(p, r string) bool {
	return p == r || r == "/" || strings.HasPrefix(p, r+"/")
}

// onFloor says whether p is, is inside or holds one of outerFloor under HOME (as given and resolved).
// On macOS, whose file systems ignore case by default, in one case (~/.SSH is ~/.ssh; EvalSymlinks keeps the case it
// was given): a fold only ever refuses more.
func (o *outerWall) onFloor(p string, forRead bool) bool {
	fold := func(s string) string {
		if runtime.GOOS == "darwin" {
			return strings.ToLower(s)
		}
		return s
	}
	p = fold(p)
	for _, h := range o.homes {
		h = fold(h)
		for _, s := range outerFloor {
			if forRead && s == ".nexus" && pathUnder(p, h+"/"+outerFloorRead) {
				continue
			}
			s = fold(s)
			if pathUnder(p, h+"/"+s) || pathUnder(h+"/"+s, p) {
				return true
			}
		}
	}
	return false
}

// holds says whether the resolved path is inside one of roots and off the floor (onFloor). A root that is /, the
// home directory or above it, or on the floor, holds nothing.
func (o *outerWall) holds(resolved string, roots []string, forRead bool) bool {
	if o.onFloor(resolved, forRead) {
		return false
	}
	for _, r := range roots {
		if r == "/" || o.floor(r) || o.onFloor(r, forRead) {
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
