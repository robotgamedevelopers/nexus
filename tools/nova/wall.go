package main

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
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

// floorStores (floor_gen.go, from policy/wall_floor.txt) are the places under HOME no grant reaches and no wall root
// holds, whatever the server named: the ssh keys, nexus's own state, nova-bus's settings, the keychains and the
// person's other logins and credential files.

// floorReadable is the one part of the floor a read may still reach: this server's builds (the install the wall
// reads), never ~/.nexus above it or beside it.
const floorReadable = ".nexus/server/builds"

func under(p, r string) bool {
	return p == r || r == "/" || strings.HasPrefix(p, r+"/")
}

// foldFloor is how a path is compared with the floor: on macOS, whose file systems ignore case by default, in one case,
// so ~/.SSH is ~/.ssh (filepath.EvalSymlinks keeps the case it was given). A fold only ever refuses more.
func foldFloor(p string) string {
	if runtime.GOOS == "darwin" {
		return strings.ToLower(p)
	}
	return p
}

// inFloor says whether p is, is inside or holds one of the floor's places under any of homes. A read inside this
// server's builds directory (forRead) is not.
func inFloor(p string, homes []string, forRead bool) bool {
	p = foldFloor(p)
	for _, home := range homes {
		home = foldFloor(home)
		for _, s := range floorStores {
			store := home + "/" + foldFloor(s)
			if forRead && s == ".nexus" && under(p, home+"/"+floorReadable) {
				continue
			}
			if under(p, store) || under(store, p) {
				return true
			}
		}
	}
	return false
}

// plainRoot says whether a wall root holds anything: no component of it is a link (each one there a directory; the
// rest, from the first not there, not yet made). The server names roots by their names and checks them when it starts
// the driver; a root that a link replaced since (whoever can write its parent can rename it) holds nothing, rather
// than what the link names. A grant is judged as the file system resolves it, so a root that is not its own real path
// (macOS's /tmp, which is /private/tmp) holds nothing either: the server names the resolved form beside it.
func plainRoot(root string) bool {
	if !filepath.IsAbs(root) || filepath.Clean(root) != root {
		return false
	}
	p := "/"
	for _, part := range strings.Split(root, "/")[1:] {
		p = filepath.Join(p, part)
		info, err := os.Lstat(p)
		if errors.Is(err, fs.ErrNotExist) {
			return true
		}
		if err != nil || !info.IsDir() {
			return false
		}
	}
	return true
}

// floorRoot says whether a wall root may hold nothing: the file system's root, the home directory or above it, or a
// root that is, holds or is inside one of the floor's places. The server never names one (src/policy/host.cpp
// wallFloor), and a root that resolves to one is not a plain root (plainRoot).
func floorRoot(root string, homes []string, forRead bool) bool {
	for _, home := range homes {
		if home == root || strings.HasPrefix(home, root+"/") {
			return true
		}
	}
	return root == "/" || inFloor(root, homes, forRead)
}

// within says whether path, as the file system resolves it, is inside one of roots: each a plain root (plainRoot), not
// on the floor (floorRoot).
func within(path string, roots []string, homes []string, forRead bool) bool {
	for _, r := range roots {
		if floorRoot(r, homes, forRead) || !plainRoot(r) {
			continue
		}
		if under(path, r) {
			return true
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

// resolvedGrants is nova-sandbox's arguments with each --read and --write value as the wall check resolved it
// (`checked`, from checkedGrants): the very path that was checked is the one granted, never one a second resolution
// finds after a link was swapped in. A value the check did not see is resolved now.
func resolvedGrants(args []string, checked map[string]string) []string {
	out := append([]string(nil), args...)
	for i := 0; i+1 < len(out) && out[i] != "--"; i++ {
		if out[i] == "--read" || out[i] == "--write" {
			clean := filepath.Clean(out[i+1])
			if r, ok := checked[clean]; ok {
				out[i+1] = r
			} else {
				out[i+1] = realPath(clean)
			}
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
// write in the write list, as the file system resolves it (the form nova-sandbox is given), never on the floor.
func wallHolds(reads, writes []string, env []string) error {
	_, err := checkedGrants(reads, writes, env)
	return err
}

// checkedGrants is wallHolds, with each grant as it was resolved for the check (by its cleaned form), for
// resolvedGrants to hand nova-sandbox: one resolution, checked and granted.
func checkedGrants(reads, writes []string, env []string) (map[string]string, error) {
	resolved := map[string]string{}
	if len(reads) == 0 && len(writes) == 0 {
		return resolved, nil
	}
	readRoots, okR := wallList(env, wallReadVariable)
	writeRoots, okW := wallList(env, wallWriteVariable)
	if !okR || !okW {
		return nil, errors.New("this server named no process wall (" + wallReadVariable + ", " + wallWriteVariable +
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
			// Resolved once: the deny, floor and wall checks and the grant (resolvedGrants) all take this one path.
			real := realPath(clean)
			resolved[clean] = real
			for _, p := range []string{clean, real} {
				for _, d := range denied {
					if p == d || strings.HasPrefix(p, d+"/") {
						return fmt.Errorf("%s %s is inside %s, a directory this AI is kept out of", flag, g, d)
					}
				}
			}
			// Judged as it resolves, the form nova-sandbox is given (resolvedGrants): /tmp/x on macOS is
			// /private/tmp/x, and a link inside a root to a place outside the wall is outside it.
			if inFloor(clean, homes, flag == "read") || inFloor(real, homes, flag == "read") {
				return fmt.Errorf("%s %s is, holds or is inside ~/.ssh, ~/.nexus, ~/.config/nova-bus or a credential "+
					"store, which no grant reaches", flag, g)
			}
			if !within(real, roots, homes, flag == "read") {
				return fmt.Errorf("%s %s is outside the process wall (docs/policy.md \"The process wall\"): give a "+
					"%s inside one of %s (a root that is a link, or has one in its path, holds nothing)", flag, g, flag,
					strings.Join(roots, " "))
			}
		}
		return nil
	}
	// Named as the tool's own fields, read and write, which the AI gives.
	if err := check("read", reads, readRoots); err != nil {
		return nil, err
	}
	if err := check("write", writes, writeRoots); err != nil {
		return nil, err
	}
	return resolved, nil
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
