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

func within(path string, roots []string) bool {
	for _, r := range roots {
		for _, root := range []string{r, realPath(r)} {
			if path == root || root == "/" || strings.HasPrefix(path, root+"/") {
				return true
			}
		}
	}
	return false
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
	check := func(flag string, grants, roots []string) error {
		for _, g := range grants {
			if !filepath.IsAbs(g) {
				return fmt.Errorf("%s %s is not an absolute path", flag, g)
			}
			clean := filepath.Clean(g)
			if !within(clean, roots) || !within(realPath(clean), roots) {
				return fmt.Errorf("%s %s is outside the process wall (docs/policy.md \"The process wall\"); %s is "+
					"limited to: %s", flag, g, flag, strings.Join(roots, " "))
			}
		}
		return nil
	}
	if err := check("--read", reads, readRoots); err != nil {
		return err
	}
	return check("--write", writes, writeRoots)
}
