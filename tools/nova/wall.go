package main

import (
	"errors"
	"fmt"
	"path/filepath"
	"strings"
)

// The process wall (docs/policy.md "The process wall"; policy/rules/server/wall.star): nexus-server names, in its
// drivers' environment, the directories everything it starts may read and write, each list colon-joined. A
// nexus_sandbox grant outside them is refused before nova-sandbox runs, so no AI's command is granted the home
// directory, Music, Documents or another place the person keeps their own files (Glenn, 2026-11-30: "by default it
// accesses the one work directory where the AIs are under, and tmp dirs and that's it").
const (
	wallReadVariable  = "NEXUS_WALL_READ"
	wallWriteVariable = "NEXUS_WALL_WRITE"
	// A limited AI's keep-outs: never granted, and denied to nova-sandbox even inside a grant (--deny).
	wallDenyVariable = "NEXUS_WALL_DENY"
)

// realPath is the path as the file system resolves it, or as given (cleaned) when it is not there.
var realPath = func(p string) string {
	if r, err := filepath.EvalSymlinks(p); err == nil {
		return r
	}
	return filepath.Clean(p)
}

func wallList(env []string, name string) ([]string, bool) {
	for i := len(env) - 1; i >= 0; i-- {
		if v, ok := strings.CutPrefix(env[i], name+"="); ok {
			var out []string
			for _, p := range strings.Split(v, ":") {
				if filepath.IsAbs(p) {
					out = append(out, filepath.Clean(p))
				}
			}
			return out, true
		}
	}
	return nil, false
}

// floorRoot says whether a wall root may hold nothing: the file system's root, or the home directory or above it. The
// server never names one (src/policy/host.cpp wallFloor), but a root it named can be replaced later by a link to one,
// and then it would hold every path: such a root, as given or as it resolves, holds nothing here.
func floorRoot(root string, homes []string) bool {
	for _, home := range homes {
		if home == root || strings.HasPrefix(home, root+"/") {
			return true
		}
	}
	return root == "/"
}

func within(path string, roots []string, homes []string) bool {
	for _, r := range roots {
		real := realPath(r)
		if floorRoot(r, homes) || floorRoot(real, homes) {
			continue
		}
		for _, root := range []string{r, real} {
			if path == root || strings.HasPrefix(path, root+"/") {
				return true
			}
		}
	}
	return false
}

func envValue(env []string, name string) string {
	for i := len(env) - 1; i >= 0; i-- {
		if v, ok := strings.CutPrefix(env[i], name+"="); ok {
			return v
		}
	}
	return ""
}

// resolvedGrants is nova-sandbox's arguments with each --read and --write value as the file system resolves it now.
func resolvedGrants(args []string) []string {
	out := append([]string(nil), args...)
	for i := 0; i+1 < len(out) && out[i] != "--"; i++ {
		if out[i] == "--read" || out[i] == "--write" {
			out[i+1] = realPath(filepath.Clean(out[i+1]))
			i++
		}
	}
	return out
}

// withDenies is nova-sandbox's arguments with a --deny for each directory the wall keeps this AI out of, first.
func withDenies(args, env []string) []string {
	denies, _ := wallList(env, wallDenyVariable)
	var out []string
	for _, d := range denies {
		out = append(out, "--deny", d)
	}
	return append(out, args...)
}

// grantedDir is the first --write in nova-sandbox's arguments, else the first --read, else "".
func grantedDir(args []string) string {
	var read string
	for i := 0; i+1 < len(args) && args[i] != "--"; i++ {
		switch args[i] {
		case "--write":
			return args[i+1]
		case "--read":
			if read == "" {
				read = args[i+1]
			}
			i++
		}
	}
	return read
}

// wallEnv is the wall's two variables as this helper was given them, for nova-sandbox to check its grants against.
func wallEnv(env []string) []string {
	var out []string
	for _, name := range []string{wallReadVariable, wallWriteVariable} {
		for i := len(env) - 1; i >= 0; i-- {
			if strings.HasPrefix(env[i], name+"=") {
				out = append(out, env[i])
				break
			}
		}
	}
	return out
}

// wallHolds says why a grant is outside the wall, or nil when every one is inside: each read in the read list, each
// write in the write list, both as given and as the file system resolves it.
func wallHolds(reads, writes []string, env []string) error {
	if len(reads) == 0 && len(writes) == 0 {
		return nil
	}
	readRoots, okR := wallList(env, wallReadVariable)
	writeRoots, okW := wallList(env, wallWriteVariable)
	if !okR || !okW {
		return errors.New("this server named no process wall (" + wallReadVariable + ", " + wallWriteVariable +
			"), so nexus_sandbox grants no directory; run it with no read or write")
	}
	var homes []string
	if home := envValue(env, "HOME"); filepath.IsAbs(home) {
		homes = []string{filepath.Clean(home), realPath(home)}
	}
	denies, _ := wallList(env, wallDenyVariable)
	var denied []string
	for _, d := range denies {
		denied = append(denied, d, realPath(d))
	}
	check := func(flag string, grants, roots []string) error {
		for _, g := range grants {
			if !filepath.IsAbs(g) {
				return fmt.Errorf("%s %s is not an absolute path", flag, g)
			}
			clean := filepath.Clean(g)
			for _, p := range []string{clean, realPath(clean)} {
				for _, d := range denied {
					if p == d || strings.HasPrefix(p, d+"/") {
						return fmt.Errorf("%s %s is inside %s, a directory this AI is kept out of", flag, g, d)
					}
				}
			}
			if !within(clean, roots, homes) || !within(realPath(clean), roots, homes) {
				return fmt.Errorf("%s %s is outside the process wall (docs/policy.md \"The process wall\"): give a "+
					"%s inside one of %s", flag, g, flag, strings.Join(roots, " "))
			}
		}
		return nil
	}
	// Named as the tool's own fields, read and write, which the AI gives.
	if err := check("read", reads, readRoots); err != nil {
		return err
	}
	return check("write", writes, writeRoots)
}

// cacheWallHolds enforces NEXUS_WALL_DENY unconditionally and NEXUS_WALL_READ/WRITE when set on nexus_go_cache_clean.
func cacheWallHolds(reads, writes, env []string) error {
	denies, _ := wallList(env, wallDenyVariable)
	var denied []string
	for _, d := range denies {
		denied = append(denied, d, realPath(d))
	}
	for _, g := range append(append([]string(nil), reads...), writes...) {
		clean := filepath.Clean(g)
		for _, p := range []string{clean, realPath(clean)} {
			for _, d := range denied {
				if p == d || strings.HasPrefix(p, strings.TrimSuffix(d, "/")+"/") {
					return fmt.Errorf("%s is inside %s, a directory this AI is kept out of", g, d)
				}
			}
		}
	}
	if _, okR := wallList(env, wallReadVariable); okR {
		return wallHolds(reads, writes, env)
	}
	if _, okW := wallList(env, wallWriteVariable); okW {
		return wallHolds(reads, writes, env)
	}
	return nil
}
